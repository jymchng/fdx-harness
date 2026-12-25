/* fdx - tests/test_approvals.c
 * Execution Engine PRD 6: approval center (6.4) with expiry, shared context
 * (7.3), direct agent messaging (7.2), findings + critical gate (11.3). */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

int main(void) {
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-approvals");
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf %s && mkdir -p %s", proj, proj);
    system(cmd);

    Config cfg;
    config_defaults(&cfg);
    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, "lead agent");
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);
    Agent *w = mgr_create_idle(&mgr, NULL);
    mgr_set_role(w, ROLE_CODER, CAP_READ | CAP_WRITE);   /* no shell (PRD 6.3 tiers) */

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "test0001", proj, eerr, sizeof eerr) == 0);

    /* ---------- approval center (PRD 6.4) ---------- */
    ApprovalRec *r = ac_raise(&e, w, "Execute command", "make install",
                              "wants to install", 2, 300);
    CHECK(r && r->state == AR_PENDING && r->agent_id == w->id);
    CHECK(r->expires > r->created);
    CHECK(ac_pending_for_agent(&e.ac, w->id) == r);
    JVal *list = ac_list_json(&e.ac, 1);
    CHECK(j_arr_len(list) == 1);
    j_free(list);
    CHECK(ac_respond(&e, r->id, "approve", "user") == 0);
    CHECK(r->state == AR_APPROVED);
    CHECK(ac_respond(&e, r->id, "reject", "user") == -2);  /* not pending anymore */
    CHECK(ac_respond(&e, "apr-999", "approve", "user") == -1);

    /* rejection resolves the agent's gate (PRD 6.4: explicit resolution) */
    ApprovalRec *r2 = ac_raise(&e, w, "Write file", "src/x.c", "wants to write", 1, 300);
    /* simulate the agent's blocking gate as the engine does */
    pthread_mutex_lock(&w->mx);
    Approval *gate = approval_new("create", "Write file", "src/x.c", "reason", "1 hello", 0);
    CHECK(gate->preview && !strcmp(gate->preview, "1 hello"));
    w->req = gate;
    pthread_mutex_unlock(&w->mx);
    CHECK(ac_respond(&e, r2->id, "reject", "user") == 0);
    pthread_mutex_lock(&w->mx);
    int resolved = gate->resolved && !gate->allow;
    w->req = NULL;
    pthread_mutex_unlock(&w->mx);
    CHECK(resolved);
    approval_free(gate);

    /* expiry: expired requests resolve as denial (PRD 6.4 expiration) */
    ApprovalRec *r3 = ac_raise(&e, w, "Execute command", "make", "wants", 1, 1);
    pthread_mutex_lock(&w->mx);
    gate = approval_new("run", "Execute command", "make", "reason", NULL, 0);
    w->req = gate;
    pthread_mutex_unlock(&w->mx);
    msleep(1100);
    ac_expire(&e, time(NULL));
    CHECK(r3->state == AR_EXPIRED);
    pthread_mutex_lock(&w->mx);
    resolved = gate->resolved && !gate->allow;
    w->req = NULL;
    pthread_mutex_unlock(&w->mx);
    CHECK(resolved);
    approval_free(gate);

    /* the card preview shows what changes, bounded */
    char *pv = perm_approval_preview(NULL, "hello\nworld\n");
    CHECK(pv && strstr(pv, "  1 hello") && strstr(pv, "  2 world"));
    free(pv);
    pv = perm_approval_preview("old line\n", "new line\n");
    CHECK(pv && strstr(pv, "- old line") && strstr(pv, "+ new line"));
    free(pv);
    CHECK(perm_approval_preview(NULL, "") == NULL);
    Sb many; sb_init(&many);
    for (int i = 1; i <= 500; i++) sb_addf(&many, "line-%d\n", i);
    pv = perm_approval_preview(NULL, many.s);
    CHECK(pv && strstr(pv, "500 line-500\n") && !strstr(pv, "NOT SHOWN"));     /* all of it */
    free(pv);
    pv = perm_preview_cut("one\ntwo\nthr\xC3\xA9\nfour", 12);
    CHECK(pv && !strcmp(pv, "NOT SHOWN: the last 7 bytes, 2 lines. Only the beginning is here.\none\ntwo\nthr\n"));
    free(pv);

    /* the record that `fdx approval` answers has all of a command */
    ApprovalRec *whole = ac_raise(&e, NULL, "Execute command", many.s, many.s, 1, 0);
    CHECK(whole && !strcmp(whole->target, many.s) && !strcmp(whole->reason, many.s));
    sb_free(&many);

    /* ---------- direct messaging (PRD 7.2) ---------- */
    char merr[256];
    CHECK(mail_send(&e, "lead", "coder-1", "message", "please check the diff", merr, sizeof merr) == -1); /* no such agent */
    CHECK(mail_send(&e, "lead", w->name, "request_help", "please check the diff", merr, sizeof merr) == 0);
    CHECK(e.mail.n == 1 && strcmp(e.mail.m[0].kind, "request_help") == 0);
    /* the message was delivered to the agent queue (async, PRD 7.2) */
    pthread_mutex_lock(&w->mx);
    int queued = w->nq > 0;
    pthread_mutex_unlock(&w->mx);
    CHECK(queued);
    JVal *mlist = mail_list_json(&e, w->name);
    CHECK(j_arr_len(mlist) == 1);
    j_free(mlist);

    /* ---------- shared context (PRD 7.3) ---------- */
    CHECK(sctx_publish(&e, "architecture", "runtime uses one process per session", w->name) == 0);
    CHECK(sctx_publish(&e, "api-contract", "IPC is JSON framed", w->name) == 0);
    CHECK(sctx_publish(&e, "architecture", "updated: sessions own their sockets", w->name) == 0);
    CHECK(e.sctx.n == 2);            /* same key updates in place */
    JVal *hits = sctx_search(&e, "sockets");
    CHECK(j_arr_len(hits) == 1);
    j_free(hits);
    hits = sctx_search(&e, "");
    CHECK(j_arr_len(hits) == 2);
    j_free(hits);

    /* ---------- findings + critical gate (PRD 11.3) ---------- */
    CHECK(rl_add(&e, SEV_LOW, "src/a.c", 10, "long line", "evidence", "wrap") != NULL);
    CHECK(rl_add(&e, SEV_CRITICAL, "src/b.c", 20, "hardcoded secret", "password=\"x\"", "use env") != NULL);
    CHECK(e.findings.n == 2);
    CHECK(rl_critical_open(&e.findings) == 1);
    JVal *flist = rl_list_json(&e.findings);
    CHECK(j_arr_len(flist) == 2);
    j_free(flist);

    engine_free(&e);
    mgr_free(&mgr);

    char cmd2[300];
    snprintf(cmd2, sizeof cmd2, "rm -rf %s", proj);
    system(cmd2);
    if (fails == 0) printf("test_approvals: ALL PASSED\n");
    else printf("test_approvals: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

/* fdx - tests/test_storage.c: persistence round-trip (flat backend). */
#include "../src/storage.h"
#include "../src/events.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    Config cfg;
    config_defaults(&cfg);

    /* --- session 1: create agent + messages, flush --- */
    setenv("HOME", "/tmp/fdx_test_home", 1);
    fs_mkdir_p("/tmp/fdx_test_home");
    /* conversations that a build without SQLite left there */
    char dir[] = "/tmp/fdx_test_home/.local/share/fdx/sessions";
    size_t nf = 0;
    char **files = fs_list_dir(dir, &nf);
    for (size_t i = 0; files && i < nf; i++) {
        char *path = path_join(dir, files[i]);
        if (str_ends_with(files[i], ".fdx")) unlink(path);
        free(path);
    }
    fs_free_list(files, nf);

    AgentMgr m1;
    mgr_init(&m1, "/tmp/fdx_test_project", &cfg);
    CHECK(storage_open("/tmp/fdx_test_project") == 0);

    Agent *a = mgr_create_idle(&m1, "Implement authentication");
    pthread_mutex_lock(&a->mx);
    Msg *um = conv_add_user(&a->conv, "Implement authentication", NULL, 0);
    Msg *am = conv_add_agent(&a->conv);
    msg_append(am, "I'll add JWT authentication.", strlen("I'll add JWT authentication."));
    Msg *act = conv_add_activity(&a->conv, "Read 2 files · main.c, server.c", NULL, ACT_DONE);
    Msg *bad_cmd = conv_add_activity(&a->conv, "Ran false · exit 1", "Error: exit 1", ACT_FAIL);
    Msg *cut_off = conv_add_activity(&a->conv, "Ran sleep 100", "", ACT_RUNNING);
    Msg *mark = conv_add_system(&a->conv, "Compacted.");
    msg_set_detail(mark, "the summary,\nit's long");
    a->status = AG_DONE;
    pthread_mutex_unlock(&a->mx);
    (void)um; (void)act;

    Attachment *at = att_new("1", "log line one\nlog line two\n");
    Msg *um2 = conv_add_user(&a->conv, "check this pasted-text-one", NULL, 0);
    um2->atts = xrealloc(um2->atts, sizeof *um2->atts);
    um2->atts[0] = at;
    um2->natt = 1;

    storage_save_agent(a);
    storage_save_message(a, um);
    storage_save_message(a, am);
    storage_note_activity(a, act);
    storage_note_activity(a, bad_cmd);
    storage_note_activity(a, cut_off);
    storage_save_message(a, mark);
    storage_save_message(a, um2);
    storage_save_attachment(a, um2, at);
    /* a compaction: text that looks like the file's own lines and like SQL */
    CHECK(um2->id > 0);
    agent_set_summary(a, "it's done;\nEND\nM 9 0 0 3\nA 1", um2->id);
    storage_flush();
    storage_close();

    /* --- session 2: load and verify --- */
    AgentMgr m2;
    mgr_init(&m2, "/tmp/fdx_test_project", &cfg);
    storage_open("/tmp/fdx_test_project");
    int n = storage_load(&m2);
    CHECK(n == 1);
    if (n == 1) {
        Agent *b = m2.a[0];
        fprintf(stderr, "debug: conv.n=%zu task=[%s]\n", b->conv.n, b->task ? b->task : "(null)");
        for (size_t i = 0; i < b->conv.n; i++)
            fprintf(stderr, "  msg %zu type=%d text=%.40s\n", i, b->conv.msgs[i]->type,
                    b->conv.msgs[i]->text ? b->conv.msgs[i]->text : b->conv.msgs[i]->act.summary);
        CHECK(strcmp(b->name, "agent-1") == 0);
        CHECK(b->task && strcmp(b->task, "Implement authentication") == 0);
        CHECK(b->status == AG_DONE);
        CHECK(b->conv.n == 7);
        CHECK(b->summary && !strcmp(b->summary, "it's done;\nEND\nM 9 0 0 3\nA 1"));
        CHECK(b->conv.n == 7 && b->summary_from == b->conv.msgs[6]->id);
        if (b->conv.n == 7) {
            CHECK(b->conv.msgs[2]->act.status == ACT_DONE);
            CHECK(b->conv.msgs[3]->act.status == ACT_FAIL);
            CHECK(b->conv.msgs[3]->act.detail && !strcmp(b->conv.msgs[3]->act.detail, "Error: exit 1"));
            CHECK(b->conv.msgs[4]->act.status == ACT_FAIL);     /* it ended with its session */
            CHECK(b->conv.msgs[5]->type == MSG_SYSTEM && !strcmp(b->conv.msgs[5]->text, "Compacted."));
            CHECK(b->conv.msgs[5]->act.detail &&
                  !strcmp(b->conv.msgs[5]->act.detail, "the summary,\nit's long"));
            CHECK(strcmp(b->conv.msgs[0]->text, "Implement authentication") == 0);
            CHECK(strstr(b->conv.msgs[1]->text, "JWT") != NULL);
            CHECK(b->conv.msgs[2]->type == MSG_ACTIVITY);
            CHECK(strcmp(b->conv.msgs[2]->act.summary, "Read 2 files · main.c, server.c") == 0);
            CHECK(b->conv.msgs[6]->natt == 1);
            if (b->conv.msgs[6]->natt == 1) {
                CHECK(strstr(b->conv.msgs[6]->atts[0]->content, "log line two") != NULL);
            }
        }
    }
    storage_close();

    /* --- cleared and written again, with a whole prompt as its task --- */
    AgentMgr m4, m5;
    mgr_init(&m4, "/tmp/fdx_test_project_long", &cfg);
    storage_open("/tmp/fdx_test_project_long");
    char *prompt = xmalloc(9001);
    memset(prompt, 'x', 9000);
    prompt[9000] = 0;
    Agent *lng = mgr_create_idle(&m4, prompt);
    storage_save_agent(lng);
    storage_clear_agent(lng);
    storage_save_agent(lng);
    storage_save_message(lng, conv_add_user(&lng->conv, prompt, NULL, 0));
    int gone = conv_add_user(&lng->conv, "taken back", NULL, 0)->id;
    storage_save_message(lng, lng->conv.msgs[lng->conv.n - 1]);
    conv_remove(&lng->conv, gone);
    storage_delete_message(lng, gone);
    storage_flush();
    storage_close();
    mgr_init(&m5, "/tmp/fdx_test_project_long", &cfg);
    storage_open("/tmp/fdx_test_project_long");
    CHECK(storage_load(&m5) == 1 && m5.a[0]->conv.n == 1);
    storage_close();
    mgr_free(&m4);
    mgr_free(&m5);
    free(prompt);

    /* the list of all projects, and a conversation as text */
    storage_set_namespace("0a1b2c3d");
    storage_open("/tmp/fdx_test_project");
    AgentMgr m6;
    mgr_init(&m6, "/tmp/fdx_test_project", &cfg);
    CHECK(storage_load(&m6) == 0);
    Agent *said = mgr_create_idle(&m6, "list me");
    Msg *q = conv_add_user(&said->conv, "one\n\ttwo \x1b[31m", NULL, 0), *an = conv_add_agent(&said->conv);
    msg_append(an, "an answer", 9);
    storage_save_agent(said);
    storage_save_message(said, q);
    storage_save_message(said, an);
    storage_flush();
    storage_close();
    storage_set_namespace("");
    StoredSession *all = NULL;
    size_t nall = 0, there = 0;
    CHECK(storage_list_sessions(NULL, &all, &nall) >= 1);
    for (size_t i = 0; i < nall; i++) there += !strcmp(all[i].project, "/tmp/fdx_test_project") && !strcmp(all[i].id, "0a1b2c3d");
    CHECK(there == 1);
    free(all);
    char *text = storage_read_text("/tmp/fdx_test_project", "0a1b2c3d", 1000);
    CHECK(text && !strncmp(text, "> one\n   two <", 13) && strstr(text, "\n\nan answer\n") && !strchr(text, '\x1b'));
    free(text);
    text = storage_read_text("/tmp/fdx_test_project", "0a1b2c3d", 11);
    CHECK(text && !strcmp(text, "(the beginning is not shown)\nan answer\n"));
    free(text);
    CHECK(storage_read_text("/tmp/fdx_test_project", "ffffffff", 100) == NULL);
    CHECK(storage_delete_session("/tmp/fdx_test_project", "0a1b2c3d") == 0);
    mgr_free(&m6);

    /* a folder's name is only a name: with an apostrophe, and a long one */
    static char odd[2000] = "/tmp/fdx_test_it's", evil[] = "/tmp/x'; DELETE FROM messages; --";
    for (int i = 0; i < 9; i++) strcat(odd, "/a-long-name-of-a-folder-a-long-name-of-a-folder-a-long-name-of-a-folder-a-long-name-of-a-folder's");
    const char *names[] = { "/tmp/fdx_test_other", "/tmp/fdx_test_it's", odd, evil };
    for (int i = 0; i < 4; i++) {
        char id[9];
        snprintf(id, sizeof id, "0000000%d", i + 1);
        storage_set_namespace(id);
        storage_delete_session(names[i], id);          /* of a run that was cut off */
        AgentMgr one, two;
        mgr_init(&one, names[i], &cfg);
        mgr_init(&two, names[i], &cfg);
        CHECK(storage_open(names[i]) == 0 && storage_load(&one) == 0);
        Agent *w = mgr_create_idle(&one, "it's here");
        Msg *line = conv_add_user(&w->conv, "it's said", NULL, 0);
        storage_save_agent(w);
        storage_save_message(w, line);
        storage_flush();
        storage_close();
        CHECK(storage_open(names[i]) == 0);
        CHECK(storage_load(&two) == 1 && two.a[0]->conv.n == 1 && !strcmp(two.a[0]->conv.msgs[0]->text, "it's said"));
        storage_close();
        StoredSession *v = NULL;
        size_t nv = 0;
        CHECK(storage_list_sessions(names[i], &v, &nv) == 1 && !strcmp(v[0].id, id) && v[0].msg_count == 1);
        free(v);
        if (i) CHECK(storage_delete_session(names[i], id) == 0);
        CHECK(storage_list_sessions(names[0], &v, &nv) == 1 && v[0].msg_count == 1);   /* that of another project */
        free(v);
        mgr_free(&one);
        mgr_free(&two);
    }
    CHECK(storage_delete_session(names[0], "00000001") == 0);
    storage_set_namespace("");

    /* --- a damaged file: a length that no file holds, impossible numbers.
     * Only the flat backend has such a file (*.fdx). --- */
    files = fs_list_dir(dir, &nf);
    static const char bad[] =
        "FDXSESSION1\nA 2147483647 0 1 1 1 1\nx\ny\n"
        "A 3 77 1 1 4 4\nname\ntask\n"
        "M 1 0 1 18446744073709551615\nhello\n";
    int flat = 0;
    for (size_t i = 0; files && i < nf; i++) {
        if (!str_ends_with(files[i], ".fdx")) continue;
        char *path = path_join(dir, files[i]);
        CHECK(fs_write_file(path, bad, sizeof bad - 1) == 0);
        free(path);
        flat = 1;
    }
    fs_free_list(files, nf);
    AgentMgr m3;
    mgr_init(&m3, "/tmp/fdx_test_project", &cfg);
    storage_open("/tmp/fdx_test_project");
    int n3 = storage_load(&m3);
    CHECK(n3 == 1);
    if (flat && n3 == 1) {
        CHECK(m3.a[0]->status == AG_STOPPED && m3.a[0]->conv.n == 1);
        CHECK(m3.next_id == 4);
    }
    mgr_free(&m3);
    mgr_free(&m1);
    mgr_free(&m2);
    att_free(at);

    if (fails == 0) { printf("test_storage: OK\n"); return 0; }
    return 1;
}

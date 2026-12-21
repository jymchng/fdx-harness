/* fdx - integration.c: integration engine (Execution Engine PRD 9).
 *
 * Collects completed agents' contributions, inspects the relationship
 * between changes, detects overlapping/incompatible modifications and
 * applies non-conflicting changes into the shared project root.
 *
 * Conflict model (PRD 9.4):
 *   - two agents changed the same path -> conflict, first-completed writer
 *     is applied, the other is recorded and never silently discarded
 *   - the shared file moved on since the agent's snapshot (base drift) ->
 *     conflict for that path
 *   - workspaces and their diffs are preserved until integration is
 *     validated or the user explicitly discards them */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

typedef struct Applied { char path[256]; char after_hash[32]; } Applied;

static Applied *G_APPLIED = NULL;
static size_t G_NAPPLIED, G_CAPAPPLIED;

static unsigned hash_buf(const char *s, size_t n) {
    unsigned h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 16777619u; }
    return h;
}

static void applied_reset(void) { G_NAPPLIED = 0; }

static int applied_mark(const char *path, const char *after, size_t alen) {
    if (G_NAPPLIED == G_CAPAPPLIED) {
        G_CAPAPPLIED = G_CAPAPPLIED ? G_CAPAPPLIED * 2 : 16;
        G_APPLIED = xrealloc(G_APPLIED, G_CAPAPPLIED * sizeof *G_APPLIED);
    }
    Applied *a = &G_APPLIED[G_NAPPLIED++];
    snprintf(a->path, sizeof a->path, "%s", path);
    snprintf(a->after_hash, sizeof a->after_hash, "%08x", hash_buf(after ? after : "", alen));
    return 0;
}

static Applied *applied_find(const char *path) {
    for (size_t i = 0; i < G_NAPPLIED; i++)
        if (strcmp(G_APPLIED[i].path, path) == 0) return &G_APPLIED[i];
    return NULL;
}

int integ_collect_and_apply(struct Engine *e, IntegResult *res) {
    memset(res, 0, sizeof *res);
    applied_reset();
    char conflict_list[64][256];
    size_t conflicts_seen = 0;
    AgentMgr *m = e->mgr;
    Sb rep; sb_init(&rep);
    sb_add(&rep, "Integration report:\n");
    Sb conflicts; sb_init(&conflicts);
    Sb applied; sb_init(&applied);

    pthread_mutex_lock(&e->mx);
    char mission_id[24];
    snprintf(mission_id, sizeof mission_id, "%s", e->mission.id);
    pthread_mutex_unlock(&e->mx);

    for (size_t ai = 0; ai < m->n; ai++) {
        Agent *a = m->a[ai];
        pthread_mutex_lock(&a->mx);
        size_t nch = a->nch;
        Change *changes = NULL;
        if (nch) {
            changes = xmalloc(nch * sizeof *changes);
            for (size_t i = 0; i < nch; i++) {
                changes[i].path = xstrdup(a->changes[i].path);
                changes[i].before = a->changes[i].before ? xstrndup(a->changes[i].before, a->changes[i].before_len) : NULL;
                changes[i].before_len = a->changes[i].before_len;
                changes[i].after = a->changes[i].after ? xstrndup(a->changes[i].after, a->changes[i].after_len) : NULL;
                changes[i].after_len = a->changes[i].after_len;
                changes[i].status = a->changes[i].status;
            }
        }
        char aname[32];
        snprintf(aname, sizeof aname, "%s", a->name);
        pthread_mutex_unlock(&a->mx);
        log_msg(LOG_DEBUG, "integration: agent %s has %zu change(s)", aname, nch);

        for (size_t i = 0; i < nch; i++) {
            Change *ch = &changes[i];
            const char *path = ch->path;

            /* base drift: shared file changed since the agent's snapshot */
            char *abs = path_join(e->project, path);
            char *cur = NULL; size_t curlen = 0;
            int cur_exists = fs_exists(abs) && fs_read_file(abs, &cur, &curlen) == 0;
            int conflict = 0;
            const char *why = "";

            Applied *ap = applied_find(path);
            if (ap) {
                char curhash[32], afterhash[32];
                snprintf(curhash, sizeof curhash, "%08x",
                         hash_buf(cur ? cur : "", cur_exists ? curlen : 0));
                snprintf(afterhash, sizeof afterhash, "%08x",
                         hash_buf(ch->after ? ch->after : "", ch->after ? ch->after_len : 0));
                if (strcmp(curhash, ap->after_hash) != 0) {
                    conflict = 1;
                    why = "another agent already modified this path differently";
                } else if (strcmp(curhash, afterhash) != 0) {
                    /* path already integrated from another agent with
                     * different content than ours -> conflict (PRD 9.4) */
                    conflict = 1;
                    why = "overlapping modification with another agent";
                } else {
                    /* identical content: nothing to apply, not a conflict */
                    sb_addf(&rep, "  duplicate %s (%s) already integrated\n", path, aname);
                }
            } else if (cur_exists && ch->before && ch->before_len > 0 &&
                       (curlen != ch->before_len ||
                        memcmp(cur, ch->before, curlen) != 0)) {
                conflict = 1;
                why = "project file changed since the agent's workspace snapshot";
            }

            if (conflict) {
                res->conflicts++;
                if (conflicts_seen < 64)
                    snprintf(conflict_list[conflicts_seen++], 256, "%s", path);
                sb_addf(&conflicts, "%s%s", conflicts.len ? ", " : "", path);
                sb_addf(&rep, "  CONFLICT %s (%s) — %s; contribution preserved in workspace %s\n",
                        path, aname, why, a->ws_id[0] ? a->ws_id : "(shared)");
                JVal *pl = j_obj();
                j_obj_set(pl, "path", j_str(path));
                j_obj_set(pl, "agent", j_str(aname));
                j_obj_set(pl, "reason", j_str(why));
                if (mission_id[0]) j_obj_set(pl, "mission", j_str(mission_id));
                engev_post(e, "workspace.conflict", pl);
            } else {
                int rc;
                if (ch->status == 'D' && !ch->after) {
                    rc = unlink(abs) == 0 ? 0 : -1;
                    if (rc == 0) res->deleted++;
                } else {
                    /* ensure parent directories exist in the shared project
                     * (agents may create new subdirectories, PRD 4.3) */
                    char *dircopy = xstrdup(abs);
                    char *slash = strrchr(dircopy, '/');
                    if (slash && slash != dircopy) {
                        *slash = 0;
                        fs_mkdir_p(dircopy);
                    }
                    free(dircopy);
                    rc = fs_write_file(abs, ch->after ? ch->after : "",
                                       ch->after ? ch->after_len : 0);
                    if (rc == 0) res->applied++;
                }
                if (rc == 0) {
                    applied_mark(path, ch->after, ch->after_len);
                    sb_addf(&applied, "%s%s", applied.len ? "," : "", path);
                    sb_addf(&rep, "  applied %s %s (%s)\n",
                            ch->status == 'A' ? "new file" :
                            ch->status == 'D' ? "deletion" : "change",
                            path, aname);
                    JVal *pl = j_obj();
                    j_obj_set(pl, "path", j_str(path));
                    j_obj_set(pl, "agent", j_str(aname));
                    j_obj_set(pl, "status", j_str(ch->status == 'A' ? "added" :
                                                 ch->status == 'D' ? "deleted" : "modified"));
                    engev_post(e, "workspace.modified", pl);
                } else {
                    sb_addf(&rep, "  FAILED to apply %s (%s)\n", path, aname);
                }
            }
            free(cur);
            free(abs);
            free(changes[i].path);
            free(changes[i].before);
            free(changes[i].after);
        }
        free(changes);

        /* ---- workspace-level collection fallback (PRD 4.3) ----
         * The per-tool change tracker skips no-op writes; a workspace may
         * still hold work the shared project never received (e.g. after a
         * crash before integration). Collect the workspace's changed files
         * against its snapshot manifest and integrate what the tracker
         * missed — an agent's work is never silently discarded (PRD 9.4). */
        Workspace *wsp = a->ws_id[0] ? wsm_by_id(&e->wsm, a->ws_id) : NULL;
        if (wsp && wsp->active) {
            Sb wschanges; sb_init(&wschanges);
            if (wsm_changed_files(&e->wsm, wsp, &wschanges) == 0 && wschanges.len) {
                char *save = NULL;
                for (char *line = strtok_r(wschanges.s, "\n", &save); line;
                     line = strtok_r(NULL, "\n", &save)) {
                    char *tab = strchr(line, '\t');
                    if (!tab) continue;
                    *tab = 0;
                    const char *path = line;
                    const char *basehash = tab + 1;   /* snapshot hash or "-" */

                    /* skip paths already handled via tracked changes */
                    int handled = 0;
                    for (size_t k = 0; k < G_NAPPLIED; k++)
                        if (strcmp(G_APPLIED[k].path, path) == 0) { handled = 1; break; }
                    if (!handled) {
                        for (size_t k = 0; k < (size_t)conflicts_seen; k++)
                            if (strcmp(conflict_list[k], path) == 0) { handled = 1; break; }
                    }
                    if (handled) continue;

                    char *wabs = path_join(wsp->root, path);
                    char *after = NULL; size_t after_len = 0;
                    int ws_has = fs_exists(wabs) && fs_read_file(wabs, &after, &after_len) == 0;
                    free(wabs);
                    char *abs2 = path_join(e->project, path);
                    char *cur = NULL; size_t curlen = 0;
                    int cur_exists = fs_exists(abs2) && fs_read_file(abs2, &cur, &curlen) == 0;

                    int conflict2 = 0;
                    const char *why2 = "";
                    if (cur_exists && basehash[0] && basehash[0] != '-') {
                        char curhash[9];
                        wsm_content_hash8(cur, curlen, curhash);
                        if (strcmp(curhash, basehash) != 0) {
                            conflict2 = 1;
                            why2 = "project file changed since the workspace snapshot";
                        }
                    } else if (applied_find(path)) {
                        conflict2 = 1;
                        why2 = "another agent already modified this path";
                    }

                    if (!conflict2) {
                        int rc;
                        if (!ws_has && cur_exists) {
                            rc = unlink(abs2) == 0 ? 0 : -1;   /* deleted in ws */
                            if (rc == 0) res->deleted++;
                        } else {
                            char *dircopy = xstrdup(abs2);
                            char *slash = strrchr(dircopy, '/');
                            if (slash && slash != dircopy) { *slash = 0; fs_mkdir_p(dircopy); }
                            free(dircopy);
                            rc = fs_write_file(abs2, after ? after : "", after ? after_len : 0);
                            if (rc == 0) res->applied++;
                        }
                        if (rc == 0) {
                            applied_mark(path, after, after ? after_len : 0);
                            sb_addf(&applied, "%s%s", applied.len ? "," : "", path);
                            sb_addf(&rep, "  applied workspace change %s (%s)\n", path, aname);
                        } else {
                            sb_addf(&rep, "  FAILED to apply workspace change %s (%s)\n", path, aname);
                        }
                    } else {
                        res->conflicts++;
                        if (conflicts_seen < 64)
                            snprintf(conflict_list[conflicts_seen++], 256, "%s", path);
                        sb_addf(&conflicts, "%s%s", conflicts.len ? ", " : "", path);
                        sb_addf(&rep, "  CONFLICT %s (%s) — %s; contribution preserved in workspace %s\n",
                                path, aname, why2, a->ws_id);
                        JVal *pl = j_obj();
                        j_obj_set(pl, "path", j_str(path));
                        j_obj_set(pl, "agent", j_str(aname));
                        j_obj_set(pl, "reason", j_str(why2));
                        if (mission_id[0]) j_obj_set(pl, "mission", j_str(mission_id));
                        engev_post(e, "workspace.conflict", pl);
                    }
                    free(cur);
                    free(after);
                    free(abs2);
                    if (res->conflicts + res->applied > 200) break;  /* bounded */
                }
            }
            sb_free(&wschanges);
        }
    }

    snprintf(res->conflict_paths, sizeof res->conflict_paths, "%s", conflicts.s);
    snprintf(res->applied_paths, sizeof res->applied_paths, "%s", applied.s);
    sb_addf(&rep, "  summary: %d applied, %d deleted, %d conflict%s\n",
            res->applied, res->deleted, res->conflicts,
            res->conflicts == 1 ? "" : "s");
    if (res->conflicts)
        sb_add(&rep, "  conflicting contributions are preserved for resolution (never discarded)\n");
    snprintf(res->report, sizeof res->report, "%s", rep.s);
    sb_free(&rep);
    sb_free(&conflicts);
    sb_free(&applied);
    log_msg(LOG_INFO, "integration: %d applied, %d conflicts", res->applied, res->conflicts);
    return 0;
}

JVal *integ_status_json(struct Engine *e) {
    JVal *o = j_obj();
    pthread_mutex_lock(&e->mx);
    j_obj_set(o, "integration_ok", j_bool(e->mission.integration_ok));
    pthread_mutex_unlock(&e->mx);
    return o;
}

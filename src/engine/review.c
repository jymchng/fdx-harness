/* fdx - review.c: quality assurance and code review (Execution Engine PRD 11).
 *
 * 11.1 automated review: build + test via detected build system; result is
 *      recorded as a validation report.
 * 11.2 adversarial review: an independent, deterministic scan over the
 *      actually changed files (not the agent's explanation) searching for
 *      incorrect assumptions and defects: hardcoded secrets, unsafe C
 *      string handling, swallowed exceptions, debug leftovers, new TODOs.
 * 11.3 findings carry id/severity/location/description/evidence/suggestion
 *      and CRITICAL findings block completion until explicitly waived. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#define REVIEW_MAX_FILE (256 * 1024)

void rl_init(ReviewLog *l) {
    memset(l, 0, sizeof *l);
    pthread_mutex_init(&l->mx, NULL);
    l->next = 1;
}

void rl_free(ReviewLog *l) {
    free(l->f);
    pthread_mutex_destroy(&l->mx);
    memset(l, 0, sizeof *l);
}

const char *sev_str(Severity s) {
    switch (s) {
        case SEV_CRITICAL: return "CRITICAL";
        case SEV_HIGH: return "HIGH";
        case SEV_MEDIUM: return "MEDIUM";
        case SEV_LOW: return "LOW";
        case SEV_INFO: return "INFORMATIONAL";
    }
    return "?";
}

Finding *rl_add(struct Engine *e, Severity sev, const char *file, int line,
                const char *desc, const char *evidence, const char *suggestion) {
    ReviewLog *l = &e->findings;
    pthread_mutex_lock(&l->mx);
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->f = xrealloc(l->f, l->cap * sizeof *l->f);
    }
    Finding *f = &l->f[l->n++];
    memset(f, 0, sizeof *f);
    snprintf(f->id, sizeof f->id, "find-%d", l->next++);
    f->sev = sev;
    snprintf(f->file, sizeof f->file, "%s", file ? file : "");
    f->line = line;
    snprintf(f->desc, sizeof f->desc, "%s", desc ? desc : "");
    snprintf(f->evidence, sizeof f->evidence, "%s", evidence ? evidence : "");
    snprintf(f->suggestion, sizeof f->suggestion, "%s", suggestion ? suggestion : "");
    pthread_mutex_unlock(&l->mx);
    log_msg(LOG_INFO, "finding %s (%s) %s:%d", f->id, sev_str(sev), f->file, f->line);
    if (e) {
        JVal *pl = j_obj();
        j_obj_set(pl, "finding_id", j_str(f->id));
        j_obj_set(pl, "severity", j_str(sev_str(sev)));
        j_obj_set(pl, "file", j_str(f->file));
        j_obj_set(pl, "line", j_num(f->line));
        j_obj_set(pl, "description", j_str(f->desc));
        engev_post(e, "review.finding", pl);
    }
    return f;
}

int rl_critical_open(ReviewLog *l) {
    pthread_mutex_lock(&l->mx);
    int n = 0;
    for (size_t i = 0; i < l->n; i++)
        if (l->f[i].sev == SEV_CRITICAL && !l->f[i].waived) n++;
    pthread_mutex_unlock(&l->mx);
    return n;
}

JVal *rl_list_json(ReviewLog *l) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&l->mx);
    for (size_t i = 0; i < l->n; i++) {
        Finding *f = &l->f[i];
        JVal *o = j_obj();
        j_obj_set(o, "finding_id", j_str(f->id));
        j_obj_set(o, "severity", j_str(sev_str(f->sev)));
        j_obj_set(o, "file", j_str(f->file));
        j_obj_set(o, "line", j_num(f->line));
        j_obj_set(o, "description", j_str(f->desc));
        j_obj_set(o, "evidence", j_str(f->evidence));
        j_obj_set(o, "suggested_correction", j_str(f->suggestion));
        j_obj_set(o, "waived", j_bool(f->waived));
        j_obj_set(o, "status", j_str(f->waived ? "waived" : "open"));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&l->mx);
    return arr;
}

/* ---- adversarial scan (PRD 11.2) ---- */

struct ScanCtx { Engine *e; int added; };

static void scan_line(struct ScanCtx *sc, const char *path, int lno,
                      const char *line) {
    const char *trim = line;
    while (*trim == ' ' || *trim == '\t') trim++;

    /* hardcoded secrets (PRD 11.2 security vulnerabilities) */
    static const char *secret_keys[] = { "password", "passwd", "api_key", "apikey",
                                         "secret", "token", "auth_token", NULL };
    for (int i = 0; secret_keys[i]; i++) {
        if (str_contains_ci(trim, secret_keys[i])) {
            const char *q = strchr(trim, '=');
            if (!q) q = strchr(trim, ':');
            if (q && (strchr(q, '"') || strchr(q, '\'')) && !str_contains_ci(q, "getenv")
                && !str_contains_ci(trim, "placeholder") && !str_contains_ci(trim, "example")
                && !strstr(trim, "***")) {
                rl_add(sc->e, SEV_CRITICAL, path, lno,
                       "Possible hardcoded secret",
                       trim,
                       "Load secrets from the environment or a secret store instead of embedding them in source.");
                sc->added++;
                break;
            }
        }
    }
    /* unsafe C string handling in changed code */
    if (str_ends_with(path, ".c") || str_ends_with(path, ".h") ||
        str_ends_with(path, ".cpp")) {
        if (strstr(trim, "strcpy(") || strstr(trim, "strcat(") ||
            strstr(trim, "gets(")) {
            rl_add(sc->e, SEV_HIGH, path, lno,
                   "Unsafe C string function without bounds checking",
                   trim,
                   "Use snprintf/strlcpy or explicit length checks.");
            sc->added++;
        }
    }
    /* swallowed exceptions */
    if (strstr(trim, "except:") && trim[strspn(trim, " \t")] == 'e' &&
        (strstr(trim, "except: pass") || strstr(trim, "except Exception: pass"))) {
        rl_add(sc->e, SEV_HIGH, path, lno,
               "Exception silently swallowed",
               trim,
               "Handle the error explicitly or log and re-raise.");
        sc->added++;
    }
    /* empty catch blocks */
    if (strstr(trim, "catch") && strstr(trim, "{}")) {
        rl_add(sc->e, SEV_HIGH, path, lno,
               "Empty catch block ignores errors",
               trim,
               "Handle or report the error; never ignore it silently.");
        sc->added++;
    }
    /* new TODO markers in changed files (PRD 11.2 error-handling gaps) */
    if (strstr(trim, "TODO") || strstr(trim, "FIXME")) {
        rl_add(sc->e, SEV_MEDIUM, path, lno,
               "Unfinished-work marker left in the implementation",
               trim,
               "Complete the work or track it in an issue before completion.");
        sc->added++;
    }
    /* debug leftovers */
    if (strstr(trim, "DEBUG") && (strstr(trim, "printf") || strstr(trim, "console.log"))) {
        rl_add(sc->e, SEV_LOW, path, lno,
               "Debug output left in the code",
               trim,
               "Remove debug prints or route them through the logging facility.");
        sc->added++;
    }
    /* style: very long lines */
    if (strlen(trim) > 160) {
        rl_add(sc->e, SEV_INFO, path, lno,
               "Line longer than 160 characters",
               trim,
               "Wrap long lines to keep diffs reviewable.");
        sc->added++;
    }
}

int review_scan_files(struct Engine *e, char **paths, size_t npaths) {
    struct ScanCtx sc = { e, 0 };
    for (size_t i = 0; i < npaths; i++) {
        const char *rel = paths[i];
        char *abs = path_join(e->project, rel);
        char *data = NULL; size_t len = 0;
        if (fs_read_file(abs, &data, &len) != 0) { free(abs); continue; }
        free(abs);
        if (len > REVIEW_MAX_FILE) { free(data); continue; }
        int lno = 0;
        char *save = NULL;
        for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            lno++;
            scan_line(&sc, rel, lno, line);
        }
        free(data);
    }
    return sc.added;
}

/* ---- automated review (PRD 11.1) ---- */

int review_validate(struct Engine *e, char *report, size_t rn) {
    int failed = 0;
    Sb rep; sb_init(&rep);
    sb_add(&rep, "Automated review:\n");

    int code = 0;
    ToolResult build = tool_build_run(e->project, NULL, &code);
    if (build.err && !build.ok && !build.out) {
        sb_addf(&rep, "  build: not runnable (%s)\n", build.err);
    } else {
        sb_addf(&rep, "  build (%s): %s\n",
                build.code == 0 ? "exit 0" : "FAILED",
                build.code == 0 ? "passed" : "failed");
        if (build.code != 0) failed = 1;
        /* compiler diagnostics (PRD 11.1) */
        char diag[1024];
        if (build.out) {
            int warns = 0, errs = 0;
            char *save = NULL;
            for (char *line = strtok_r(build.out, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
                if (strstr(line, "warning:")) warns++;
                if (strstr(line, "error:")) errs++;
            }
            if (warns || errs) {
                sb_addf(&rep, "  diagnostics: %d warnings, %d errors\n", warns, errs);
                if (errs) failed = 1;
            }
        }
        (void)diag;
    }
    tr_free(&build);

    ToolResult test = tool_test_run(e->project, NULL, &code);
    if (test.err && !test.ok && !test.out) {
        sb_addf(&rep, "  tests: not runnable (%s)\n", test.err);
    } else {
        sb_addf(&rep, "  tests (%s): %s\n",
                test.code == 0 ? "exit 0" : "FAILED",
                test.code == 0 ? "passed" : "failed");
        if (test.code != 0) failed = 1;
    }
    tr_free(&test);

    snprintf(report, rn, "%s", rep.s);
    sb_free(&rep);
    return failed ? -1 : 0;
}

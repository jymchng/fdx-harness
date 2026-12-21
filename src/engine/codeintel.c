/* fdx - codeintel.c: dependency-free code intelligence (Execution Engine
 * PRD 5.4). Heuristic symbol indexing over common languages: definition
 * search (functions, structs, classes, interfaces), reference search and
 * file navigation. LSP servers would be a heavier integration; these
 * primitives give agents searchable, honest answers without external
 * processes. Language detection is extension-based. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#define CI_MAX_FILES   3000
#define CI_MAX_READ    (256 * 1024)
#define CI_MAX_RESULTS 100

static const char *ci_langs[] = {
    ".c", ".h", ".cc", ".cpp", ".hpp", ".py", ".js", ".ts", ".go", ".rs",
    ".java", ".zig", ".swift", ".kt", ".rb", ".php", ".cs", ".lua", NULL
};

static int ci_is_source(const char *path) {
    for (int i = 0; ci_langs[i]; i++)
        if (str_ends_with(path, ci_langs[i])) return 1;
    return 0;
}

/* does this line look like a definition of `symbol`?
 * C-like: [type] symbol(...)  / struct|class|enum|interface symbol
 * Python: def symbol / class symbol */
static int ci_line_defines(const char *line, const char *symbol, size_t slen) {
    const char *p = strstr(line, symbol);
    if (!p) return 0;
    if (p != line && !(isspace((unsigned char)p[-1]) || p[-1] == '*' ||
                       p[-1] == '(')) return 0;
    const char *after = p + slen;
    int deflike = 0;
    if (*after == '(') deflike = 1;                    /* function */
    if (*after == ':' || *after == '{' || *after == ';') deflike = 1;
    if (strncasecmp(p, "def ", 4) == 0 || strncasecmp(p, "class ", 6) == 0)
        deflike = 1;
    /* "struct sym {", "class sym {", "interface Sym", "enum Sym" */
    const char *kw[5] = { "struct ", "class ", "enum ", "interface ", "trait " };
    for (int i = 0; i < 5; i++) {
        size_t klen = strlen(kw[i]);
        if (p >= line + klen && strncmp(p - klen, kw[i], klen) == 0)
            deflike = 1;
    }
    return deflike;
}

static void ci_scan_file(const char *root, const char *abs, const char *rel,
                         const char *symbol, size_t slen, int defs_only,
                         Sb *out, int *count) {
    char *data = NULL; size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0) return;
    if (len > CI_MAX_READ) { free(data); return; }
    int lno = 0;
    char *save = NULL;
    char *copy = xstrdup(data);
    free(data);
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        lno++;
        char *trim = str_trim(line);
        if (defs_only) {
            if (ci_line_defines(trim, symbol, slen)) {
                sb_addf(out, "%s:%d: %s\n", rel, lno, trim);
                (*count)++;
                if (*count >= CI_MAX_RESULTS) break;
            }
        } else {
            if (strstr(trim, symbol)) {
                sb_addf(out, "%s:%d: %s\n", rel, lno, trim);
                (*count)++;
                if (*count >= CI_MAX_RESULTS) break;
            }
        }
    }
    free(copy);
}

static ToolResult ci_search(const char *root, const char *symbol, int defs_only) {
    if (!symbol || !*symbol) return tr_err("symbol required");
    size_t nf = 0;
    char **files = fs_walk_files(root, &nf, CI_MAX_FILES);
    if (!files) return tr_err("cannot scan project");
    Sb out; sb_init(&out);
    int count = 0;
    for (size_t i = 0; i < nf && count < CI_MAX_RESULTS; i++) {
        if (!ci_is_source(files[i])) continue;
        char *abs = path_join(root, files[i]);
        ci_scan_file(root, abs, files[i], symbol, strlen(symbol), defs_only, &out, &count);
        free(abs);
    }
    fs_free_list(files, nf);
    if (count == 0) {
        sb_free(&out);
        return tr_ok(xstrdup(defs_only ? "no definitions found" : "no references found"));
    }
    return tr_ok(out.s);
}

ToolResult ci_symbols(const char *root, const char *pattern) {
    /* project-wide definition index; pattern filters by substring */
    size_t nf = 0;
    char **files = fs_walk_files(root, &nf, CI_MAX_FILES);
    if (!files) return tr_err("cannot scan project");
    Sb out; sb_init(&out);
    int count = 0;
    for (size_t i = 0; i < nf && count < CI_MAX_RESULTS; i++) {
        if (!ci_is_source(files[i])) continue;
        char *abs = path_join(root, files[i]);
        char *data = NULL; size_t len = 0;
        if (fs_read_file(abs, &data, &len) != 0) { free(abs); continue; }
        free(abs);
        if (len > CI_MAX_READ) { free(data); continue; }
        int lno = 0;
        char *save = NULL;
        for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            lno++;
            char *trim = str_trim(line);
            /* definition heuristics per broad syntax family */
            const char *kw[6] = { "def ", "class ", "struct ", "enum ", "interface ", "fn " };
            int hit = 0;
            for (int k = 0; k < 6; k++) {
                size_t klen = strlen(kw[k]);
                if (strncmp(trim, kw[k], klen) == 0) {
                    if (pattern && *pattern && !str_contains_ci(trim, pattern)) break;
                    sb_addf(&out, "%s:%d: %s\n", files[i], lno, trim);
                    count++;
                    hit = 1;
                    break;
                }
            }
            /* C-family function definitions: identifier(...) { at statement
             * start, excluding control-flow keywords */
            if (!hit && (str_ends_with(files[i], ".c") || str_ends_with(files[i], ".h") ||
                         str_ends_with(files[i], ".cpp") || str_ends_with(files[i], ".go"))) {
                static const char *ctrl[] = { "if", "else", "for", "while", "switch",
                                              "return", "case", "do", NULL };
                int is_ctrl = 0;
                for (int k = 0; ctrl[k]; k++) {
                    size_t cl = strlen(ctrl[k]);
                    if (strncmp(trim, ctrl[k], cl) == 0 &&
                        (trim[cl] == ' ' || trim[cl] == '(')) { is_ctrl = 1; break; }
                }
                if (!is_ctrl && isalpha((unsigned char)trim[0]) &&
                    strchr(trim, '(') && strchr(trim, ')') &&
                    (strchr(trim, '{') || strstr(trim, "\n"))) {
                    if (pattern && *pattern && !str_contains_ci(trim, pattern)) hit = 0;
                    else {
                        sb_addf(&out, "%s:%d: %s\n", files[i], lno, trim);
                        count++;
                    }
                }
            }
            if (count >= CI_MAX_RESULTS) break;
        }
        free(data);
    }
    fs_free_list(files, nf);
    if (count == 0) {
        sb_free(&out);
        return tr_ok(xstrdup("no symbols found"));
    }
    return tr_ok(out.s);
}

ToolResult ci_definition(const char *root, const char *symbol) {
    return ci_search(root, symbol, 1);
}

ToolResult ci_references(const char *root, const char *symbol) {
    return ci_search(root, symbol, 0);
}

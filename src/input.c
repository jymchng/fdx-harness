/* fdx - input.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "input.h"
#include "term.h"

#include <ctype.h>
#include <pwd.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void ed_push_undo(Editor *e);   /* defined below (used by insert) */
static void kill_break(void);          /* defined below (kill ring) */

void ed_init(Editor *e) {
    memset(e, 0, sizeof *e);
    sb_init(&e->buf);
    sb_init(&e->draft);
    e->cur = 0;
    e->hist_idx = -1;
    e->browsing = 0;
}
void ed_free(Editor *e) {
    sb_free(&e->buf);
    sb_free(&e->draft);
    for (size_t i = 0; i < e->nh; i++) free(e->hist[i]);
    free(e->hist);
    for (size_t i = 0; i < e->nu; i++) free(e->undo[i].text);
    free(e->undo);
    for (int i = 0; i < 26; i++) free(e->vim_regs[i]);
    memset(e, 0, sizeof *e);
}

static int is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

int ed_replace_range(Editor *e, size_t start, size_t end, const char *text) {
    if (!e || start > end || end > e->buf.len) return -1;
    size_t tlen = text ? strlen(text) : 0;
    size_t newlen = e->buf.len - (end - start) + tlen;
    ed_push_undo(e);
    while (newlen + 1 > e->buf.cap) {
        e->buf.cap = e->buf.cap ? e->buf.cap * 2 : 64;
        e->buf.s = xrealloc(e->buf.s, e->buf.cap);
    }
    memmove(e->buf.s + start + tlen, e->buf.s + end, e->buf.len - end);
    if (tlen) memcpy(e->buf.s + start, text, tlen);
    e->buf.len = newlen;
    e->buf.s[newlen] = 0;
    e->cur = start + tlen;
    e->browsing = 0;
    e->hist_idx = -1;
    return 0;
}

int ed_complete_emoji(Editor *e, size_t token_start, const char *completed) {
    if (ed_replace_range(e, token_start, e->cur, completed) != 0) return -1;
    ed_insert(e, " ", 1);
    return 0;
}

void ed_insert(Editor *e, const char *s, size_t n) {
    if (!n) return;
    kill_break();
    ed_push_undo(e);
    size_t rest = e->buf.len - e->cur;
    while (e->buf.len + n + 1 > e->buf.cap) {
        e->buf.cap = e->buf.cap ? e->buf.cap * 2 : 64; /* guard against cap=0 */
        e->buf.s = xrealloc(e->buf.s, e->buf.cap);
    }
    memmove(e->buf.s + e->cur + n, e->buf.s + e->cur, rest);
    memcpy(e->buf.s + e->cur, s, n);
    e->buf.len += n;
    e->buf.s[e->buf.len] = 0;
    e->cur += n;
    e->browsing = 0;
    e->hist_idx = -1;
}
void ed_insert_cp(Editor *e, uint32_t cp) {
    char tmp[8]; int tl = 0;
    if (cp < 0x80) tmp[tl++] = (char)cp;
    else if (cp < 0x800) { tmp[tl++] = (char)(0xC0 | (cp >> 6)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { tmp[tl++] = (char)(0xE0 | (cp >> 12)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    else { tmp[tl++] = (char)(0xF0 | (cp >> 18)); tmp[tl++] = (char)(0x80 | ((cp >> 12) & 0x3F)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    ed_insert(e, tmp, (size_t)tl);
}
void ed_backspace(Editor *e) {
    if (e->cur == 0) return;
    kill_break();
    ed_push_undo(e);
    size_t i = utf8_prev_grapheme(e->buf.s, e->buf.len, e->cur);
    size_t n = e->cur - i;
    memmove(e->buf.s + i, e->buf.s + e->cur, e->buf.len - e->cur);
    e->buf.len -= n;
    e->buf.s[e->buf.len] = 0;
    e->cur = i;
    e->browsing = 0; e->hist_idx = -1;
}
void ed_delete(Editor *e) {
    if (e->cur >= e->buf.len) return;
    kill_break();
    ed_push_undo(e);
    size_t n = utf8_next_grapheme(e->buf.s, e->buf.len, e->cur) - e->cur;
    memmove(e->buf.s + e->cur, e->buf.s + e->cur + n, e->buf.len - e->cur - n);
    e->buf.len -= n;
    e->buf.s[e->buf.len] = 0;
    e->browsing = 0; e->hist_idx = -1;
}
void ed_left(Editor *e) {
    kill_break();
    if (e->cur == 0) return;
    e->cur = utf8_prev_grapheme(e->buf.s, e->buf.len, e->cur);
}
void ed_right(Editor *e) {
    kill_break();
    if (e->cur >= e->buf.len) return;
    e->cur = utf8_next_grapheme(e->buf.s, e->buf.len, e->cur);
}
int ed_key(Editor *e, int code, uint32_t cp) {
    switch (code) {
        case K_CHAR: ed_insert_cp(e, cp); return 1;
        case K_BSP: ed_backspace(e); return 1;
        case K_DEL: ed_delete(e); return 1;
        case K_LEFT: ed_left(e); return 1;
        case K_RIGHT: ed_right(e); return 1;
        case K_HOME: ed_home(e); return 1;
        case K_END: ed_end(e); return 1;
        case CTRL_KEY('a'): ed_home(e); return 1;
        case CTRL_KEY('e'): ed_end(e); return 1;
        case CTRL_KEY('k'): ed_kill_end(e); return 1;
        case CTRL_KEY('w'): ed_kill_word(e); return 1;
        case CTRL_KEY('y'): ed_yank(e); return 1;
        case K_CTRLJ: ed_insert(e, "\n", 1); return 1;
        case K_ALTENTER: ed_insert(e, "\n", 1); return 1;
        default: return 0;
    }
}

void ed_home(Editor *e) {                     /* Ctrl+A: current line start */
    kill_break();
    while (e->cur > 0 && e->buf.s[e->cur - 1] != '\n') e->cur--;
}
void ed_end(Editor *e) {                      /* Ctrl+E: current line end */
    kill_break();
    while (e->cur < e->buf.len && e->buf.s[e->cur] != '\n') e->cur++;
}
void ed_clear(Editor *e) {
    kill_break();
    sb_clear(&e->buf);
    e->cur = 0;
    e->browsing = 0; e->hist_idx = -1; e->hist_shell_only = 0;
}
void ed_set_text(Editor *e, const char *s) {
    kill_break();
    sb_clear(&e->buf);
    sb_add(&e->buf, s ? s : "");
    e->cur = e->buf.len;
    e->browsing = 0; e->hist_idx = -1;
}
int ed_shell_mode(const Editor *e) {
    return e && e->buf.s && e->buf.len > 0 && e->buf.s[0] == '!';
}
void ed_shell_leave(Editor *e) {
    if (!ed_shell_mode(e)) return;
    ed_push_undo(e);
    memmove(e->buf.s, e->buf.s + 1, e->buf.len - 1);
    e->buf.len--;
    e->buf.s[e->buf.len] = 0;
    if (e->cur > 0) e->cur--;
    e->browsing = 0;
    e->hist_idx = -1;
}
const char *ed_mode_label(const Editor *e) {
    return ed_shell_mode(e) ? "! shell" : NULL;
}
EdSendKind ed_send_kind(const char *text) {
    if (!text || !text[0]) return ED_SEND_AGENT;
    if (text[0] == '/') return ED_SEND_COMMAND;
    if (text[0] == '!' && text[1]) return ED_SEND_SHELL;
    if (text[0] == '#') return ED_SEND_NOTE;
    return ED_SEND_AGENT;
}
int ed_shell_token(const Editor *e, size_t *start, int *is_command) {
    if (!ed_shell_mode(e) || !start || !is_command) return 0;
    size_t s = e->cur;
    while (s > 1 && !strchr(" \t\n", e->buf.s[s - 1])) s--;
    *start = s;
    size_t p = 1;
    while (p < s && strchr(" \t\n", e->buf.s[p])) p++;
    *is_command = p == s;
    return 1;
}

static int cmp_completion(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

int ed_path_commands(const char *prefix, char out[][ED_COMPLETION_LEN], int max) {
    const char *path = getenv("PATH");
    if (!path || !out || max <= 0) return 0;
    size_t plen = prefix ? strlen(prefix) : 0;
    char *dirs = xstrdup(path);
    int count = 0;
    for (char *dir = strtok(dirs, ":"); dir && count < max; dir = strtok(NULL, ":")) {
        DIR *d = opendir(dir[0] ? dir : ".");
        if (!d) continue;
        struct dirent *entry;
        while ((entry = readdir(d)) != NULL && count < max) {
            const char *name = entry->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            if (plen && strncmp(name, prefix, plen)) continue;
            char full[1200];
            snprintf(full, sizeof full, "%s/%s", dir[0] ? dir : ".", name);
            if (access(full, X_OK) != 0) continue;
            int duplicate = 0;
            for (int i = 0; i < count; i++) if (!strcmp(out[i], name)) duplicate = 1;
            if (duplicate) continue;
            snprintf(out[count], ED_COMPLETION_LEN, "%.*s", ED_COMPLETION_LEN - 1, name);
            count++;
        }
        closedir(d);
    }
    free(dirs);
    qsort(out, (size_t)count, ED_COMPLETION_LEN, cmp_completion);
    return count;
}

int ed_shell_builtin_parse(const char *cmd, int *kind, const char **arg) {
    if (kind) *kind = ED_SHELL_BUILTIN_NONE;
    if (arg) *arg = "";
    if (!cmd || !kind) return 0;
    const char *p = cmd;
    while (*p == ' ' || *p == '\t') p++;
    struct { const char *name; int kind; int needs_arg; } table[] = {
        { "cd", ED_SHELL_BUILTIN_CD, 0 },
        { "export", ED_SHELL_BUILTIN_EXPORT, 1 },
        { "unset", ED_SHELL_BUILTIN_UNSET, 1 },
        { "pwd", ED_SHELL_BUILTIN_PWD, 0 },
        { "env", ED_SHELL_BUILTIN_ENV, 0 },
        { "reset-shell", ED_SHELL_BUILTIN_RESET, 0 },
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        size_t len = strlen(table[i].name);
        if (strncmp(p, table[i].name, len)) continue;
        if (p[len] && p[len] != ' ' && p[len] != '\t') continue;
        const char *rest = p + len;
        while (*rest == ' ' || *rest == '\t') rest++;
        if (table[i].needs_arg && !*rest) return 0;
        /* `env` alone lists the tracked exports; `env NAME=x cmd` is a real
         * command and must run through the shell. */
        if (table[i].kind == ED_SHELL_BUILTIN_ENV && *rest) return 0;
        *kind = table[i].kind;
        if (arg) *arg = rest;
        return 1;
    }
    return 0;
}

int ed_shell_cd_target(const char *cwd, const char *arg, char *out, size_t n) {
    if (!out || n == 0) return -1;
    const char *base = cwd && cwd[0] ? cwd : ".";
    if (!arg || !arg[0]) arg = "~";
    int need = 0;
    if (arg[0] == '~' && arg[1] && arg[1] != '/') {
        const char *slash = strchr(arg, '/');
        size_t ul = slash ? (size_t)(slash - arg - 1) : strlen(arg + 1);
        char user[64];
        if (ul == 0 || ul >= sizeof user) return -1;
        memcpy(user, arg + 1, ul);
        user[ul] = 0;
        struct passwd *pw = getpwnam(user);
        if (!pw) return -1;
        need = slash ? snprintf(out, n, "%s%s", pw->pw_dir, slash)
                     : snprintf(out, n, "%s", pw->pw_dir);
    } else {
        if (!strcmp(arg, "~")) arg = getenv("HOME") ? getenv("HOME") : base;
        need = arg[0] == '/' ? snprintf(out, n, "%s", arg)
                            : snprintf(out, n, "%s/%s", base, arg);
    }
    if (need < 0 || (size_t)need >= n) { out[0] = 0; return -1; }
    size_t len = strlen(out);
    while (len > 1 && out[len - 1] == '/') out[--len] = 0;
    return 0;
}

int ed_shell_profile_parse(const char *cmd, int *action, const char **name) {
    if (action) *action = ED_SHELL_PROFILE_NONE;
    if (name) *name = "";
    if (!cmd) return 0;
    const char *p = cmd;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "profile", 7)) return 0;
    p += 7;
    if (*p && *p != ' ' && *p != '\t') return 0;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) { if (action) *action = ED_SHELL_PROFILE_LIST; return 1; }
    if (!strncmp(p, "import=", 7)) {
        if (!p[7]) return 0;
        if (action) *action = ED_SHELL_PROFILE_IMPORT;
        if (name) *name = p + 7;
        return 1;
    }
    char verb[16];
    size_t len = 0;
    while (p[len] && p[len] != ' ' && p[len] != '\t' && len + 1 < sizeof verb) len++;
    memcpy(verb, p, len); verb[len] = 0;
    p += len;
    while (*p == ' ' || *p == '\t') p++;
    int act = !strcmp(verb, "save") ? ED_SHELL_PROFILE_SAVE
            : !strcmp(verb, "list") ? ED_SHELL_PROFILE_LIST
            : !strcmp(verb, "apply") ? ED_SHELL_PROFILE_APPLY
            : !strcmp(verb, "delete") ? ED_SHELL_PROFILE_DELETE
            : !strcmp(verb, "export") ? ED_SHELL_PROFILE_EXPORT
            : !strcmp(verb, "import_apply") ? ED_SHELL_PROFILE_IMPORT_APPLY
            : !strcmp(verb, "import_cancel") ? ED_SHELL_PROFILE_IMPORT_CANCEL
            : !strcmp(verb, "default") ? ED_SHELL_PROFILE_DEFAULT
            : !strcmp(verb, "rename") ? ED_SHELL_PROFILE_RENAME : ED_SHELL_PROFILE_NONE;
    if (act == ED_SHELL_PROFILE_NONE) return 0;
    if ((act == ED_SHELL_PROFILE_SAVE || act == ED_SHELL_PROFILE_APPLY ||
         act == ED_SHELL_PROFILE_DELETE || act == ED_SHELL_PROFILE_DEFAULT ||
         act == ED_SHELL_PROFILE_RENAME) && !*p) {
        /* Recognized verb without a name: let the handler explain it. */
        if (action) *action = act;
        if (name) *name = "";
        return 1;
    }
    if (action) *action = act;
    if (name) *name = p;
    return 1;
}

int ed_shell_cd_resolve(const char *cwd, const char *prev, const char *arg,
                        char *out, size_t n, int *from_prev) {
    if (from_prev) *from_prev = 0;
    if (arg && !strcmp(arg, "-")) {
        if (from_prev) *from_prev = 1;
        snprintf(out, n, "%s", prev && prev[0] ? prev : (cwd && cwd[0] ? cwd : "."));
        return 0;
    }
    return ed_shell_cd_target(cwd, arg, out, n);
}

int ed_shell_env_name_valid(const char *name) {
    if (!name || !name[0]) return 0;
    if (!(isalpha((unsigned char)name[0]) || name[0] == '_')) return 0;
    for (size_t i = 1; name[i]; i++)
        if (!(isalnum((unsigned char)name[i]) || name[i] == '_')) return 0;
    return 1;
}

int ed_shell_export_parse(const char *arg, char *name, size_t name_n, char *value, size_t value_n) {
    if (!arg || !name || name_n == 0 || !value || value_n == 0) return -1;
    const char *eq = strchr(arg, '=');
    if (!eq || eq == arg) return -1;
    size_t len = (size_t)(eq - arg);
    if (len >= name_n) return -1;
    memcpy(name, arg, len);
    name[len] = 0;
    if (!(isalpha((unsigned char)name[0]) || name[0] == '_')) return -1;
    for (size_t i = 1; i < len; i++)
        if (!(isalnum((unsigned char)name[i]) || name[i] == '_')) return -1;
    if (strlen(eq + 1) >= value_n) return -1;     /* never export a part */
    snprintf(value, value_n, "%s", eq + 1);
    return 0;
}

int ed_shell_job_parse(const char *cmd, int *kind, int *job) {
    if (kind) *kind = ED_SHELL_RUN;
    if (job) *job = 0;
    if (!cmd || !kind) return 0;
    const char *p = cmd;
    while (*p == ' ' || *p == '\t') p++;
    if (!strncmp(p, "jobs show", 9) && (!p[9] || p[9] == ' ' || p[9] == '\t')) {
        const char *q = p + 9;
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '%') q++;
        int id = 0;
        while (*q >= '0' && *q <= '9') { if (id < 100000000) id = id * 10 + (*q - '0'); q++; }
        if (job) *job = id;
        *kind = ED_SHELL_SHOW;
        return 1;
    }
    if (!strncmp(p, "jobs", 4) && (!p[4] || p[4] == ' ' || p[4] == '\t')) {
        *kind = ED_SHELL_JOBS;
        return 1;
    }
    if ((!strncmp(p, "fg", 2) && (p[2] == ' ' || p[2] == '\t')) ||
        (!strncmp(p, "kill", 4) && (p[4] == ' ' || p[4] == '\t'))) {
        int kill = p[0] == 'k';
        const char *q = p + (kill ? 4 : 2);
        while (*q == ' ' || *q == '\t') q++;
        int kill9 = 0;
        if (kill && *q == '-') {
            q++;
            if (*q == '9') { kill9 = 1; q++; }
            else if (!strncmp(q, "KILL", 4)) { kill9 = 1; q += 4; }
        }
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '%') q++;
        int id = 0;
        while (*q >= '0' && *q <= '9') { if (id < 100000000) id = id * 10 + (*q - '0'); q++; }
        if (job) *job = id;
        *kind = kill ? (kill9 ? ED_SHELL_KILL9 : ED_SHELL_KILL) : ED_SHELL_FG;
        return 1;
    }
    size_t len = strlen(cmd);
    while (len > 0 && (cmd[len - 1] == ' ' || cmd[len - 1] == '\t' || cmd[len - 1] == '\n')) len--;
    if (len > 0 && cmd[len - 1] == '&') {
        *kind = ED_SHELL_BG;
        return 1;
    }
    return 1;
}

/* append to history unless it repeats the newest entry */
static void hist_push(Editor *e, const char *text) {
    if (!text) return;
    if (e->nh && strcmp(e->hist[e->nh - 1], text) == 0) return;
    if (e->nh == e->hcap) {
        e->hcap = e->hcap ? e->hcap * 2 : 16;
        e->hist = xrealloc(e->hist, e->hcap * sizeof *e->hist);
    }
    e->hist[e->nh++] = xstrdup(text);
}

void ed_history_keep(Editor *e, const char *text) {
    for (size_t i = e->nh; i > 0; i--)
        if (!strcmp(e->hist[i - 1], text)) return;
    hist_push(e, text);
}

char *ed_submit(Editor *e) {
    char *t = xstrdup(e->buf.s);
    /* trim trailing whitespace for the emptiness check */
    Sb tmp; sb_init(&tmp); sb_add(&tmp, t);
    char *tt = str_trim(tmp.s);
    if (!*tt) { sb_free(&tmp); free(t); return NULL; }
    sb_free(&tmp);
    hist_push(e, t);
    ed_clear(e);
    return t;
}
static int hist_allowed(const Editor *e, int idx) {
    return !e->hist_shell_only || (e->hist[idx] && e->hist[idx][0] == '!');
}

void ed_history_prev(Editor *e) {
    if (e->nh == 0) return;
    if (!e->browsing) {
        e->browsing = 1;
        sb_clear(&e->draft);
        sb_add(&e->draft, e->buf.s);
        e->hist_idx = (int)e->nh;
        /* In `!` shell mode, Up/Down recall shell lines only. */
        e->hist_shell_only = e->buf.s && e->buf.s[0] == '!';
    }
    int idx = e->hist_idx - 1;
    while (idx >= 0 && !hist_allowed(e, idx)) idx--;
    if (idx < 0) return;
    /* ed_set_text leaves history browsing; keep the position across it so
     * repeated Up walks the history instead of recalling the newest entry. */
    ed_set_text(e, e->hist[idx]);
    e->browsing = 1;
    e->hist_idx = idx;
}
void ed_history_next(Editor *e) {
    if (!e->browsing) return;
    int idx = e->hist_idx + 1;
    while (idx < (int)e->nh && !hist_allowed(e, idx)) idx++;
    if (idx < (int)e->nh) {
        ed_set_text(e, e->hist[idx]);
        e->browsing = 1;
        e->hist_idx = idx;
    } else {
        e->browsing = 0; e->hist_idx = -1; e->hist_shell_only = 0;
        sb_clear(&e->buf);
        sb_add(&e->buf, e->draft.s);
        e->cur = e->buf.len;
        kill_break();
    }
}
int ed_history_label(const Editor *e, char *buf, size_t n) {
    if (!e || !e->browsing || e->hist_idx < 0 || e->nh == 0) return 0;
    snprintf(buf, n, "History %d/%zu", e->hist_idx + 1, e->nh);
    return 1;
}
int ed_count_lines(Editor *e, int width) {
    int w = width - 2; /* "> " prefix */
    if (w < 2) w = 2;
    int lines = 1, x = 0;
    size_t i = 0, len = e->buf.len;
    const char *s = e->buf.s;
    while (i < len) {
        int cw; uint32_t cp = utf8_next(s, len, &i, &cw);
        if (cp == '\n') { lines++; x = 0; continue; }
        if (x + cw > w && x > 0) { lines++; x = 0; }
        x += cw;
    }
    return lines;
}
size_t ed_token_start(Editor *e) {
    size_t i = e->cur;
    while (i > 0 && e->buf.s[i - 1] != ' ' && e->buf.s[i - 1] != '\n') i--;
    return i;
}

/* ---- multiline cursor movement (logical lines, column kept) ---- */

/* back up to a UTF-8 codepoint boundary */
static size_t cp_floor(const char *s, size_t i) {
    while (i > 0 && is_cont((unsigned char)s[i])) i--;
    return i;
}

static size_t line_start_at(const char *s, size_t pos) {
    while (pos > 0 && s[pos - 1] != '\n') pos--;
    return pos;
}
static size_t line_end_at(const char *s, size_t len, size_t pos) {
    while (pos < len && s[pos] != '\n') pos++;
    return pos;
}

int ed_line_up(Editor *e) {
    size_t start = line_start_at(e->buf.s, e->cur);
    if (start == 0) return 0;                  /* already on the first line */
    size_t col = e->cur - start;
    size_t prev_end = start - 1;               /* the separating newline */
    size_t prev_start = line_start_at(e->buf.s, prev_end);
    size_t prev_len = prev_end - prev_start;
    if (col > prev_len) col = prev_len;
    e->cur = cp_floor(e->buf.s, prev_start + col);
    return 1;
}

int ed_line_down(Editor *e) {
    size_t end = line_end_at(e->buf.s, e->buf.len, e->cur);
    if (end >= e->buf.len) return 0;           /* already on the last line */
    size_t start = line_start_at(e->buf.s, e->cur);
    size_t col = e->cur - start;
    size_t next_start = end + 1;
    size_t next_end = line_end_at(e->buf.s, e->buf.len, next_start);
    size_t next_len = next_end - next_start;
    if (col > next_len) col = next_len;
    e->cur = cp_floor(e->buf.s, next_start + col);
    return 1;
}

int ed_backslash_newline(Editor *e) {
    if (e->cur == 0 || e->buf.s[e->cur - 1] != '\\') return 0;
    kill_break();
    ed_push_undo(e);
    /* same byte count: the backslash becomes the newline, cursor stays after */
    e->buf.s[e->cur - 1] = '\n';
    e->browsing = 0;
    e->hist_idx = -1;
    return 1;
}

/* ---- persistent prompt history ---- */

static void hist_encode(const char *text, Sb *out) {
    for (const char *p = text; *p; p++) {
        switch (*p) {
            case '\\': sb_add(out, "\\\\"); break;
            case '\n': sb_add(out, "\\n"); break;
            case '\r': sb_add(out, "\\r"); break;
            default: sb_addch(out, *p); break;
        }
    }
}

static void hist_decode(const char *s, size_t n, Sb *out) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\' && i + 1 < n) {
            i++;
            if (s[i] == 'n') sb_addch(out, '\n');
            else if (s[i] == 'r') sb_addch(out, '\r');
            else sb_addch(out, s[i]);       /* \\ and unknown escapes */
        } else {
            sb_addch(out, s[i]);
        }
    }
}

/* Decodes a history file into owned entries. Only complete (newline
 * terminated) lines are read, so a truncated tail from an interrupted write
 * is dropped. CRLF files lose the carriage return; empty entries and entries
 * with an embedded NUL are skipped. */
static char **hist_read_entries(const char *path, size_t *n) {
    if (n) *n = 0;
    char *data = NULL;
    size_t len = 0;
    if (!path || fs_read_file(path, &data, &len) != 0) { free(data); return NULL; }
    char **v = NULL;
    size_t cnt = 0, cap = 0, i = 0;
    while (i < len) {
        size_t j = i;
        while (j < len && data[j] != '\n') j++;
        if (j == len) break;               /* no newline: truncated write */
        size_t end = j;
        if (end > i && data[end - 1] == '\r') end--;   /* CRLF */
        Sb dec; sb_init(&dec);
        hist_decode(data + i, end - i, &dec);
        if (dec.len && !memchr(dec.s, 0, dec.len)) {
            if (cnt == cap) {
                cap = cap ? cap * 2 : 16;
                v = xrealloc(v, cap * sizeof *v);
            }
            v[cnt++] = xstrndup(dec.s, dec.len);
        }
        sb_free(&dec);
        i = j + 1;
    }
    free(data);
    if (n) *n = cnt;
    return v;
}

int ed_history_load(Editor *e, const char *path) {
    size_t n = 0;
    char **v = hist_read_entries(path, &n);
    int added = 0;
    for (size_t i = 0; i < n; i++) {
        size_t before = e->nh;
        hist_push(e, v[i]);
        if (e->nh != before) added++;
        free(v[i]);
    }
    free(v);
    /* keep only the newest entries */
    while (e->nh > ED_HISTORY_MAX) {
        free(e->hist[0]);
        memmove(e->hist, e->hist + 1, (e->nh - 1) * sizeof *e->hist);
        e->nh--;
    }
    return added;
}

char **ed_history_read(const char *path, size_t *n) {
    return hist_read_entries(path, n);
}

int ed_history_append(const char *path, const char *text) {
    if (!path || !text || !text[0]) return -1;
    /* create the state directory on first use */
    char *dir = xstrdup(path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; fs_mkdir_p(dir); }
    free(dir);
    FILE *fp = fopen(path, "a");
    if (!fp) return -1;
    Sb enc; sb_init(&enc);
    hist_encode(text, &enc);
    int rc = 0;
    if (enc.len && fwrite(enc.s, 1, enc.len, fp) != enc.len) rc = -1;
    if (fputc('\n', fp) == EOF) rc = -1;
    if (fclose(fp) != 0) rc = -1;
    sb_free(&enc);
    return rc;
}

/* ---- readline-style editing (Claude Code parity) ---- */

/* kill ring: process-global like emacs, newest entry at g_kill_head.
 * Ctrl+K/U/W push killed text; consecutive kills combine into the head entry
 * instead of pushing (backward kills prepend, forward kills append, so the
 * yanked text keeps buffer order), and a kill identical to the head is
 * not pushed at all. Ctrl+Y yanks the head; Alt+Y (ed_yank_pop) replaces a
 * just-yanked region with older entries, cycling and wrapping. */
#define KILL_RING_MAX 16
static char *g_kill[KILL_RING_MAX];
static size_t g_kill_len[KILL_RING_MAX];
static int g_kill_count = 0;    /* filled entries, <= KILL_RING_MAX */
static int g_kill_head = 0;     /* index of the newest entry */
static int g_kill_append = 0;   /* previous command was a kill */

/* the last yank, so Alt+Y can replace exactly that region */
static int g_yank_valid = 0;
static size_t g_yank_start = 0, g_yank_len = 0;
static int g_yank_idx = 0;

/* any non-kill, non-yank-pop command ends the kill chain and yank-pop run */
static void kill_break(void) {
    g_kill_append = 0;
    g_yank_valid = 0;
}

/* previous (older) valid ring index; wraps over the filled entries */
static int kill_prev(int idx) {
    if (g_kill_count < KILL_RING_MAX) return idx > 0 ? idx - 1 : g_kill_count - 1;
    return (idx - 1 + KILL_RING_MAX) % KILL_RING_MAX;
}

static void kill_set(const char *s, size_t n, int prepend) {
    if (!n) return;
    if (g_kill_append && g_kill_count) {   /* consecutive kill: combine */
        size_t hl = g_kill_len[g_kill_head];
        char *old = g_kill[g_kill_head];
        char *joined = xmalloc(hl + n + 1);
        /* backward kills (Ctrl+W/U) prepend, forward kills (Ctrl+K) append,
         * so the yanked text keeps buffer order */
        if (prepend) {
            memcpy(joined, s, n);
            memcpy(joined + n, old, hl);
        } else {
            memcpy(joined, old, hl);
            memcpy(joined + hl, s, n);
        }
        joined[hl + n] = 0;
        g_kill[g_kill_head] = joined;
        g_kill_len[g_kill_head] = hl + n;
        free(old);
        g_yank_valid = 0;
        return;
    }
    if (g_kill_count && g_kill_len[g_kill_head] == n &&
        memcmp(g_kill[g_kill_head], s, n) == 0) {  /* same as head: dedupe */
        g_kill_append = 1;
        g_yank_valid = 0;
        return;
    }
    g_kill_head = g_kill_count ? (g_kill_head + 1) % KILL_RING_MAX : 0;
    if (g_kill_count < KILL_RING_MAX) g_kill_count++;
    free(g_kill[g_kill_head]);
    g_kill[g_kill_head] = xstrndup(s, n);
    g_kill_len[g_kill_head] = n;
    g_kill_append = 1;
    g_yank_valid = 0;
}

void ed_kill_push(const char *text) {
    if (!text || !*text) return;
    kill_break();                  /* a copied line starts a fresh entry */
    size_t n = strlen(text);
    if (g_kill_count && g_kill_len[g_kill_head] == n &&
        memcmp(g_kill[g_kill_head], text, n) == 0)
        return;                    /* identical to the head: keep it */
    g_kill_head = g_kill_count ? (g_kill_head + 1) % KILL_RING_MAX : 0;
    if (g_kill_count < KILL_RING_MAX) g_kill_count++;
    free(g_kill[g_kill_head]);
    g_kill[g_kill_head] = xstrndup(text, n);
    g_kill_len[g_kill_head] = n;
}

static void ed_push_undo(Editor *e) {
    if (e->nu == e->ucap) {
        e->ucap = e->ucap ? e->ucap * 2 : 8;
        e->undo = xrealloc(e->undo, e->ucap * sizeof *e->undo);
    }
    e->undo[e->nu].text = xstrndup(e->buf.s ? e->buf.s : "", e->buf.len);
    e->undo[e->nu].cur = e->cur;
    e->nu++;
    if (e->nu > 64) { /* keep it bounded */
        free(e->undo[0].text);
        memmove(e->undo, e->undo + 1, (e->nu - 1) * sizeof *e->undo);
        e->nu--;
    }
}

/* erase [from,to) with optional kill capture; keeps buffer valid */
static void ed_erase(Editor *e, size_t from, size_t to, int kill) {
    if (to <= from || from > e->buf.len || to > e->buf.len) return;
    ed_push_undo(e);
    if (kill) kill_set(e->buf.s + from, to - from,
                       to == e->cur && from < e->cur);
    size_t n = to - from;
    memmove(e->buf.s + from, e->buf.s + to, e->buf.len - to);
    e->buf.len -= n;
    e->buf.s[e->buf.len] = 0;
    e->cur = from;
    e->browsing = 0; e->hist_idx = -1;
}

static int is_word_byte(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c >= 0x80; /* letters+digits+UTF-8 */
}

static int is_space_byte(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* word start before cursor (rule A): skip alnum run, or skip a punctuation
 * run and then the word before it — "src/utils/foo.ts": Alt+B stops at the
 * starts of ts, foo, utils and src, one press each (Claude Code docs) */
size_t ed_word_start(Editor *e) {
    size_t i = e->cur;
    while (i > 0 && is_space_byte((unsigned char)e->buf.s[i - 1])) i--;
    if (i > 0 && is_word_byte((unsigned char)e->buf.s[i - 1])) {
        while (i > 0 && is_word_byte((unsigned char)e->buf.s[i - 1])) i--;
    } else if (i > 0) {
        while (i > 0 && !is_word_byte((unsigned char)e->buf.s[i - 1]) &&
               !is_space_byte((unsigned char)e->buf.s[i - 1])) i--;
        while (i > 0 && is_word_byte((unsigned char)e->buf.s[i - 1])) i--;
    }
    return i;
}

/* word end after cursor (rule A) */
size_t ed_word_end(Editor *e) {
    size_t i = e->cur;
    while (i < e->buf.len && is_space_byte((unsigned char)e->buf.s[i])) i++;
    if (i < e->buf.len && is_word_byte((unsigned char)e->buf.s[i]))
        while (i < e->buf.len && is_word_byte((unsigned char)e->buf.s[i])) i++;
    else if (i < e->buf.len) i++;  /* one punctuation char */
    return i;
}

void ed_word_left(Editor *e)  { e->cur = ed_word_start(e); }
void ed_word_right(Editor *e) { e->cur = ed_word_end(e); }

static void vim_line_bounds(Editor *e, size_t *start, size_t *end) {
    *start = e->cur;
    while (*start > 0 && e->buf.s[*start - 1] != '\n') (*start)--;
    *end = e->cur;
    while (*end < e->buf.len && e->buf.s[*end] != '\n') (*end)++;
    if (*end < e->buf.len) (*end)++;
}

/* Small vim layer: modes, h/l/0/$/w/b, x, dw/dd, yw/yy, p, u, i/a, visual
 * d/y. Slash and other fdx keys fall through to the normal app handler. */
static void vim_register_store(Editor *e, const char *text, size_t n, int linewise) {
    if (!text || n == 0) return;
    char reg = e->vim_register;
    if (reg >= 'a' && reg <= 'z') {
        int idx = reg - 'a';
        free(e->vim_regs[idx]);
        e->vim_regs[idx] = xstrndup(text, n);
        e->vim_reg_linewise[idx] = linewise;
    }
    e->vim_register = 0;
}

static int vim_register_paste(Editor *e) {
    char reg = e->vim_register;
    e->vim_register = 0;
    if (reg >= 'a' && reg <= 'z') {
        int idx = reg - 'a';
        if (e->vim_regs[idx]) {
            ed_insert(e, e->vim_regs[idx], strlen(e->vim_regs[idx]));
            return 1;
        }
        return 0;
    }
    ed_yank(e);                     /* unnamed, + and * hit the kill ring */
    return 1;
}

/* Erase or yank [start,end): the kill ring stays the clipboard ring and a
 * named register gets a copy. */
static void vim_take(Editor *e, size_t start, size_t end, int yank_only, int linewise) {
    if (end <= start || start > e->buf.len || end > e->buf.len) return;
    char *text = xstrndup(e->buf.s + start, end - start);
    if (yank_only) {
        ed_kill_push(text);
        e->cur = start;
    } else {
        ed_erase(e, start, end, 1);
    }
    vim_register_store(e, text, end - start, linewise);
    free(text);
}

/* Basic text objects: iw/aw, i"/a", i'/a', i(/a(, i[/a[, i{/a{. */
static int vim_text_object(Editor *e, char prefix, char obj, size_t *start, size_t *end) {
    if (obj == 'w') {
        *start = ed_word_start(e);
        *end = ed_word_end(e);
        if (prefix == 'a') {
            while (*end < e->buf.len && is_space_byte((unsigned char)e->buf.s[*end])) (*end)++;
            if (*end == *start) while (*start > 0 && is_space_byte((unsigned char)e->buf.s[*start - 1])) (*start)--;
        }
        return *end > *start;
    }
    char open = 0, close = 0;
    if (obj == '"' || obj == '\'' || obj == '`') open = close = obj;
    else if (obj == '(' || obj == ')' || obj == 'b') { open = '('; close = ')'; }
    else if (obj == '[' || obj == ']') { open = '['; close = ']'; }
    else if (obj == '{' || obj == '}' || obj == 'B') { open = '{'; close = '}'; }
    else return 0;

    size_t line_start = 0, line_end = 0;
    vim_line_bounds(e, &line_start, &line_end);
    size_t from = e->cur, to = e->cur;
    if (obj == '"' || obj == '\'' || obj == '`') {
        while (from > line_start && e->buf.s[from - 1] != open) from--;
        while (to < line_end && e->buf.s[to] != close) to++;
        if (from == 0 || e->buf.s[from - 1] != open || to >= line_end) return 0;
        *start = from; *end = to;
    } else {
        int depth = 0;
        for (size_t i = e->cur + 1; i > line_start; i--) {
            char ch = e->buf.s[i - 1];
            if (ch == close) depth++;
            else if (ch == open) {
                if (depth == 0) { from = i - 1; break; }
                depth--;
            }
        }
        depth = 0;
        for (size_t i = e->cur; i < line_end; i++) {
            char ch = e->buf.s[i];
            if (ch == open) depth++;
            else if (ch == close) {
                if (depth == 0) { to = i; break; }
                depth--;
            }
        }
        if (e->buf.s[from] != open || to >= line_end || e->buf.s[to] != close) return 0;
        *start = from + 1; *end = to;
    }
    if (prefix == 'a') {
        if (*start > 0) (*start)--;
        if (*end < e->buf.len) (*end)++;
    }
    return *end > *start;
}

static int vim_motion(Editor *e, char c, int count) {
    if (count < 1) count = 1;
    switch (c) {
        case 'h': for (int i = 0; i < count; i++) ed_left(e); return 1;
        case 'l': for (int i = 0; i < count; i++) ed_right(e); return 1;
        case '0': ed_home(e); return 1;
        case '$':
            ed_end(e);
            if (e->cur == e->buf.len && e->cur > 0)
                e->cur = utf8_prev_grapheme(e->buf.s, e->buf.len, e->cur);
            return 1;
        case 'w': for (int i = 0; i < count; i++) ed_word_right(e); return 1;
        case 'b': for (int i = 0; i < count; i++) ed_word_left(e); return 1;
        case 'G':
            e->cur = e->buf.len;
            if (e->cur > 0) e->cur = utf8_prev_grapheme(e->buf.s, e->buf.len, e->cur);
            return 1;
        default: return 0;
    }
}

static void vim_lines(Editor *e, int count, size_t *start, size_t *end) {
    vim_line_bounds(e, start, end);
    for (int i = 1; i < count && *end < e->buf.len; i++) {
        while (*end < e->buf.len && e->buf.s[*end] != '\n') (*end)++;
        if (*end < e->buf.len) (*end)++;
    }
}

static char vim_remaps[64];

void ed_vim_remaps(const char *pairs) { snprintf(vim_remaps, sizeof vim_remaps, "%s", pairs ? pairs : ""); }

/* second 0: does one begin with `first`? */
static int remap_has(uint32_t first, uint32_t second) {
    for (const char *p = vim_remaps; *p; ) {
        uint32_t cp[2] = { 0, 0 };
        for (int k = 0; k < 2 && *p; k++) {
            size_t i = 0;
            int w;
            cp[k] = utf8_next(p, strlen(p), &i, &w);
            p += i ? i : 1;
        }
        if (first == cp[0] && (!second || second == cp[1])) return 1;
        if (*p == ',') p++;
    }
    return 0;
}

/* 1: the pair is complete, its first half is gone from the text. */
static int vim_remapped(Editor *e, int code, uint32_t cp) {
    int64_t now = now_ms(), began = e->remap_ms;
    uint32_t first = e->remap_cp;
    e->remap_ms = 0;
    if (code != K_CHAR) return 0;
    if (began && now - began <= 1000 && remap_has(first, cp)) { ed_backspace(e); return 1; }
    if (remap_has(cp, 0)) { e->remap_ms = now; e->remap_cp = cp; }
    return 0;
}

/* Vim subset round 2: counts, r/c/o/O/gg/G and linewise visual ranges. */
int ed_vim_key(Editor *e, int code, uint32_t cp) {
    if (!e || !e->vim) return 0;
    if (e->vim_mode == 0 && vim_remaps[0] && vim_remapped(e, code, cp)) code = K_ESC;
    if (code == K_ESC) {
        e->vim_pending = 0;
        e->vim_count = 0;
        if (e->vim_mode == 0) e->vim_mode = 1;
        else if (e->vim_mode >= 2) e->vim_mode = 1;
        else e->vim_mode = 0;       /* practical way back to typing */
        return 1;
    }
    if (e->vim_mode == 0) return 0;  /* insert mode keeps normal editing */
    if (code == K_LEFT) { ed_left(e); return 1; }
    if (code == K_RIGHT) { ed_right(e); return 1; }
    if (code != K_CHAR) return 0;
    char c = cp < 128 ? (char)cp : 0;

    if (e->vim_register_wait) {
        if ((c >= 'a' && c <= 'z') || c == '+' || c == '*') e->vim_register = c;
        e->vim_register_wait = 0;
        return 1;
    }
    if (c == '"' && !e->vim_pending) {
        e->vim_register_wait = 1;
        return 1;
    }

    /* count prefix: 3w, 2dd, 10G */
    if ((c >= '1' && c <= '9') || (c == '0' && e->vim_count > 0)) {
        e->vim_count = e->vim_count * 10 + (c - '0');
        if (e->vim_count > 999) e->vim_count = 999;
        return 1;
    }
    int count = e->vim_count > 0 ? e->vim_count : 1;

    if (e->vim_pending) {
        char op = (char)e->vim_pending;
        if (e->vim_object_pending) {
            char prefix = (char)e->vim_object_pending;
            e->vim_object_pending = 0;
            size_t start = e->cur, end = e->cur;
            if (vim_text_object(e, prefix, c, &start, &end)) {
                vim_take(e, start, end, op == 'y', 0);
                if (op == 'c') e->vim_mode = 0;
                if (op == 'd') {
                    e->vim_last_cmd = 'd';
                    e->vim_last_motion = c;
                    e->vim_last_count = count;
                }
            }
            e->vim_pending = 0;
            e->vim_count = 0;
            return 1;
        }
        if ((c == 'i' || c == 'a') && (op == 'd' || op == 'y' || op == 'c')) {
            e->vim_object_pending = c;
            return 1;
        }
        if (op == 'g') {
            if (c == 'g') e->cur = 0;
            else if (c == 'G') vim_motion(e, 'G', 1);
            e->vim_pending = 0;
            e->vim_count = 0;
            return 1;
        }
        if (op == 'r') {
            for (int i = 0; i < count && e->cur < e->buf.len; i++) {
                size_t next = utf8_next_grapheme(e->buf.s, e->buf.len, e->cur);
                ed_erase(e, e->cur, next, 0);
                char rep[8]; int rl = 0;
                if (cp < 0x80) rep[rl++] = (char)cp;
                else if (cp < 0x800) { rep[rl++] = (char)(0xC0 | (cp >> 6)); rep[rl++] = (char)(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { rep[rl++] = (char)(0xE0 | (cp >> 12)); rep[rl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); rep[rl++] = (char)(0x80 | (cp & 0x3F)); }
                else { rep[rl++] = (char)(0xF0 | (cp >> 18)); rep[rl++] = (char)(0x80 | ((cp >> 12) & 0x3F)); rep[rl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); rep[rl++] = (char)(0x80 | (cp & 0x3F)); }
                ed_insert(e, rep, (size_t)rl);
            }
            e->vim_last_cmd = 'r';
            e->vim_last_replace = (char)cp;
            e->vim_last_count = count;
            e->vim_pending = 0;
            e->vim_count = 0;
            return 1;
        }

        size_t start = e->cur, end = e->cur;
        if (c == op) {
            vim_lines(e, count, &start, &end);
        } else if (c == 'w') {
            end = ed_word_end(e);
            while (end < e->buf.len && is_space_byte((unsigned char)e->buf.s[end])) end++;
            for (int i = 1; i < count; i++) {
                e->cur = end;
                end = ed_word_end(e);
                while (end < e->buf.len && is_space_byte((unsigned char)e->buf.s[end])) end++;
            }
            e->cur = start;
        } else if (c == '$') {
            while (end < e->buf.len && e->buf.s[end] != '\n') end++;
        } else if (c == 'b') {
            start = ed_word_start(e);
            for (int i = 1; i < count; i++) { e->cur = start; start = ed_word_start(e); }
            e->cur = start;
        } else {
            e->vim_pending = 0;
            e->vim_count = 0;
            return 1;
        }
        vim_take(e, start, end, op == 'y', c == op);
        if (op == 'c') e->vim_mode = 0;
        if (op == 'd') {
            e->vim_last_cmd = 'd';
            e->vim_last_motion = c;
            e->vim_last_count = count;
        }
        e->vim_pending = 0;
        e->vim_count = 0;
        return 1;
    }

    if (e->vim_mode >= 2) {
        if (c == 'o') {
            size_t tmp = e->vim_anchor;
            e->vim_anchor = e->cur;
            e->cur = tmp;
        } else if (c == 'v') e->vim_mode = 1;
        else if (c == 'V') e->vim_mode = e->vim_mode == 3 ? 1 : 3;
        else if (c == 'd' || c == 'y') {
            size_t a = e->vim_anchor < e->cur ? e->vim_anchor : e->cur;
            size_t b = e->vim_anchor < e->cur ? e->cur : e->vim_anchor;
            size_t start = a, end = b;
            if (e->vim_mode == 3) {
                size_t saved = e->cur;
                e->cur = a; vim_line_bounds(e, &start, &end);
                e->cur = b; size_t s2, e2; vim_line_bounds(e, &s2, &e2);
                end = e2; e->cur = saved;
            } else if (end < e->buf.len) {
                end = utf8_next_grapheme(e->buf.s, e->buf.len, end);
            }
            vim_take(e, start, end, c == 'y', e->vim_mode == 3);
            e->vim_mode = 1;
        } else {
            (void)vim_motion(e, c, count);
        }
        e->vim_count = 0;
        return 1;
    }

    size_t line_start = 0, line_end = 0;
    if (vim_motion(e, c, count)) { e->vim_count = 0; return 1; }
    switch (c) {
        case 'i': e->vim_mode = 0; break;
        case 'a': ed_right(e); e->vim_mode = 0; break;
        case 'o':
            ed_end(e);
            ed_insert(e, "\n", 1);
            e->vim_mode = 0;
            break;
        case 'O':
            ed_home(e);
            ed_insert(e, "\n", 1);
            e->vim_mode = 0;
            break;
        case 'v':
            if (e->vim_mode == 2) e->vim_mode = 1;
            else { e->vim_mode = 2; e->vim_anchor = e->cur; }
            break;
        case 'V':
            if (e->vim_mode == 3) e->vim_mode = 1;
            else { e->vim_mode = 3; e->vim_anchor = e->cur; }
            break;
        case 'x': {
            size_t start = e->cur, end = e->cur;
            for (int i = 0; i < count && end < e->buf.len; i++)
                end = utf8_next_grapheme(e->buf.s, e->buf.len, end);
            vim_take(e, start, end, 0, 0);
            e->vim_last_cmd = 'x';
            e->vim_last_count = count;
            break;
        }
        case '.': {
            if (!e->vim_last_cmd) break;
            int repeat = e->vim_count > 0 ? e->vim_count : (e->vim_last_count > 0 ? e->vim_last_count : 1);
            e->vim_count = repeat > 1 ? repeat : 0;
            char op = e->vim_last_cmd;
            if (op == 'x' || op == 'p') {
                (void)ed_vim_key(e, K_CHAR, (uint32_t)op);
            } else if (op == 'r') {
                (void)ed_vim_key(e, K_CHAR, 'r');
                (void)ed_vim_key(e, K_CHAR, (uint32_t)e->vim_last_replace);
            } else if (op == 'd') {
                (void)ed_vim_key(e, K_CHAR, 'd');
                (void)ed_vim_key(e, K_CHAR, (uint32_t)e->vim_last_motion);
            }
            break;
        }
        case 'd': case 'y': case 'c':
            e->vim_pending = c;
            return 1;               /* keep the count for the second key */
        case 'g':
            e->vim_pending = 'g';
            return 1;
        case 'r':
            e->vim_pending = 'r';
            return 1;
        case 'p':
            for (int i = 0; i < count; i++) (void)vim_register_paste(e);
            e->vim_last_cmd = 'p';
            e->vim_last_count = count;
            break;
        case 'u': for (int i = 0; i < count; i++) ed_undo(e); break;
        case 'D':
            vim_line_bounds(e, &line_start, &line_end);
            ed_erase(e, e->cur, line_end, 1);
            break;
        default:
            break;
    }
    e->vim_count = 0;
    return 1;
}

/* Ctrl+K: kill to the end of the current logical line. At end of line the
 * newline itself is killed, joining the next line (readline/Claude Code). */
void ed_kill_end(Editor *e) {
    size_t end = e->cur;
    while (end < e->buf.len && e->buf.s[end] != '\n') end++;
    if (end < e->buf.len && end == e->cur) end++;   /* at EOL: join next line */
    ed_erase(e, e->cur, end, 1);
}

/* Ctrl+U: kill to the start of the current logical line (not the buffer). */
void ed_kill_home(Editor *e) {
    size_t start = e->cur;
    while (start > 0 && e->buf.s[start - 1] != '\n') start--;
    ed_erase(e, start, e->cur, 1);
}

void ed_kill_word(Editor *e) {           /* Ctrl+W: to previous whitespace */
    size_t i = e->cur;
    while (i > 0 && is_space_byte((unsigned char)e->buf.s[i - 1])) i--;
    while (i > 0 && !is_space_byte((unsigned char)e->buf.s[i - 1])) i--;
    ed_erase(e, i, e->cur, 1);
}

void ed_kill_word_end(Editor *e) {       /* Alt+D: to word end (rule A) */
    size_t end = ed_word_end(e);
    if (end > e->cur) ed_erase(e, e->cur, end, 1);
}

void ed_yank(Editor *e) {
    if (!g_kill_count) return;
    int idx = g_kill_head;
    size_t n = g_kill_len[idx];
    size_t start = e->cur;
    ed_insert(e, g_kill[idx], n);   /* breaks the kill chain / yank run */
    g_yank_start = start;
    g_yank_len = n;
    g_yank_idx = idx;
    g_yank_valid = 1;
}

void ed_yank_pop(Editor *e) {
    if (!g_yank_valid || !g_kill_count) return;
    if (e->cur != g_yank_start + g_yank_len) return;  /* moved away: no-op */
    int idx = kill_prev(g_yank_idx);
    size_t n = g_kill_len[idx];
    size_t tail = g_yank_start + g_yank_len;
    size_t newlen = e->buf.len - g_yank_len + n;
    while (newlen + 1 > e->buf.cap) {
        e->buf.cap = e->buf.cap ? e->buf.cap * 2 : 64;
        e->buf.s = xrealloc(e->buf.s, e->buf.cap);
    }
    ed_push_undo(e);
    memmove(e->buf.s + g_yank_start + n, e->buf.s + tail, e->buf.len - tail);
    memcpy(e->buf.s + g_yank_start, g_kill[idx], n);
    e->buf.len = newlen;
    e->buf.s[newlen] = 0;
    e->cur = g_yank_start + n;
    g_yank_len = n;
    g_yank_idx = idx;
    e->browsing = 0; e->hist_idx = -1;
    g_kill_append = 0;
}

void ed_undo(Editor *e) {
    kill_break();
    if (e->nu == 0) return;
    char *txt = e->undo[e->nu - 1].text;
    size_t cur = e->undo[e->nu - 1].cur;
    e->nu--;
    sb_clear(&e->buf);
    sb_add(&e->buf, txt);
    if (cur > e->buf.len) cur = e->buf.len;
    e->cur = cur;
    e->browsing = 0; e->hist_idx = -1;
    free(txt);
}

/* ---- external editor handoff (Ctrl+X Ctrl+E) ---- */

int ed_draft_write(Editor *e, int fd) {
    if (fd < 0) return -1;
    const char *s = e->buf.s ? e->buf.s : "";
    size_t off = 0;
    while (off < e->buf.len) {
        ssize_t n = write(fd, s + off, e->buf.len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

int ed_draft_load(Editor *e, const char *path) {
    char *data = NULL;
    size_t len = 0;
    if (!path || fs_read_file(path, &data, &len) != 0) { free(data); return -1; }
    /* an empty (or whitespace-only) file keeps the current draft */
    size_t i = 0;
    while (i < len && (data[i] == ' ' || data[i] == '\t' ||
                      data[i] == '\n' || data[i] == '\r')) i++;
    if (i == len) { free(data); return 0; }
    /* drop the single trailing newline editors append on save */
    if (len > 0 && data[len - 1] == '\n') {
        len--;
        if (len > 0 && data[len - 1] == '\r') len--;
    }
    ed_push_undo(e);              /* Ctrl+_ restores the pre-editor draft */
    sb_clear(&e->buf);
    sb_addn(&e->buf, data, len);
    e->cur = e->buf.len;
    e->browsing = 0; e->hist_idx = -1;
    free(data);
    return 1;
}

/* fdx - codex.c: see codex.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "codex.h"
#include "../util.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *text_of(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

static JVal *copy_of(const JVal *v) {
    char *s = j_dump(v);
    JVal *c = j_parse(s, strlen(s));
    free(s);
    return c;
}

static JVal *part(const char *type, const char *key, const char *value) {
    JVal *p = j_obj();
    j_obj_set(p, "type", j_str(type));
    j_obj_set(p, key, j_str(value));
    return p;
}

/* A text, or a list of texts and pictures, of the person or the model */
static JVal *content_of(const JVal *content, const char *text_type) {
    JVal *out = j_arr();
    if (content && content->t == J_STR) {
        if (*content->str) j_arr_add(out, part(text_type, "text", content->str));
        return out;
    }
    for (size_t i = 0; i < j_arr_len(content); i++) {
        const JVal *p = j_arr_get(content, i);
        const char *type = text_of(p, "type");
        if (!strcmp(type, "text")) j_arr_add(out, part(text_type, "text", text_of(p, "text")));
        else if (!strcmp(type, "image_url")) j_arr_add(out, part("input_image", "image_url", text_of(j_obj_get(p, "image_url"), "url")));
    }
    return out;
}

static JVal *item(const char *type) {
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str(type));
    return o;
}

static void add_message(JVal *input, const JVal *m) {
    const char *role = text_of(m, "role");
    if (!strcmp(role, "tool")) {
        JVal *o = item("function_call_output");
        j_obj_set(o, "call_id", j_str(text_of(m, "tool_call_id")));
        const JVal *said = j_obj_get(m, "content");
        j_obj_set(o, "output", said && said->t == J_ARR ? content_of(said, "input_text") : j_str(j_as_str(said, "")));
        j_arr_add(input, o);
        return;
    }
    int assistant = !strcmp(role, "assistant");
    JVal *content = content_of(j_obj_get(m, "content"), assistant ? "output_text" : "input_text");
    if (content->n) {
        JVal *o = item("message");
        j_obj_set(o, "role", j_str(assistant ? "assistant" : "user"));
        j_obj_set(o, "content", content);
        j_arr_add(input, o);
    } else j_free(content);
    const JVal *calls = j_obj_get(m, "tool_calls");
    for (size_t i = 0; i < j_arr_len(calls); i++) {
        const JVal *call = j_arr_get(calls, i), *fn = j_obj_get(call, "function");
        JVal *o = item("function_call");
        j_obj_set(o, "name", j_str(text_of(fn, "name")));
        const char *args = text_of(fn, "arguments");
        JVal *whole = *args ? j_parse(args, strlen(args)) : NULL;       /* what was no object was answered as a fault */
        j_obj_set(o, "arguments", j_str(whole && whole->t == J_OBJ ? args : "{}"));
        j_free(whole);
        j_obj_set(o, "call_id", j_str(text_of(call, "id")));
        j_arr_add(input, o);
    }
}

JVal *codex_request(const JVal *chat, const char *cache_key) {
    JVal *req = j_obj(), *input = j_arr();
    const char *instructions = "";
    const JVal *msgs = j_obj_get(chat, "messages"), *tools = j_obj_get(chat, "tools");
    for (size_t i = 0; i < j_arr_len(msgs); i++) {
        const JVal *m = j_arr_get(msgs, i);
        if (!i && !strcmp(text_of(m, "role"), "system")) instructions = text_of(m, "content");
        else add_message(input, m);
    }
    j_obj_set(req, "model", j_str(text_of(chat, "model")));
    j_obj_set(req, "instructions", j_str(instructions));
    if (j_arr_len(tools)) {
        JVal *flat = j_arr();
        for (size_t i = 0; i < tools->n; i++) {
            const JVal *fn = j_obj_get(tools->items[i], "function"), *schema = j_obj_get(fn, "parameters");
            JVal *t = item("function");
            j_obj_set(t, "name", j_str(text_of(fn, "name")));
            j_obj_set(t, "description", j_str(text_of(fn, "description")));
            j_obj_set(t, "strict", j_bool(0));
            j_obj_set(t, "parameters", schema ? copy_of(schema) : j_obj());
            j_arr_add(flat, t);
        }
        j_obj_set(req, "tools", flat);
    }
    j_obj_set(req, "input", input);
    j_obj_set(req, "stream", j_bool(1));
    j_obj_set(req, "store", j_bool(0));
    j_obj_set(req, "tool_choice", j_str("auto"));
    j_obj_set(req, "parallel_tool_calls", j_bool(0));
    const char *effort = text_of(chat, "reasoning_effort");
    if (*effort) {                          /* nothing above high is taken */
        JVal *r = j_obj();
        j_obj_set(r, "effort", j_str(!strcmp(effort, "xhigh") || !strcmp(effort, "max") ? "high" : effort));
        j_obj_set(req, "reasoning", r);
    }
    if (cache_key && *cache_key) j_obj_set(req, "prompt_cache_key", j_str(cache_key));
    return req;
}

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static JVal *g_windows;
static char g_first[128], g_base[512];
static long long g_at;

long codex_window(const char *model) {
    pthread_mutex_lock(&g_mx);
    long n = g_windows ? j_as_long(j_obj_get(g_windows, model), 0) : 0;
    pthread_mutex_unlock(&g_mx);
    return n;
}

static void add_id(JVal *out, JVal *seen, const JVal *m, int show) {
    const char *id = *text_of(m, "slug") ? text_of(m, "slug") : text_of(m, "id");
    if (!*id || j_obj_get(seen, id)) return;
    long window = j_as_long(j_obj_get(m, "context_window"), 0);
    j_obj_set(seen, id, j_num(window > 0 && window < 100000000 ? (double)window : 0));
    if (show) j_arr_add(out, j_str(id));
}

int codex_known(const char *url, char **first) {
    pthread_mutex_lock(&g_mx);
    size_t n = strlen(g_base);
    int ok = n && g_first[0] && !strncmp(url, g_base, n) && url[n] == '/' && now_ms() - g_at < 15 * 60 * 1000;
    if (ok) *first = xstrdup(g_first);
    pthread_mutex_unlock(&g_mx);
    return ok;
}

JVal *codex_models(const JVal *root, const char *base) {
    const JVal *all = j_obj_get(root, "models"), *more = j_obj_get(root, "data");
    size_t n = j_arr_len(all);
    if ((!all || all->t != J_ARR) && (!more || more->t != J_ARR)) return NULL;
    JVal *out = j_arr(), *seen = j_obj();
    char *used = xcalloc(n + 1, 1);
    for (size_t k = 0; k < n; k++) {        /* those without a priority last, in their own order */
        size_t best = n;
        double least = 0;
        for (size_t i = 0; i < n; i++) {
            if (used[i]) continue;
            const JVal *p = j_obj_get(all->items[i], "priority");
            double v = p && p->t == J_NUM ? j_as_num(p, 0) : 1e18;
            if (best == n || v < least) { best = i; least = v; }
        }
        used[best] = 1;
        const char *see = text_of(all->items[best], "visibility");
        add_id(out, seen, all->items[best], !*see || !strcmp(see, "list"));
    }
    free(used);
    for (size_t i = 0; i < j_arr_len(more); i++) add_id(out, seen, more->items[i], 1);
    pthread_mutex_lock(&g_mx);
    j_free(g_windows);
    g_windows = seen;
    snprintf(g_first, sizeof g_first, "%s", out->n ? out->items[0]->str : "");
    snprintf(g_base, sizeof g_base, "%s", base);
    for (size_t i = strlen(g_base); i && g_base[i - 1] == '/'; ) g_base[--i] = 0;
    g_at = now_ms();
    pthread_mutex_unlock(&g_mx);
    return out;
}

void codex_limit_ends(const JVal *error, char *out, size_t n) {
    long at = j_as_long(j_obj_get(error, "resets_at"), 0), in = j_as_long(j_obj_get(error, "resets_in_seconds"), 0);
    time_t now = time(NULL), end = at > 0 ? (time_t)at : in > 0 ? now + in : 0;
    out[0] = 0;
    if (end <= now) return;
    long left = (long)(end - now + 59) / 60;
    struct tm tm;
    char when[40] = "", wait[40];
    if (localtime_r(&end, &tm)) strftime(when, sizeof when, left < 20 * 60 ? "%H:%M" : "%d %b, %H:%M", &tm);
    if (left < 60) snprintf(wait, sizeof wait, "%ld min", left);
    else if (left < 48 * 60) snprintf(wait, sizeof wait, "%ld h %ld min", left / 60, left % 60);
    else snprintf(wait, sizeof wait, "%ld days", left / 1440);
    snprintf(out, n, " The limit ends at %s (in %s).", when, wait);
}

char *codex_page(const char *body) {
    const char *title = strcasestr(body, "<title"), *from = title ? strchr(title, '>') : NULL;
    int page = title || strcasestr(body, "<html") || strcasestr(body, "<!doctype");
    from = from ? from + 1 : page ? "" : body;
    size_t n = strcspn(from, page ? "<" : ""), at = 0;
    char some[301];
    for (size_t i = 0; i < n && at + 1 < sizeof some; i++) {
        unsigned char c = (unsigned char)from[i];
        if (c >= 0x80 && at + 8 > sizeof some) break;       /* no half character */
        if (c > ' ' && c != 0x7f) some[at++] = (char)c;
        else if (at && some[at - 1] != ' ') some[at++] = ' ';
    }
    while (at && some[at - 1] == ' ') at--;
    some[at] = 0;
    return !page ? xstrdupf("ChatGPT answered with something fdx cannot read: %s", some)
         : xstrdupf("a web page came instead of an answer%s%s%s. A proxy, a firewall or ChatGPT itself may be holding the request back",
                    *some ? " (\"" : "", some, *some ? "\")" : "");
}

char *codex_said(const char *body, const char *token) {
    if (!body || !body[strspn(body, " \t\r\n")]) return NULL;
    char *text = xstrdup(body), *out = NULL;
    if (token) codex_hide(text, token);
    JVal *v = j_parse(text, strlen(text));
    if (v && v->t == J_OBJ) {
        const JVal *e = j_obj_get(v, "error"), *d = j_obj_get(v, "detail");
        const char *said = j_as_str(d, "");
        if (!*said) said = text_of(d && d->t == J_OBJ ? d : e && e->t == J_OBJ ? e : v, "message");
        if (!*said) said = j_as_str(e, "");
        out = *said ? xstrdup(said) : xstrndup(text, 300);
    } else out = codex_page(text);
    j_free(v);
    free(text);
    return out;
}

void codex_hide(char *text, const char *token) {
    size_t n = strlen(token);
    for (char *p = text; n >= 8 && (p = strstr(p, token)); p += n) memset(p, '*', n);
}

void codex_refusal(int status, const char *model, const char *code, const char *said, char *out, size_t n) {
    char low[700];
    snprintf(low, sizeof low, "%.90s %.600s", code ? code : "", said ? said : "");
    out[0] = 0;
    if (status < 400 || status == 429) return;
    if (strcasestr(low, "model_not_found") || strcasestr(low, "not_in_accessible_catalog") ||
        (strcasestr(low, "model") && strcasestr(low, "not supported")))
        snprintf(out, n, "Model \"%s\" is not available on this ChatGPT plan. Pick one your account offers with /model", model);
    else if (status == 401) snprintf(out, n, "The ChatGPT session was refused. Sign in again: fdx auth login codex");
}

int codex_passes(const char *said) {
    static const char *const HINTS[] = { "connection reset", "stream error", "server_error", "internal error", "internal_error",
                                         "overloaded", "broken pipe", "unexpected eof", "timed out" };
    for (size_t i = 0; i < sizeof HINTS / sizeof *HINTS; i++) if (strcasestr(said, HINTS[i])) return 1;
    return 0;
}


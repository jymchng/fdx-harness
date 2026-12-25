/* fdx - tasks.c: see tasks.h. */
#include "tasks.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_TASKS 500

static const char *const TOOLS[] = { "TaskCreate", "TaskGet", "TaskList", "TaskUpdate", NULL };

int tasks_tool(const char *tool) {
    for (int i = 0; tool && TOOLS[i]; i++) if (!strcasecmp(tool, TOOLS[i])) return 1;
    return 0;
}

int tasks_offered(const char *tool) {
    const char *v = getenv("CLAUDE_CODE_ENABLE_TASKS");
    int off = v && (!strcmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcasecmp(v, "off"));
    if (tool && !strcasecmp(tool, "TodoWrite")) return off;
    return !tasks_tool(tool) || !off;
}

static const char *str(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

static JVal *copy(const JVal *v) {
    char *text = j_dump(v);
    JVal *out = text ? j_parse(text, strlen(text)) : NULL;
    free(text);
    return out;
}

/* An id as a model writes it: "3", 3 or "#3". */
static void id_text(const JVal *v, char out[24]) {
    if (v && v->t == J_NUM) snprintf(out, 24, "%.0f", v->num);
    else {
        const char *s = j_as_str(v, "");
        snprintf(out, 24, "%s", *s == '#' ? s + 1 : s);
    }
}

static JVal *find(const JVal *list, const char *id) {
    for (size_t i = 0; *id && i < j_arr_len(list); i++)
        if (!strcmp(str(j_arr_get(list, i), "id"), id)) return j_arr_get(list, i);
    return NULL;
}

/* An id is not given twice, also not after its task is deleted: discard() leaves
 * the highest one that there was as "lastId" in the list. */
static long next_id(const JVal *list) {
    long top = 0;
    for (size_t i = 0; i < j_arr_len(list); i++) {
        const JVal *t = j_arr_get(list, i);
        long n = atol(str(t, "id")), used = j_as_long(j_obj_get(t, "lastId"), 0);
        if (n > top) top = n;
        if (used > top) top = used;
    }
    return top + 1;
}

static void number_all(JVal *list) {
    for (size_t i = 0; i < j_arr_len(list); i++) {
        JVal *t = j_arr_get(list, i);
        if (*str(t, "id")) continue;
        char id[24];
        snprintf(id, sizeof id, "%ld", next_id(list));
        j_obj_set(t, "id", j_str(id));
    }
}

static int waits_for(const JVal *t, const char *id) {
    const JVal *by = j_obj_get(t, "blockedBy");
    for (size_t i = 0; i < j_arr_len(by); i++) if (!strcmp(j_as_str(j_arr_get(by, i), ""), id)) return 1;
    return 0;
}

/* Would `t` in the end wait for itself, if it waited for `on`? Each task is
 * looked at once. */
static int circle(const JVal *list, const char *t, const char *on) {
    size_t n = j_arr_len(list), todo = 0;
    const JVal **next = xcalloc(n + 1, sizeof *next);
    char *seen = xcalloc(n + 1, 1);
    int found = !strcmp(t, on);
    for (size_t i = 0; i < n; i++)
        if (!strcmp(str(j_arr_get(list, i), "id"), on)) { seen[i] = 1; next[todo++] = j_arr_get(list, i); }
    while (todo && !found) {
        const JVal *at = next[--todo];
        for (size_t i = 0; i < n && !found; i++) {
            const JVal *other = j_arr_get(list, i);
            if (seen[i] || !waits_for(at, str(other, "id"))) continue;
            seen[i] = 1;
            next[todo++] = other;
            found = !strcmp(str(other, "id"), t);
        }
    }
    free(next);
    free(seen);
    return found;
}

static void wait_for(JVal *t, const char *id) {
    JVal *by = j_obj_get(t, "blockedBy");
    if (waits_for(t, id)) return;
    if (!by) j_obj_set(t, "blockedBy", by = j_arr());
    j_arr_add(by, j_str(id));
}

/* "#1, #4": what still holds the task up */
static void open_blockers(const JVal *list, const JVal *t, Sb *b) {
    const JVal *by = j_obj_get(t, "blockedBy");
    for (size_t i = 0; i < j_arr_len(by); i++) {
        const char *id = j_as_str(j_arr_get(by, i), "");
        const JVal *on = find(list, id);
        if (on && strcmp(str(on, "status"), "completed")) sb_addf(b, "%s#%s", b->len ? ", " : "", id);
    }
}

static TaskResult fail(char *said) { return (TaskResult){ .said = said, .failed = 1 }; }

static TaskResult create(JVal *list, const JVal *args) {
    const char *subject = str(args, "subject");
    if (!*subject) return fail(xstrdup("TaskCreate: subject is missing"));
    if (j_arr_len(list) >= MAX_TASKS) return fail(xstrdupf("There are %d tasks already; delete some first", MAX_TASKS));
    char id[24];
    snprintf(id, sizeof id, "%ld", next_id(list));
    JVal *t = j_obj();
    j_obj_set(t, "id", j_str(id));
    j_obj_set(t, "content", j_str(subject));
    j_obj_set(t, "status", j_str("pending"));
    static const char *const MORE[] = { "description", "activeForm", NULL };
    for (int i = 0; MORE[i]; i++) if (*str(args, MORE[i])) j_obj_set(t, MORE[i], j_str(str(args, MORE[i])));
    const JVal *meta = j_obj_get(args, "metadata");
    if (meta && meta->t == J_OBJ) j_obj_set(t, "metadata", copy(meta));
    j_arr_add(list, t);
    return (TaskResult){ .said = xstrdupf("Task #%s created: %s", id, subject), .changed = 1, .created = t };
}

static TaskResult get(const JVal *list, const JVal *args) {
    char id[24];
    id_text(j_obj_get(args, "taskId"), id);
    const JVal *t = find(list, id);
    if (!t) return fail(xstrdupf("Task #%s not found", id));
    Sb b, by;
    sb_init(&b);
    sb_init(&by);
    sb_addf(&b, "Task #%s: %s\nStatus: %s", id, str(t, "content"), str(t, "status"));
    if (*str(t, "owner")) sb_addf(&b, "\nOwner: %s", str(t, "owner"));
    if (*str(t, "description")) sb_addf(&b, "\nDescription: %s", str(t, "description"));
    open_blockers(list, t, &by);
    if (by.len) sb_addf(&b, "\nBlocked by: %s", by.s);
    sb_clear(&by);
    for (size_t i = 0; i < j_arr_len(list); i++)
        if (waits_for(j_arr_get(list, i), id)) sb_addf(&by, "%s#%s", by.len ? ", " : "", str(j_arr_get(list, i), "id"));
    if (by.len) sb_addf(&b, "\nBlocks: %s", by.s);
    sb_free(&by);
    char *meta = j_obj_get(t, "metadata") ? j_dump(j_obj_get(t, "metadata")) : NULL;
    if (meta) sb_addf(&b, "\nMetadata: %s", meta);
    free(meta);
    return (TaskResult){ .said = b.s };
}

static TaskResult show(const JVal *list) {
    Sb b, by;
    sb_init(&b);
    for (size_t i = 0; i < j_arr_len(list); i++) {
        const JVal *t = j_arr_get(list, i);
        sb_init(&by);
        open_blockers(list, t, &by);
        sb_addf(&b, "%s#%s [%s] %s", b.len ? "\n" : "", str(t, "id"), str(t, "status"), str(t, "content"));
        if (*str(t, "owner")) sb_addf(&b, " (%s)", str(t, "owner"));
        if (by.len) sb_addf(&b, " [blocked by %s]", by.s);
        sb_free(&by);
    }
    return (TaskResult){ .said = b.len ? b.s : xstrdup("No tasks") };
}

static TaskResult discard(JVal *list, JVal *t, const char *id) {
    long top = next_id(list) - 1;
    for (size_t i = 0; i < list->n; i++) {
        if (list->items[i] != t) continue;
        memmove(list->items + i, list->items + i + 1, (--list->n - i) * sizeof *list->items);
        break;
    }
    for (size_t i = 0; i < list->n; i++) {      /* nobody waits for it any more */
        JVal *by = j_obj_get(list->items[i], "blockedBy");
        for (size_t k = 0; k < j_arr_len(by);) {
            if (strcmp(j_as_str(by->items[k], ""), id)) { k++; continue; }
            j_free(by->items[k]);
            memmove(by->items + k, by->items + k + 1, (--by->n - k) * sizeof *by->items);
        }
    }
    if (list->n) j_obj_set(list->items[0], "lastId", j_num((double)top));
    j_free(t);
    return (TaskResult){ .said = xstrdupf("Task #%s deleted", id), .changed = 1 };
}

static TaskResult update(JVal *list, const JVal *args) {
    static const char *const STATUS[] = { "pending", "in_progress", "completed", "deleted" };
    char id[24], other[24];
    id_text(j_obj_get(args, "taskId"), id);
    JVal *t = find(list, id);
    if (!t) return fail(xstrdupf("Task #%s not found", id));
    const char *status = str(args, "status");
    int known = !*status;
    for (int i = 0; i < 4; i++) known |= !strcmp(status, STATUS[i]);
    if (!known) return fail(xstrdupf("TaskUpdate: status is pending, in_progress, completed or deleted, not %.40s", status));
    /* everything is checked before anything is changed */
    static const char *const LINKS[] = { "addBlockedBy", "addBlocks" };
    for (int k = 0; k < 2; k++) {
        const JVal *more = j_obj_get(args, LINKS[k]);
        for (size_t i = 0; i < j_arr_len(more); i++) {
            id_text(j_arr_get(more, i), other);
            if (!find(list, other)) return fail(xstrdupf("Task #%s not found", other));
            if (k ? circle(list, other, id) : circle(list, id, other))
                return fail(xstrdupf("#%s and #%s would wait for each other", id, other));
        }
    }
    if (!strcmp(status, "deleted")) return discard(list, t, id);
    TaskResult r = { .changed = 1 };
    Sb what;
    sb_init(&what);
    if (*status && strcmp(status, str(t, "status"))) {
        if (!strcmp(status, "completed")) r.completed = t;
        j_obj_set(t, "status", j_str(status));
        sb_addf(&what, ", now %s", status);
    }
    static const struct { const char *arg, *key; } FIELDS[] = {
        { "subject", "content" }, { "description", "description" }, { "activeForm", "activeForm" }, { "owner", "owner" } };
    for (int i = 0; i < 4; i++) {
        const JVal *v = j_obj_get(args, FIELDS[i].arg);
        if (!v || v->t != J_STR || (!i && !*v->str)) continue;
        j_obj_set(t, FIELDS[i].key, j_str(v->str));
        sb_addf(&what, ", %s", FIELDS[i].arg);
    }
    for (int k = 0; k < 2; k++) {
        const JVal *more = j_obj_get(args, LINKS[k]);
        for (size_t i = 0; i < j_arr_len(more); i++) {
            id_text(j_arr_get(more, i), other);
            wait_for(k ? find(list, other) : t, k ? id : other);
            sb_addf(&what, k ? ", blocks #%s" : ", waits for #%s", other);
        }
    }
    const JVal *meta = j_obj_get(args, "metadata");
    if (meta && meta->t == J_OBJ) {              /* merged; null takes a key away */
        JVal *mine = j_obj_get(t, "metadata");
        if (!mine) j_obj_set(t, "metadata", mine = j_obj());
        for (size_t i = 0; i < meta->n; i++) {
            if (meta->items[i]->t == J_NULL) j_free(j_obj_take(mine, meta->keys[i]));
            else j_obj_set(mine, meta->keys[i], copy(meta->items[i]));
        }
        sb_add(&what, ", metadata");
    }
    r.said = xstrdupf("Task #%s updated%s", id, what.len ? what.s : ": nothing is different");
    sb_free(&what);
    return r;
}

TaskResult tasks_call(JVal *list, const char *tool, const JVal *args) {
    number_all(list);
    if (!strcasecmp(tool, "TaskCreate")) return create(list, args);
    if (!strcasecmp(tool, "TaskGet")) return get(list, args);
    if (!strcasecmp(tool, "TaskUpdate")) return update(list, args);
    return show(list);
}

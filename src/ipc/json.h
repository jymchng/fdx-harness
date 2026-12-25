/* fdx - json.h: minimal RFC 8259 JSON parser/serializer (IPC protocol layer).
 *
 * Tree model with owned children. Parsing is depth-capped and never
 * allocates unbounded memory from hostile input. Strings are UTF-8 with
 * \uXXXX (incl. surrogate pairs) handled. Serializer emits compact JSON. */
#ifndef FDX_JSON_H
#define FDX_JSON_H

#include <stddef.h>
#include "util.h"   /* Sb */

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;

typedef struct JVal JVal;
struct JVal {
    JType t;
    double num;          /* J_NUM */
    int boolean;         /* J_BOOL */
    char *str;           /* J_STR */
    /* J_ARR: items only. J_OBJ: keys[i] with items[i] */
    char **keys;
    JVal **items;
    size_t n, cap;
};

#define FDX_JSON_MAX_DEPTH 64

/* parse; NULL on error. len excludes NUL (string must be NUL-terminated or
 * len-bounded copy). */
JVal *j_parse(const char *s, size_t len);
/* The same; when it fails, *at is where in the text (a byte). */
JVal *j_parse_at(const char *s, size_t len, size_t *at);
void  j_free(JVal *v);
char *j_dump(const JVal *v);                      /* malloc'd compact JSON */
void  j_escape_sb(Sb *sb, const char *s, size_t n); /* append escaped string body */

/* constructors (all return owned values; NULL on OOM) */
JVal *j_null(void);
JVal *j_bool(int b);
JVal *j_num(double d);
JVal *j_str(const char *s);                       /* copies */
JVal *j_arr(void);
JVal *j_obj(void);

/* container ops (take ownership of v; ignore NULL v) */
void  j_arr_add(JVal *arr, JVal *v);
void  j_obj_set(JVal *obj, const char *key, JVal *v); /* replaces existing key */
JVal *j_obj_get(const JVal *obj, const char *key);    /* NULL if absent */
JVal *j_obj_take(JVal *obj, const char *key);         /* removes + returns (or NULL) */

size_t j_arr_len(const JVal *arr);
JVal  *j_arr_get(const JVal *arr, size_t i);

/* typed accessors with defaults */
const char *j_as_str(const JVal *v, const char *dflt);
double      j_as_num(const JVal *v, double dflt);
int         j_as_bool(const JVal *v, int dflt);
long        j_as_long(const JVal *v, long dflt);

#endif

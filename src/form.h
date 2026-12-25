/* fdx - form.h: a question of an MCP server (elicitation) as the terminal
 * shows it: the fields of a flat JSON schema, or a link to open. */
#ifndef FDX_FORM_H
#define FDX_FORM_H

#include "ipc/json.h"
#include "util.h"

#define FORM_FIELDS 32
#define FORM_CHOICES 64
#define FORM_LINK_MAX 8000                  /* a longer one can only be declined */

typedef enum { FORM_TEXT, FORM_NUMBER, FORM_WHOLE, FORM_BOOL, FORM_ONE, FORM_MANY } FormKind;

typedef struct {
    char *key, *label, *hint;               /* label and hint: safe to show */
    char format[16];
    FormKind kind;
    int required;
    double min, max;                        /* of the number, the length or the count */
    int has_min, has_max;
    int n, at;                              /* the choices; the one chosen (FORM_MANY: under the cursor), -1 = none */
    char *values[FORM_CHOICES], *names[FORM_CHOICES];
    uint64_t marks;                         /* FORM_MANY */
    Sb text;
} FormField;

typedef struct Form {
    char *server, *message, *url;           /* url: as shown and opened, NULL for a form */
    FormField f[FORM_FIELDS];
    int n, sel;                             /* sel: a field, n = submit or open, n + 1 = decline */
    char bad[160];                          /* why it was not submitted */
} Form;

/* {"server", "mode", "message", "url", "requestedSchema"}; never NULL */
Form *form_new(const char *json);
void  form_free(Form *f);

typedef enum { FORM_STAYS, FORM_ACCEPT, FORM_DECLINE, FORM_CANCEL } FormEnd;
FormEnd form_key(Form *f, int code, uint32_t cp);
void  form_paste(Form *f, const char *text, size_t n);
/* The values by key (owned); NULL when a field is wrong: it is selected, and
 * `bad` says why. */
JVal *form_content(Form *f);
/* What a field shows behind its label (malloc'd). */
char *form_shown(const Form *f, int field);

#endif

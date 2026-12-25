/* fdx - syntax.c: colours for code. Not a parser: words, texts, numbers and
 * comments of the languages that are met most. */
#include "syntax.h"
#include "ux.h"
#include <ctype.h>
#include <string.h>
#include <strings.h>

enum { L_SLASH = 1,      /* // and slash-star */
       L_HASH = 2,       /* # to the end of the line */
       L_DASH = 4,       /* -- to the end of the line */
       L_TRIPLE = 8,     /* """ and ''' over several lines */
       L_TICK = 16,      /* ` over several lines */
       L_NOCASE = 32, L_KEYS = 64 /* "key": is a name */, L_LIFETIME = 128 /* 'a is no text */ };

typedef struct { const char *names, *words; int how; } Lang;

static const Lang LANGS[] = {
    { " c h cc cpp cxx hpp hh c++ java kt kotlin cs csharp swift scala dart php objc m ",
      " auto bool boolean break case catch char class const continue default do double else enum extends extern false final float for"
      " foreach fun func function goto if implements import in inline int interface let long namespace new null nullptr NULL override"
      " package private protected public return short signed sizeof static struct super switch template this throw throws true try"
      " typedef typename union unsigned using val var virtual void volatile while size_t string ", L_SLASH },
    { " js jsx ts tsx mjs cjs javascript typescript ",
      " any as async await boolean break case catch class const continue default delete do else enum export extends false finally for"
      " from function if implements import in instanceof interface let new null number of return static string super switch this throw"
      " true try type typeof undefined var void while yield ", L_SLASH | L_TICK },
    { " go golang ",
      " any bool break byte case chan const continue default defer else error fallthrough false for func go goto if import int"
      " interface map nil package range return rune select string struct switch true type var ", L_SLASH | L_TICK },
    { " rs rust ",
      " as async await bool break const continue crate dyn else enum extern false fn for if impl in let loop match mod move mut pub"
      " ref return self Self static struct super trait true type unsafe use where while ", L_SLASH | L_LIFETIME },
    { " py python python3 pyi ",
      " and as assert async await break class continue def del elif else except False finally for from global if import in is lambda"
      " None nonlocal not or pass raise return self True try while with yield match case ", L_HASH | L_TRIPLE },
    { " rb ruby ",
      " alias and begin break case class def do else elsif end ensure false for if in module next nil not or redo rescue retry return"
      " self super then true undef unless until when while yield require ", L_HASH },
    { " sh bash zsh shell console fish ",
      " case do done elif else esac export fi for function if in local readonly return set then until while exit echo cd source ", L_HASH },
    { " yaml yml toml ini conf dockerfile makefile make mk cmake ",
      " true false null yes no on off FROM RUN CMD COPY ADD ENV ARG WORKDIR ENTRYPOINT EXPOSE USER ifeq ifneq else endif include ", L_HASH },
    { " sql ",
      " add all alter and as asc between by case create delete desc distinct drop else end exists from group having in index inner"
      " insert into is join key left like limit not null on or order outer primary references right select set table then union unique"
      " update values when where with ", L_DASH | L_SLASH | L_NOCASE },
    { " lua hs haskell ",
      " and break data do else elseif end false for function if import in let local module nil not of or repeat return then true type"
      " until where while ", L_DASH },
    { " json jsonc json5 ", " true false null ", L_SLASH | L_KEYS },
    { " css scss less ", " important ", L_SLASH },
};

static int off;
void syntax_enable(int on) { off = !on; }
int syntax_enabled(void) { return !off; }

static int among(const char *list, const char *word, size_t n, int nocase) {
    for (const char *p = list + 1; *p; p += strcspn(p, " ") + 1)
        if (strcspn(p, " ") == n && !(nocase ? strncasecmp(p, word, n) : strncmp(p, word, n))) return 1;
    return 0;
}

static const Lang *lang_of(const char *name) {
    if (!name) return NULL;
    name += strspn(name, " \t{.");
    size_t n = strcspn(name, " \t,}:");
    for (size_t i = n; i > 0; i--)
        if (name[i - 1] == '/') { name += i; n -= i; break; }
    for (size_t i = n; i > 0; i--)
        if (name[i - 1] == '.') { name += i; n -= i; break; }
    if (!n) return NULL;
    for (size_t i = 0; i < sizeof LANGS / sizeof *LANGS; i++)
        if (among(LANGS[i].names, name, n, 1)) return &LANGS[i];
    return NULL;
}

/* states: a comment, a ` text, a """ text, a ''' text */
enum { S_CODE = 0, S_COMMENT, S_TICK, S_TRIPLE2, S_TRIPLE1 };

static size_t until(const char *s, size_t n, size_t i, const char *end, int *state) {
    size_t k = strlen(end);
    for (; i + k <= n; i++) {
        if (s[i] == '\\' && *state != S_COMMENT) { i++; continue; }
        if (!memcmp(s + i, end, k)) { *state = S_CODE; return i + k; }
    }
    return n;
}

int syntax_ink(const char *lang, const char *s, size_t n, int *state, uint8_t *ink) {
    static const char *const END[] = { "", "*/", "`", "\"\"\"", "'''" };
    const Lang *l = off ? NULL : lang_of(lang);
    if (!l) return 0;
    int word = ux_syntax_color(UX_SYN_WORD), text = ux_syntax_color(UX_SYN_TEXT), number = ux_syntax_color(UX_SYN_NUMBER),
        name = ux_syntax_color(UX_SYN_NAME);
    for (size_t i = 0; i < n; ) {
        size_t from = i;
        int fg = FG_DEFAULT;
        char c = s[i], next = i + 1 < n ? s[i + 1] : 0;
        if (*state == S_CODE) {
            if (l->how & L_SLASH && c == '/' && next == '*') { *state = S_COMMENT; i += 2; }
            else if (l->how & L_TICK && c == '`') { *state = S_TICK; i++; }
            else if (l->how & L_TRIPLE && (c == '"' || c == '\'') && next == c && i + 2 < n && s[i + 2] == c) {
                *state = c == '"' ? S_TRIPLE2 : S_TRIPLE1;
                i += 3;
            }
        }
        if (*state != S_CODE) {
            fg = *state == S_COMMENT ? FG_GRAY : text;
            i = until(s, n, i, END[*state], state);
        } else if ((l->how & L_SLASH && c == '/' && next == '/') || (l->how & L_DASH && c == '-' && next == '-') ||
                   (l->how & L_HASH && c == '#' && (!i || isspace((unsigned char)s[i - 1])))) {
            fg = FG_GRAY;
            i = n;
        } else if (c == '\'' && l->how & L_LIFETIME && !(i + 2 < n && (s[i + 2] == '\'' || next == '\\'))) {
            i++;
        } else if (c == '"' || c == '\'') {
            for (i++; i < n && s[i] != c; i++) if (s[i] == '\\') i++;
            if (i < n) i++;
            else i = n;
            size_t k = i;
            while (k < n && s[k] == ' ') k++;
            fg = l->how & L_KEYS && k < n && s[k] == ':' ? name : text;
        } else if (isdigit((unsigned char)c)) {
            while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '.' || s[i] == '_')) i++;
            fg = number;
        } else if (isalpha((unsigned char)c) || c == '_' || c == '$') {
            i++;
            while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_')) i++;
            fg = among(l->words, s + from, i - from, l->how & L_NOCASE) ? word
                 : i < n && s[i] == '(' ? name : FG_DEFAULT;
        } else i++;
        memset(ink + from, fg, i - from);
    }
    return 1;
}

void seg_add_ink(SegLine *l, const char *text, size_t n, const uint8_t *ink) {
    for (size_t i = 0, k; i < n; i = k) {
        for (k = i + 1; k < n && ink[k] == ink[i]; k++) { }
        seg_addn(l, text + i, k - i, ink[i], 0);
    }
}

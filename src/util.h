/* fdx - util.h: dynamic strings, filesystem helpers, misc utilities. */
#ifndef FDX_UTIL_H
#define FDX_UTIL_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <time.h>

/* ---- growable string buffer ---- */
typedef struct { char *s; size_t len, cap; } Sb;

void sb_init(Sb *b);
void sb_free(Sb *b);
void sb_clear(Sb *b);
void sb_addn(Sb *b, const char *s, size_t n);
void sb_add(Sb *b, const char *s);
void sb_addch(Sb *b, char c);
void sb_addf(Sb *b, const char *fmt, ...);
/* `s` as one word for the shell, in single quotes. */
void sb_add_shell_word(Sb *b, const char *s);
/* Folders that commands of the model find programs in, behind the PATH of the
 * person ("/a:/b" or NULL): set at the start and by /reload-plugins; an
 * earlier line stays allocated, since a command may be reading it. shell_path_line() is the
 * piece of shell that adds them, "" when there are none. */
void shell_path_set(const char *dirs);
const char *shell_path_line(void);


/* ---- allocation ---- */
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrdupf(const char *fmt, ...);   /* malloc'd formatted copy */
char *xstrndup(const char *s, size_t n);     /* s has n bytes: it does not stop at the end of a text */
char *xstrncut(const char *s, size_t max);   /* at most max bytes of a text, no half character; NULL: "" */

/* ---- string helpers ---- */
int  str_ieq(const char *a, const char *b);
int  str_contains_ci(const char *hay, const char *needle);
int  str_starts_ci(const char *s, const char *prefix);
char *str_lower(const char *s);            /* malloc'd lowercase copy */
char *str_trim(char *s);                   /* in place */
int  str_ends_with(const char *s, const char *suffix);
/* malloc'd copy of s[0..n) (stops at NUL) with invalid UTF-8 replaced by U+FFFD */
char *utf8_sanitize(const char *s, size_t n);
/* text that somebody else wrote, for a terminal: control and invisible
 * characters become <XXXX> */
char *utf8_visible(const char *s);
/* the name of a session: control and invisible characters are spaces, at most
 * 200 characters, "" when nothing is left */
char *name_clean(const char *s);
/* A control character, or one that takes no room or changes the direction. */
int utf8_invisible(unsigned cp);

/* ---- filesystem ---- */
int  fs_exists(const char *path);
int  fs_is_dir(const char *path);
long fs_size(const char *path);
int  fs_read_file(const char *path, char **out, size_t *len);   /* 0 = ok, NUL terminated */
int  fs_write_file(const char *path, const char *data, size_t len);
/* From here on this thread opens `path`, a real path, and what is below it
 * without following any link: whoever puts one there after the path was looked
 * at gets nothing. The caller keeps the string; NULL ends it. */
void fs_no_links(const char *path);
/* open() that keeps to it */
int  fs_open(const char *path, int flags, int mode);
int  fs_mkdir_p(const char *path);
/* Delete dir/name, a folder with all that is in it. name is one name, no path;
 * no link is followed. 0 also when it is not there. errno says why not. */
int  fs_remove_below(const char *dir, const char *name);
/* Conversations, prompts and logs live below ~/.local/state/fdx and
 * ~/.local/share/fdx: make both folders the user's alone (0700), also those
 * an earlier version left open. */
void  fs_private_state(void);
char **fs_list_dir(const char *path, size_t *count);            /* sorted entry names, dirs get '/' suffix */
char **fs_walk_files(const char *root, size_t *count, size_t max_files); /* sorted relative paths */
int  fs_skip_dir(const char *name);        /* 1 = build output / VCS metadata directory */
void fs_free_list(char **list, size_t n);
char *fs_home_dir(void);

/* ---- paths ---- */
char *path_join(const char *a, const char *b);
char *path_normalize(const char *path);    /* lexical, malloc'd */
int   path_is_within(const char *root, const char *p); /* lexical containment after normalize */
char *path_tilde(const char *path);        /* abbreviate $HOME to ~ */
const char *path_base(const char *p);
/* The file a path leads to: links of the part that exists are followed, what
 * does not exist yet is kept. NULL when that cannot be said (a link to
 * nothing). malloc'd. */
char *path_canonical(const char *abs);

/* ---- folders added to the project (--add-dir, /add-dir, the settings) ----
 * The file tools and the permission rules take them for a part of the project.
 * A session process has one list, for all its agents; a client keeps that of
 * the session it looks at. Entries are real, absolute paths. */
#define WORKDIRS_MAX 32
#define WORKDIR_SESSION  1      /* --add-dir and /add-dir: saved with the session */
#define WORKDIR_SETTINGS 2      /* permissions.additionalDirectories */
/* path may begin with ~/ or be relative to root. 0 = added, 1 = it was within
 * reach already, -1 = it cannot be added; err then says why. */
int   workdirs_add(const char *root, const char *path, int from, char *err, size_t errn);
/* Take a folder of the session back. 0 = gone, 1 = the settings still have
 * it, -1 = not in the list. */
int   workdirs_remove(const char *path);
void  workdirs_clear(void);
void  workdirs_set(const char *lines);   /* replace the list, one path a line */
char *workdirs_list(int from);           /* one path a line, malloc'd, "" when empty */
unsigned workdirs_version(void);         /* another number after every change */
/* 1 when this path (a real one) is one of the folders or in one of them. */
int   workdirs_has(const char *real);
/* The path below its folder ("." for the folder), and the folder; NULL when it
 * is in none. Both malloc'd. */
char *workdirs_relative(const char *abs, char **dir);
/* Media type of a picture by its first bytes (12 are enough): PNG, JPEG, GIF
 * or WebP; NULL for anything else, whatever its name says. */
const char *image_type_of(const char *head, size_t n);
/* Standard base64 (no line breaks); malloc'd NUL-terminated result. */
char *base64_encode(const unsigned char *data, size_t len);
/* The bytes of it (malloc'd), white space skipped; NULL when it is none. */
unsigned char *base64_decode(const char *text, size_t *len);

/* ---- fuzzy matching ---- */
int fuzzy_match(const char *pattern, const char *text);  /* 1 = subsequence match */

/* ---- processes ---- */
/* Path of the running executable, links resolved (Linux: /proc, macOS: dyld).
 * 0 on success, -1 when the system does not say. */
int self_exe_path(char *buf, size_t n);

/* ---- the way out: what curl is told of the network ----
 * The variables have the names that Claude Code documents (network-config).
 * Every request that fdx itself makes goes this way. */
/* The proxy for an address, or NULL. This machine is always reached directly. */
const char *net_proxy(const char *url);
/* Lines for curl -K (malloc'd): the proxy, the certificates of
 * NODE_EXTRA_CA_CERTS beside those of the system and, for the provider
 * (`client`), the client's own certificate. They hold passwords: never an
 * argument. */
char *net_curl_config(const char *url, int client);
/* The same to read from a descriptor, or -1: there is nothing to say. It is
 * closed on exec until the child calls net_config_arg(). */
int net_curl_open(const char *url, int client);
/* In the child: "/dev/fd/N", or /dev/null when there is none. */
void net_config_arg(int fd, char *buf, size_t n);
/* What is wrong with NODE_EXTRA_CA_CERTS; 0 = nothing. */
int net_ca_problem(char *buf, size_t n);

/* ---- misc ---- */
int64_t now_ms(void);
/* A time for the screen, as timeFormat wants it: `own` (for strftime) when it is
 * "" or "auto", else a preset or a pattern of the person, which is the whole. */
void clock_format_set(const char *format);
void clock_text(char *out, size_t n, time_t t, const char *own);
/* A variable that holds a number above 0, else dflt. */
/* The setting "bashOutputMaxChars" of this process, 0: none. set >= 0 changes it. */
long bash_output_setting(long set);
long env_number(const char *name, long dflt);
void msleep(int ms);
void now_str(char *buf, size_t n);         /* "%Y-%m-%d %H:%M" */
uint64_t hash_str(const char *s);
/* 1 when an environment variable name looks like it holds a secret. One
 * policy shared by persistence (shellstate) and display (ux). */
int env_name_is_secret(const char *name);

/* Where a folder stands. top: its checkout. main: the main checkout. */
typedef struct {
    char top[PATH_MAX];
    char main[PATH_MAX];
    char gitdir[PATH_MAX];      /* git's own folder for this checkout */
    int linked;                 /* 1: top is a worktree of main, and main's git folder says so, too */
} WtPlace;

/* 0 when path is in a checkout. Reads files only, never runs git. */
int wt_place(const char *path, WtPlace *p);

/* The main checkout of a folder that is itself a worktree of it. Real paths
 * are compared: the `.git` file of the folder names a folder of its own below
 * MAIN/.git/worktrees, and what stands there names this folder. So nothing in
 * a downloaded folder alone can make it one. 1 = yes. */
int wt_main_of(const char *path, char *main, size_t n);
/* 1: the file did not come with a repository: git lists it as untracked, or
 * there is no repository around it. 0 also when git cannot say. */
int fs_git_untracked(const char *path);

/* Worktrees that a WorktreeCreate hook made need not be git's. fdx notes them in
 * the person's state folder: the path, the checkout they were made for, and the
 * commit they began at, "" without git. 1 = noted, and still a folder. */
int  wt_hook_note(const char *path, const char *main, const char *base);
int  wt_hook_main(const char *path, char *main, size_t n, char *base, size_t basen);
void wt_hook_forget(const char *path);

#endif

/* fdx - account.c: see account.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "account.h"
#include "auth.h"
#include "mcp_login.h"
#include "sha256.h"
#include "util.h"
#include "agent/mcp_http.h"
#include "agent/mcp_oauth.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SECTION    "credentials"
#define ENTRY      "account:onlybash"
#define TOKEN_VAR  "FDX_LOGIN_TOKEN"
#define TOKEN_MAX  8192
#define DAY_S      86400L
#define REQUEST_MS 30000
#define WAIT_MS    900000

static char *ENV_TOKEN;

typedef struct {
    char *id, *who;                 /* "github:7", "Ada (ada@example.com)" */
    char *email;
    int  automation;
    long iat, exp, signed_in;       /* seconds; signed_in 0: not said */
} Account;

static void forget(Account *a) {
    free(a->id); free(a->who); free(a->email);
    memset(a, 0, sizeof *a);
}

static void wipe(char *s) {
    if (!s) return;
    volatile char *p = s;
    while (*p) *p++ = 0;
    free(s);
}

/* The website. A test may put a stand-in there, on this computer only. */
static const char *origin(void) {
    const char *o = getenv("FDX_ACCOUNT_URL");
    return o && !strncmp(o, "http://127.0.0.1:", 17) && strspn(o + 17, "0123456789") == strlen(o + 17)
        ? o : "https://onlybash.uvwx.ai";
}

/* What a token says. The website signed it, and fdx decides nothing by it, so
 * the signature is not checked. 0, or -1 when it is none. */
static int read_token(const char *token, Account *a) {
    memset(a, 0, sizeof *a);
    size_t n = strcspn(token, "."), len = 0;
    if (!n || strlen(token) > TOKEN_MAX || !token[n] || !token[n + 1] || strchr(token + n + 1, '.')) return -1;
    if (strspn(token, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") != strlen(token)) return -1;
    Sb b; sb_init(&b);
    for (size_t i = 0; i < n; i++) sb_addch(&b, token[i] == '-' ? '+' : token[i] == '_' ? '/' : token[i]);
    while (b.len % 4) sb_addch(&b, '=');
    unsigned char *raw = base64_decode(b.s, &len);
    JVal *o = raw ? j_parse((char *)raw, len) : NULL;
    sb_free(&b);
    free(raw);
    const char *id = j_as_str(j_obj_get(o, "sub"), ""), *email = j_as_str(j_obj_get(o, "email"), ""),
               *name = j_as_str(j_obj_get(o, "name"), ""), *kind = j_as_str(j_obj_get(o, "kind"), "");
    int ok = j_as_long(j_obj_get(o, "v"), 0) == 1 && *email && (!strncmp(id, "google:", 7) || !strncmp(id, "github:", 7)) &&
             (!strcmp(kind, "person") || !strcmp(kind, "automation"));
    if (ok) {
        a->iat = j_as_long(j_obj_get(o, "iat"), 0);
        a->exp = j_as_long(j_obj_get(o, "exp"), 0);
        a->signed_in = j_as_long(j_obj_get(o, "auth_time"), 0);
        a->automation = !strcmp(kind, "automation");
        ok = a->iat > 0 && a->exp > a->iat;
    }
    if (ok) {
        char *shown = utf8_visible(name), *mail = utf8_visible(email);
        a->id = xstrdup(id);
        a->email = xstrdup(email);
        a->who = *shown && strcmp(shown, mail) ? xstrdupf("%s (%s)", shown, mail) : xstrdup(mail);
        free(shown);
        free(mail);
    }
    j_free(o);
    return ok ? 0 : -1;
}

static const char *method_of(const Account *a) {
    return !strncmp(a->id, "github:", 7) ? "GitHub account" : "Google account";
}

static void day_of(long at, char *out, size_t n) {
    time_t t = (time_t)at;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, n, "%d %B %Y", &tm);
    if (out[0] == '0') memmove(out, out + 1, strlen(out));
}

/* ---- the store ---- */

/* The token of this computer, malloc'd, or NULL. */
static char *stored(void) {
    JVal *e = auth_section_get(SECTION, ENTRY);
    const char *t = j_as_str(j_obj_get(e, "access_token"), "");
    char *token = *t ? xstrdup(t) : NULL;
    j_free(e);
    return token;
}

static JVal *entry_of(const char *token, const Account *a) {
    JVal *e = j_obj();
    char at[32];
    time_t t = (time_t)a->exp;
    struct tm tm;
    j_obj_set(e, "type", j_str("account"));
    j_obj_set(e, "access_token", j_str(token));
    j_obj_set(e, "email", j_str(a->email));
    strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%SZ", gmtime_r(&t, &tm));
    j_obj_set(e, "expires_at", j_str(at));
    t = (time_t)a->iat;
    strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%SZ", gmtime_r(&t, &tm));
    j_obj_set(e, "seen", j_str(at));
    return e;
}

/* ---- the website ---- */

/* A token for what is sent, malloc'd and read into *a; NULL with the reason. */
static char *fetch_token(const char *path, const char *bearer, const char *body, volatile int *stop,
                         Account *a, char *said, size_t n) {
    char *url = xstrdupf("%s%s", origin(), path), *auth = bearer ? xstrdupf("Authorization: Bearer %s", bearer) : NULL;
    char why[300] = "", *token = NULL;
    McpReply r;
    memset(a, 0, sizeof *a);
    if (mcp_http_fetch("POST", url, &auth, auth ? 1 : 0, "application/json", body, 0, REQUEST_MS, stop, &r, why, sizeof why) != 0)
        snprintf(said, n, "%s does not answer: %s", origin(), why);
    else {
        JVal *o = j_parse(r.body, strlen(r.body));
        const char *t = j_as_str(j_obj_get(o, "token"), "");
        if (r.status != 200) {
            char *text = utf8_visible(j_as_str(j_obj_get(o, "message"), ""));
            if (*text) snprintf(said, n, "%s refused: %.200s", origin(), text);
            else snprintf(said, n, "%s refused: HTTP %d", origin(), r.status);
            free(text);
        } else if (read_token(t, a) == 0) token = xstrdup(t);
        else snprintf(said, n, "the website gave an answer that is not a valid login; this fdx may be too old: fdx update");
        j_free(o);
        if (r.body) memset(r.body, 0, strlen(r.body));
        mcp_reply_free(&r);
    }
    free(url);
    wipe(auth);
    return token;
}

/* Why the website takes no sign-in now, before a browser opens a page that
 * leads nowhere. 0: it does. */
static int not_ready(const char *url, volatile int *stop, char *said, size_t n) {
    char why[300] = "";
    McpReply r;
    if (mcp_http_fetch("GET", url, NULL, 0, NULL, NULL, 0, 10000, stop, &r, why, sizeof why) != 0) {
        snprintf(said, n, *stop ? "cancelled, nothing was changed" : "%s does not answer: %s", origin(), why);
        return 1;
    }
    int bad = r.status >= 500;
    if (bad && r.body && strstr(r.body, "not set up yet"))
        snprintf(said, n, "%s has no sign-in yet: Google and GitHub are not set up there. Nothing was changed; try again later", origin());
    else if (bad) snprintf(said, n, "%s cannot sign you in now (HTTP %d); try again later", origin(), r.status);
    mcp_reply_free(&r);
    return bad;
}

/* ---- a sign-in ---- */

typedef struct {
    int automation;
    char *state, *verifier;
    volatile int *stop;
    char *token;
    Account who;
} SignIn;

static int trade(SignIn *s, const char *code, char *said, size_t n) {
    JVal *o = j_obj();
    j_obj_set(o, "code", j_str(code));
    j_obj_set(o, "verifier", j_str(s->verifier));
    j_obj_set(o, "kind", j_str(s->automation ? "automation" : "person"));
    char *body = j_dump(o);
    j_free(o);
    s->token = fetch_token("/auth/cli/token", NULL, body, s->stop, &s->who, said, n);
    wipe(body);
    if (s->token && s->who.automation != s->automation) {
        snprintf(said, n, "the website gave another kind of login than fdx asked for");
        wipe(s->token);
        s->token = NULL;
        forget(&s->who);
    }
    return s->token ? 0 : -1;
}

/* See SignInWait. Any page can send a browser to the listener, so an answer
 * without the state of this sign-in changes nothing. */
static int take_answer(void *ctx, const char *text, char *said, size_t n) {
    SignIn *s = ctx;
    int browser = text[0] == '/';
    if (!browser && !strstr(text, "://")) return trade(s, text, said, n) ? 1 : 0;       /* the code that the page shows */
    const char *q = strchr(text, '?');
    char *query = xstrndup(q ? q + 1 : "", q ? strcspn(q + 1, "#") : 0);
    char *state = oauth_field(query, "state"), *code = oauth_field(query, "code");
    int rc;
    if (!state || strcmp(state, s->state)) {
        snprintf(said, n, "This address is not of this sign-in");
        rc = 1;
    } else if (!code || !*code) {
        snprintf(said, n, "the sign-in was cancelled in the browser");
        rc = -1;
    } else {
        rc = trade(s, code, said, n);
        if (rc && !browser) rc = 1;
    }
    wipe(query);
    wipe(code);
    free(state);
    return rc;
}

/* 0 with s->token and s->who. The person reads what is written to `out`. */
static int sign_in(SignIn *s, int no_browser, FILE *out, char *said, size_t n) {
    int typed = isatty(STDIN_FILENO) || no_browser, browser = !no_browser && mcp_has_browser(), port = 0, rc = -1;
    if (!typed && !browser) {
        snprintf(said, n, "there is no browser here, and no terminal to paste the code into; over SSH connect with `ssh -t`");
        return -1;
    }
    s->state = oauth_random_text();
    s->verifier = oauth_random_text();
    if (!s->state || !s->verifier) {
        snprintf(said, n, "the system gives no random numbers");
        return -1;
    }
    unsigned char digest[32];
    char challenge[48];
    Sha256 h;
    sha256_init(&h);
    sha256_update(&h, s->verifier, strlen(s->verifier));
    sha256_final(&h, digest);
    oauth_base64url(digest, sizeof digest, challenge);
    /* Without a port the page shows a code: for a browser on another computer. */
    char *paste = xstrdupf("%s/auth/cli?client=fdx&challenge=%s&state=%s%s", origin(), challenge, s->state,
                           s->automation ? "&kind=automation" : "");
    char *done = xstrdupf("%s/auth/cli/done?client=fdx", origin());
    s->stop = sign_in_start();
    if (!not_ready(paste, s->stop, said, n)) {
        int lfd = browser ? sign_in_listen(0, &port, said, n) : -1, opened = 0;
        if (lfd >= 0) {
            char *url = xstrdupf("%s&port=%d", paste, port);
            opened = mcp_open_browser(url) == 0;
            free(url);
        }
        if (!opened && !typed) snprintf(said, n, "no browser could be opened here");
        else {
            fprintf(out, opened ? "Opening browser to sign in…\n\nIf it did not open, visit:\n\n"
                                : "To sign in, open this address in a browser, on any computer:\n\n");
            sign_in_show(out, paste);
            if (typed) fprintf(out, "Paste code here if prompted > ");
            fflush(out);
            SignInWait w = { take_answer, s, "Paste code here if prompted > ", done, out, WAIT_MS };
            rc = sign_in_wait(lfd, &w, typed, said, n);
        }
        if (lfd >= 0) close(lfd);
    }
    sign_in_end();
    fflush(out);
    free(paste);
    free(done);
    return rc;
}

static void end_sign_in(SignIn *s) {
    free(s->state);
    wipe(s->verifier);
    wipe(s->token);
    forget(&s->who);
}

static int could_not_save(char *said, size_t n) {
    char why[300] = "";
    if (auth_problem(why, sizeof why)) snprintf(said, n, "the login could not be saved: %s", why);
    else snprintf(said, n, "the login could not be saved");
    return 1;
}

static int login(int no_browser, char *said, size_t n) {
    SignIn s;
    memset(&s, 0, sizeof s);
    int rc = sign_in(&s, no_browser, stdout, said, n) ? 1 : 0;
    if (!rc) {
        JVal *e = entry_of(s.token, &s.who);
        if (auth_section_set(SECTION, ENTRY, e) != 0) rc = could_not_save(said, n);
        else snprintf(said, n, "Login successful. Signed in as %.300s with your %s.", s.who.who, method_of(&s.who));
        j_free(e);
    }
    end_sign_in(&s);
    return rc;
}

int account_login(char *said, size_t n) { return login(0, said, n); }

int account_logout(char *said, size_t n) {
    char *was = stored();
    int rc = 0;
    if (!was) snprintf(said, n, "You were not signed in on this computer.");
    else if (auth_section_set(SECTION, ENTRY, NULL) != 0) rc = could_not_save(said, n);
    else snprintf(said, n, "Successfully logged out from your OnlyBash account.");
    wipe(was);
    if (!rc && ENV_TOKEN) {
        size_t at = strlen(said);
        snprintf(said + at, n - at, " %s is still set.", TOKEN_VAR);
    }
    return rc;
}

static int setup_token(int no_browser, char *said, size_t n) {
    SignIn s;
    memset(&s, 0, sizeof s);
    s.automation = 1;
    int rc = sign_in(&s, no_browser, stderr, said, n) ? 1 : 0;
    if (!rc) {
        char day[40];
        day_of(s.who.exp, day, sizeof day);
        fprintf(stderr, "\nYour token for automation, for %s, valid until %s:\n\n", s.who.who, day);
        fflush(stderr);
        printf("%s\n", s.token);                /* alone, for another program to take */
        rc = fflush(stdout) != 0;
        if (rc) snprintf(said, n, "the token could not be written");
        else snprintf(said, n, "\nKeep it like a password: it is not shown again. Use it with: export " TOKEN_VAR "=<token>");
    }
    end_sign_in(&s);
    return rc;
}

static const char USAGE[] =
    "Usage:\n"
    "  fdx login                Sign in to your OnlyBash account with Google or GitHub, in the browser\n"
    "      --no-browser         only print the address, for a browser on any computer;\n"
    "                           paste the code that its page shows\n"
    "  fdx logout               Sign out on this computer\n"
    "  fdx setup-token          Make a token for scripts and CI, valid for a year. It is printed once and\n"
    "                           not stored; set it as " TOKEN_VAR "\n"
    "\n"
    "The account is optional: fdx works the same without it. The login is kept in the file of\n"
    "`fdx auth` (mode 0600). For the key of a model provider: fdx auth login PROVIDER\n";

int account_cli(int argc, char **argv) {
    const char *how = argv[0];
    int no_browser = 0, out = !strcmp(how, "logout");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { fputs(USAGE, stdout); return 0; }
        if (!out && !strcmp(argv[i], "--no-browser")) { no_browser = 1; continue; }
        /* the word could be a key: it is not repeated */
        fprintf(stderr, "fdx: %s takes no %s.%s\n\n%s", how, argv[i][0] == '-' ? "such option" : "name or key",
                !strcmp(how, "login") ? " For the key of a model provider: fdx auth login PROVIDER" : "", USAGE);
        return 2;
    }
    if (getenv("FDX_SESSION_ID")) {             /* a command of the agent has it */
        fprintf(stderr, "fdx: nothing is changed: only you can do this, not a command that fdx runs. "
                "Run it yourself, in a terminal of your own:\n  fdx %s\n", how);
        return 1;
    }
    char said[900] = "";
    int rc = out ? account_logout(said, sizeof said) : !strcmp(how, "setup-token") ? setup_token(no_browser, said, sizeof said)
           : login(no_browser, said, sizeof said);
    fprintf(rc || !strcmp(how, "setup-token") ? stderr : stdout, "%s%s\n", rc ? "fdx: " : "", said);
    return rc;
}

/* ---- the rest of fdx ---- */

void account_take_env(void) {
    const char *v = getenv(TOKEN_VAR);
    if (!v) return;
    if (*v) ENV_TOKEN = xstrdup(v);
    unsetenv(TOKEN_VAR);
}

char *account_status(void) {
    Account a;
    char *own = ENV_TOKEN ? NULL : stored(), *line;
    const char *token = ENV_TOKEN ? ENV_TOKEN : own;
    if (!token) line = xstrdup("not signed in (optional)");
    else if (read_token(token, &a) != 0) line = xstrdupf("%s is not a valid login", ENV_TOKEN ? TOKEN_VAR : "what is stored");
    else {
        char day[40];
        day_of(a.exp, day, sizeof day);
        line = xstrdupf("%s, %s, %s %s%s", a.who, method_of(&a), a.exp > (long)time(NULL) ? "until" : "ended on", day,
                        ENV_TOKEN ? " (" TOKEN_VAR ")" : "");
        forget(&a);
    }
    wipe(own);
    return line;
}

static int due(const Account *a, long now) {
    return !a->automation && now - a->iat >= 7 * DAY_S && now < a->exp && a->signed_in && a->exp < a->signed_in + 365 * DAY_S;
}

static void renew(void) {
    int lock = auth_section_lock(ENTRY, 0);     /* another one does it already */
    char *token = lock >= 0 ? stored() : NULL, said[400];
    Account a, next;
    if (token && read_token(token, &a) == 0) {
        volatile int stop = 0;
        char *fresh = due(&a, (long)time(NULL)) ? fetch_token("/auth/cli/renew", token, "", &stop, &next, said, sizeof said) : NULL;
        if (fresh) {
            if (!strcmp(a.id, next.id) && !next.automation && next.exp > a.exp) {
                JVal *e = entry_of(fresh, &next);
                auth_section_change(SECTION, ENTRY, token, e);      /* not when the person signed out meanwhile */
                j_free(e);
            }
            forget(&next);
            wipe(fresh);
        }
        forget(&a);
    }
    wipe(token);
    if (lock >= 0) close(lock);
}

void account_renew_behind(void) {
    char *token = stored();
    Account a;
    int go = token && read_token(token, &a) == 0;
    if (go) { go = due(&a, (long)time(NULL)); forget(&a); }
    wipe(token);
    if (!go) return;
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        int null = open("/dev/null", O_RDWR);
        for (int i = 0; i < 3; i++) dup2(null, i);
        alarm(60);
        renew();
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

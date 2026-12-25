/* fdx - session_main.c: the fdx-session executable (PRD 5.1, 5.4, 21.4).
 *
 * A standalone session process:
 *   fdx-session --id a91f4e2c --project ~/projects/api [--task "..."]
 *
 * Spawned detached (setsid, fds closed, stdout/stderr -> session log) by
 * the session manager; survives TUI/manager exit (Rules 2, 3). Owns its
 * socket end to end (Rule 1). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../agents.h"
#include "../managed.h"
#include "../pluginset.h"
#include "session.h"
#include "../agent/boxnet.h"
#include "../agent/sandbox.h"
#include "../runopts.h"
#include "../log.h"
#include "../trust.h"
#include "../permissions.h"
#include "../agent/provider_registry.h"
#include "../util.h"
#include "../version.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <limits.h>

/* crash diagnostics (FDX_CRASH_DEBUG=1): dump all thread backtraces when
 * glibc raises a fatal error (SIGABRT), then re-raise for the core */
#include <execinfo.h>
static void crash_dump(int sig) {
    (void)sig;
    void *bt[64];
    int n = backtrace(bt, 64);
    log_msg(LOG_ERROR, "fatal signal %d, backtrace (%d frames):", sig, n);
    char **syms = backtrace_symbols(bt, (int)n);
    if (syms) {
        for (int i = 0; i < n; i++) log_msg(LOG_ERROR, "  #%d %s", i, syms[i]);
        free(syms);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static FdxSession *G_SESS = NULL;

static void on_signal(int sig) {
    (void)sig;
    if (G_SESS) G_SESS->sig_shutdown = 1;
}

static void usage(void) {
    fprintf(stderr,
        "fdx-session - independent fdx coding session process\n"
        "\n"
        "Usage: fdx-session --id <8-hex-id> --project <dir> [--task \"...\"]\n"
        "                   [--runtime-dir <dir>] [--log-level LEVEL] [--print]\n"
        "                   [--options <file of runopts.h>]\n"
        "\n"
        "Runs until stopped over IPC (system.shutdown) or signalled.\n");
}

/* redirect stdout/stderr into this session's log (PRD section 22) */
static int redirect_output(const char *id) {
    char *home = fs_home_dir();
    char dir[1024];
    snprintf(dir, sizeof dir, "%s/.local/state/fdx/sessions", home);
    free(home);
    if (fs_mkdir_p(dir) != 0) return -1;
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.log", dir, id);
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    /* keep stdin from the parent null device */
    int nul = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (nul >= 0) { dup2(nul, STDIN_FILENO); close(nul); }
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    if (fd > STDERR_FILENO) close(fd);
    log_set_file(path);
    return 0;
}

static void hook_line(const char *line) { log_msg(LOG_DEBUG, "%s", line); }

/* --debug. What MCP servers say on stderr goes there too: they inherit ours. */
static void start_debug_log(const char *id) {
    char *path = run_debug_path(id), *dir = xstrdup(path), *slash = strrchr(dir, '/');
    if (slash && slash > dir) { *slash = 0; fs_mkdir_p(dir); }
    if (log_debug_start(path, run_options()->debug) != 0) log_msg(LOG_WARN, "no debug log in %s", path);
    else {
        int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
        if (fd >= 0) { dup2(fd, STDERR_FILENO); close(fd); }
        hooks_debug_line = hook_line;
        log_msg(LOG_DEBUG, "startup: fdx %s, session %s", FDX_VERSION, id);
    }
    free(dir);
    free(path);
}

int main(int argc, char **argv) {
    const char *id = NULL, *project = NULL, *task = NULL, *rtdir = NULL, *loglevel = NULL;
    const char *options = NULL;
    int print_mode = 0, step = boxnet_main(argc, argv);
    if (step >= 0) return step;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--id") && i + 1 < argc) id = argv[++i];
        else if (!strcmp(argv[i], "--project") && i + 1 < argc) project = argv[++i];
        else if (!strcmp(argv[i], "--task") && i + 1 < argc) task = argv[++i];
        else if (!strcmp(argv[i], "--runtime-dir") && i + 1 < argc) rtdir = argv[++i];
        else if (!strcmp(argv[i], "--log-level") && i + 1 < argc) loglevel = argv[++i];
        else if (!strcmp(argv[i], "--options") && i + 1 < argc) options = argv[++i];
        else if (!strcmp(argv[i], "--print")) print_mode = 1;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(); return 0; }
        else if (!strcmp(argv[i], "--version")) { printf("fdx-session " FDX_VERSION "\n"); return 0; }
        else {
            fprintf(stderr, "fdx-session: unknown option or missing value '%s'\n", argv[i]);
            usage();
            return 2;
        }
    }

    if (!session_id_valid(id) || !project) {
        usage();
        return 2;
    }

    if (rtdir && *rtdir) setenv("FDX_RUNTIME_DIR", rtdir, 1);
    if (loglevel && *loglevel) setenv("FDX_LOG_LEVEL", loglevel, 1);
    /* MCP servers, hooks and commands started by this session can tell which
     * session they serve. Always replaced: this process may itself have been
     * started from inside another session. */
    const char *within = getenv("FDX_SESSION_ID");
    sess_by_agent = within && *within;
    setenv("FDX_SESSION_ID", id, 1);

    /* detached process behaviour (PRD 5.4) */
    signal(SIGPIPE, SIG_IGN);
    if (getenv("FDX_CRASH_DEBUG")) {
        struct sigaction cabt;
        memset(&cabt, 0, sizeof cabt);
        cabt.sa_handler = crash_dump;
        sigaction(SIGABRT, &cabt, NULL);
        sigaction(SIGSEGV, &cabt, NULL);
    }
    redirect_output(id);                 /* before anything logs */
    log_level_from_env();
    log_msg(LOG_INFO, "fdx-session starting: id=%s project=%s task=%s",
            id, project, task ? task : "");

    /* validate project directory */
    char rpath[PATH_MAX];
    if (!realpath(project, rpath) || !fs_is_dir(rpath)) {
        log_msg(LOG_ERROR, "project directory invalid: %s", project);
        fprintf(stderr, "fdx-session: '%s' is not a directory\n", project);
        return 2;
    }

    if (options) {           /* they restrict: never start without them */
        char why[200];
        char *text = run_read_file(options, 256u << 20, why, sizeof why);
        int bad = !text || run_options_set(text) != 0;
        free(text);
        if (bad) {
            log_msg(LOG_ERROR, "options of this run cannot be read: %s", options);
            return 2;
        }
    }
    if (run_options()->debug) start_debug_log(id);

    const RunOptions *run = run_options();
    if (managed_start() != 0 || managed_options(run->agents != NULL, run->mcp != NULL, run->strict_mcp && !run->bare,
                                                 j_arr_len(run->plugin_dirs) != 0) != 0) {
        const char *why = managed_settings(0)->fatal;
        log_msg(LOG_ERROR, "the managed settings keep this session from starting: %s", why ? why : "an option");
        return 2;
    }
    Config cfg;
    config_load(&cfg, NULL);
    fs_private_state();
    cfg.print_mode = print_mode;
    config_load_settings(&cfg, rpath, project_trust_level(rpath, print_mode));
    plugins_hooks(&cfg.hooks, rpath);
    char *bins = plugins_path(rpath);
    shell_path_set(bins);
    free(bins);
    const char *model = provider_claude_model(cfg.provider, cfg.claude_model);
    if (model) snprintf(cfg.default_model, sizeof cfg.default_model, "%s", model);
    if (cfg.project_held)
        log_msg(LOG_WARN, "%d project setting(s) not used: the directory is not trusted",
                cfg.project_held);
    if (cfg.project_denied[0])
        log_msg(LOG_WARN, "not used from the settings of the project: %s", cfg.project_denied);
    if (log_debug_on()) {
        Sb from;
        sb_init(&from);
        config_sources_report(&cfg, rpath, &from);
        log_msg(LOG_DEBUG, "startup: settings files: %s", from.s);
        sb_free(&from);
        log_msg(LOG_DEBUG, "startup: provider %s, model %s, %zu hook(s)%s", cfg.provider, cfg.default_model, cfg.hooks.n,
                cfg.hooks.disabled ? ", switched off" : "");
        for (size_t i = 0; i < cfg.hooks.nwarnings; i++) log_msg(LOG_WARN, "hooks: %s", cfg.hooks.warning[i]);
    }
    agents_announce(rpath, cfg.project_level, print_mode);
    if (managed_settings(0)->notes) log_msg(LOG_WARN, "managed settings: %s", managed_settings(0)->notes);
    Sb unread; sb_init(&unread);
    if (perm_rules_report(&cfg, &unread))
        log_msg(LOG_WARN, "permission rules that are not understood:\n%s", unread.s);
    sb_clear(&unread);
    if (config_unread_report(&cfg, &unread))
        log_msg(LOG_WARN, "settings that restrict something and have no effect:\n%s", unread.s);
    sb_free(&unread);
    if (sandbox_start_refused(&cfg)) {
        log_msg(LOG_ERROR, "%s", sandbox_start_refused(&cfg));
        return 2;
    }

    FdxSession sess;
    char err[256];
    if (sess_prepare(&sess, id, rpath, task, &cfg, err, sizeof err) != 0) {
        log_msg(LOG_ERROR, "prepare failed: %s", err);
        fprintf(stderr, "fdx-session: %s\n", err);
        return 2;
    }
    G_SESS = &sess;
    sess.print_mode = print_mode;

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    int rc = sess_run(&sess);
    log_msg(LOG_INFO, "fdx-session exit rc=%d", rc);
    log_close();
    sess_free(&sess);
    return rc;
}

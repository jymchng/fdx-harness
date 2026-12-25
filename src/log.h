/* fdx - log.h: leveled logging (PRD section 22).
 *
 * Each session process logs to its own file under
 * ~/.local/state/fdx/sessions/<id>.log. The TUI logs to stderr only when
 * debugging is requested so normal operation never floods the terminal.
 * Secrets (API keys, authorization headers) are never passed to log_msg. */
#ifndef FDX_LOG_H
#define FDX_LOG_H

typedef enum {
    LOG_ERROR = 0,
    LOG_WARN  = 1,
    LOG_INFO  = 2,
    LOG_DEBUG = 3,
    LOG_TRACE = 4
} LogLevel;

LogLevel log_set_level(LogLevel lv);               /* returns the one before */
LogLevel log_level_from_str(const char *s);        /* "error".."trace", NULL default */
/* resolves $FDX_LOG_LEVEL (default INFO) */
void log_level_from_env(void);

/* direct output to a file (append). NULL path -> stderr. 0 = ok */
int  log_set_file(const char *path);
void log_close(void);
/* that file (malloc'd), or NULL */
char *log_file(void);
LogLevel log_level(void);

void log_msg(LogLevel lv, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
;

#endif

/* fdx - headless.h: non-interactive print mode (Claude-Code parity).
 *
 * `fdx -p "<prompt>"` runs one turn in the current project without a tty:
 * it spawns a session, attaches as controller, sends the prompt, waits for
 * the turn to finish (bounded) and prints the final assistant text. */
#ifndef FDX_HEADLESS_H
#define FDX_HEADLESS_H

/* Run one non-interactive turn in `project`.
 *
 * prompt_arg: the prompt text, or NULL / "-" to read it from stdin (only when
 *             stdin is not a tty).
 * format:     "text" (default) or "json".
 *
 * Returns the process exit code: 0 on success, 1 on failure/timeout,
 * 2 on bad input, 130 when interrupted by Ctrl+C. */
int headless_main(const char *project, const char *prompt_arg, const char *format);

#endif

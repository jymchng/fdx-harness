/* fdx - sysprompt.h: system prompt and project memory for external models. */
#ifndef FDX_SYSPROMPT_H
#define FDX_SYSPROMPT_H

#include <stddef.h>

struct Config;

/* The system prompt for an agent working in `root`: fdx's own rules, the
 * environment (cwd, platform, date), the added folders and the instruction
 * files (memory.h). malloc'd UTF-8. Callers build it once, so that the cached
 * request prefix stays stable. */
char *sysprompt_build(const char *root);

/* The same for one kind of agent: `prompt` stands in for fdx's rules (NULL: it
 * does not), no_memory leaves the instruction files out. The main agent
 * (`lead`) has them always and gets the texts of --system-prompt (instead of
 * the rules and the environment) and --append-system-prompt (behind them, in
 * front of the files); there `prompt` also stands in for the environment, and
 * --system-prompt wins over it. cfg has the Read deny rules. */
char *sysprompt_build_agent(const struct Config *cfg, const char *root, int lead, const char *prompt,
                            int no_memory);

#endif

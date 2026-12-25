/* fdx - sysprompt.h: system prompt and project memory for external models. */
#ifndef FDX_SYSPROMPT_H
#define FDX_SYSPROMPT_H

#include "../config.h"

#include <stddef.h>

/* Largest part of one memory file that is sent to the model. */
#define SYSPROMPT_MEMORY_MAX (32 * 1024)

/* Build the system prompt for an agent working in `root`: fdx's own rules, the
 * environment (cwd, platform, date) and the memory files, in load order:
 *   ~/.config/fdx/AGENTS.md (then CLAUDE.md),
 *   <dir>/CLAUDE.md (then AGENTS.md) for the project root and every parent
 *   directory, outermost first,
 *   <root>/CLAUDE.local.md (then AGENTS.local.md).
 * A memory file can import others with a line starting `@path` (depth 5,
 * cycle-safe). Each file is capped, and is skipped when it resolves outside
 * its base directory (the project for project memory, $HOME for user
 * memory), which also bounds imports. Returns malloc'd UTF-8. Callers build
 * it once so the cached request prefix stays stable. */
char *sysprompt_build(const char *root);

/* The same for the main agent, with the texts of --system-prompt (instead of
 * fdx's rules and the environment) and --append-system-prompt (behind them, in
 * front of the memory files). Subagents keep the default prompt. */
char *sysprompt_build_main(const char *root);

/* The same for one kind of agent: `prompt` stands in for fdx's rules (NULL: it
 * does not), no_memory leaves the memory files out. For the main agent
 * (`lead`) it also stands in for the environment, as --system-prompt does,
 * and that option wins over it. */
char *sysprompt_build_agent(const char *root, int lead, const char *prompt, int no_memory);

/* Newline-separated list of the top-level memory files loaded for `root`
 * (imports excluded), tilde-shortened and in load order. malloc'd; NULL when
 * there are none. Reads the files once; the project walk is the same one
 * sysprompt_build uses. */
char *sysprompt_memory_list(const char *root);

/* What the settings say to the model: its language, and what it writes under
 * commits and pull requests. Nothing when they say nothing. */
void sysprompt_settings(const Config *c, Sb *out);

#endif

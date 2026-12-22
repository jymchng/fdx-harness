/* fdx - sysprompt.h: system prompt and project memory for external models. */
#ifndef FDX_SYSPROMPT_H
#define FDX_SYSPROMPT_H

#include <stddef.h>

/* Largest part of one memory file that is sent to the model. */
#define SYSPROMPT_MEMORY_MAX (32 * 1024)

/* Build the system prompt for an agent working in `root`: fdx's own rules, the
 * environment (cwd, platform, date) and the memory files
 *   ~/.config/fdx/AGENTS.md, then <root>/CLAUDE.md or else <root>/AGENTS.md.
 * Each file is capped, and is skipped when it resolves outside its own base
 * directory (symlinks). Imports are never expanded. Returns malloc'd UTF-8.
 * Callers build it once so the cached request prefix stays stable. */
char *sysprompt_build(const char *root);

#endif

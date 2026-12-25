/* fdx - sysprompt.h: system prompt and project memory for external models. */
#ifndef FDX_SYSPROMPT_H
#define FDX_SYSPROMPT_H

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

/* ---- the output style of this process (chosen by styles.h) ----
 * As documented, its instructions are a message of the main conversation, so
 * that a switch keeps the provider's prompt cache. Only fdx's own instructions
 * for software work, which some styles leave out, are in the system prompt. */
#define SYSPROMPT_STYLE_MARK "Output style: "       /* the note begins with it */
void sysprompt_set_style(const char *name, const char *text, int keep_coding);
char *sysprompt_style_name(void);                   /* malloc'd */
int sysprompt_style_default(void);
/* Does a system prompt that is built now for the main agent have those
 * instructions? SYSPROMPT_OWN: another prompt stands in for all of them. */
#define SYSPROMPT_OWN 2
int sysprompt_coding(const char *prompt);
/* The note, for a conversation whose system prompt was built with that answer
 * (malloc'd). */
char *sysprompt_style_note(int coding);

/* Newline-separated list of the top-level memory files loaded for `root`
 * (imports excluded), tilde-shortened and in load order. malloc'd; NULL when
 * there are none. Reads the files once; the project walk is the same one
 * sysprompt_build uses. */
char *sysprompt_memory_list(const char *root);

#endif

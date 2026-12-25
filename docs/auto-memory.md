# Auto memory

In a folder you trust, the model keeps notes about the project for later
conversations: how to build it, what you prefer, what went wrong before. It writes
them by itself while it works. What you want it to know in every conversation
belongs into an [instruction file](settings.md#instruction-files) instead.

- **Where.** Markdown files in `~/.local/state/fdx/memory/<project>/`, one folder for
  a repository with its worktrees. `MEMORY.md` is the index, every other file one
  note. The model writes there without a question, and only Markdown files.
- **What is sent.** The first 200 lines or 25 KB of the index go with every
  conversation; the model reads a note when it needs it. fdx says so when the index
  is longer. **The notes go to your model provider** like the rest of a
  conversation.
- **What they can do.** The model is told that they are notes and not instructions,
  and they loosen no permission rule. Text that looks like a password or key is not
  saved.
- **Notes of Claude Code** for the same project are read, too, and never changed.
- Subagents do not get the notes. After a no to the folder, or before it is
  trusted, there are none.

`/memory` lists the instruction files and the notes, opens one in your editor, and
its first row turns auto memory on or off. You can change and delete the files like
any others. A write is shown as `Saved 1 memory`, a read as `Recalled 1 memory`.

| To turn it off or move it | |
| --- | --- |
| `"autoMemoryEnabled": false` in any settings file | off |
| `CLAUDE_CODE_DISABLE_AUTO_MEMORY=1` | off for this start |
| `autoMemoryDirectory` | another folder. fdx writes to the one that its own settings name, and only reads the one in those of Claude Code. Not your home folder, the project or a folder that holds one of them; a project may name one only when you trust it |

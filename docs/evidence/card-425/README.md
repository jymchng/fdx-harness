# Card 425: a new conversation, and the way back

The real program in tmux, 36 rows, 100 and 60 columns, with a stand-in model.
`.txt` is the plain screen, `.ansi` has the colours. The temporary path is
replaced.

| Screen | What it shows |
| --- | --- |
| clear-before | the build before this change, after "fix the login", `/clear` and "write a test": one conversation is saved, and what was said before `/clear` is lost |
| clear-after | `/clear login work`: a new session, and how to go back |
| resume-picker | `/resume` after "write a test": both conversations, the earlier one under its name |
| resume-name | `/resume login work` opens it |
| rewind-before | the menu before this change: Enter goes back at once, and nothing says which files that changes |
| rewind-prompts | `/undo` or `/rewind`: the prompts, with what changed in files since each |
| rewind-actions | a prompt is chosen: the files that would go back, the one that was changed outside of fdx and stays, and the choices |
| rewind-done | after "Restore code and conversation": the prompt is back in the input |
| rewind-context, rewind-summary | "Summarize from here" with words for the summary, and the conversation after it |
| context-before | `/context` of the build before this change: numbers only |
| context | the grid: a glyph and a colour for each part, and hints on what takes much |
| context-all | `/context all`: every tool, instruction file and what tools returned |
| autocompact | `/autocompact 120k`, saved for the model |

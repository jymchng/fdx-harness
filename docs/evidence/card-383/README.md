# Card 383: output styles

The real program in tmux, 100 and 60 columns, with a stand-in model, in a
project that has `.claude/output-styles/diagrams.md`. `.txt` is the plain
screen, `.ansi` has the colours. The temporary path is replaced.

| File | What it shows |
| --- | --- |
| before | the build before this change: `/output-style` is unknown |
| after-trust | the trust question counts the project's style |
| after-switch | the list, then `/output-style Diagrams first` between two messages |
| after-picker | the picker with a line on each style |
| after-config | the row "Output style" in `/config` |
| print-untrusted.txt | `fdx -p` with this style in a folder nobody decided about: one line on stderr, the default counts |
| settings.local.json | what the switch saved in `.fdx/` |

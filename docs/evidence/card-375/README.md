# Card 375: Read of pictures, PDF files and notebooks

A real `fdx` in tmux at 100 and 60 columns, against a stand-in model in the
chat completions format that says which pictures its request held. The `before`
files are of a build without this change. `xclip` in the captures of Ctrl+V is
a stand-in as well: this machine has no clipboard.

| File | What it shows |
| --- | --- |
| `before-paste-*` | the pasted path of a picture: fdx always said that the provider takes none |
| `after-read-*` | `Read` of a picture and of a notebook with a picture among its outputs; a PDF file of 14 pages asks for `pages` |
| `after-hints-*` | `pages` without `pdftoppm`, and a picture that is too large |
| `after-mention-*` | `@screen.png` is attached; `@secret.png` is not, a rule denies it |
| `after-paste-*` | Ctrl+V attaches the picture of the clipboard; the pasted path of the denied one stays text |
| `after-no-xclip-*` | Ctrl+V without `xclip` names the package |
| `after-blind-*` | a provider that answers "does not support image input": the turn goes on |
| `after-print.txt` | `fdx -p` with `@screen.png`, and the notebook |

# Card 370: a second folder

The real program in tmux, 30 rows, 100 and 60 columns, with a stand-in model
that reads and edits `../lib/api.h` by its absolute path. `.txt` is the plain
screen, `.ansi` has the colours. The temporary path is replaced.

| Screen | What it shows |
| --- | --- |
| 0-start | the folder is not added: reading the file is refused |
| 1-added | `/add-dir ../lib` |
| 2-edit | reading runs without a question, the edit asks as in the project |
| 3-done | the file is changed |
| 4-removed | the list, and `/add-dir remove ../lib` |

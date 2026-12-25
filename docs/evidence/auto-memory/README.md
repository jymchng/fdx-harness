# Auto memory

The real binary in tmux at 100 and 60 columns, with a local stand-in model that
calls the tools it is told to call.

| Capture | Shows |
| --- | --- |
| `saved-recalled-*` | the model writes a note and the index without a question, and reads the note |
| `memory-*` | `/memory`: the switch, the instruction files and the notes |
| `memory-off-*` | the same after Enter on the switch |
| `over-the-limit-*` | a new conversation with an index of 215 lines |

Tests: `tests/test_automem.c`, `tests/pty_automem.py`.

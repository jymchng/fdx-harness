# Card 399: a resumed conversation keeps its compaction

A real `fdx` in tmux at 100 and 60 columns, against a stand-in model. Four
messages, the first of them long; `/compact`; plan mode; the session stops;
`fdx --resume <id>`.

| | before | after |
| --- | --- | --- |
| `*-resumed-*`: on the screen | the whole conversation | the whole conversation |
| `*-resumed-*`: the mode | manual | plan, as it was |
| `*-context-*`: the history in the next request | 4327 tokens, all of it | 91 tokens: the summary and what came after it |

The `before` screens are of a build without this change.

# Card Q10: a model for one Agent call, and going on with a subagent

The real program in tmux, 100 and 60 columns, with a stand-in for the model.
`.ansi` has the colours.

| File | What it shows |
| --- | --- |
| `1-finished` | the model started `Explore` with `model: haiku` and `effort: low`, and collected its answer |
| `2-goes-on` | later it sends the same subagent another question with `SendMessage`, collects the second answer and lists the subagents |

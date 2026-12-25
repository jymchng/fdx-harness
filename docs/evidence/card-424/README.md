# Card 424: plugins

The real program in tmux at 100 and 60 columns, with a home, a project and a
plugin made for it. `.txt` is the screen, `.ansi` the same with colours. The
temporary paths are replaced by `/work`, `/home` and `/dev`, so some lines break
earlier than they need to.

| File | Shows |
| --- | --- |
| `1-list` | `fdx --plugin-dir ../deploy-tools plugin list`: the plugin of the session, and the one of a project that is not trusted, with the reason |
| `2-details` | `fdx plugin details deploy-tools`: each part of it, and the hook, server and programs that would run |
| `3-trust-question` | the question at the first start in that project names its plugin |

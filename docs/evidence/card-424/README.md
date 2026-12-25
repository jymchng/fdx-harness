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
| `5-install` | `fdx plugin marketplace add`, `install` and `list`: what the plugin brings that runs is printed with the installation |
| `6-claude-question` | the question about plugins that Claude Code installed; "no" is the first choice |
| `7-discover` | `/plugin`: what the marketplaces have that is not installed |
| `8-details` | the details page with its warning comes before the choice of a scope |
| `9-installed-message` | after the installation |
| `10-installed` | the Installed tab, with a plugin of Claude Code that is not used |
| `11-marketplaces` | the Marketplaces tab |
| `12-reloaded` | `/reload-plugins` says what the session has now |
| `13-menu` | the skill of the plugin in the slash menu |

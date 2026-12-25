# Card 386: signing in to an MCP server

The real `fdx` in tmux, 100 and 60 columns wide, with a stand-in model and the stand-in
authorization server of `tests/fixtures/mcp_oauth_server.py`. The `.ansi` files have the colours.

1. `1-print`: `fdx -p` names a server that needs a sign-in, and goes on.
2. `2-login`: `fdx mcp login docs` without a browser shows the address.
3. `3-pasted`: an answer with another state is refused; the right one, pasted, signs in.
4. `4-logout`: `fdx mcp logout`, then `fdx mcp get`.
5. `5-notice`: a session says once which servers need a sign-in.
6. `6-session`: after `/mcp login docs` the server is connected.

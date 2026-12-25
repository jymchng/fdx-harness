# Web search with SearXNG

`WebSearch` needs the address of a search service of yours; without one the tool
says that it is not configured. [SearXNG](https://docs.searxng.org) is a free
search service that you can run yourself. It asks other search engines and needs
no key.

## 1. Run SearXNG

Install it as [its documentation](https://docs.searxng.org/admin/installation.html)
describes, reachable from your computer only (`127.0.0.1`). In its `settings.yml`
switch on JSON, which is off by default:

```yaml
search:
  formats:
    - html
    - json
```

Try it. The answer has to be JSON with a list `results`; 403 means that `json` is
missing in `formats`:

```sh
curl "http://127.0.0.1:8888/search?format=json&q=test"
```

## 2. Tell fdx

In `~/.config/fdx/config.toml`:

```toml
[web]
search_url = "http://127.0.0.1:8888/search?format=json"
```

or `FDX_WEB_SEARCH_URL` in the environment. fdx adds `q=` with the search text. New
sessions use it. Then ask for something: "search the web for ...". fdx asks before
the first search, as before every use of the network; an `allow` rule `WebSearch`
ends that.

Optional limits, each a list with commas; a denied domain wins:

```toml
[web]
search_allow_domains = "example.com, example.org"
search_deny_domains = "example.net"
```

The same as variables: `FDX_WEB_SEARCH_ALLOW_DOMAINS`,
`FDX_WEB_SEARCH_DENY_DOMAINS`.

## What comes back

At most ten results with title, address and a piece of text. The same search within
five minutes is answered from memory. The model reads a page with `WebFetch`, which
reaches public addresses only.

Another service works, too, if it takes `q=` with GET and answers JSON with a list
`results` whose entries have `title`, `url` and `content` (or `snippet`).

## When it does not work

| fdx says | |
| --- | --- |
| not configured | `search_url` is missing, or the session is older than the setting |
| could not connect | SearXNG does not run, or on another port |
| refused by the endpoint (HTTP 403) | `json` is not in `formats` |
| rate-limited (HTTP 429) | the `limiter` of SearXNG; for a private one it can be off |
| returned no results | the search engines behind it did not answer; look at the same search in the browser |

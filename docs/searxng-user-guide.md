# SearXNG User Guide (this machine)

This guide describes the SearXNG instance installed on this machine and how to
use it. It was verified against the running service on **2026-12-21**.
Anything marked **UNVERIFIED** was not tested.

Instance version: **2026.12.18+d370bd309** (from the `/config` endpoint and the
page footer).

---

## 1. What this instance is and where it runs

SearXNG is a metasearch engine: it forwards your query to many upstream search
engines and merges their results, without profiling you.

It runs as **plain local processes, not in Docker**, from the checkout at
`/data/workspace/searxng`:

| Listener | What it is | Who can reach it |
| --- | --- | --- |
| `127.0.0.1:8888` | Bearer-authenticated proxy (`.runtime/auth_proxy.py`) | Local clients that send `Authorization: Bearer <token>` |
| `127.0.0.1:8889` | SearXNG itself (`granian searx.webapp:app`) | Anything on this machine, **no authentication** |

`ss -ltnp` confirms both sockets are bound to `127.0.0.1` only, and a request to
this machine's own address (`172.16.0.2:8888`) is refused. **The instance is not
exposed beyond localhost.**

The configuration file is the repository's `searx/settings.yml`: the service
script does not set `SEARXNG_SETTINGS_PATH`, so SearXNG uses its default
settings file from the checkout. Relevant values from that file:

```yaml
server:
  port: 8888                 # overridden by SEARXNG_PORT in the service script
  bind_address: "127.0.0.1"
  limiter: false
  public_instance: false
  image_proxy: false
  method: "GET"
search:
  formats:
    - html
    - json
  safe_search: 0
  default_lang: "auto"
```

The service is supervised by `/data/workspace/searxng/.runtime/searxng-service.sh`,
which starts Granian on `127.0.0.1:8889` and the auth proxy on `127.0.0.1:8888`,
and restarts SearXNG two seconds after an unexpected exit.

> **Docker is not used.** The Docker daemon is reachable, but `docker ps` shows
> no containers. `container/docker-compose.yml` is the upstream generic compose
> file; it references `./.env` and `./core-config/`, neither of which exists in
> this checkout. The running instance is the local-process setup above.

### Getting the access token

The proxy requires one shared bearer token:

```bash
TOKEN=$(cat /data/workspace/searxng/.runtime/auth-token)
```

The token file is mode `0600`. There are no user accounts and no per-user
tokens; anyone with the token has the same access.

---

## 2. Using the web UI

### How to open it in a browser

A plain browser cannot send the `Authorization` header, so opening
<http://127.0.0.1:8888/> in a browser returns **401 Unauthorized**. You have
three practical options on this machine:

1. **Open the backend UI directly** at <http://127.0.0.1:8889/>. It is
   loopback-only but unauthenticated, so it is the simplest way to use the full
   interface locally.
2. Use a browser extension that injects `Authorization: Bearer <token>` for
   `127.0.0.1:8888`.
3. Fetch pages with `curl`:

   ```bash
   TOKEN=$(cat /data/workspace/searxng/.runtime/auth-token)
   curl -s -H "Authorization: Bearer $TOKEN" http://127.0.0.1:8888/ > searxng.html
   ```

The old Basic Auth credentials in `.runtime/auth-credentials` are **not
accepted**; the proxy only compares a Bearer token.

### Limitations of the authenticated proxy (verified)

`.runtime/auth_proxy.py` only implements `do_GET` and forwards just the `Accept`
header. Therefore, through port 8888:

- only `GET` works (`POST` returns **501**),
- browser cookies are **not** forwarded, and
- saving preferences (a `POST` form) does **not** work.

Use `127.0.0.1:8889` for interactive browsing and keep `127.0.0.1:8888` for API
clients.

### Interface elements

- **Query box** with autocomplete after 4 characters
  (`search.autocomplete_min: 4`; the backend is `duckduckgo`).
- **Category tabs** on the results page. Ten categories are configured in
  `searx/settings.yml` (`categories_as_tabs`) and all ten are enabled:
  **general, images, videos, news, map, music, it, science, files, social media**.
  `ui.search_on_category_select: true` means clicking a tab searches
  immediately; turn that preference off to select several categories at once.
- **Filters** on the results page: language, time range and safe search.
- **Preferences** page (`/preferences`), reached from the top bar.

### What the tabs actually returned

Sample query `python`, verified on the running instance (results vary by
engine availability):

| Tab | Engines that answered |
| --- | --- |
| general | google cse (duckduckgo was suspended) |
| images | bing images, brave.images, google cse images, pinterest, wikicommons.images |
| videos | bing videos, brave.videos, dailymotion, duckduckgo videos, sepiasearch, wikicommons.videos, youtube |
| news | bing news, brave.news, duckduckgo news, wikinews |
| map | photon |
| music | genius, mixcloud, soundcloud, wikicommons.audio, youtube |
| it | askubuntu, docker hub, gentoo, github, hoogle, mankier, mdn, stackoverflow, superuser |
| science | arxiv, europepmc, openairepublications, pdbe, semantic scholar |
| files | bt4g, piratebay, wikicommons.files |
| social media | lemmy comments/communities/posts/users, mastodon hashtags/users, tootfinder |

The engine registry contains 258 engines; **77 are enabled by default** and 181
are disabled (from `/config`). Disabled engines can still be enabled in
Preferences or forced with a `!bang` (see below).

### Safe search, language and time range

- **Safe search**: default `0` (`search.safe_search: 0`); the UI offers
  *None (0)*, *Moderate (1)* and *Strict (2)*. Engines that do not support it
  ignore the setting (`safesearch` flag per engine in `/config`).
- **Language**: default `auto` (`search.default_lang: "auto"`), selectable per
  search.
- **Time range**: provided as a select on the results page; it only affects
  engines with time-range support (e.g. google cse supports it, arxiv does not,
  according to `/config`).

### Result actions

- The result title links **directly to the source site**; there is no result
  proxy or redirect wrapper.
- A **cached** link opens the page in the Wayback Machine
  (`https://web.archive.org/web/...`), as seen on the results page.
- Images are **not** proxied by default (`server.image_proxy: false`), so the
  browser loads them from the third-party host. Preferences offers an
  *Image proxy* option if you want them routed through the instance.
- URL formatting is `pretty` (`ui.url_formatting`), i.e. the display URL is
  shortened while the link target is the full URL.

### Preferences

The Preferences page contains (verified): Default categories, Search language,
Autocomplete, Favicon Resolver, DOI Resolver, SafeSearch, Unit converter
plugin, Interface language, Theme, Theme style, Center Alignment, Results in
new tabs, Search on category select, Hotkeys, URL formatting, Infinite scroll,
HTTP Method, Image proxy, Query in the page's title, and Tracker URL remover.
It also contains the engine table described next.

The engine table has one row per engine and category (261 checkboxes), with
columns *Allow*, *Engine name*, *!bang*, *SafeSearch*, *Time range*, *Weight*,
*Response time*, *Max time* and *Reliability*.

There is also an **Engine stats** page at `/stats` (returns 200 with a token).

---

## 3. Search syntax

Operators are passed through to the upstream engines, so how strictly they are
honoured depends on the engine. The following were tested with
`!goc` (Google CSE), which is the most reliable general engine on this
instance.

| Syntax | Example | Verified result |
| --- | --- | --- |
| Quoted phrase | `"python asyncio"` | 12 of 20 results contained the exact phrase in title/content; engines may still return loose matches |
| Site filter | `site:docs.python.org asyncio` | 20 of 20 result URLs were on `docs.python.org` |
| File type | `filetype:pdf python tutorial` | 16 of 20 result URLs contained `.pdf`; download endpoints without the extension also appeared (engine-dependent) |
| Exclusion | `python -django` | 0 of 20 results mentioned "django" (sample check) |
| Bang | `!arx transformer` | Results came only from arxiv |

### Engine shortcuts (`!bang`)

A bang at the start of the query selects specific engines. Verified working on
this instance:

| Bang | Engine |
| --- | --- |
| `!goc` | google cse |
| `!arx` | arxiv |
| `!gh` | github |
| `!st` | stackoverflow |
| `!bi` | bing (disabled by default, but a bang still uses it) |
| `!images`, `!news` | category selection (e.g. `!images cat`, `!news python`) |
| `!boa` | boardreader |
| `!9g` | 9gag |
| `!toot` | tootfinder |
| `!leco`, `!leus`, `!lepo`, `!lecom` | lemmy communities/users/posts/comments |
| `!mau`, `!mah` | mastodon users / mastodon hashtags (`!mah` was recognized but the engine timed out during testing) |

Notes and quirks:

- An **unknown bang is treated as ordinary text**: `!wp python` (Wikipedia did
  not register as an engine) searched for the literal string `!wp python` with
  the general engines.
- A bang can force an engine that is disabled in settings, but it cannot revive
  a **suspended** engine: `!ddg python` failed with `duckduckgo: access denied`.
- `!ddg` is DuckDuckGo, which is enabled by default but was suspended during
  testing (`HTTP error 403`).
- Query parameters also work: `language=de`, `time_range=day` and
  `safesearch=2` are accepted (the requests succeeded); their effect depends on
  the engine.
- Multiple operators can be combined, e.g. `!goc site:docs.python.org
  filetype:html asyncio`.

---

## 4. Using the JSON API

JSON output is enabled (`searx/settings.yml`, `search.formats: [html, json]`).
The endpoint is `GET /search?q=...&format=json` on the authenticated proxy.

### curl

```bash
TOKEN=$(cat /data/workspace/searxng/.runtime/auth-token)

curl -sS -H "Authorization: Bearer $TOKEN" \
  --get http://127.0.0.1:8888/search \
  --data-urlencode 'q=python asyncio' \
  --data 'format=json' | python3 -m json.tool | head -40
```

Add a bang or operators the same way:

```bash
curl -sS -H "Authorization: Bearer $TOKEN" \
  --get http://127.0.0.1:8888/search \
  --data-urlencode 'q=!arx transformer attention' \
  --data 'format=json'
```

Check the status code with `-o /dev/null -w '%{http_code}\n'` if you pipe the
body elsewhere; error responses are not JSON (the proxy's 401 is plain text).

### Python

```python
import json
import urllib.parse
import urllib.request

TOKEN = open("/data/workspace/searxng/.runtime/auth-token").read().strip()
params = urllib.parse.urlencode({"q": "python asyncio", "format": "json"})
req = urllib.request.Request(
    "http://127.0.0.1:8888/search?" + params,
    headers={"Authorization": f"Bearer {TOKEN}"},
)
with urllib.request.urlopen(req, timeout=60) as resp:
    data = json.load(resp)

for result in data["results"][:10]:
    print(result["title"], "-", result["url"])
print("failed engines:", data["unresponsive_engines"])
```

### Response and errors

The JSON response contains (verified keys): `query`, `results`, `answers`,
`corrections`, `infoboxes`, `suggestions`, `unresponsive_engines`. Each result
has fields such as `title`, `url`, `content`, `engine`, `template`, `img_src`
and `publishedDate` where applicable.

| Status | Meaning |
| --- | --- |
| 200 | Success |
| 401 | Missing or wrong Bearer token |
| 403 | Requested `format` is not enabled (e.g. `format=csv`) |
| 501 | `POST` through the proxy (only `GET` is implemented) |
| 502 | Backend unavailable (returned by the proxy, per its source) |

The backend on `127.0.0.1:8889` answers the same API **without** a token:

```bash
curl -sS 'http://127.0.0.1:8889/search?q=test&format=json'
```

That is convenient locally but is exactly why 8889 must stay loopback-only.

### Rate limits and caution

- The instance itself has no rate limiter (`server.limiter: false`), so there
  is no per-client quota or throttling on port 8888.
- Upstream engines throttle and ban: during testing DuckDuckGo returned
  *access denied*, Google videos/news returned *CAPTCHA*, and PubMed timed out.
- Suspension times are configured in `searx/settings.yml`: 180 s for access
  denied, 3600 s for CAPTCHA, 180 s for HTTP 429/too many requests, and much
  longer Cloudflare-specific values.
- The token is a static shared secret; nothing in this setup rotates or
  expires it. Keep it out of scripts you share, and send `format=json` requests
  at a human pace rather than in tight loops.

---

## 5. Managing the deployment

All paths below are real paths on this machine.

### Is it running?

```bash
ss -ltnp | grep -E ':8888|:8889'
kill -0 "$(cat /data/workspace/searxng/.runtime/searxng-supervisor.pid)" && echo "supervisor alive"
pgrep -af 'searxng-service|granian|auth_proxy'

TOKEN=$(cat /data/workspace/searxng/.runtime/auth-token)
curl -fsS -o /dev/null -w '%{http_code}\n' \
  -H "Authorization: Bearer $TOKEN" http://127.0.0.1:8888/
```

Expected: both ports listening, supervisor alive, HTTP `200`.

### Stop and start

Stop (the supervisor's `TERM` trap also stops the SearXNG child and the proxy):

```bash
kill "$(cat /data/workspace/searxng/.runtime/searxng-supervisor.pid)"
```

Start:

```bash
cd /data/workspace/searxng
nohup setsid ./.runtime/searxng-service.sh >> .runtime/supervisor.log 2>&1 < /dev/null &
echo $! > .runtime/searxng-supervisor.pid
```

Killing only the SearXNG child (`.runtime/searxng-child.pid`) does not stop the
service: the supervisor restarts it after two seconds.

### Logs

```bash
tail -f /data/workspace/searxng/.runtime/searxng.log
tail -f /data/workspace/searxng/.runtime/supervisor.log
```

`searxng.log` holds Granian/SearXNG output plus proxy output (currently tens of
kilobytes); `supervisor.log` is currently empty. There is no log rotation.

### Changing the port or bind address

The effective values are in the service script and the proxy, not only in
`settings.yml`:

- `.runtime/searxng-service.sh`: `SEARXNG_PORT=8889`, `GRANIAN_HOST=127.0.0.1`,
  `GRANIAN_PORT=8889`, and `SEARXNG_BACKEND=http://127.0.0.1:8889`.
- `.runtime/auth_proxy.py`: `ThreadingHTTPServer(("127.0.0.1", 8888), Proxy)`
  (the client-facing port is hard-coded there).
- `searx/settings.yml`: `server.port: 8888` and
  `server.bind_address: "127.0.0.1"` (the port is overridden by
  `SEARXNG_PORT`; keep the values consistent).

Edit those values, then stop and start the supervisor as shown above.

To expose the service beyond this machine you would change `GRANIAN_HOST` and
the proxy bind address, but note that `127.0.0.1:8889` currently has **no
authentication at all**. `SETUP.md` recommends TLS and a production-grade
reverse proxy plus secret management before exposing anything.

### Updating

The deployment is a git checkout of `https://github.com/searxng/searxng.git`,
on branch `master` at commit `d370bd309`:

```bash
cd /data/workspace/searxng
git status --short
git log -1 --oneline
git pull --ff-only
./manage pyenv.install   # if dependencies changed
kill "$(cat .runtime/searxng-supervisor.pid)"
# then start it again (see above)
```

`git status` currently shows `M searx/settings.yml` (local configuration),
`?? .runtime/` and `?? SETUP.md`. A pull may conflict with the local settings
change; review `git diff searx/settings.yml` before pulling and never delete
`.runtime/` (it holds the token, secret and logs).

The `searxng-cloudflare` variant is updated separately through Wrangler; see
section 7. That deployment path was not exercised here (**UNVERIFIED**).

---

## 6. Troubleshooting

| Symptom | Check | Fix |
| --- | --- | --- |
| `401 Unauthorized` from 8888 | `curl -i http://127.0.0.1:8888/` without a header | Send `Authorization: Bearer $(cat /data/workspace/searxng/.runtime/auth-token)`; the old Basic Auth credentials do not work |
| Browser shows 401 | Browser cannot send the header | Use <http://127.0.0.1:8889/> locally, or a header-injecting extension |
| `Connection refused` on 8888/8889 | `ss -ltnp \| grep -E ':8888\|:8889'` | Supervisor is down: start it with the commands in section 5 |
| `502 SearXNG backend unavailable` | `kill -0 "$(cat /data/workspace/searxng/.runtime/searxng-child.pid)"`; `tail /data/workspace/searxng/.runtime/searxng.log` | Backend died: kill the child and let the supervisor restart it, or restart the supervisor |
| Port already in use | `ss -ltnp 'sport = :8888'` (and `:8889`) | Stop the stale proxy/SearXNG process, then restart the supervisor |
| Search returns few/no results; `unresponsive_engines` lists failures | Read the `unresponsive_engines` field of the JSON response | Engine is rate-limited/suspended (e.g. `duckduckgo: access denied`, Google `CAPTCHA`); wait out the suspension or use another bang such as `!goc`, `!arx`, `!gh` |
| `403` for `format=json` | `grep -A4 'formats:' /data/workspace/searxng/searx/settings.yml` | Add `- json` under `search.formats` and restart the supervisor |
| Preferences do not save through 8888 | `POST` returns 501 | Use the UI on 8889; the proxy only forwards GET |
| Wikipedia results/bang missing | `grep -i wikipedia /data/workspace/searxng/.runtime/searxng.log` | Log shows `wikipedia engine requires general.contact_url`; set `general.contact_url` in `settings.yml` and restart |
| Search is slow | Each search hits every engine in the category | Use a `!bang` to query one engine |
| Old log lines say `server.secret_key is not changed` | Historical startup output in `.runtime/searxng.log` | The current service passes `SEARXNG_SECRET` from `.runtime/searxng-secret`; these lines are from earlier starts |
| Anyone on the machine can query 8889 without a token | `curl 'http://127.0.0.1:8889/search?q=test&format=json'` | Expected; 8889 is bound to loopback only. Do not expose it without adding authentication |

---

## 7. Privacy notes

### What leaves this machine

- Every search query is forwarded to each upstream engine that runs for the
  selected category - potentially dozens of engines per search - together with
  the language, safe-search and time-range values. A `!bang` narrows this to
  the selected engine(s).
- **Autocomplete**: `search.autocomplete: "duckduckgo"` means the partial query
  typed after 4 characters is sent to DuckDuckGo for suggestions. Verified:
  `/autocompleter?q=python%20asy` returns DuckDuckGo suggestions.
- **Images**: with `server.image_proxy: false`, image results are loaded by the
  browser directly from the source host. Users can enable *Image proxy* in
  Preferences.
- No Tor or proxy is configured (`outgoing.proxies` and `using_tor_proxy` are
  commented out), so upstream engines see this machine's IP.
- `favicon_resolver` is empty, so no favicon service is contacted.

### What is logged

- There is no access log configured in `searx/settings.yml`, and no client IP
  or request lines were found in `.runtime/searxng.log`.
- The Bearer proxy suppresses its own request logging
  (`log_message` returns immediately in `.runtime/auth_proxy.py`).
- SearXNG's engine warnings *can contain the query*, because they include
  upstream request URLs: e.g. a logged Reuters URL contained
  `"keyword": "python"`. The log file is mode `0664`, so other local users can
  read it. It is not rotated.
- SearXNG stores no search history; `valkey.url: false` means no cache database
  is attached. Preferences live in browser cookies (which the 8888 proxy does
  not forward).
- Metrics: `general.enable_metrics: true` but `open_metrics` is empty, so
  `/metrics` returns 404 (verified).

### Cloudflare variant (`/data/workspace/searxng-cloudflare`)

This is a separate deployment configuration, **not what is running here**:

- `Dockerfile` builds `searxng/searxng:latest` and copies its own
  `settings.yml` to `/etc/searxng/settings.yml`.
- `wrangler.jsonc` deploys a Cloudflare Worker named `searxng` backed by a
  Cloudflare Container (a Durable Object), with `observability` enabled.
- `src/index.js` adds Bearer authentication in the Worker (header
  `Authorization: Bearer $SEARXNG_AUTH_TOKEN`), exposes `/healthz` publicly,
  strips the `Authorization` header before forwarding, and stops the container
  after 10 minutes of inactivity (it starts on demand with internet access).
  If the `SEARXNG_AUTH_TOKEN` environment variable is unset, the Worker
  forwards requests **without authentication**.
- Its `settings.yml` differs from the local one: `default_lang: "en"`,
  `image_proxy: true`, and a literal `secret_key` value (which should be
  overridden with `SEARXNG_SECRET`).

Privacy consequence: in that variant Cloudflare terminates the connection and
can see client IPs and full queries, and Worker observability logs are enabled;
upstream searches originate from Cloudflare's network, and images are proxied
through the instance. Deployment status here is **UNVERIFIED**: `.wrangler`
contains only cache/tmp files, and no deployed instance was reachable from this
machine.

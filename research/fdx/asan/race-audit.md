# fdx `!` shell worker vs UI thread — race/crash audit

Scope: `/data/home/fdx/src/app.c`, `app.h`, `render.c`, `term.c`, `conversation.c`
(read-only). Reproducer under audit: attach, `!sleep 8` + Enter, Ctrl+L.
Source line numbers are from the current working tree (render.c is modified in
the tree; the footer-counter block at render.c:689-703 is part of that diff).

Thread inventory of the TUI process (`fdx`): the UI thread (`app_run`), the
`!` shell worker (`shell_thread_main`, app.c:326), and the background session
creation worker (`create_thread_main`, app.c:1084). Only the shell worker is
relevant here. The session process (`fdx-session`) is a different address
space; its agent/orchestrator threads cannot corrupt the TUI's memory (the
`core` file in the repo root is from `./fdx-session`, not from the TUI).

---

## Ranked candidate causes

### 1. [Certain, critical] Empty shell output underflows `out.len - 1` → `memcpy(..., SIZE_MAX)`

**Where:** app.c:342-344

```c
sb_add(&out, "");                       /* 342: no-op: sb_addn(...,0) returns */
sb_clear(&ap->shell_out);               /* 343 */
sb_addn(&ap->shell_out, out.s, out.len - 1);  /* 344: out.len == 0 -> SIZE_MAX */
```

**Why it is a crash:** `sb_addn` (util.c:38-44) calls `sb_grow(b, SIZE_MAX)`.
In `sb_grow` (util.c:31-37) the test is

```c
if (b->len + need + 1 <= b->cap) return;      /* 0 + SIZE_MAX + 1 wraps to 0 <= cap */
```

so the overflow check passes and `memcpy(b->s + b->len, s, SIZE_MAX)` runs.
Both pointers are heap buffers, so the copy walks the heap writing garbage
until it hits the first unmapped page → SIGSEGV in the worker thread (which
kills the whole process).

**Exact sequence for the reproducer:** user submits `!sleep 8` → app_start_shell
(app.c:352) → worker runs `popen("sh -c sleep 8", "r")` (app.c:331). Note that
this is a *double* shell: popen already runs `/bin/sh -c`, so the string
`sleep 8` becomes the command `sh -c sleep` with `$0=8`; `sleep` runs without
an operand (`sleep: missing operand`, to stderr = the TUI tty), exits at once,
and produces **no stdout**. `fread` returns 0, `out.len` stays 0, and line 344
executes the SIZE_MAX copy. Verified with `sh -c "sh -c sleep 2"` (returns in
1 ms).

**Symptoms explained:** the segfault; the heap trample also explains garbage
activity rows (Msg/cache/TuiSession objects are overwritten while the UI
thread keeps rendering).

**Minimal fix:** never subtract from an unsigned count:

```c
sb_addn(&ap->shell_out, out.s, out.len ? out.len - 1 : 0);
```

(or simply copy `out.len`; `sb_addn` copies bytes, not the NUL, and `out` is
already NUL-terminated). Optionally also guard `sb_grow` against
`need > SIZE_MAX - b->len - 1`.

---

### 2. [High] `finish_shell` passes `m->act.summary` into `conv_set_activity`, which frees it and then duplicates it (use-after-free)

**Where:** app.c:377-384 → conversation.c:94-106

```c
/* app.c:380 */
conv_set_activity(m, m->act.summary, ap->shell_out.len ? ap->shell_out.s : "(no output)", st);

/* conversation.c:96 */
if (summary) { free(m->act.summary); m->act.summary = xstrdup(summary); }
```

`summary` aliases the very pointer that is freed. `xstrdup` (util.c:23) calls
`strlen` on the freed chunk and then `xmalloc`/`strcpy`.

**Interleaving:** EV_SHELL_DONE is drained at app.c:1522-1524; `finish_shell`
runs on the UI thread, finds the last `ACT_RUNNING` message (app.c:377-384)
and calls `conv_set_activity`. glibc writes tcache `next`/`key` into the first
16 bytes of the freed chunk, so `strlen` reads allocator metadata. The result
is a short garbage "summary" (heap-pointer bytes) that is rendered as an
activity row → **garbage activity rows**. If the metadata bytes contain no
NUL for a long run (or the chunk sits at the end of a mapping), `strlen`
walks into unmapped memory → SIGSEGV. If `xmalloc` returns the same chunk,
`strcpy(d, s)` is called with `d == s` (undefined behaviour, benign in
practice).

**Second bug in the same loop:** it completes *any* running activity, not the
shell's. The session mirror also creates `ACT_RUNNING` activities
(tui_client.c:147-168); if one of those is newer than the shell row,
`finish_shell` overwrites it with the shell output and leaves the shell row
running forever.

**Minimal fix:** keep the existing summary (`conv_set_activity(m, NULL, ...)`)
and make the setter alias-safe (`if (summary && summary != m->act.summary)`),
and tag the shell Msg (store `m->id` in `App` at app.c:362, match by id in
`finish_shell`) instead of matching by status.

---

### 3. [High] The shell worker is never joined; `App` and `TuiSession` can be torn down underneath it

**Where:** app.c:365 (`pthread_create(&ap->shell_thread, ...)`), app.c:371-386
(no `pthread_join`), app.c:1619-1624 (`app_run` returns), main.c:769-780
(`tui_main` frees sessions, destroys `smgr_mx`, returns).

**Interleaving:** `!sleep 8`, then double Ctrl+C (app.c:953) → `ST_EXIT` →
`app_run` returns without waiting → `tui_main` calls `tui_free(ap.sess[i])`
(main.c:772), `smgr_free`, `pthread_mutex_destroy(&ap.smgr_mx)` (main.c:779) and
returns; `main` returns and the process starts `exit()`. The worker is still
inside `popen`/`pclose`; when the command finishes it writes
`ap->shell_out` (a field of the dead `tui_main` stack frame), sets
`ap->shell_code`/`shell_busy`, and calls `ev_post`. That is a
use-after-scope write during process teardown (and a genuine UAF if fdx is
ever embedded or the teardown is slow).

The same missing join makes `ap->shell_thread` reusable: after `shell_busy`
drops to 0 (app.c:347) the thread is still alive until it returns; a new
`!cmd` in that window overwrites the `pthread_t` (app.c:365) and the first
thread can never be joined (leak, and two `EV_SHELL_DONE`s can pair with the
wrong `shell_out` generation).

**Minimal fix:** `pthread_join(ap->shell_thread, NULL)` in `finish_shell`
once the result has been consumed (and a final join in `app_run` before
returning), or set a `shutting_down` flag that the worker checks before
touching `App`, or make the worker own a heap result that the UI takes over
via the event queue.

---

### 4. [Medium] `shell_busy` / `shell_out` / `shell_code` are shared without synchronization

**Where:** app.h:90-95; worker writes app.c:343-347; UI reads app.c:1541,
1592, app.c:372/380-381, render.c:36, 166, 696-702; UI writes app.c:355-358.

`shell_busy` is `volatile int`; `volatile` is not an atomic or a
happens-before edge. `shell_out.s/len/cap` can be reallocated at app.c:344
while the UI thread reads them at app.c:381, and `shell_code` can be read
stale. In practice x86 store ordering plus the event-queue mutex (events.c:14,
posted at app.c:348, consumed at app.c:1522) makes the handshake work most of
the time: the worker's writes precede `shell_busy = 0`, and `finish_shell`
only reads `shell_out` when it observes 0. The exception is a stale read of
`shell_busy` (UB allows it) or a second `EV_SHELL_DONE` generation, where
`finish_shell` can read `shell_out` while a newer worker is rewriting it.
That is a real data race but I could not construct a deterministic
realloc-vs-read interleaving on x86 from this code alone.

**Minimal fix:** one mutex (or a `pthread_mutex_t shell_mx`) around
`shell_busy/shell_out/shell_code`, or double-buffer: the worker builds a
private `Sb`, then under the event mutex publishes a malloc'd copy that
`finish_shell` takes ownership of.

---

### 5. [Medium, screen corruption only] Child process and `log_msg` write straight to the TUI terminal

**Where:** app.c:331 (`popen`), log.c:84-87, app.c:927 (Ctrl+L).

`popen` redirects only stdout to the pipe. The child inherits **stdin**
(the raw-mode tty) and **stderr** (the tty). So `!cat` steals the TUI's
input, and `!whatever` error text (e.g. `sleep: missing operand` for the
reproducer) is written into the alternate screen behind the cell renderer's
back. In addition, the TUI never calls `log_set_file` (only the session does,
session_main.c:76), so any `log_msg` at WARN/ERROR from any thread writes to
stderr while `term_flip` is emitting ANSI to the same tty (e.g.
ipc/client.c:162,261, session/manager.c:225,318). Interleaved writes produce
exactly the kind of garbage rows the report shows, and a full repaint
(Ctrl+L → `term_clear_screen`, term.c:105) is what makes it visible again.

**Minimal fix:** run the command with stdin from `/dev/null` and stderr into
the captured stream (`popen` a wrapper like `sh -c '<cmd>' 2>&1 </dev/null`
or dup2 in the child), and call `log_set_file` for the TUI
(`~/.local/state/fdx/tui.log`).

---

### 6. [Low, cosmetic] Layout can overlap widgets on degenerate terminal sizes

**Where:** render.c:1059-1073 (row budget), 1095-1104, 1121.

`conv_rows = H - header - footer - input_rows - status_rows - rules` is
clamped to 0, but the draw calls still run: with `conv_rows < status_rows`,
`draw_status_row(ap, header + conv_rows - status_rows)` can land above the
header, and `draw_welcome` (render.c:138-157) writes its banner at `y0 + 1`
even when `rows <= 0`. At `H <= 3` the footer overwrites the second input rule.
All writes go through `put_cell`/`put_text`, which bounds-check against
`W`/`H` (term.c:154-179), so this is overlap/garbage, **not** an out-of-bounds
write and not the segfault. `draw_popup` (render.c:1101) is also drawn after
the status row and can cover it.

**Minimal fix:** compute the rects once, `if (conv_rows < 1) skip the body`,
and clamp `rows` before calling `draw_welcome`/`draw_status_row`.

---

## Answers to the specific analysis points

### 1. Shared state touched by both threads

| Object | Worker | UI thread | Lock | Race / consequence |
|---|---|---|---|---|
| `shell_busy` (app.h:90) | write 0 (app.c:347) | write 1 (358), read 1541/1592, render.c:36/166/696 | none (`volatile` only) | C11 data race; stale read can let UI read `shell_out` early |
| `shell_out` (Sb: s/len/cap) | clear+add (343-344), realloc in sb_grow | clear (357), read (381) | none | concurrent realloc/read possible in theory; mutex needed |
| `shell_code` (app.h:92) | write (346) | read (375) | none | stale value possible without acquire |
| `shell_cmd[512]` | read (330) | write (355) | none | safe by the busy handshake (worker reads it before dropping busy) |
| `shell_id[9]` | — | write (356), read (373) | none | UI-only |
| `shell_thread` | — | write (365) | none | overwritten without join |
| `TuiSession.conv` | not touched | all `conv_*` calls | none needed in TUI | UI-only (tui_client.c:94 comment) |
| `TuiSession.ed` | not touched | UI | none | UI-only |
| `sess/nsess/dirty` | not touched | UI | none (smgr_mx only for smgr) | UI-only |
| event ring | `ev_post` (348) | `ev_poll` (1522) | `MX` (events.c:14) | safe |

No `conv_*` mutation happens on the shell worker (point 3). The only
cross-thread `Conv` mutation in the whole product is inside the session
process (engine thread vs IPC pump), which is out of the TUI's address space.

### 2. `App` lifetime vs the worker

There is no join and no cancellation. `App ap` is a stack object in
`tui_main` (main.c:700). After `app_run` returns, main.c:769-780 frees the
sessions, destroys the mutex, and returns from `tui_main`; the worker can
still execute `sb_addn(&ap->shell_out, ...)` (app.c:344) and
`ev_post` (348) against the dead frame. The mutex destroy at main.c:779 can
also race with `create_thread_main` (locks `smgr_mx`, app.c:1087-1090) if the
user exits while a session is being created. See candidate 3.

### 3. `conv_*` from the worker

None. `shell_thread_main` touches only `shell_cmd`, `shell_out`,
`shell_code`, `shell_busy` and the event ring. `finish_shell` (which does
touch the conversation) runs on the UI thread from the event loop
(app.c:1522-1524). The mirror in `TuiSession.conv` is UI-thread-owned.

### 4. `term_*` / tty writes from non-UI threads

The worker calls no `term_*` function. But two non-UI writers reach the same
tty: the `popen` child (stderr, stdin) and `log_msg` from any thread
(log.c:85 writes to stderr when no log file is set). These interleave with
`term_flip`'s escape sequences and corrupt the screen, not memory.

### 5. Layout math (ui_render)

Within a frame all row counts are computed once (render.c:1064-1072), so
`draw_status_row` cannot overlap the conversation rows it just drew
(`draw_conversation` gets `conv_rows - status_rows` rows and the status row is
placed at `header + conv_rows - status_rows`). Overlap is possible only on
degenerate sizes (see candidate 6) and is bounds-checked.

### 6. Use-after-free / double-free of the shell activity Msg

- UAF of the Msg's `summary` string: candidate 2 (definite).
- No double free in the normal path: `act.summary`/`act.detail` stay owned by
  the Msg and are freed once in `msg_free` (conversation.c:107-114).
  `conv_set_activity` becomes double-free-ish only if a caller ever passes
  `m->act.detail` as `summary` (it would `free` detail and then read it at
  conversation.c:99); not reachable from `finish_shell` today.
- `/clear` or `/compact` while the shell runs frees the shell Msg
  (conversation.c:123-133). `finish_shell` re-walks the live array, so it
  cannot dereference the freed Msg, but the shell row is never completed and
  a later `finish_shell` can complete an unrelated activity.

---

## Notes on the Ctrl+L trigger

By inspection, Ctrl+L (app.c:927) only calls `term_clear_screen` (term.c:105):
a `memset` over the valid `front` allocation plus an ANSI clear, then a full
repaint. There is no heap or stack write there that depends on the shell
thread, and `front`/`back` are always valid between `term_init` and
`term_restore`. If the crash reliably needs Ctrl+L, the most plausible
mechanism is that the full repaint is the first frame that re-walks the
already-corrupted heap (cache rebuild in `draw_conversation`, footer counter
loop at render.c:694-695 dereferencing `ap->sess[i]`), not that Ctrl+L itself
corrupts anything. The `out.len - 1` crash (candidate 1) and the summary UAF
(candidate 2) are the only memory-unsafe writes I can prove statically in
this path.

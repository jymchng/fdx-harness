# PTY regression: Ctrl+L during `!sleep 8` (local shell worker)

Date: 2026-12-21
Test: `/data/home/fdx/tests/pty_shell_bg.py` (PTY harness, reuses `tests/pty_smoke.py`'s `Screen`)
Own repo copy: `/data/tmp/pty-reg-fdx` (`/data/home/fdx` source was not modified by this task)

## What the test does

Spawns the real `fdx` in a 100x30 PTY with a temp runtime dir and project, waits for the
hub, presses `N`, types a task, `Enter`, waits for the session to attach (`session-`),
lets the first agent turn settle, types `!sleep 8` + `Enter`, sends Ctrl+L (`\x0c`),
waits ~3 s, and asserts `p.poll() is None`. Exit 0 = pass, 1 = fdx died.
It also cleans up the session processes that survive the TUI by design.

## Exact commands

```sh
# copy + normal build (as instructed)
rm -rf /data/tmp/pty-reg-fdx && mkdir -p /data/tmp/pty-reg-fdx
cd /data/home/fdx && tar -c --exclude='*.zip' --exclude='.git' . | tar -x -C /data/tmp/pty-reg-fdx
cd /data/tmp/pty-reg-fdx && make clean && make -j8

# run against the normal build
cd /data/tmp/pty-reg-fdx
FDX_BIN=/data/tmp/pty-reg-fdx/fdx \
FDX_SESSION_BIN_OVERRIDE=/data/tmp/pty-reg-fdx/fdx-session \
  python3 /data/home/fdx/tests/pty_shell_bg.py

# ASAN -O1 build of the same (pre-fix) source, used to prove the test catches the bug
cd /data/tmp/asan-repro-fdx && make clean
make -j8 CFLAGS="-O1 -g -std=c17 -Wall -Wextra -Wshadow -Wno-unused-parameter -Isrc -D_GNU_SOURCE -fsanitize=address" \
         LDLIBS="-pthread -fsanitize=address"

# run against the ASAN build
cd /data/tmp/pty-reg-fdx
FDX_BIN=/data/tmp/asan-repro-fdx/fdx \
FDX_SESSION_BIN_OVERRIDE=/data/tmp/asan-repro-fdx/fdx-session \
  python3 /data/home/fdx/tests/pty_shell_bg.py
```

The test defaults to `../fdx` next to it (so a plain `python3 tests/pty_shell_bg.py`
uses the repo binary). `FDX_BIN` / `FDX_SESSION_BIN_OVERRIDE` select another build.

## Results

### Normal -O2 build (pre-fix copy, as requested)

| run | exit | result |
|-----|------|--------|
| 1 | 1 | **FAIL** `fdx died after Ctrl+L during !sleep 8 (exit -6)` — SIGABRT, glibc `munmap_chunk(): invalid pointer` |
| 2 | 0 | PASS |
| 3 | 0 | PASS |

An earlier 3-run series on the same binary was PASS/PASS/PASS, i.e. the normal build is
**not deterministic**: 1 crash in 12 runs. The crash, when it happens, is a glibc abort
from heap corruption, not the Ctrl+L handler.

### ASAN -O1 build (pre-fix)

| run | exit | result |
|-----|------|--------|
| 1-6 | 1 | **FAIL** 6/6, `fdx died after Ctrl+L during !sleep 8 (exit 1)` |

ASAN abort is deterministic here:

```
==212751==ERROR: AddressSanitizer: negative-size-param: (size=-1)
    #0 ... in memcpy
    #1 ... in sb_addn src/util.c:41
    #2 ... in shell_thread_main src/app.c:344
    #3 ... in asan_thread_start
Thread T2 created by T0:
    #1 ... in app_start_shell src/app.c:365
SUMMARY: AddressSanitizer: negative-size-param ... in memcpy
```

### Fixed build (`/data/home/fdx/fdx`, rebuilt 12:13)

| run | exit | result |
|-----|------|--------|
| 1-3 | 0 | PASS 3/3 |

## Why the normal build is not deterministic

Root cause (`src/app.c:344` in the pre-fix source):

```c
sb_add(&out, "");
sb_clear(&ap->shell_out);
sb_addn(&ap->shell_out, out.s, out.len - 1);   /* out.len == 0 -> SIZE_MAX */
```

`!sleep 8` runs `sh -c sleep 8`, which executes `sleep` with `8` as `$0`
("sleep: missing operand" on stderr), so stdout is empty and `out.len == 0`.
`out.len - 1` underflows to `SIZE_MAX`; `sb_addn`'s `sb_grow` arithmetic also wraps,
so `memcpy` is called with a huge size.

- In a normal -O2 build glibc's `memcpy` computes wrapped end pointers and usually copies
  nothing (verified with a small `sb_addn(..., -1)` micro-repro: the process survives and
  `Sb.len` becomes `SIZE_MAX`). The state is corrupt but latent; when it does touch heap
  metadata, glibc aborts later (`munmap_chunk(): invalid pointer`, SIGABRT).
- ASAN's `memcpy` interceptor validates the size before copying and aborts with
  `negative-size-param`, so the bug is caught reliably under ASAN.

Ctrl+L is **not** the trigger: the abort happens in the shell worker when the command
finishes. A variant of the test without Ctrl+L also aborts on the ASAN build. Ctrl+L is
kept in the test because that is the reported scenario.

There is a second defect on the same path: `finish_shell()` passed `m->act.summary` to
`conv_set_activity()`, which frees it and then `xstrdup`s the same pointer (use-after-free;
visible on a normal build as a garbled activity row, e.g. `⏺ ߘ� � ✗` instead of
`⏺ Bash(sleep 8) ✗`).

## Notes

- Terminal size (100x30) and `animation = false` do not affect the outcome; the failing
  work happens on the shell worker thread, not in rendering.
- While this task ran, `/data/home/fdx/src/app.c` was changed by another process in this
  shared workspace (both defects fixed) and `/data/home/fdx/fdx` was rebuilt at 12:13.
  The `/data/tmp/pty-reg-fdx` copy predates that fix, which is why it still reproduces.

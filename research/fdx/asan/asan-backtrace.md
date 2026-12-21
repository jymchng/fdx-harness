# fdx ASAN crash reproduction

Date: 2026-12-21
Repo copied to: `/data/tmp/asan-repro-fdx` (own copy; `/data/home/fdx` was not modified)
Build: ASAN, `-O1 -g`

## Exact commands

### Setup and ASAN build (in the copy)

```sh
export PATH=/data/home/fdx/bin:$PATH
rm -rf /data/tmp/asan-repro-fdx && mkdir -p /data/tmp/asan-repro-fdx
cd /data/home/fdx && tar -c --exclude='*.zip' --exclude='.git' . | tar -x -C /data/tmp/asan-repro-fdx
cd /data/tmp/asan-repro-fdx
make clean
make -j8 CFLAGS="-O1 -g -std=c17 -Wall -Wextra -Wshadow -Wno-unused-parameter -Isrc -D_GNU_SOURCE -fsanitize=address" LDLIBS="-pthread -fsanitize=address"
```

### Reproduction (tmux 100x32, unique session `asan-repro`)

```sh
rm -rf /tmp/asan-repro-rt /data/tmp/asan-repro-proj
mkdir -p /tmp/asan-repro-rt /data/tmp/asan-repro-proj
chmod 700 /tmp/asan-repro-rt

tmux new-session -d -s asan-repro -x 100 -y 32
# capture aid: record the raw pane byte stream (keeps alt-screen content that would otherwise be discarded)
tmux pipe-pane -t asan-repro 'cat >> /data/tmp/asan-raw2.log'

tmux send-keys -t asan-repro "cd /data/tmp/asan-repro-fdx && FDX_RUNTIME_DIR=/tmp/asan-repro-rt ASAN_OPTIONS=abort_on_error=1:detect_leaks=0 ./fdx /data/tmp/asan-repro-proj" Enter
# wait for the Agents Hub, then:
tmux send-keys -t asan-repro N          # new session
tmux send-keys -t asan-repro -l "task"; tmux send-keys -t asan-repro Enter
# wait ~8 s until the conversation attaches, then:
tmux send-keys -t asan-repro -l "!sleep 8"; tmux send-keys -t asan-repro Enter
# wait 1 s
tmux send-keys -t asan-repro C-l
```

The same crash also reproduces **without** Ctrl+L, and with `!echo hi` instead of `!sleep 8`
(see "Second crash" below) – Ctrl+L is not part of the trigger.

### Capture

```sh
tmux capture-pane -t asan-repro -p -S -
tmux capture-pane -t asan-repro -p -e -S -
# raw log: /data/tmp/asan-raw2.log (ANSI stripped copy: /data/tmp/asan-raw2-clean.txt)
```

## Why the first attempt showed nothing

Without `pipe-pane`, the ASAN report was printed while the TUI still owned the
alternate screen. On abort the terminal switched back to the primary screen and
the report vanished with the alt screen, so `capture-pane` only showed the shell
prompt (the Ctrl+L `^[[H^[[J` then cleared even that). `pipe-pane` records the raw
byte stream and preserves the full report.

## Full ASAN report (main crash)

`!sleep 8` → the shell worker runs `sh -c sleep 8`; because app.c:334 does not
quote the command, `sh` executes `sleep` with `8` as `$0` ("sleep: missing
operand" on stderr). Stdout is empty, and the shell thread then aborts:

```
==212751==ERROR: AddressSanitizer: negative-size-param: (size=-1)
    #0 0x7fb7092f2ac7 in memcpy ../../../../src/libsanitizer/sanitizer_common/sanitizer_common_interceptors_memintrinsics.inc:115
    #1 0x56140944fdd2 in sb_addn src/util.c:41
    #2 0x56140942f97c in shell_thread_main src/app.c:344
    #3 0x7fb70925b1d5 in asan_thread_start ../../../../src/libsanitizer/asan/asan_interceptors.cpp:234
    #4 0x7fb70909e8ba  (/lib/x86_64-linux-gnu/libc.so.6+0x928ba) (BuildId: 5e5b51f4c39af9ac589408c1dc432ba390a273cc)
    #5 0x7fb70911c537  (/lib/x86_64-linux-gnu/libc.so.6+0x110537) (BuildId: 5e5b51f4c39af9ac589408c1dc432ba390a273cc)

0x506000029000 is located 0 bytes inside of 64-byte region [0x506000029000,0x506000029040)
allocated by thread T2 here:
    #0 0x7fb7092f4c57 in malloc ../../../../src/libsanitizer/asan/asan_malloc_linux.cpp:69
    #1 0x56140944f8d5 in xmalloc src/util.c:20

Thread T2 created by T0 here:
    #0 0x7fb7092ecae1 in pthread_create ../../../../src/libsanitizer/asan/asan_interceptors.cpp:245
    #1 0x561409432d00 in app_start_shell src/app.c:365

SUMMARY: AddressSanitizer: negative-size-param ../../../../src/libsanitizer/sanitizer_common/sanitizer_common_interceptors_memintrinsics.inc:115 in memcpy
==212751==ABORTING
Aborted
```

Crash location: thread **T2** (the `!` shell worker), frame `shell_thread_main`
`src/app.c:344` → `sb_addn` `src/util.c:41` → `memcpy`.

## Second crash (control test with output: `!echo hi`)

With a command that produces output, the negative-size-param path is skipped but
`finish_shell()` then hits an aliasing use-after-free:

```
==213540==ERROR: AddressSanitizer: heap-use-after-free on address 0x5020000094d0 at pc 0x7f83df079026 bp 0x7fffaeb61d40 sp 0x7fffaeb61500
    #0 0x7f83df079025 in strlen ../../../../src/libsanitizer/sanitizer_common/sanitizer_common_interceptors.inc:391
    #1 0x561e2f16db81 in xstrdup src/util.c:23
    #2 0x561e2f17304c in conv_set_activity src/conversation.c:96
    #3 0x561e2f1542d9 in finish_shell src/app.c:380
    #4 0x561e2f1542d9 in app_run src/app.c:1524
    #5 0x561e2f14cf76 in tui_main src/main.c:769
    #6 0x561e2f14d4a5 in main src/main.c:808
    #7 0x7f83dee35ca7  (/lib/x86_64-linux-gnu/libc.so.6+0x29ca7) (BuildId: 5e5b51f4c39af9ac589408c1dc432ba390a273cc)
    #8 0x7f83dee35d64 in __libc_start_main (/lib/x86_64-linux-gnu/libc.so.6+0x29d64) (BuildId: 5e5b51f4c39af9ac589408c1dc432ba390a273cc)
    #9 0x561e2f1469e0 in _start (/data/tmp/asan-repro-fdx/fdx+0x319e0) (BuildId: 8b7ca06631f260099623be4f5f0dea9b74049bcd)

0x5020000094d0 is located 0 bytes inside of 14-byte region [0x5020000094d0,0x5020000094de)
    #0 0x7f83df0f38f8 in free ../../../../src/libsanitizer/asan/asan_malloc_linux.cpp:52
    #1 0x561e2f173044 in conv_set_activity src/conversation.c:96
previously allocated by thread T0 here:
    #0 0x7f83df0f4c57 in malloc ../../../../src/libsanitizer/asan/asan_malloc_linux.cpp:69
    #1 0x561e2f16d8d5 in xmalloc src/util.c:20

SUMMARY: AddressSanitizer: heap-use-after-free ../../../../src/libsanitizer/sanitizer_common/sanitizer_common_interceptors.inc:391 in strlen
==213540==ABORTING
Aborted
```

`finish_shell` passes `m->act.summary` as the `summary` argument, then
`conv_set_activity` does `free(m->act.summary); m->act.summary = xstrdup(summary);`
– `xstrdup` reads the just-freed string.

## Diagnosis (one line)

`shell_thread_main()` underflows `out.len - 1` when the shell command emits no
stdout, so `sb_addn()` calls `memcpy` with `SIZE_MAX` and ASAN aborts with
negative-size-param (Ctrl+L is unrelated; a non-empty-output command instead
trips a heap-use-after-free in `conv_set_activity` because it frees the summary
string it is aliasing).

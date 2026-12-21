# Claude Code animation timelines

Measured frame-by-frame in tmux. Capture interval 100 ms (streaming, tool)
or 80 ms (spinner); timings are therefore quantized and approximate.

## Spinner cycle (`animations/spinner-01`, 80 ms samples)

| samples | frame | duration |
|---|---|---|
| 1-3 | ✢ | ~0.24 s |
| 4-7 | · | ~0.32 s |
| 8-10 | ✢ | ~0.24 s |
| 11 | * | ~0.08 s |
| 12 | ✶ | ~0.08 s |
| 13-15 | ✻ | ~0.24 s |
| 16-19 | ✽ | ~0.32 s |
| 20-22 | ✻ | ~0.24 s |
| 23 | ✶ | ~0.08 s |
| 24 | * | ~0.08 s |
| 25-27 | ✢ | ~0.24 s |
| 28-31 | · | ~0.32 s |

The short samples at `*`/`✶` are capture aliasing: the true sequence is a
ping-pong and each phase lasts about 250 ms. Full cycle ~2.5 s.

## Streaming text (`animations/streaming-05`, 100 ms samples)

Visible assistant characters after the user message:

| frame | time (approx) | chars | delta |
|---|---|---|---|
| 02 | 0.2 s | 64 | first paint |
| 04 | 0.4 s | 83 | +19 |
| 10 | 1.0 s | 108 | +25 |
| 12 | 1.2 s | 145 | +37 |
| 14 | 1.4 s | 179 | +34 |
| 16 | 1.6 s | 203 | +24 |
| 17 | 1.7 s | 228 | +25 |
| 21 | 2.1 s | 334 | +106 (two deltas between samples) |
| 23 | 2.3 s | - | completion line |

Average ~25-35 characters per 200 ms while text streams.

## Tool call (`animations/tool-01`, 100 ms samples)

| frame | time | state |
|---|---|---|
| 02 | 0.2 s | `✻ Beaming…` |
| 04 | 0.4 s | `Reading 1 file…` + `(0s · ↓ 2 tokens)` |
| 08 | 0.8 s | `Read 1 file` + `↓ 8 tokens` |
| 12 | 1.2 s | `(1s · ↓ 15 tokens)` |
| 26 | 2.6 s | `(2s · ↓ 96 tokens)` |
| 27 | 2.7 s | `✻ Brewed for 2s · done 8:29 AM` |

## Interruption (`captures/34..36`)

`SLOW` stream -> Esc at ~1.2 s: `⎿ Interrupted · What should Claude do instead?`
is appended in the next capture (0.3 s later); partial text stays; the
spinner is gone in the same capture.

## Limitations

- tmux captures the rendered screen, not the app's internal frame clock.
- Token counts come from the app's own counter, not from the mock payload.
- No animation frames exist for menus/dialogs because none animate.

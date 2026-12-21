# 17-exit - Exit and restoration

- **Reference artifacts:** interactions/lifecycle/01..07, 29..30 (mode flags before/after)
- **fdx artifacts:** src/term.c alternate-screen restore; pty smoke exit
- **Dimensions:** 100x32 unless a capture name says otherwise; reference also at 80x24, 60x20, 40x16, 120x40, 160x48.
- **Interaction sequence / observations:** Claude restores the shell screen and terminal modes exactly. fdx restores the alternate screen on normal exit; signal-kill restoration is untested.
- **Verification result:** RECORDED

Evidence tags: OBSERVED in the running reference; UNKNOWN where noted; FDX for fdx behaviour.

# 16-session-resume - Session resume

- **Reference artifacts:** interactions/lifecycle/15-continue-first-screen.txt,16-resume-picker.txt
- **fdx artifacts:** tests/test_recovery.c, test_sessions.c (headless); no TUI capture
- **Dimensions:** 100x32 unless a capture name says otherwise; reference also at 80x24, 60x20, 40x16, 120x40, 160x48.
- **Interaction sequence / observations:** Claude --continue restores, --resume opens a picker. fdx reattaches via fdx session attach; no PTY comparison captured.
- **Verification result:** PARTIAL - runtime verified by tests

Evidence tags: OBSERVED in the running reference; UNKNOWN where noted; FDX for fdx behaviour.

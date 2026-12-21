# 01-launch - Launch from shell

- **Reference artifacts:** startup/01-launch-frames/ (20 frames @0.1s), interactions/lifecycle/notes.md section 1
- **fdx artifacts:** not re-captured this round; fdx uses the alternate screen per src/term.c
- **Dimensions:** 100x32 unless a capture name says otherwise; reference also at 80x24, 60x20, 40x16, 120x40, 160x48.
- **Interaction sequence / observations:** Claude clears to its UI 0.32-0.43 s after launch and enters the alternate screen. fdx enters the alternate screen too (term.c ?1049h) but no launch frame series was captured.
- **Verification result:** PARTIAL - reference observed, fdx launch frames missing

Evidence tags: OBSERVED in the running reference; UNKNOWN where noted; FDX for fdx behaviour.

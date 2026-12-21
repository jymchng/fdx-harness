#!/usr/bin/env python3
"""Side-by-side comparison of Claude Code and fdx tmux captures.

Every pair is a plain-text capture taken at identical terminal dimensions.
Writes research/comparisons/<group>/<name>.txt with both screens stacked
horizontally and a one-line provenance header.
"""
import os

ROOT = os.path.dirname(os.path.abspath(__file__))

# (group, name, claude capture, fdx capture, dimensions, note)
PAIRS = [
    ("startup", "startup-100x32",
     "claude-code/captures/07-agents-view-trusted-100x32.txt",
     "fdx/captures/18-hub-sectioned-100x32.txt", "100x32",
     "Claude agents view vs fdx Agents Hub"),
    ("startup", "startup-80x24",
     "claude-code/captures/17-agents-sections-80x24.txt",
     "fdx/captures/19-hub-80x24.txt", "80x24",
     "responsive: art kept, sections kept"),
    ("responsive", "hub-60x20",
     "claude-code/captures/17-agents-sections-60x20.txt",
     "fdx/captures/19-hub-60x20.txt", "60x20",
     "responsive: Claude drops the logo art below 70 cols"),
    ("responsive", "hub-40x16",
     "claude-code/captures/17-agents-sections-40x16.txt",
     "fdx/captures/19-hub-40x16.txt", "40x16",
     "responsive: sections and the logo are gone at this height"),
    ("menus", "slash-100x32",
     "claude-code/captures/09-agents-slash-100x32.txt",
     "fdx/captures/13-slash-fixed-100x32.txt", "100x32",
     "slash menu: marker, name column, description column"),
    ("menus", "slash-60x20",
     "claude-code/captures/19-agents-slash-60x20.txt",
     "fdx/captures/14-slash-60x20.txt", "60x20",
     "slash menu: wrapped selected description, overflow badge"),
    ("menus", "slash-40x16",
     "claude-code/captures/19-agents-slash-40x16.txt",
     "fdx/captures/14-slash-40x16.txt", "40x16",
     "slash menu at the narrowest captured width"),
    ("input", "input-framing-100x32",
     "claude-code/captures/07-agents-view-trusted-100x32.txt",
     "fdx/captures/13-slash-fixed-100x32.txt", "100x32",
     "input framing: rules above/below, hint row"),
    ("permissions", "trust-vs-approval-100x32",
     "claude-code/captures/05-agents-view-100x32.txt",
     "fdx/captures/20-approval-100x32.txt", "100x32",
     "Claude trust confirmation vs fdx permission card"),
    ("agents", "agents-view-100x32",
     "claude-code/captures/07-agents-view-trusted-100x32.txt",
     "fdx/captures/18-hub-sectioned-100x32.txt", "100x32",
     "background-agent management view vs Agents Hub"),
]


def read_lines(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read().split("\n")


def pad(lines, n):
    return lines + [""] * (n - len(lines))


def main():
    for group, name, cref, fref, dims, note in PAIRS:
        a = read_lines(cref)
        b = read_lines(fref)
        w = int(dims.split("x")[0])
        aw = max([len(x) for x in a] + [1])
        bw = max([len(x) for x in b] + [1])
        aw = max(aw, min(w, 40))
        lines = []
        lines.append("COMPARISON: %s   (%s)   %s" % (name, dims, note))
        lines.append("LEFT  = Claude Code v2.1.336  %s" % cref)
        lines.append("RIGHT = fdx                 %s" % fref)
        lines.append("")
        header_l = "CLAUDE CODE".ljust(aw)
        header_r = "FDX"
        lines.append(header_l + " │ " + header_r)
        lines.append("─" * aw + "─┼─" + "─" * bw)
        n = max(len(a), len(b))
        a = pad(a, n)
        b = pad(b, n)
        for la, lb in zip(a, b):
            lines.append(la.ljust(aw) + " │ " + lb)
        outdir = os.path.join(ROOT, "comparisons", group)
        os.makedirs(outdir, exist_ok=True)
        out = os.path.join(outdir, name + ".txt")
        with open(out, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        print("wrote", out)


if __name__ == "__main__":
    main()

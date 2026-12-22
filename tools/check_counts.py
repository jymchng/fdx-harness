#!/usr/bin/env python3
"""Check that the documented verification counts match the repository.

Single source of truth:
  suites      TESTS entries in the Makefile
  golden      tests/visual/golden/*.txt
  invariants  invs["..."] registrations in tests/visual_capture.py
  screens     golden + invariants

The live claims are scanned in README.md, docs/TESTING.md,
docs/ux/implementation-status.md and MANIFEST.txt. Dated verification logs
(docs/PHASE4.md, docs/ux/implementation-report.md) are historical records and
are intentionally not scanned. A line containing `counts:ignore` is skipped,
so a live document can keep an explicitly historical claim.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

CLAIM_FILES = [
    "README.md",
    "docs/TESTING.md",
    "docs/ux/implementation-status.md",
    "MANIFEST.txt",
]

# (label, regex with one numeric capture group)
CLAIM_PATTERNS = [
    ("suites", re.compile(r"\b(\d+)\s+(?:test\s+)?suites?\b", re.IGNORECASE)),
    ("suites", re.compile(r"\bTESTS\b[^\n]*?\((\d+)\s+entries\)")),
    ("golden", re.compile(r"\b(\d+)\s+golden\b", re.IGNORECASE)),
    ("invariants", re.compile(r"\b(\d+)\s+(?:live\s+)?invariants?\b", re.IGNORECASE)),
    ("screens", re.compile(r"\b(\d+)\s+screens?\b", re.IGNORECASE)),
    ("screens", re.compile(r"\ball\s+(\d+)\s+entries\b", re.IGNORECASE)),
]


def makefile_tests():
    """Return the TESTS entries from the Makefile, following continuations."""
    parts = []
    collecting = False
    for line in (ROOT / "Makefile").read_text().splitlines():
        if not collecting:
            match = re.match(r"^TESTS\s*=\s*(.*)$", line)
            if not match:
                continue
            collecting = True
            chunk = match.group(1)
        else:
            chunk = line
        chunk = chunk.split("#", 1)[0].strip()
        if chunk.endswith("\\"):
            parts.append(chunk[:-1])
        else:
            parts.append(chunk)
            break
    return [entry for part in parts for entry in part.split()]


def golden_screens():
    return sorted((ROOT / "tests" / "visual" / "golden").glob("*.txt"))


def invariant_screens():
    source = (ROOT / "tests" / "visual_capture.py").read_text()
    return re.findall(r'^\s*invs\["[^"]+"\]\s*=', source, re.MULTILINE)


def derive_counts():
    tests = makefile_tests()
    golden = golden_screens()
    invariants = invariant_screens()
    return {
        "suites": (len(tests), "Makefile TESTS"),
        "golden": (len(golden), "tests/visual/golden/*.txt"),
        "invariants": (len(invariants), "tests/visual_capture.py invs[...]"),
        "screens": (len(golden) + len(invariants), "golden + invariants"),
    }


def collect_claims():
    claims = []
    for name in CLAIM_FILES:
        path = ROOT / name
        for lineno, line in enumerate(path.read_text().splitlines(), start=1):
            if "counts:ignore" in line:
                continue
            for label, pattern in CLAIM_PATTERNS:
                for match in pattern.finditer(line):
                    claims.append(
                        {
                            "file": name,
                            "line": lineno,
                            "label": label,
                            "claimed": int(match.group(1)),
                            "text": match.group(0),
                        }
                    )
    return claims


def main():
    counts = derive_counts()
    claims = collect_claims()

    print("Derived counts")
    for label in ("suites", "golden", "invariants", "screens"):
        value, source = counts[label]
        print(f"  {label:<10} {value:>3}  {source}")

    print()
    print("Documented claims")
    print(f"  {'location':<44} {'label':<10} {'claim':>5} {'expected':>8}  status")
    failures = []
    for claim in claims:
        expected = counts[claim["label"]][0]
        ok = claim["claimed"] == expected
        status = "ok" if ok else "MISMATCH"
        if not ok:
            failures.append(claim)
        location = f"{claim['file']}:{claim['line']}"
        print(
            f"  {location:<44} {claim['label']:<10} {claim['claimed']:>5} "
            f"{expected:>8}  {status}"
        )

    print()
    if failures:
        print(f"{len(failures)} stale count(s):")
        for claim in failures:
            print(
                f"  {claim['file']}:{claim['line']}: {claim['label']} says "
                f"{claim['claimed']}, expected {counts[claim['label']][0]} "
                f"({claim['text']!r})"
            )
        return 1

    print(f"OK: {len(claims)} documented counts match the Makefile and visual harness.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

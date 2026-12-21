#!/usr/bin/env python3
"""Show two benchmark results side by side.

    python3 bench/compare.py build/bench_melonds.txt bench_01.txt

The last column is second / first, for lines that have a number in both.
"""

import re
import sys


def load(path):
    rows = {}
    with open(path, errors="replace") as f:
        for line in f:
            if not line.startswith("#") and len(line.split(None, 1)) == 2:
                name, value = line.split(None, 1)
                rows[name] = value.strip()
    # A run without "done" stopped early or lost its tail: do not trust it.
    if rows.get("done") != "yes":
        print(f"FAILED RUN: {path} has no 'done yes' line", file=sys.stderr)
    if "results.lost" in rows:
        print(f"FAILED RUN: {path} lost results ({rows['results.lost']})", file=sys.stderr)
    return rows


def number(value):
    m = re.match(r"-?\d+(\.\d+)?(?= |$)", value)
    return float(m.group()) if m else None


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    a, b = load(sys.argv[1]), load(sys.argv[2])
    print(f"{'':<20} {'first':>22} {'second':>22}   ratio")
    for name in list(a) + [n for n in b if n not in a]:
        x, y = a.get(name, "-"), b.get(name, "-")
        nx, ny = number(x), number(y)
        ratio = f"{ny / nx:7.2f}" if nx and ny is not None else ""
        print(f"{name:<20} {x:>22} {y:>22} {ratio}")


if __name__ == "__main__":
    main()

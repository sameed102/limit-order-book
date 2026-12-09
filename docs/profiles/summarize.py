#!/usr/bin/env python3
"""Aggregate the 'Sort by top of stack' section of a macOS `sample` report into coarse categories."""
import sys

CATS = [
    ("malloc/free/new/delete", ("xzm", "malloc", "_free", "operator new", "operator delete", "DYLD-STUB", "memset", "bzero", "deduplicated_symbol")),
    ("std::unordered_map (id index)", ("__hash",)),
    ("flat id table", ("IdTable",)),
    ("std::map rebalancing", ("__tree",)),
    ("engine + inlined benchmark code", ("OrderBook", "one_rep", "lob_bench", "???")),
]

def main(path):
    lines = open(path).read().split("\n")
    start = next(i for i, l in enumerate(lines) if l.startswith("Sort by top of stack"))
    tot, cat = 0, {}
    for l in lines[start + 1:]:
        parts = l.split()
        if not parts or not parts[-1].isdigit():
            continue
        n = int(parts[-1])
        key = "other (startup, timer, harness)"
        for name, needles in CATS:
            if any(x in l for x in needles):
                key = name
                break
        cat[key] = cat.get(key, 0) + n
        tot += n
    for k, v in sorted(cat.items(), key=lambda kv: -kv[1]):
        print(f"{100 * v / tot:5.1f}%  {v:6d}  {k}")

main(sys.argv[1])

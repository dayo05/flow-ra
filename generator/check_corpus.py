#!/usr/bin/env python3
"""Compare a corpus with the frozen one on design, not on random bytes."""
import argparse
import gzip
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_amd64_corpus as gen


def load(path):
    opener = gzip.open if str(path).endswith(".gz") else open
    with opener(path, "rt") as stream:
        return json.load(stream)


def compare(frozen, mine):
    problems = []
    if len(frozen) != len(mine):
        problems.append("function count %d vs %d" % (len(frozen), len(mine)))
    for a, b in zip(frozen, mine):
        if a["kernel"] != b["kernel"]:
            problems.append("name %s vs %s" % (a["kernel"], b["kernel"]))
        if a["dataset"] != b["dataset"]:
            problems.append("split %s vs %s" % (a["dataset"], b["dataset"]))
        ka = a.get("kind") or gen.classify(a["source"])
        kb = b.get("kind") or gen.classify(b["source"])
        if ka != kb:
            problems.append("template %s: %s vs %s" % (a["kernel"], ka, kb))
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("frozen")
    parser.add_argument("--generated", help="defaults to a fresh in-memory build")
    args = parser.parse_args()
    frozen = load(args.frozen)
    mine = load(args.generated) if args.generated else gen.build()
    problems = compare(frozen, mine)
    print("frozen %d, generated %d" % (len(frozen), len(mine)))
    if problems:
        print("MISMATCH %d" % len(problems))
        for line in problems[:10]:
            print("  " + line)
        return 1
    print("PASS: same design (count, splits, names, template per slot)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

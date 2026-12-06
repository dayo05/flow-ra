#!/usr/bin/env python3
"""Rebuild the AMD64 random corpus used for the 2,000-function comparison.

The original generator script was not kept, so this is a reimplementation that
reproduces the recorded design, not the original random byte stream.  What it
does reproduce: the function count and split, the ten template slots in their
recorded order, the 32-word read window, the 40-word write window, the control
words s[88..91] and the alias index s[92], the absence of main, and the
`void fNNNN(U *s)` signature.

Recommended use: compile the *frozen* corpus shipped in
`flow-direct/verification/amd64-cases.json.gz` (it carries each function's C
source, so it is byte-exact).  Use this script when you need a fresh corpus
with the same shape, for example to check that the allocator's behaviour does
not depend on one particular sample.

    python3 gen_amd64_corpus.py                    # print one sample function
    python3 gen_amd64_corpus.py --out corpus.json.gz
    python3 gen_amd64_corpus.py --stats corpus.json.gz
    python3 gen_amd64_corpus.py --emit-c all.c     # single translation unit
"""
import argparse
import collections
import gzip
import json
import random
import re

SEED = 2987936247
PER_SPLIT = 1000
READ_WINDOW = 32
WRITE_LO, WRITE_HI = 48, 88
SLOTS = ["pq", "alias", "u", "loopgate", "pq", "switch",
         "loopconst", "dag", "window", "idx"]

PROLOGUE = ('typedef unsigned int U;\n'
            '_Static_assert(sizeof(U)==4,"32-bit words");\n')


def odd(rng):
    """Six-to-ten digit odd constant, as in the frozen sources."""
    return (rng.getrandbits(32) & 0x7FFFFFFF) | 1


def write_slot(rng):
    return rng.randrange(WRITE_LO, WRITE_HI)


def read_slot(rng):
    return rng.randrange(READ_WINDOW)


def trip(rng):
    return rng.randrange(7, 25)


def binop(rng, weighted=("+", "-", "*")):
    return rng.choice(weighted)


# ---------------------------------------------------------------- templates

def t_pq(rng):
    """if/else arm that defines p and q, then straight-line stores."""
    n = rng.choice([4, 5, 5, 6, 6, 7, 7, 8, 8, 9])
    x = [read_slot(rng) for _ in range(n)]
    lines = ["    U x%d = s[%du];" % (k, v) for k, v in enumerate(x)]
    lines += ["    U p = 0u;", "    U q = 0u;"]
    if rng.getrandbits(1):
        lines += ["    if ((s[88u] & 1u)) {",
                  "        p = (%s);" % _term(rng, x),
                  "        q = (%s);" % _term(rng, x),
                  "        s[%du] = (p %s q);" % (write_slot(rng), binop(rng)),
                  "    } else {",
                  "        p = (%s);" % _term(rng, x),
                  "        q = (%s);" % _term(rng, x),
                  "        s[%du] = (p %s q);" % (write_slot(rng), binop(rng)),
                  "    }"]
    else:
        lines += ["    if ((s[88u] & 1u)) {",
                  "        if ((s[89u] & 1u)) {",
                  "            p = (%s);" % _term(rng, x),
                  "            q = (%s);" % _term(rng, x),
                  "            s[%du] = (%s);" % (write_slot(rng), _term(rng, x)),
                  "        } else {",
                  "            p = (%s);" % _term(rng, x),
                  "            q = (%s);" % _term(rng, x),
                  "            s[%du] = (%s);" % (write_slot(rng), _term(rng, x)),
                  "        }",
                  "    } else {",
                  "        if ((s[89u] & 1u)) {",
                  "            p = (%s);" % _term(rng, x),
                  "            q = (%s);" % _term(rng, x),
                  "            s[%du] = (%s);" % (write_slot(rng), _term(rng, x)),
                  "        } else {",
                  "            p = (%s);" % _term(rng, x),
                  "            q = (%s);" % _term(rng, x),
                  "            s[%du] = (%s);" % (write_slot(rng), _term(rng, x)),
                  "        }",
                  "    }"]
    for _ in range(rng.randrange(2, 6)):
        a, b, c = (rng.randrange(n) for _ in range(3))
        form = rng.randrange(3)
        if form == 0:
            lines.append("    s[%du] = (p %s (q * x%d));" % (write_slot(rng), binop(rng), a))
        elif form == 1:
            lines.append("    s[%du] = ((q * p) %s x%d);" % (write_slot(rng), binop(rng), a))
        else:
            lines.append("    s[%du] = (x%d %s (x%d * x%d));" % (write_slot(rng), a, binop(rng), b, c))
    return "\n".join(lines) + "\n"



def finish(body, rng):
    """Make every declared value observable so the load actually creates pressure."""
    lines = body.rstrip("\n").split("\n")
    declared = []
    for line in lines:
        m = re.match(r"    U (x\d+) = s\[", line)
        if m:
            declared.append(m.group(1))
    used = set()
    for line in lines:
        if re.match(r"    U x\d+ = s\[", line):
            continue
        used.update(re.findall(r"\bx\d+\b", line))
    spare = [name for name in declared if name not in used]
    if spare:
        extra = []
        for k in range(0, len(spare) - 1, 2):
            extra.append("    s[%du] = (%s %s %s);" % (
                write_slot(rng), spare[k], binop(rng), spare[k + 1]))
        if len(spare) % 2:
            extra.append("    s[%du] = (%s + 1u);" % (write_slot(rng), spare[-1]))
        lines += extra
    for name in ("p", "q"):
        if not re.search(r"    U %s = 0u;" % name, "\n".join(lines)):
            continue
        used_pq = any(re.search(r"\b%s\b" % name, line)
                      for line in lines if line.startswith("    s["))
        if not used_pq:
            lines.append("    s[%du] = (%s + 1u);" % (write_slot(rng), name))
    return "\n".join(lines) + "\n"

def _term(rng, x):
    a, b = rng.randrange(len(x)), rng.randrange(len(x))
    return "x%d %s x%d" % (a, binop(rng), b)


def t_alias(rng):
    """Store through a data-dependent index, then a straight-line tail."""
    n = rng.randrange(4, 11)
    x = [read_slot(rng) for _ in range(n)]
    lines = ["    U x%d = s[%du];" % (k, v) for k, v in enumerate(x)]
    lines += ["    if ((s[88u] & 1u)) {",
              "        s[(s[92u] & 31u)] = (x%d %s x%d);" % (
                  rng.randrange(n), binop(rng), rng.randrange(n)),
              "    }"]
    for _ in range(n - 1):
        a, b, c = (rng.randrange(n) for _ in range(3))
        lines.append("    s[%du] = (x%d %s (x%d %s x%d));" % (
            write_slot(rng), a, binop(rng), b, binop(rng), c))
    return "\n".join(lines) + "\n"


def t_u(rng):
    """One hot value reused by every store, plus a folded branch."""
    n = rng.randrange(17, 33)
    x = [read_slot(rng) for _ in range(n)]
    u = rng.randrange(32, 40)
    lines = ["    U x%d = s[%du];" % (k, v) for k, v in enumerate(x)]
    lines += ["    U u = s[%du];" % u, "    U j = (s[92u] & 31u);",
              "    if ((s[88u] & 1u)) {",
              "        s[j] = (u + s[40u]);",
              "        s[83u] = (u + s[42u]);",
              "    } else {",
              "        s[j] = (u + s[41u]);",
              "        s[85u] = (u + s[43u]);",
              "    }"]
    for k in range(n):
        lines.append("    s[%du] = (x%d %s (x%d * u));" % (
            write_slot(rng), k, binop(rng), (k + rng.randrange(1, n)) % n))
    return "\n".join(lines) + "\n"


def t_loopgate(rng):
    """Data-dependent trip count from s[90]."""
    x, y = write_slot(rng), write_slot(rng)
    const = rng.randrange(3, 34, 2)
    mask = rng.choice([3, 7, 15])
    load = rng.randrange(0, 24)
    store = rng.randrange(48, 60)
    return ("    U x = s[%du];\n    U y = s[%du];\n"
            "    for (U i=0; i < (s[90u] & %du); ++i) {\n"
            "        x = ((x * %du) %s s[(%du + i)]);\n"
            "        s[(%du + i)] = x;\n    }\n"
            "    s[%du] = x;\n    s[%du] = (x %s y);\n") % (
        x, y, mask, const, binop(rng, ("^", "+")), load, store,
        write_slot(rng), write_slot(rng), binop(rng))


def t_switch(rng):
    """Four-way switch that defines p and q in every arm."""
    n = rng.randrange(4, 10)
    x = [read_slot(rng) for _ in range(n)]
    lines = ["    U x%d = s[%du];" % (k, v) for k, v in enumerate(x)]
    lines += ["    U p = 0u;", "    U q = 0u;", "    switch ((s[91u] & 3u)) {"]
    for case in range(4):
        lines += ["    case %du:" % case,
                  "        p = (%s);" % _term(rng, x),
                  "        q = (p %s x%d);" % (binop(rng), rng.randrange(n)),
                  "        s[%du] = (%s);" % (write_slot(rng), _term(rng, x)),
                  "        break;"]
    lines += ["    }",
              "    s[%du] = (p %s q);" % (write_slot(rng), binop(rng)),
              "    s[%du] = (q + (%s));" % (write_slot(rng), _term(rng, x))]
    return "\n".join(lines) + "\n"


def t_loopconst(rng):
    """Constant-trip loop over four contiguous windows."""
    n = rng.choice([4, 8, 12, 16])
    dst = rng.randrange(48, 78)
    order = [0, 16, 32, 48]
    rng.shuffle(order)
    a, b, c, d = order
    return ("    for (U i=0; i < %du; ++i) {\n"
            "        s[(%du + i)] = ((s[(%du + i)] * s[(%du + i)]) %s "
            "(s[(%du + i)] %s s[(%du + i)]));\n"
            "    }\n") % (n, dst, a, b, binop(rng, ("+", "-", "^", "|", "&")),
                         c, binop(rng, ("&", "|", "^")), d)


def t_dag(rng):
    """DAG of temporaries, one store per temporary."""
    depth = rng.randrange(8, 23)
    m = rng.randrange(8, 9)
    x = [read_slot(rng) for _ in range(m)]
    lines = ["    U x%d = s[%du];" % (k, v) for k, v in enumerate(x)]
    for k in range(depth):
        a = _pick(rng, k, m, "x")
        b = _pick(rng, k, m, "x")
        lines.append("    U t%d = (%s %s %s);" % (k, a, binop(rng, ("+", "-", "|", "&", "^", "*")), b))
    for k in range(depth):
        lines.append("    s[%du] = t%d;" % (write_slot(rng), k))
    return "\n".join(lines) + "\n"


def _pick(rng, k, m, prefix):
    if k and rng.getrandbits(1):
        return "t%d" % rng.randrange(k)
    return "x%d" % rng.randrange(m)


def t_window(rng):
    """Sliding-window recurrence over the write window."""
    width = rng.randrange(4, 15)
    base = rng.randrange(48, 60)
    stagger = rng.randrange(0, 18)
    m1, m2 = rng.randrange(0, 18), rng.randrange(34, 40)
    tail = rng.randrange(4, 12)
    lines = []
    for k in range(width):
        lines.append(
            "    s[%du] = ((((s[%du] + s[%du]) - (s[%du] * s[%du])) - (s[%du] * s[%du])) + s[%du]);" % (
                base + k, base + k,
                6 + (k + stagger) % 18, 11 + (k + stagger) % 18, m1,
                9 + (k + tail) % 18, m2, 6 + (k + tail) % 18))
    return "\n".join(lines) + "\n"


def t_idx(rng):
    """Computed indices, one pair per statement."""
    n = rng.randrange(3, 10)
    x = [read_slot(rng) for _ in range(4)]
    lines = ["    U x%d = s[%du];" % (k, v) for k, v in enumerate(x)]
    for k in range(n):
        lines.append("    U ix%d = ((x%d ^ s[%du]) & 31u);" % (k, k % 4, 40 + 2 * k))
        lines.append("    U iy%d = ((x%d + s[%du]) & 31u);" % (k, (k + 1) % 4, 41 + 2 * k))
        lines.append("    s[ix%d] = (s[iy%d] %s x%d);" % (k, k, binop(rng, ("^", "+", "-")), (k + 2) % 4))
        lines.append("    s[%du] = (s[ix%d] + s[iy%d]);" % (48 + k, k, k))
    return "\n".join(lines) + "\n"


BUILDERS = {"pq": t_pq, "alias": t_alias, "u": t_u, "loopgate": t_loopgate,
            "switch": t_switch, "loopconst": t_loopconst, "dag": t_dag,
            "window": t_window, "idx": t_idx}


def function(name, kind, rng):
    body = finish(BUILDERS[kind](rng), rng)
    source = (PROLOGUE + "__attribute__((noinline)) void %s(U *s) {\n" % name
              + body + "}\n")
    return {"dataset": None, "kernel": name, "kind": kind, "source": source}


def build(seed=SEED, per_split=PER_SPLIT):
    rng = random.Random(seed)
    out = []
    for dataset in ("holdout", "training"):
        for i in range(per_split):
            name = "f%04d" % i
            item = function(name, SLOTS[i % len(SLOTS)], rng)
            item["dataset"] = dataset
            out.append(item)
    return out


# ---------------------------------------------------------------- reporting

def classify(source):
    if "U ix0" in source:
        return "idx"
    if "U t0 = " in source:
        return "dag"
    if "switch (" in source:
        return "switch"
    if "U p = 0u;" in source:
        return "pq"
    if re.search(r"for \(U i=0; i < \d+u; \+\+i\) \{\n        s\[", source):
        return "loopconst"
    if "for (U i=0; i < (" in source:
        return "loopgate"
    if "U u = s[" in source:
        return "u"
    if "s[(s[92u] & 31u)]" in source:
        return "alias"
    return "window"


def stats(corpus):
    counts = collections.Counter(item.get("kind") or classify(item["source"]) for item in corpus)
    splits = collections.Counter(item["dataset"] for item in corpus)
    loads = []
    stores = []
    for item in corpus:
        src = item["source"]
        loads.append(len(re.findall(r"^    U x\d+ = s\[", src, re.M)))
        stores.append(len(re.findall(r"^    s\[[^\]]*\] = ", src, re.M)))
    print("functions   %d" % len(corpus))
    print("splits      %s" % dict(splits))
    print("templates   %s" % dict(counts))
    print("reads       min %d  max %d" % (min(loads), max(loads)))
    print("stores      min %d  max %d" % (min(stores), max(stores)))
    print("has main    %d" % sum("main(" in item["source"] for item in corpus))


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", help="write the corpus as JSON (gzip if it ends in .gz)")
    parser.add_argument("--stats", help="report the shape of an existing corpus")
    parser.add_argument("--emit-c", help="write every function into one C file")
    parser.add_argument("--seed", type=int, default=SEED)
    args = parser.parse_args()

    if args.stats:
        opener = gzip.open if args.stats.endswith(".gz") else open
        with opener(args.stats, "rt") as stream:
            stats(json.load(stream))
        return

    corpus = build(args.seed)

    if args.emit_c:
        parts = ['#include <stdint.h>\ntypedef uint32_t U;\n',
                 'extern U adjust(U);\n']
        for item in corpus:
            body = item["source"].split("\n", 2)[2].rstrip()
            # Both splits reuse f0000..f0999, so prefix the symbol to keep one TU valid.
            name = "%s_%s" % (item["dataset"][:4], item["kernel"])
            body = re.sub(r"void f\d{4}\(U \*s\)", "void %s(U *s)" % name, body)
            parts.append(body + "\n")
        with open(args.emit_c, "w") as stream:
            stream.write("\n".join(parts))
        print("wrote %s (%d functions)" % (args.emit_c, len(corpus)))
        return

    if args.out:
        opener = gzip.open if args.out.endswith(".gz") else open
        with opener(args.out, "wt") as stream:
            json.dump(corpus, stream)
        print("wrote %s (%d functions)" % (args.out, len(corpus)))
        return

    print(corpus[0]["source"])


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Compile a generated corpus with Greedy and Flow, and compare the objects.

This is a smoke test that the corpus actually reaches the allocator: if every
object were identical, the functions would be too small to create pressure.
"""
import argparse
import gzip
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import gen_amd64_corpus as gen


def object_hashes(source_text, llvm, flow_root, workdir):
    src = workdir / "f.c"
    src.write_text(source_text)
    ir = workdir / "m.ll"
    subprocess.run([str(llvm / "bin/clang"), "-x", "c", "-target", "x86_64-unknown-linux-gnu",
                    "-march=x86-64-v3", "-fomit-frame-pointer", "-ffreestanding",
                    "-ffunction-sections", "-fdata-sections", "-O3", "-S", "-emit-llvm",
                    str(src), "-o", str(ir)], check=True, capture_output=True)
    greedy = workdir / "g.o"
    subprocess.run([str(llvm / "bin/llc"), "-O3", "-verify-machineinstrs", "-function-sections",
                    "-data-sections", "-mcpu=x86-64-v3", "-regalloc=greedy", "-filetype=obj",
                    str(ir), "-o", str(greedy)], check=True, capture_output=True)
    flow = workdir / "f.o"
    env = {**os.environ, "LLVM_PREFIX": str(llvm)}
    subprocess.run(["sh", str(flow_root / "compile.sh"), str(src), "amd64", "-o", str(flow)],
                   check=True, capture_output=True, env=env)
    return greedy.read_bytes(), flow.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--llvm", required=True)
    parser.add_argument("--flow-root", required=True)
    parser.add_argument("--corpus", help="defaults to a fresh in-memory build")
    parser.add_argument("--limit", type=int, default=200)
    parser.add_argument("--out", default="exercise.json")
    args = parser.parse_args()

    llvm, flow_root = Path(args.llvm), Path(args.flow_root)
    if args.corpus:
        opener = gzip.open if args.corpus.endswith(".gz") else open
        with opener(args.corpus, "rt") as stream:
            corpus = json.load(stream)
    else:
        corpus = gen.build()
    corpus = corpus[: args.limit]

    rows, same, diff, fail = [], 0, 0, 0
    for item in corpus:
        with tempfile.TemporaryDirectory(prefix="corpus-") as tmp:
            try:
                g, f = object_hashes(item["source"], llvm, flow_root, Path(tmp))
            except subprocess.CalledProcessError as error:
                fail += 1
                rows.append({"kernel": item["kernel"], "error": str(error)[:200]})
                continue
        equal = g == f
        same += equal
        diff += (not equal)
        rows.append({"kernel": item["kernel"], "dataset": item["dataset"],
                     "same_object": equal, "bytes": len(g)})

    summary = {"checked": len(corpus), "same_object": same, "different_object": diff, "failed": fail}
    Path(args.out).write_text(json.dumps({"summary": summary, "rows": rows}, indent=1))
    print(json.dumps(summary))


if __name__ == "__main__":
    main()

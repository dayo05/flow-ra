#!/usr/bin/env python3
"""Rebuild a frozen allocator's fixtures and compare them with recorded objects."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


def verify(root, quick, jobs):
    fixtures = root / "verification"
    with gzip.open(fixtures / "amd64-cases.json.gz", "rt") as stream:
        cases = json.load(stream)
    if len(cases) != 2000:
        raise ValueError("Incomplete AMD64 verification corpus")
    with (fixtures / "kernels.csv").open(newline="") as stream:
        kernels = list(csv.DictReader(stream))
    if quick:
        samples = {("training", "f0568"), ("holdout", "f0002"), ("holdout", "f0118")}
        cases = [case for case in cases if (case["dataset"], case["kernel"]) in samples]

    def check(source, target, expected, work):
        output = work / "fixture.o"
        command = ["sh", root / "compile.sh", source, target, "-o", output]
        result = subprocess.run(command, capture_output=True, text=True, timeout=180)
        if result.returncode:
            raise RuntimeError(f"{source.name} ({target})\n{result.stderr or result.stdout}")
        actual = hashlib.sha256(output.read_bytes()).hexdigest()
        if actual != expected:
            raise ValueError(f"{source.name} ({target}): expected {expected}, got {actual}")

    def check_case(case):
        with tempfile.TemporaryDirectory(prefix="flow-check-") as tmp:
            work = Path(tmp)
            source = work / f'{case["kernel"]}.c'
            source.write_text(case["source"])
            check(source, "amd64", case["elf_sha256"], work)

    # These calls also build each required host plugin before launching the batch.
    with tempfile.TemporaryDirectory(prefix="flow-check-") as tmp:
        for kernel in kernels:
            check(fixtures / "fixtures" / kernel["source"], kernel["target"],
                  kernel["elf_sha256"], Path(tmp))
    with ThreadPoolExecutor(jobs) as pool:
        for _ in pool.map(check_case, cases):
            pass
    print(f"PASS: {len(kernels)} kernel modules and {len(cases)} AMD64 objects match the recorded hashes")


def main():
    location = Path(__file__).resolve().parent
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("variant", nargs="?", help="direct, flow-direct, or a frozen folder")
    p.add_argument("--quick", action="store_true", help="check the kernels and three AMD64 functions")
    p.add_argument("--all", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--jobs", type=int, default=min(os.cpu_count() or 1, 8))
    args = p.parse_args()
    variant = "flow-direct" if args.variant == "direct" else args.variant
    if variant is None:
        root = location if (location / "compile.sh").is_file() else location / "flow-direct"
    else:
        root = Path(variant).expanduser()
        if not (root / "compile.sh").is_file():
            root = location if variant == location.name else location / variant
    if not (root / "compile.sh").is_file() or not (root / "verification/kernels.csv").is_file():
        p.error(f"snapshot not found at {root}; specify flow-direct or a frozen folder")
    if args.jobs < 1 or (args.quick and args.all):
        p.error("use a positive job count and select one verification mode")
    verify(root.resolve(), args.quick, args.jobs)


if __name__ == "__main__":
    main()

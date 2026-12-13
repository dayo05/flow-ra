"""Validate the frozen files, helper fingerprints and board configuration offline.

No builds, board access, subprocesses or custom cycle calculations.
Use ../ra report RUN_ID in driver/ for official replay of a measurement.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "reproduction"


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def sha(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def main():
    files = json.loads((HERE / "files.json").read_text())
    for rel, expected in files.items():
        path = ROOT / rel
        require(path.resolve().is_relative_to(ROOT), f"Path leaves checkout: {rel}")
        require(path.is_file() or path.is_symlink(), f"Missing {rel}")
        if path.is_symlink():
            require(path.exists(), f"Broken link: {rel}")
            actual = ["link", os.readlink(path)]
        else:
            actual = ["executable" if path.stat().st_mode & 0o111 else "file", sha(path)]
        require(actual == expected, f"Content or mode differs: {rel}")
    print(f"Verified {len(files):,} files and links")

    sys.path.insert(0, str(ROOT / "tools"))
    import ra
    import protocol

    require(ra.ROOT == ROOT and protocol.ROOT == ROOT, "Wrong RA helper path")
    info = json.loads((HERE / "freeze.json").read_text())
    driver = ROOT / "driver"
    revision = ra.tree_hash(ra.driver_files(driver), driver)
    require(revision == info["driver"], "Driver fingerprint differs")
    require(protocol.verify() == info["protocol"], "Protocol fingerprint differs")
    print("Driver", revision)
    print("Measurement protocol", info["protocol"])

    sdk = ROOT / "research/work/toolchains/llvm-nightly-sdk"
    require(ra.SDK == sdk, "Another SDK is shadowing the frozen SDK")
    require(info["llvm"] in (sdk / "include/llvm/Support/VCSRevision.h").read_text(),
            "LLVM revision differs")
    llc = sha(sdk / "bin/llc")
    lib = sha(sdk / "lib/libLLVM.dylib")
    plugin = sha(HERE / "flow.dylib")
    debug = ROOT / "research/work/ra-publication/ra-mcu-nightly/esp32c6/openocd-esp32"
    scripts = debug / "share/openocd/scripts"
    c6_tcl = ra.tree_hash((p for p in scripts.rglob("*")
                          if p.is_file() and p.suffix in (".cfg", ".tcl")), scripts)
    presets = json.loads((driver / "presets.json").read_text())
    require(set(presets) == {"h533", "c6"}, "Unexpected board set")
    require((len(presets["h533"]), len(presets["c6"])) == (36, 27), "Preset length differs")
    host = json.loads((HERE / "host-tools.json").read_text())
    full = set()
    for group in ("full", "repeats"):
        for run in info["runs"][group]:
            meta = json.loads((ROOT / "results" / run / "run.json").read_text())
            board, suite = meta["board"], meta["suite"]
            require(meta["command"] == "eval" and meta["status"] == "complete", run)
            require(meta["driver"] == revision and meta["protocol"] == info["protocol"], run)
            require(meta["plugin"] == plugin and meta["preset"] == ra.BOARDS[board], run)
            require(meta["allocator_options"] == presets[board], f"Preset mismatch: {run}")
            require(not any(meta[name] for name in ("flow_options", "llc_options", "clang_options")),
                    f"Found an override: {run}")
            measurement = meta["measurement"]
            require(measurement["llc"] == llc and measurement["libllvm"] == lib, run)
            if board == "c6":
                require(sha(debug / "bin/openocd") == measurement["openocd"], run)
                require(c6_tcl == measurement["scripts"], run)
            else:
                require(measurement["openocd"] == host["/usr/local/bin/openocd"]["sha256"], run)
            if group == "full":
                require((board, suite) not in full, f"Duplicate suite: {run}")
                full.add((board, suite))
                expected = {"beebs": 80, "tacle": 49 if board == "h533" else 50, "embench": 19}
                require(len(set(meta["cases"])) == len(meta["cases"]) == expected[suite], run)
                if suite == "tacle":
                    require(("mpeg2" in meta["cases"]) == (board == "c6"), run)
    require(full == {(board, suite) for board in presets for suite in ra.SUITES}, "Missing suite")
    for ids in info["runs"].values():
        for run in ids:
            require((HERE / "reports" / f"{run}.json").is_file(), run)
            require((ROOT / "results" / run / "run.json").is_file(), run)
    print("Matched the LLVM tools, Flow plugin and both presets to six full runs and six repeats.")
    print("Run ../ra report RUN_ID from driver/ to check the original board samples.")


if __name__ == "__main__":
    main()

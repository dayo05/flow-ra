#!/usr/bin/env python3
"""Compile a freestanding C file to Greedy and Flow objects from the same IR.

    python3 compile.py h533 kernels/kernels.c
    python3 compile.py c6 path/to/source.c -I path/to/headers
    python3 compile.py cortex-m33 --dry-run

This standalone compiler does no linking, board access or timing. Use the
project's tools/ra-agent for the benchmark harness and hardware evaluations.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent
ALIASES = {"h533": "h533", "cortex-m33": "h533", "stm32h533": "h533",
           "c6": "c6", "esp32c6": "c6", "esp32-c6": "c6"}
TARGETS = {
    "h533": (["-target", "thumbv8m.main-none-eabi", "-mcpu=cortex-m33",
              "-mthumb", "-mfloat-abi=soft"], ["-mcpu=cortex-m33"]),
    "c6": (["-target", "riscv32-unknown-elf", "-march=rv32imac_zicsr_zifencei",
            "-mabi=ilp32"], ["-mattr=+m,+a,+c,+zicsr,+zifencei", "-target-abi=ilp32"]),
}


def commands(board, source, sdk, preset, includes, defines):
    """Keep the frontend and backend common to both allocators."""
    front, back = TARGETS[board]
    clang = [str(sdk / "bin/clang"), "-x", "c", *front, "-O3", "-ffreestanding",
             "-fomit-frame-pointer", "-ffunction-sections", "-fdata-sections", "-DNDEBUG"]
    for directory in includes:
        clang.extend(["-I", str(directory.resolve())])
    clang.extend("-D" + definition for definition in defines)
    stem = source.stem
    # Prefix the input to llc so leading '-' or '@' in a filename stays literal.
    ir = "./" + stem + ".ll"
    llc = [str(sdk / "bin/llc"), "-O3", *back, "-verify-machineinstrs",
           "-function-sections", "-data-sections"]
    return {
        "clang": [*clang, "-S", "-emit-llvm", str(source), "-o", ir],
        "greedy": [*llc, "-regalloc=greedy", "-filetype=obj", ir, "-o", stem + "-greedy.o"],
        "flow": [*llc, "-regalloc=project-flow", *preset, "-filetype=obj", ir,
                 "-o", stem + "-flow.o"],
    }


def build(plan, outdir, plugin):
    """Publish outputs only after both backends have succeeded."""
    env = os.environ.copy()
    env.pop("DYLD_INSERT_LIBRARIES", None)
    env.pop("LD_PRELOAD", None)
    env["DYLD_FALLBACK_LIBRARY_PATH"] = "/opt/homebrew/opt/zstd/lib"
    outdir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=outdir, prefix=".compile-") as temp:
        work = Path(temp)
        for step, argv in plan.items():
            child = env.copy()
            if step == "flow":
                child["DYLD_INSERT_LIBRARIES"] = str(plugin)
            subprocess.run(argv, cwd=work, env=child, check=True)
            product = work / argv[-1]
            if not product.is_file() or not product.stat().st_size:
                raise RuntimeError(f"{step} did not produce {product.name}")
        for argv in plan.values():
            output = outdir / argv[-1]
            (work / argv[-1]).replace(output)
            print("built", output)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("target", choices=sorted(ALIASES), type=str.lower)
    parser.add_argument("source", nargs="?", type=Path, help="C input (default kernels/kernels.c)")
    parser.add_argument("--outdir", type=Path, help="default build/<board> in this checkout")
    parser.add_argument("--flow-root", type=Path, default=ROOT, help="root of the H533/C6 checkout")
    parser.add_argument("--llvm", type=Path, help="alternative LLVM SDK, requires --plugin")
    parser.add_argument("--plugin", type=Path, help="matching macOS Flow dylib, requires --llvm")
    parser.add_argument("-I", dest="includes", type=Path, action="append", default=[])
    parser.add_argument("-D", dest="defines", action="append", default=[])
    parser.add_argument("--dry-run", action="store_true", help="show commands as JSON, write no files")
    args = parser.parse_args(argv)
    if bool(args.llvm) != bool(args.plugin):
        parser.error("specify --llvm and --plugin together to keep the SDK and plugin compatible")
    board = ALIASES[args.target]
    root = args.flow_root.resolve()
    source = (args.source or root / "kernels/kernels.c").resolve()
    sdk = (args.llvm or root / "research/work/toolchains/llvm-nightly-sdk").resolve()
    plugin = (args.plugin or root / "reproduction/flow.dylib").resolve()
    outdir = (args.outdir or root / "build" / board).resolve()
    if not source.is_file() or source.suffix != ".c":
        parser.error(f"expected an existing .c input file, got {source}")
    for path in (sdk / "bin/clang", sdk / "bin/llc", plugin):
        if not path.is_file():
            parser.error(f"missing compiler component {path}")
    try:
        preset = json.loads((root / "driver/presets.json").read_text())[board]
        if not isinstance(preset, list) or not preset or not all(
                isinstance(flag, str) and flag.startswith("-flow-ra-") for flag in preset):
            raise ValueError(f"invalid Flow settings for {board}")
        plan = commands(board, source, sdk, preset, args.includes, args.defines)
        if args.dry_run:
            print(json.dumps(dict(board=board, outdir=str(outdir), plugin=str(plugin),
                                  commands=plan), indent=2))
            return 0
        if sys.platform != "darwin" or (not args.llvm and platform.machine() != "arm64"):
            parser.error("the bundled compiler and plugin require Apple silicon macOS")
        build(plan, outdir, plugin)
    except subprocess.CalledProcessError as error:
        print(f"{error.cmd[0]} exited with status {error.returncode}", file=sys.stderr)
        return error.returncode if error.returncode > 0 else 1
    except (OSError, RuntimeError, ValueError, KeyError, TypeError) as error:
        print(f"compile.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Build Greedy and Flow versions of a kernel file, then benchmark both.

On the Arduino Uno the script also builds LLVM's own PBQP allocator from the
same IR, so the three allocators can be compared on the same kernel.

    python3 compile.py apple-m1 kernels/kernels.c
    python3 compile.py amd64    kernels/kernels.c
    python3 compile.py cortex-m33 kernels/kernels.c --openocd-board st_nucleo_h5
    python3 compile.py esp32c6   kernels/kernels.c --openocd-board esp32c6-builtin
    python3 compile.py uno       kernels/kernels.c --port /dev/cu.usbmodem21101

Two objects are produced from the same C source and the same LLVM IR, differing
only in the register allocator: Greedy is LLVM's own allocator, Flow is the
plugin described in the report. When the requested target matches the machine
running the script, the driver also links both against a small harness and
reports per-kernel timings. Otherwise it stops after building the objects and
prints how to run them on the real device, so the same entry point works on
Windows (amd64), macOS (apple-m1), and a cross toolchain.

All code generation happens in LLVM. This script only orchestrates processes,
parses output and prints numbers.
"""
from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_SOURCE = HERE / "kernels" / "kernels.c"
HARNESS = HERE / "harness" / "host_main.c"
BENCH = HERE / "harness" / "bench.c"
KERNELS = ("matmul", "wht", "branch", "fir")

# Mirrors native/tools/flow-native-compile.cpp so the Greedy build and the
# Flow build receive identical code-generation flags.
TARGETS = {
    "amd64": {
        "host_family": "x86_64",
        "triple": "x86_64-unknown-linux-gnu",
        "clang": ["-march=x86-64-v3", "-fomit-frame-pointer"],
        "llc": ["-mcpu=x86-64-v3"],
        "run": "native",
    },
    "apple-m1": {
        "host_family": "arm64",
        "triple": "arm64-apple-macos11",
        "clang": ["-mcpu=apple-m1"],
        "llc": ["-mcpu=apple-m1"],
        "run": "native",
    },
    "cortex-m33": {
        "host_family": "arm64",
        "triple": "thumbv8m.main-none-eabi",
        "clang": ["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft", "-fomit-frame-pointer"],
        "llc": ["-mcpu=cortex-m33"],
        "run": "openocd",
        "device": "arm",
        "profile": "h533",
        "openocd_board": "st_nucleo_h5",
        "default_port": None,
    },
    "esp32c6": {
        "host_family": "arm64",
        "triple": "riscv32-unknown-elf",
        "clang": ["-march=rv32imac_zicsr_zifencei", "-mabi=ilp32"],
        "llc": ["-mattr=+m,+a,+c,+zicsr,+zifencei", "-target-abi=ilp32"],
        "run": "openocd",
        "device": "riscv",
        "profile": "c6",
        "openocd_board": "esp32c6-builtin",
        "default_port": None,
    },
    "uno": {
        "host_family": "arm64",
        "triple": "avr",
        "clang": ["-mmcu=atmega328p"],
        "llc": ["-mcpu=atmega328p"],
        "run": "serial",
        "device": "avr",
        "default_port": "/dev/cu.usbmodem21101",
    },
}


def find_llvm(explicit: Path | None) -> Path:
    candidates = []
    if explicit:
        candidates.append(explicit)
    if os.environ.get("LLVM_PREFIX"):
        candidates.append(Path(os.environ["LLVM_PREFIX"]))
    candidates += [
        HERE.parents[2] / "work" / "toolchains" / "llvm-nightly-sdk",
        Path("/opt/homebrew/opt/llvm"),
        Path("/usr/local/opt/llvm"),
    ]
    for path in candidates:
        if (path / "bin" / "clang").is_file() and (path / "bin" / "llc").is_file():
            return path.resolve()
    raise SystemExit("Set LLVM_PREFIX to an LLVM 24.0.0git SDK containing clang and llc.")


def run(command, **kwargs):
    shown = " ".join(str(part) for part in command[:2])
    result = subprocess.run([str(part) for part in command], text=True, **kwargs)
    if result.returncode:
        detail = (result.stderr or result.stdout or "").strip()
        raise SystemExit(f"failed: {shown} ...\n{detail}")
    return result


def common_flags(target: str) -> list:
    flags = ["-O3", "-ffreestanding", "-ffunction-sections", "-fdata-sections"]
    if target.startswith("apple-"):
        sdk = run(["xcrun", "--sdk", "macosx", "--show-sdk-path"],
                  capture_output=True).stdout.strip()
        flags += ["-isysroot", sdk]
    return flags


def host_matches(target: str, spec: dict) -> bool:
    """True when binaries for this target can run on the current machine."""
    machine = platform.machine().lower()
    system = platform.system()
    family = "x86_64" if machine in ("x86_64", "amd64") else "arm64"
    if family != spec["host_family"]:
        return False
    if target.startswith("apple-"):
        return system == "Darwin"
    if target == "amd64":
        return system in ("Linux", "Windows", "Darwin")
    return False


@dataclass
class Build:
    target: str
    source: Path
    llvm: Path
    outdir: Path
    flow_root: Path | None
    iterations: int
    repeats: int
    measurements: list = field(default_factory=list)
    device: bool = False
    port: str | None = None
    board_cfg: Path | None = None
    openocd: Path | None = None


def emit_ir(build: Build) -> Path:
    spec = TARGETS[build.target]
    llvm, outdir = build.llvm, build.outdir
    outdir.mkdir(parents=True, exist_ok=True)
    ir = outdir / "kernels.ll"
    run([llvm / "bin" / "clang", "-x", "c", "-target", spec["triple"],
         *spec["clang"], *common_flags(build.target), "-S", "-emit-llvm",
         build.source, "-o", ir],
        capture_output=True)
    shutil.copyfile(ir, outdir / "kernels-greedy.ll")
    return ir


def build_objects(build: Build) -> dict:
    spec = TARGETS[build.target]
    llvm, outdir = build.llvm, build.outdir
    run([llvm / "bin" / "llc", "-O3", "-verify-machineinstrs",
         "-function-sections", "-data-sections", *spec["llc"],
         "-regalloc=greedy", "-filetype=obj", outdir / "kernels-greedy.ll",
         "-o", outdir / "kernels-greedy.o"], capture_output=True)

    if build.flow_root is None:
        raise SystemExit(
            "--flow-root is required: pass the flow-direct tree that contains compile.sh")
    # compile.sh is a POSIX wrapper. On Windows invoke the Python driver
    # directly so the same tree works without a shell.
    if shutil.which("sh"):
        command = ["sh", build.flow_root / "compile.sh", build.source,
                   build.target, "-o", outdir / "kernels-flow.o"]
    else:
        command = [sys.executable, build.flow_root / "driver", build.source,
                   build.target, "-o", outdir / "kernels-flow.o"]
    run(command, capture_output=True,
        env={**os.environ, "LLVM_PREFIX": str(llvm)})
    modes = ["greedy", "flow"]
    if build.target == "uno":
        # Same IR and backend flags; only the register allocator differs.
        run([llvm / "bin" / "llc", "-O3", "-verify-machineinstrs",
             "-function-sections", "-data-sections", *spec["llc"],
             "-regalloc=pbqp", "-filetype=obj", outdir / "kernels-greedy.ll",
             "-o", outdir / "kernels-pbqp.o"], capture_output=True)
        modes.insert(1, "pbqp")
    return {mode: outdir / f"kernels-{mode}.o" for mode in modes}


def link_and_bench(build: Build) -> None:
    spec = TARGETS[build.target]
    llvm, outdir = build.llvm, build.outdir
    binaries = {}
    for mode in ("greedy", "flow"):
        binary = outdir / f"{build.source.stem}-{mode}"
        link = [llvm / "bin" / "clang", "-O2", *common_flags(build.target),
                "-I", outdir, HARNESS]
        if build.target.startswith("apple-"):
            link += ["-target", spec["triple"], *spec["clang"]]
        elif build.target == "amd64":
            # Use the host default triple so the harness links against the
            # local C library; the kernel object keeps x86-64-v3 code. MSVC
            # cannot consume ELF objects, so Windows needs clang installed.
            link = [llvm / "bin" / "clang", "-O2", "-I", outdir, HARNESS,
                    outdir / f"kernels-{mode}.o", "-o", binary]
            if platform.system() == "Windows":
                link = [shutil.which("clang") or str(llvm / "bin" / "clang"),
                        "-O2", "-I", outdir, HARNESS,
                        outdir / f"kernels-{mode}.o", "-o", binary]
        link += [outdir / f"kernels-{mode}.o", "-o", binary, "-lm"]
        run(link, capture_output=True)
        binaries[mode] = binary
        print(f"built {binary}")

    for kernel in KERNELS:
        results = {}
        for mode, binary in binaries.items():
            samples, checksums = [], set()
            for _ in range(build.repeats):
                out = run([binary, kernel, str(build.iterations)],
                          capture_output=True).stdout
                row = [line.split() for line in out.splitlines()
                       if line.startswith("RESULT ")]
                if not row:
                    raise SystemExit(f"no RESULT line from {binary} for {kernel}")
                samples.append(int(row[0][2]))
                checksums.add(row[0][4])
            if len(checksums) != 1:
                raise SystemExit(f"{kernel}/{mode}: checksum not reproducible")
            results[mode] = (statistics.median(samples), checksums.pop())
        if results["greedy"][1] != results["flow"][1]:
            raise SystemExit(f"{kernel}: Greedy and Flow produce different results "
                             f"({results['greedy'][1]} vs {results['flow'][1]})")
        delta = 100.0 * (results["flow"][0] / results["greedy"][0] - 1.0)
        build.measurements.append({
            "target": build.target, "kernel": kernel,
            "greedy_ns": results["greedy"][0], "flow_ns": results["flow"][0],
            "delta_pct": delta, "checksum": results["greedy"][1]})
        print(f"  {kernel:8s} greedy {results['greedy'][0]/1e3:10.2f} us   "
              f"flow {results['flow'][0]/1e3:10.2f} us   {delta:+7.2f}%")


def spec_for(build: Build) -> dict:
    """TARGETS entry plus the keys device.py needs."""
    return {**TARGETS[build.target], "llvm": build.llvm,
            "compiler": TARGETS[build.target]}


def bench_device(build: Build, objects: dict, toolchain: Path | None = None) -> None:
    import device

    spec = spec_for(build)
    tools = {}
    if toolchain is not None:
        tools = {
            "toolchain": toolchain,
            "avr_ld": toolchain / "avr-binutils" / "bin" / "avr-ld",
            "arm_gcc": toolchain / "arm-none-eabi-gcc",
            "lld": toolchain / "ld.lld",
        }
    rows = {}
    for mode, kernel in objects.items():
        folder = build.outdir / mode
        print(f"flashing {mode} image from {kernel.name} ...")
        rows[mode] = device.measure(spec, build.target, mode, kernel, folder,
                                    port=build.port, board_cfg=build.board_cfg,
                                    openocd=build.openocd, tools=tools)
    for index, name in enumerate(KERNELS):
        greedy, flow = rows["greedy"][index], rows["flow"][index]
        modes = [mode for mode in ("pbqp", "flow") if mode in rows]
        for mode in modes:
            if greedy[1] != rows[mode][index][1]:
                raise SystemExit(f"{name}: Greedy and {mode} checksums differ "
                                 f"({greedy[1]:08x} vs {rows[mode][index][1]:08x}); "
                                 "not benchmarking")
        delta = 100.0 * (flow[0] / greedy[0] - 1.0) if greedy[0] else 0.0
        row = {"target": build.target, "kernel": name,
               "greedy_cycles": greedy[0], "flow_cycles": flow[0],
               "delta_pct": delta, "checksum": f"{greedy[1]:08x}"}
        unit = "cycles"
        line = (f"  {name:8s} greedy {greedy[0]:10d} {unit}")
        if "pbqp" in rows:
            pbqp = rows["pbqp"][index]
            pbqp_delta = 100.0 * (pbqp[0] / greedy[0] - 1.0) if greedy[0] else 0.0
            row["pbqp_cycles"] = pbqp[0]
            row["pbqp_delta_pct"] = pbqp_delta
            line += (f"   pbqp {pbqp[0]:10d} {unit} {pbqp_delta:+7.2f}%")
        line += f"   flow {flow[0]:10d} {unit} {delta:+7.2f}%"
        build.measurements.append(row)
        print(line)


def summarize(build: Build) -> None:
    if not build.measurements:
        return
    count = len(build.measurements)
    for key, label in (("delta_pct", "Flow"), ("pbqp_delta_pct", "PBQP")):
        if any(key not in row for row in build.measurements):
            continue
        product = 1.0
        for row in build.measurements:
            product *= 1.0 + row[key] / 100.0
        geomean = (product ** (1.0 / count) - 1.0) * 100.0
        print(f"\n{build.target}: geometric mean {label} vs Greedy {geomean:+.2f}% "
              f"over {count} kernels")


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("target", choices=sorted(TARGETS))
    parser.add_argument("source", nargs="?", type=Path, default=DEFAULT_SOURCE)
    parser.add_argument("--llvm", type=Path)
    parser.add_argument("--flow-root", type=Path,
                        help="flow-direct tree containing compile.sh")
    parser.add_argument("--outdir", type=Path,
                        help="output directory (default: build/<target>)")
    parser.add_argument("--iterations", type=int, default=200000)
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--json", type=Path, help="write measurements here")
    parser.add_argument("--device", action="store_true",
                        help="link a bare-metal image, flash it and measure on the board")
    parser.add_argument("--port", help="serial port for the Uno (e.g. /dev/cu.usbmodem21101)")
    parser.add_argument("--openocd-board", type=Path,
                        help="OpenOCD board config (default: st_nucleo_h5 / esp32c6-builtin)")
    parser.add_argument("--openocd", type=Path, help="path to an OpenOCD executable")
    parser.add_argument("--toolchain", type=Path,
                        help="directory holding arm-none-eabi-gcc, avr-ld and ld.lld")
    args = parser.parse_args()

    flow_root = args.flow_root
    if flow_root is None:
        local = HERE / "flow-direct"
        flow_root = local if (local / "compile.sh").is_file() else None

    outdir = args.outdir or (HERE / "build" / args.target)
    build = Build(target=args.target, source=args.source.resolve(),
                  llvm=find_llvm(args.llvm), outdir=outdir.resolve(),
                  flow_root=flow_root, iterations=args.iterations,
                  repeats=args.repeats, device=args.device, port=args.port,
                  board_cfg=args.openocd_board, openocd=args.openocd)

    emit_ir(build)
    objects = build_objects(build)
    print(f"built {objects['greedy']}\nbuilt {objects['flow']}")

    if args.device:
        bench_device(build, objects, args.toolchain)
        summarize(build)
    elif host_matches(args.target, TARGETS[args.target]):
        link_and_bench(build)
        summarize(build)
    elif args.target == "amd64" and platform.machine().lower() in ("arm64", "aarch64"):
        # An x86-64 ELF cannot run here, but the objects and how to link them
        # are still useful on a Windows/Linux x86-64 host.
        print(f"\n{args.target} objects built; they run only on x86-64 hosts.")
        for mode, obj in objects.items():
            print(f"  {mode:6s} {obj}")
    else:
        spec = TARGETS[args.target]
        print(f"\n{args.target} binaries cannot run on this host "
              f"({platform.system()} {platform.machine()}).")
        print("Objects for this target:")
        for mode, obj in objects.items():
            print(f"  {mode:6s} {obj}")
        if spec["run"] == "serial":
            print("Uno: add --device --port <serial port> to flash and measure "
                  "on the board.")
        elif spec["run"] == "openocd":
            print(f"{args.target}: add --device to link an image, flash it with "
                  "OpenOCD and read the cycle counters back.")
        else:
            print(f"{args.target} runs only on a {spec['host_family']} host of the "
                  "matching OS; copy the objects there and link them with the "
                  "harness, or run compile.py on that machine.")

    if args.json:
        args.json.write_text(json.dumps(build.measurements, indent=2) + "\n")
        print(f"wrote {args.json}")


if __name__ == "__main__":
    main()

"""Build every TACLeBench program for one MCU board, greedy and flow arms.

TACLeBench directories are self-contained: one .c file (a few have a handful)
plus a uniform `<name>_init` / `<name>_main` / `<name>_return` interface. The
adapter renames `main` so the fixed-sample harness owns repetition and timing.
"""
from __future__ import annotations
import importlib.util, json, os, re, subprocess, sys
from pathlib import Path

TACLE = Path(os.environ.get("TACLE_SRC", "/tmp/tacle/bench"))
HERE = Path(__file__).resolve().parent
ADAPTER = HERE / "adapter"
BEEBS_INCLUDE = HERE / "beebs/include"
SDK = Path("/Users/dayo/RA/research/work/toolchains/llvm-nightly-sdk")
FLOW_PLUGIN_DEFAULT = "/Users/dayo/.cache/flow-ra/f70db6fd7238b803b9024cf8/flow.dylib"
PLUGIN = os.environ.get("FLOW_PLUGIN", FLOW_PLUGIN_DEFAULT)
ROOT = Path(os.environ.get("TACLE_OUT", "/Users/dayo/RA/research/work/bench-extra/tacle-campaign"))

spec = importlib.util.spec_from_file_location("rb", str(Path(__file__).with_name("link_embench.py")))
rb = importlib.util.module_from_spec(spec); spec.loader.exec_module(rb)

BOARD = {
    "h533": dict(triple="thumbv8m.main-none-eabi", cpu="cortex-m33",
                 cf=["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft"],
                 llc=["-mcpu=cortex-m33"],
                 flow=["-flow-ra-loop-residency", "-flow-ra-local-order",
                       "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
                       "-flow-ra-repair", "-flow-ra-loop-defer-all-hot-spills",
                       "-flow-ra-thumb16", "-flow-ra-loop-group-distance=16",
                       "-flow-ra-loop-address-remat", "-flow-ra-loop-retain-reloads",
                       "-flow-ra-forward-spill-stores", "-flow-ra-restore-stable-spill-sources"]),
    "c6": dict(triple="riscv32-unknown-elf", cpu="esp32c6",
               cf=["-march=rv32imac_zicsr_zifencei", "-mabi=ilp32"],
               llc=["-mattr=+m,+a,+c,+zicsr,+zifencei", "-target-abi=ilp32"],
               flow=["-flow-ra-loop-residency", "-flow-ra-local-order",
                     "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
                     "-flow-ra-repair", "-flow-ra-loop-defer-all-hot-spills",
                     "-flow-ra-loop-group-distance=48", "-flow-ra-loop-reload-lead=1",
                     "-flow-ra-loop-source-reload", "-flow-ra-loop-retain-reloads",
                     "-flow-ra-loop-address-remat", "-flow-ra-loop-literal-remat",
                     "-flow-ra-hoist-loop-recoveries", "-flow-ra-cache-mutable-loop-spills",
                     "-flow-ra-write-back-loop-spills", "-flow-ra-retain-spill-reloads",
                     "-flow-ra-stable-load", "-flow-ra-recolor-reload-windows",
                      "-flow-ra-riscv-fetch-cost=13"]),

    "c6nh": dict(triple="riscv32-unknown-elf", cpu="esp32c6",
               cf=["-march=rv32imac_zicsr_zifencei", "-mabi=ilp32"],
               llc=["-mattr=+m,+a,+c,+zicsr,+zifencei", "-target-abi=ilp32"],
               flow=["-flow-ra-loop-residency", "-flow-ra-local-order",
                     "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
                     "-flow-ra-repair", "-flow-ra-loop-defer-all-hot-spills",
                     "-flow-ra-loop-group-distance=48", "-flow-ra-loop-reload-lead=1",
                     "-flow-ra-loop-source-reload", "-flow-ra-loop-retain-reloads",
                     "-flow-ra-loop-address-remat", "-flow-ra-loop-literal-remat",
                     "-flow-ra-cache-mutable-loop-spills",
                     "-flow-ra-write-back-loop-spills", "-flow-ra-retain-spill-reloads",
                     "-flow-ra-stable-load", "-flow-ra-recolor-reload-windows",
                      "-flow-ra-riscv-fetch-cost=13"]),

    "h533lo": dict(triple="thumbv8m.main-none-eabi", cpu="cortex-m33",
                   cf=["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft"],
                   llc=["-mcpu=cortex-m33"],
                   flow=["-flow-ra-thumb16", "-flow-ra-thumb-low-loop-carried",
                         "-flow-ra-local-order", "-flow-ra-target-priority",
                         "-flow-ra-evict-retry", "-flow-ra-copy-cost", "-flow-ra-repair",
                         "-flow-ra-retain-spill-reloads",
                         "-flow-ra-price-thumb-immediates",
                         "-flow-ra-price-thumb-address-windows",
                         "-flow-ra-weight-thumb-encodings",
                         "-flow-ra-forward-spill-stores",
                         "-flow-ra-restore-stable-spill-sources",
                         "-flow-ra-forward-spill-aliases",
                         "-flow-ra-forward-tied-spills",
                         "-flow-ra-drop-overwritten-spills",
                         "-flow-ra-loop-address-remat", "-flow-ra-loop-literal-remat",
                         "-flow-ra-hoist-loop-recoveries", "-flow-ra-loop-retain-reloads",
                         "-flow-ra-cache-mutable-loop-spills",
                         "-flow-ra-write-back-loop-spills", "-flow-ra-stable-load",
                         "-flow-ra-recolor-reload-windows"]),
    # Ship presets. Same model as `build_campaign.py`; duplicated here because
    # the TACLeBench builder predates the campaign presets and used to run an
    # older plugin (2026-12-08), which made its "canonical" numbers stale.
    "h533tr": dict(triple="thumbv8m.main-none-eabi", cpu="cortex-m33",
                   cf=["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft"],
                   llc=["-mcpu=cortex-m33"],
                   flow=["-flow-ra-thumb16", "-flow-ra-local-order",
                         "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
                         "-flow-ra-repair", "-flow-ra-retain-spill-reloads",
                         "-flow-ra-price-thumb-immediates", "-flow-ra-price-thumb-address-windows",
                         "-flow-ra-weight-thumb-encodings",
                         "-flow-ra-forward-spill-stores", "-flow-ra-restore-stable-spill-sources",
                         "-flow-ra-forward-spill-aliases", "-flow-ra-forward-tied-spills",
                         "-flow-ra-drop-overwritten-spills",
                         "-flow-ra-loop-address-remat", "-flow-ra-loop-literal-remat",
                         "-flow-ra-hoist-loop-recoveries", "-flow-ra-loop-retain-reloads",
                         "-flow-ra-cache-mutable-loop-spills", "-flow-ra-write-back-loop-spills",
                         "-flow-ra-stable-load", "-flow-ra-recolor-reload-windows",
                         "-flow-ra-thumb-low-loop-carried",
                         "-flow-ra-order-global-by-spill-traffic"]),
    "c6dy": dict(triple="riscv32-unknown-elf", cpu="esp32c6",
                 cf=["-march=rv32imac_zicsr_zifencei", "-mabi=ilp32"],
                 llc=["-mattr=+m,+a,+c,+zicsr,+zifencei", "-target-abi=ilp32"],
                 flow=["-flow-ra-loop-residency", "-flow-ra-local-order",
                       "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
                       "-flow-ra-repair", "-flow-ra-loop-defer-all-hot-spills",
                       "-flow-ra-loop-group-distance=48", "-flow-ra-loop-reload-lead=1",
                       "-flow-ra-loop-source-reload", "-flow-ra-loop-retain-reloads",
                       "-flow-ra-loop-address-remat", "-flow-ra-loop-literal-remat",
                       "-flow-ra-hoist-loop-recoveries",
                       "-flow-ra-cache-mutable-loop-spills", "-flow-ra-write-back-loop-spills",
                       "-flow-ra-retain-spill-reloads", "-flow-ra-stable-load",
                       "-flow-ra-recolor-reload-windows", "-flow-ra-riscv-fetch-cost=13",
                       "-flow-ra-price-dynamic-spills"]),
}

GROUPS = ("kernel", "sequential", "app")


def programs() -> list[tuple[str, Path]]:
    """(group/name, directory) for every buildable TACLeBench program.

    A directory is buildable when it holds at least one .c file and defines
    `main`. `kernel_tosplit` and `parallel` are excluded: the first is a
    fragment, the second needs an RTOS.
    """
    found = []
    for group in GROUPS:
        base = TACLE / group
        for d in sorted(base.iterdir()):
            if not d.is_dir():
                continue
            srcs = sorted(d.glob("*.c"))
            if not srcs:
                continue
            text = "".join(p.read_text(errors="replace") for p in srcs)
            if not re.search(r"\bmain\s*\(", text):
                continue
            found.append((f"{group}/{d.name}", d))
    return found


def build_program(board: str, label: str, progdir: Path, *, flow_options=None) -> dict:
    cfg = BOARD[board]
    drop = set(os.environ.get("BEEBS_FLOW_DROP", "").split())
    extra_flow = os.environ.get("BEEBS_FLOW_EXTRA", "").split()
    # `LLC_EXTRA` carries codegen switches that are not allocator flags
    # (alignment experiments), kept separate so the flow preset stays intact.
    llc_extra = os.environ.get("LLC_EXTRA", "").split()
    if drop or extra_flow:
        flow = [f for f in cfg["flow"] if f.split("=")[0] not in drop]
        cfg = dict(cfg, flow=[*flow, *extra_flow])
    if llc_extra:
        cfg = dict(cfg, llc=[*cfg["llc"], *llc_extra])
    if flow_options is None:  # Standalone legacy campaign.
        no_gaps = os.environ.get("BEEBS_NO_COMMIT_GAPS") == "1" and cfg["triple"].startswith("thumb")
        gaps = [] if no_gaps else ["-flow-ra-commit-gaps"]
        flow_options = [*gaps, *cfg["flow"]]
    progdir = rb.port_sources("tacle", progdir, ROOT)
    srcs = sorted(progdir.glob("*.c"))
    newlib = Path(rb.run("arm-none-eabi-gcc", "-print-sysroot").strip()) / "include"
    base = [str(SDK / "bin/clang"), "-target", cfg["triple"], *cfg["cf"],
            "-std=gnu11", "-fomit-frame-pointer", "-ffreestanding", "-ffunction-sections", "-fdata-sections",
            "-O3", "-DHAVE_BOARDSUPPORT_H=1", "-DHAVE_CHIPSUPPORT_H=1",
            f"-I{ADAPTER}", f"-I{BEEBS_INCLUDE}", f"-I{progdir}", f"-isystem{newlib}", "-DNDEBUG", "-w"]
    tag = label.split("/", 1)[1] if "/" in label else label
    work = ROOT / "build" / board / tag
    work.mkdir(parents=True, exist_ok=True)
    lls, skipped = [], []
    for src in srcs:
        ll = work / (src.stem + ".ll")
        r = subprocess.run([*base, *os.environ.get("RA_BENCH_CFLAGS", "").split(), "-Dmain=tacle_orig_main", "-S", "-emit-llvm",
                            str(src), "-o", str(ll)], capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"{src.name}: {r.stderr[-1600:]}")
        lls.append(ll)
    if not lls:
        raise RuntimeError("no compilable sources: " + ",".join(skipped))
    adapter = work / "tacle_adapter.ll"
    r = subprocess.run([*base, "-S", "-emit-llvm", str(ADAPTER / "tacle_adapter.c"),
                        "-o", str(adapter)], capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError("adapter: " + r.stderr[-800:])
    lls.append(adapter)

    env = dict(os.environ, DYLD_FALLBACK_LIBRARY_PATH="/opt/homebrew/opt/zstd/lib",
               DYLD_INSERT_LIBRARIES=PLUGIN)
    report = ROOT / "reports" / board / f"{tag}.jsonl"
    report.parent.mkdir(parents=True, exist_ok=True)
    result = {"skipped": skipped}
    for arm in ("greedy", "flow"):
        if arm == "flow":
            report.unlink(missing_ok=True)
        alloc = ["-regalloc=greedy"] if arm == "greedy" else [
            "-regalloc=project-flow", *flow_options,
            f"-flow-ra-report={report}"]
        objs, code = [], 0
        for ll in lls:
            obj = work / f"{ll.stem}.{arm}.o"
            r = subprocess.run([str(SDK / "bin/llc"), "-O3", *cfg["llc"], "-verify-machineinstrs",
                                "-function-sections", "-data-sections", *alloc,
                                "-filetype=obj", str(ll), "-o", str(obj)],
                               capture_output=True, env=env)
            if r.returncode:
                raise RuntimeError(f"{ll.name} [{arm}]: " + r.stderr.decode("utf-8", "replace")[-800:])
            h = rb.run(SDK / "bin/llvm-objdump", "-h", obj)
            code += sum(int(v, 16) for v in re.findall(
                r"(?m)^\s*\d+\s+\.text(?:\.\S+)?\s+([0-9a-f]+)\b", h))
            objs.append(obj)
        dest = ROOT / "images" / board / tag / arm
        dest.mkdir(parents=True, exist_ok=True)
        rb.OUT = ROOT / "images"
        meta = rb.link(board, tag, arm, dest, objs, code, 0, 0)
        result[arm] = dict(code=meta["code_bytes"], image=meta["image_size"],
                           data_start=meta["data_start"])
    return result


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    board = args[0]
    only = set(args[1].split(",")) if len(args) > 1 and args[1] else None
    status = {}
    path = ROOT / f"build-{board}.json"
    if path.is_file():
        status = json.loads(path.read_text())
    force = "--force" in sys.argv
    for label, progdir in programs():
        name = label.split("/", 1)[1]
        if only and name not in only and label not in only:
            continue
        if status.get(label, {}).get("ok") and not force:
            continue
        try:
            got = build_program(board, name, progdir)
            status[name] = {"ok": True, **got}
            print("OK", board, label, got["greedy"]["code"], got["flow"]["code"], flush=True)
        except Exception as error:
            status[name] = {"ok": False, "error": str(error)[-400:]}
            print("FAIL", board, label, str(error)[-200:], flush=True)
        path.write_text(json.dumps(status, indent=1))


if __name__ == "__main__":
    main()

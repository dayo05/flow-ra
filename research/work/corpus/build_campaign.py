"""Build every BEEBS benchmark for one MCU board, greedy and flow arms.

The BEEBS sources keep their own `benchmark()`; the adapter wraps it so the
fixed-sample harness owns repetition and timing. Sources come from each
program's Makefile.am SOURCES list when present, otherwise every .c in the
directory (Embench-style benchmarks have exactly one).
"""
from __future__ import annotations
import importlib.util, json, os, re, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
from campaign_status import CampaignStatus as HEARTBEAT  # noqa: E402
BEEBS = Path(os.environ.get("BEEBS_SRC", HERE / "beebs"))
ADAPTER = HERE / "adapter"
SDK = Path(os.environ.get("LLVM_PREFIX", "/Users/dayo/RA/research/work/toolchains/llvm-nightly-sdk"))
# The hash directory is the build cache key for native/. The previous default
# (54e4428..., 2026-12-08) predates several switches and produced a different
# allocation for `tarai` on RISC-V, which showed up as a +30% cycle regression
# that the current source does not reproduce. Pin the current build so a
# campaign can never silently measure an older allocator.
FLOW_PLUGIN_DEFAULT = "/Users/dayo/.cache/flow-ra/f70db6fd7238b803b9024cf8/flow.dylib"
PLUGIN = os.environ.get("FLOW_PLUGIN", FLOW_PLUGIN_DEFAULT)
ROOT = Path(os.environ.get("BEEBS_OUT", "/Users/dayo/RA/research/work/bench-extra/beebs-campaign"))

spec = importlib.util.spec_from_file_location("rb", str(Path(__file__).with_name("link_embench.py")))
rb = importlib.util.module_from_spec(spec); spec.loader.exec_module(rb)

BOARD = {
    "h533w": dict(triple="thumbv8m.main-none-eabi", cpu="cortex-m33",
                  cf=["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft"],
                  llc=["-mcpu=cortex-m33"],
                  flow=["-flow-ra-loop-residency", "-flow-ra-local-order",
                        "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
                        "-flow-ra-repair", "-flow-ra-loop-defer-all-hot-spills",
                        "-flow-ra-thumb16", "-flow-ra-weight-thumb-encodings=1",
                        "-flow-ra-loop-group-distance=16",
                        "-flow-ra-loop-address-remat", "-flow-ra-loop-retain-reloads",
                        "-flow-ra-forward-spill-stores", "-flow-ra-restore-stable-spill-sources"]),
    "h533": dict(triple="thumbv8m.main-none-eabi", cpu="cortex-m33",
                 cf=["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft"],
                 llc=["-mcpu=cortex-m33"],
                 flow=["-flow-ra-loop-residency", "-flow-ra-local-order",
                       "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
                       "-flow-ra-repair", "-flow-ra-loop-defer-all-hot-spills",
                       "-flow-ra-thumb16", "-flow-ra-loop-group-distance=16",
                       "-flow-ra-loop-address-remat", "-flow-ra-loop-retain-reloads",
                       "-flow-ra-forward-spill-stores", "-flow-ra-restore-stable-spill-sources"]),
    "c6nh": dict(triple="riscv32-unknown-elf", cpu="esp32c6",
                cf=["-march=rv32imac_zicsr_zifencei", "-mabi=ilp32"],
                # A function that crosses a 64-byte fetch line pays a refetch on
                # the first instruction. Aligning every function and every
                # fallthrough block to 32 bytes removes that without changing
                # the allocator: measured on real C6 hardware, the whole corpus
                # moves +0.094% -> -0.105% with the worst program going from
                # +10.82% to +8.69%.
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
                         "-flow-ra-thumb-low-loop-carried"]),
    "h533drv": dict(triple="thumbv8m.main-none-eabi", cpu="cortex-m33",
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
                          "-flow-ra-stable-load", "-flow-ra-recolor-reload-windows"]),
    # H533 with traffic-ordered global assignment. Static instruction counts on
    # the 78-program corpus move +0.179% -> +0.092% (best: levenshtein -3.26%,
    # fdct -1.54%), so this is the arm the 2026-12-11 hardware run validates.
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
    # C6 with executed-traffic eviction pricing plus traffic-ordered global
    # assignment. Static corpus: -0.081% -> -0.193% ins geo; slre (the worst
    # real program, +6.1% cycles) drops 1223 -> 1194 instructions and 224 -> 191
    # loads in `bar`, below greedy's 630/194.
    "c6tr": dict(triple="riscv32-unknown-elf", cpu="esp32c6",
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
                       "-flow-ra-price-dynamic-spills",
                       "-flow-ra-order-global-by-spill-traffic"]),
    # C6 ship arm: `c6nh` plus executed-traffic eviction pricing. Real C6
    # hardware over 80 programs (bench-extra/c6dy, ROUNDS=2 alternating):
    # cycle geo -0.028% -> -0.241%, mean +0.014% -> -0.200%, slre -6.00pp,
    # picojpeg -4.50pp, qrduino -2.65pp, fdct -1.88pp, jfdctint -1.36pp, and
    # no program worse by more than 1pp. Global traffic ordering on top of it
    # (bench-extra/c6tr) measured -0.142%: it buys fac/bubblesort but loses
    # fir +8.79pp and huffbench +5.00pp, so ordering stays off on RISC-V.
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
}


def _logical_lines(am: Path) -> list[str]:
    text = am.read_text().replace("\\\n", " ")
    return [line.strip() for line in text.splitlines() if line.strip() and not line.lstrip().startswith("#")]


def _variables(lines: list[str]) -> dict[str, str]:
    """Collect make-style variable assignments, including `:=`, `+=`, `?=`."""
    table: dict[str, list[str]] = {}
    for line in lines:
        m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*(\+=|:=|\?=|=)\s*(.*)$", line)
        if not m:
            continue
        name, op, value = m.group(1), m.group(2), m.group(3)
        if op == "+=":
            table.setdefault(name, []).append(value)
        elif name not in table or op != "?=":
            table[name] = [value]
    return {k: " ".join(v) for k, v in table.items()}


def _expand(value: str, table: dict[str, str], depth: int = 0) -> str:
    if depth > 6:
        return value
    def repl(m):
        name = m.group(1) or m.group(2)
        inner = table.get(name)
        return value if inner is None else _expand(inner, table, depth + 1)
    return re.sub(r"\$[({]([A-Za-z_][A-Za-z0-9_]*)[)}]", repl, value)


def sources(prog: Path) -> list[Path]:
    """Resolve the .c list from the program's Makefile.am, following ../ paths.

    BEEBS programs sometimes list sources through a variable (trio does
    `trio_snprintf_SOURCES=${SRC}`), so resolve make variables before splitting.
    """
    am = prog / "Makefile.am"
    if am.is_file():
        lines = _logical_lines(am)
        table = _variables(lines)
        merged: list[str] = []
        for line in lines:
            m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*_SOURCES)\s*(?::=|\+?=)\s*(.*)$", line)
            if m:
                merged.append(_expand(m.group(2), table))
        names = [n for n in " ".join(merged).split() if n.endswith(".c")]
        found = [prog / n for n in names if (prog / n).is_file()]
        if found:
            return sorted(set(found))
    return sorted(prog.glob("*.c"))


def program_flags(prog: Path) -> list[str]:
    """Collect the -D flags a program's Makefile.am sets for its own objects.

    Several benchmarks share one source directory and are selected by a
    compile-time switch (ctl.c becomes ctl-stack / ctl-vector this way), so
    ignoring these flags silently builds the wrong program. Both the per-target
    `*_CFLAGS` line and any `AM_CFLAGS` additions count.
    """
    am = prog / "Makefile.am"
    if not am.is_file():
        return []
    lines = _logical_lines(am)
    table = _variables(lines)
    flags: list[str] = []
    for line in lines:
        m = re.match(r"^(?:AM_CPPFLAGS|AM_CFLAGS|[A-Za-z0-9_]+_(?:CFLAGS|CPPFLAGS))\s*(?:\\+=|:=|=)\s*(.*)$", line)
        if not m:
            continue
        for token in _expand(m.group(1), table).split():
            if token.startswith("-D") and "${" not in token and "$(" not in token:
                flags.append(token)
    return list(dict.fromkeys(flags))


def program_dir(prog: str) -> Path:
    """Where a program's sources live.

    BEEBS programs are under `beebs/src`. The staged CoreMark kernels are a
    second corpus with the same build contract (a directory of .c files plus a
    Makefile.am listing them), so they resolve to their own tree instead of
    pretending to be BEEBS programs.
    """
    coremark = HERE / "coremark" / "src" / prog
    if prog.startswith("coremark-") and coremark.is_dir():
        return coremark
    return BEEBS / "src" / prog


def build_program(board: str, prog: str, *, flow_options=None) -> dict:
    cfg = BOARD[board]
    # `BEEBS_FLOW_DROP` names whole switches to remove from the board preset so a
    # single-knob ablation does not have to restate the entire flag list.
    drop = set(os.environ.get("BEEBS_FLOW_DROP", "").split())
    extra_flow = os.environ.get("BEEBS_FLOW_EXTRA", "").split()
    llc_extra = os.environ.get("LLC_EXTRA", "").split()
    if drop or extra_flow:
        flow = [f for f in cfg["flow"]
                if f.split("=")[0] not in drop]
        cfg = dict(cfg, flow=[*flow, *extra_flow])
    if llc_extra:
        cfg = dict(cfg, llc=[*cfg["llc"], *llc_extra])
    if flow_options is None:  # Standalone legacy campaign.
        no_gaps = os.environ.get("BEEBS_NO_COMMIT_GAPS") == "1" and cfg["triple"].startswith("thumb")
        gaps = [] if no_gaps else ["-flow-ra-commit-gaps"]
        flow_options = [*gaps, *cfg["flow"]]
    progdir = rb.port_sources("beebs", program_dir(prog), ROOT)
    srcs = sources(progdir)
    if not srcs:
        raise RuntimeError("no sources")
    extra_flags = program_flags(progdir)
    # A staged corpus may ship its own harness hooks (CoreMark defines
    # initialise_benchmark/verify_benchmark/warm_caches in harness.inc). Those
    # must win over the adapter's weak defaults, so the adapter drops them.
    if any(src.stem in ("workload", "harness") for src in srcs):
        extra_flags = [*extra_flags, "-DFLOW_ADAPTER_EXTERNAL_HOOKS=1"]
    newlib = Path(rb.run("arm-none-eabi-gcc", "-print-sysroot").strip()) / "include"
    base = [str(SDK / "bin/clang"), "-target", cfg["triple"], *cfg["cf"],
            "-fomit-frame-pointer", "-ffreestanding", "-ffunction-sections", "-fdata-sections",
            "-O3", "-DHAVE_BOARDSUPPORT_H=1", "-DHAVE_CHIPSUPPORT_H=1",
            f"-I{ADAPTER}", f"-I{BEEBS / 'include'}", f"-isystem{newlib}",
            "-DNDEBUG", *extra_flags]
    work = ROOT / "build" / board / prog
    work.mkdir(parents=True, exist_ok=True)
    lls = []
    for src in srcs:
        # Some Makefile.am variants compile the same source in a sibling directory.
        if src.resolve().parent != progdir.resolve():
            shared = rb.port_sources("beebs", src.resolve().parent, ROOT)
            src = shared / src.name
        ll = work / (src.stem + ".ll")
        extra = ["-Dbenchmark=flow_benchmark_body"] if not src.stem.startswith("beebs_adapter") else []
        r = subprocess.run([*base, *os.environ.get("RA_BENCH_CFLAGS", "").split(), *extra, "-S", "-emit-llvm", str(src), "-o", str(ll)],
                           capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"{src.name}: {r.stderr[-1200:]}")
        lls.append(ll)
    adapter = work / "beebs_adapter.ll"
    r = subprocess.run([*base, *extra_flags, "-S", "-emit-llvm",
                        str(ADAPTER / "beebs_adapter.c"), "-o", str(adapter)],
                       capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f"adapter: {r.stderr[-1200:]}")
    lls.append(adapter)

    env = dict(os.environ, DYLD_FALLBACK_LIBRARY_PATH="/opt/homebrew/opt/zstd/lib",
               DYLD_INSERT_LIBRARIES=PLUGIN)
    report = ROOT / "reports" / board / f"{prog}.jsonl"
    report.parent.mkdir(parents=True, exist_ok=True)
    result = {}
    for arm in ("greedy", "flow"):
        if arm == "flow":
            report.unlink(missing_ok=True)
        alloc = ["-regalloc=greedy"] if arm == "greedy" else [
            "-regalloc=project-flow", *flow_options,
            f"-flow-ra-report={report}"]
        objs, code = [], 0
        for ll in lls:
            obj = work / f"{ll.stem}.{arm}.o"
            # LOOP_ALIGN=1 emits assembly, pads only the basic blocks LLVM
            # marks as loop headers, then assembles. Every loop then starts on a
            # 32-byte fetch block, which removes the placement lottery measured
            # on C6 (bubblesort +10.40% -> -9.42% from a 2-byte shift alone).
            asm = work / f"{ll.stem}.{arm}.s"
            if os.environ.get("LOOP_ALIGN") == "1":
                r = subprocess.run([str(SDK / "bin/llc"), "-O3", *cfg["llc"], "-verify-machineinstrs",
                                    "-function-sections", "-data-sections", *alloc,
                                    "-filetype=asm", str(ll), "-o", str(asm)],
                                   capture_output=True, env=env)
                if r.returncode:
                    raise RuntimeError(f"{ll.name} [{arm}] asm: {r.stderr.decode('utf-8', 'replace')[-1200:]}")
                import loop_align
                padded, _ = loop_align.pad_loop_headers(asm.read_text())
                asm.write_text(padded)
                # Assemble only: reuse the same triple but drop -march, which
                # clang spells differently from llc for this target.
                asm_cf = [a for a in cfg["cf"] if not a.startswith("-march=")]
                r = subprocess.run([str(SDK / "bin/clang"), "-target", cfg["triple"], *asm_cf,
                                    "-c", str(asm), "-o", str(obj)],
                                   capture_output=True, env=env)
            else:
                r = subprocess.run([str(SDK / "bin/llc"), "-O3", *cfg["llc"], "-verify-machineinstrs",
                                    "-function-sections", "-data-sections", *alloc,
                                    "-filetype=obj", str(ll), "-o", str(obj)],
                                   capture_output=True, env=env)
            if r.returncode:
                raise RuntimeError(f"{ll.name} [{arm}]: {r.stderr.decode('utf-8', 'replace')[-1200:]}")
            h = rb.run(SDK / "bin/llvm-objdump", "-h", obj)
            code += sum(int(v, 16) for v in re.findall(
                r"(?m)^\s*\d+\s+\.text(?:\.\S+)?\s+([0-9a-f]+)\b", h))
            objs.append(obj)
        dest = ROOT / "images" / board / prog / arm
        dest.mkdir(parents=True, exist_ok=True)
        rb.OUT = ROOT / "images"
        meta = rb.link(board, prog, arm, dest, objs, code, 0, 0)
        result[arm] = dict(code=meta["code_bytes"], image=meta["image_size"],
                           data_start=meta["data_start"])
    return result


def benchmark_list() -> list[str]:
    """The authoritative program list: configure.ac's benchmarklist macro.

    Several directories are shared sources or templates rather than programs
    (matmult, sglib-arraysort, ctl, trio), so enumerating directories builds
    the wrong set.
    """
    text = (BEEBS / "configure.ac").read_text()
    start = text.index("m4_define([benchmarklist]")
    block = text[start:text.index("])", start)]
    progs = re.findall(r"(?m)^\[([A-Za-z0-9_.-]+)\],?$", block)
    # Staged CoreMark kernels are appended rather than folded into configure.ac:
    # that file is upstream BEEBS and must stay byte-identical.
    staged = HERE / "coremark" / "src"
    if staged.is_dir():
        progs += sorted(d.name for d in staged.iterdir()
                        if d.is_dir() and any(d.glob("*.c")))
    return progs


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    board = args[0]
    only = args[1].split(",") if len(args) > 1 and args[1] else None
    progs = only or benchmark_list()
    status = {}
    path = ROOT / f"build-{board}.json"
    if path.is_file():
        status = json.loads(path.read_text())
    force = "--force" in sys.argv
    heartbeat = HEARTBEAT(ROOT, board, "build", len(progs))
    for index, prog in enumerate(progs, 1):
        if status.get(prog, {}).get("ok") and not force:
            continue
        heartbeat.update(state="running", index=index, program=prog)
        try:
            got = build_program(board, prog)
            status[prog] = {"ok": True, **got}
            print("OK", board, prog, got["greedy"]["code"], got["flow"]["code"], flush=True)
        except Exception as error:
            status[prog] = {"ok": False, "error": str(error)[-400:]}
            heartbeat.update(state="running", error=str(error)[-300:])
            print("FAIL", board, prog, str(error)[-200:], flush=True)
        path.write_text(json.dumps(status, indent=1))
    heartbeat.update(state="done", program=None)


if __name__ == "__main__":
    main()

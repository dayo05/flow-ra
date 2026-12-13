"""Build, measure and report LLVM register allocator experiments."""
import argparse
import contextlib
import datetime
import hashlib
import fcntl
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import uuid

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
WORK = ROOT / "research/work"
CORPUS = WORK / "corpus"
RESULTS = ROOT / "results"
LOCAL_SDK = ROOT / "build/llvm-sdk"
SDK = LOCAL_SDK if (LOCAL_SDK / ".complete").is_file() else WORK / "toolchains/llvm-nightly-sdk"
sys.path[:0] = [str(TOOLS), str(CORPUS)]
from board_lock import board_lock
import ra_report as report
import ra_progress as live
import protocol as pinned

BOARDS = {"h533": "h533tr", "c6": "c6dy"}
SUITES = ("beebs", "tacle", "embench")
MODES = ("greedy", "flow")
# The BEEBS correctness vectors describe the state after a fixed batch.
BEEBS_REFERENCE_REPEATS = {"crc32": 128, "fdct": 2048, "nettle-md5": 4096}


def save(path, data):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n")
    tmp.replace(path)


def file_hash(path):
    with path.open("rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def tree_hash(files, root):
    h = hashlib.sha256()
    for p in sorted(files):
        h.update(str(p.relative_to(root)).encode() + b"\0" + file_hash(p).encode())
    return h.hexdigest()


def driver_files(base):
    return [p for p in base.rglob("*") if p.is_file() and p.suffix.lower() != ".md"
            and not any(part.startswith(".") or part == "__pycache__" for part in p.relative_to(base).parts)]


def validate_flags(flow, common, clang=()):
    for v in clang:
        if not re.fullmatch(r"-O[0123sz]|-f(?:no-)?(?:unroll-loops|vectorize|slp-vectorize|omit-frame-pointer|inline-functions)", v):
            raise ValueError(f"unsupported benchmark clang option: {v!r}")
    for v in flow:
        if not re.fullmatch(r"-flow-ra-[a-z0-9-]+(?:=(?:-?[0-9]+(?:\.[0-9]+)?|true|false))?", v) or v.startswith("-flow-ra-report"):
            raise ValueError(f"expected a numeric/boolean Flow allocator option, got {v!r}")
    for v in common:
        if not re.fullmatch(r"-(?:align-all-functions|align-all-blocks|align-all-nofallthru-blocks|align-loops)=[0-9]+", v):
            raise ValueError(f"unsupported common llc option: {v!r}")


def snapshot(scratch):
    src = ROOT / "driver"
    dst = scratch / "driver"
    before = tree_hash(driver_files(src), src)
    shutil.copytree(src, dst, ignore=shutil.ignore_patterns(".*", "__pycache__"))
    if tree_hash(driver_files(dst), dst) != before:
        raise ValueError("driver changed while taking its snapshot, retry")
    os.environ["FLOW_CACHE_DIR"] = str(ROOT / "build/plugins" / before)
    sys.path.insert(0, str(dst))
    return before, dst


def configure_env():
    # The legacy backends read build settings at import time. Only the CLI sets them.
    for name in list(os.environ):
        if name.startswith(("FLOW_", "BEEBS_", "EMBENCH_", "TACLE_", "DYLD_", "LLVM_", "LLC_", "PYTHON")) or name in {
                "LOOP_ALIGN", "C6_HALT", "H533_HALT", "TARGET_MIN_CYCLES", "QUIET_MS", "ROUNDS",
                "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "LIBRARY_PATH", "CXX"}:
            del os.environ[name]
    os.environ.update(LLVM_PREFIX=str(SDK), FLOW_CACHE_DIR=str(ROOT / "build/plugins"),
                      DYLD_FALLBACK_LIBRARY_PATH="/opt/homebrew/opt/zstd/lib",
                      TACLE_SRC=str(CORPUS/"tacle/bench"))


def cases(suite):
    import build_campaign as beebs
    if suite == "beebs":
        return {n: beebs.program_dir(n) for n in beebs.benchmark_list()}
    if suite == "tacle":
        import build_tacle
        return {p.name: p for _, p in build_tacle.programs()}
    return {p.name: p for p in sorted((beebs.rb.EMB / "src").iterdir()) if list(p.glob("*.c"))}


def make_pair(args, src, name, work, preset, flags):
    import build_campaign as bc
    import build_tacle as tc
    import link_embench as emb
    module = {"beebs": bc, "tacle": tc, "embench": emb}[args.suite]
    os.environ["LLC_EXTRA"] = " ".join(args.llc_opt)
    os.environ["RA_BENCH_CFLAGS"] = " ".join(args.clang_opt)
    image_dir = work / "images"
    if args.suite == "embench":
        emb.SDK, emb.OUT = SDK, image_dir
        emb.prog_uses_adapter = True  # adapter/harness.c always emits the full 40-word report
        for mode in MODES:
            dest, objs, size, stores, loads = emb.build(args.board, name, mode, flow_options=flags)
            emb.link(args.board, name, mode, dest, objs, size, stores, loads)
        return image_dir / args.board / name
    module.SDK = module.rb.SDK = SDK
    module.ROOT, module.PLUGIN = work, os.environ["FLOW_PLUGIN"]
    if args.suite == "beebs":
        module.build_program(preset, name, flow_options=flags)
    else:
        module.BOARD[preset] = bc.BOARD[preset]  # Use the same target and ABI for both suites.
        result = module.build_program(preset, name, src, flow_options=flags)
        if result["skipped"]:
            raise ValueError(f"{name}: failed to compile {result['skipped']}")
    return image_dir / preset / name


def probe_identity(board):
    vid, pid = {"h533": (0x0483, 0x374e), "c6": (0x303a, 0x1001)}[board]
    tree = plistlib.loads(subprocess.check_output(["ioreg", "-a", "-p", "IOUSB", "-l"]))
    queue = tree if isinstance(tree, list) else [tree]
    ids = []
    while queue:
        node = queue.pop()
        queue.extend(node.get("IORegistryEntryChildren", []))
        if (node.get("idVendor"), node.get("idProduct")) == (vid, pid):
            ids.append((node.get("USB Serial Number"), node.get("sessionID")))
    if len(ids) != 1 or not all(ids[0]):
        raise ValueError(f"{board}: expected exactly one identifiable USB probe, found {len(ids)}")
    return report.digest(repr(ids[0]).encode())


def record_capture(label, images, evidence, mode, index, repeat, lease):
    import measure_campaign as hw
    folder = images / mode
    try:
        hw.capture(label, folder, index, 2200 if index != 1 else 0, repeat, lock_fd=lease)
    finally:
        for filename in (f"run-{index}.log", f"run-{index}.cfg", f"cycles-{index}.bin"):
            if (folder / filename).is_file():
                shutil.copyfile(folder / filename, evidence / filename)
    path = evidence / f"cycles-{index}.bin"
    data = path.read_bytes()
    try:
        report.sample(data, report.VALIDATION)
    except ValueError as error:
        raise ValueError(f"{mode} capture {index} (repeat {repeat}): {error}") from error
    return {"file": path.name, "sha256": report.digest(data)}


def measure(args, images, dest, metas, common, lease, progress):
    # Reference an immutable completed capture, never a cached summary alone.
    # Cohort identity includes every port. A different case's source edit does
    # not invalidate the exact Greedy image and capture procedure checked below.
    capture_protocol = {k:v for k,v in common.items() if k != "workloads"}
    key_data = dict(capture_protocol, suite=args.suite, case=dest.name, greedy=metas["greedy"],
                    common_options=args.llc_opt, clang_options=args.clang_opt)
    if probe_identity(args.board) != common["probe_session"]:
        raise ValueError("USB probe changed since the start of this run")
    key = report.digest(json.dumps(key_data, sort_keys=True).encode())
    pointer = RESULTS / "baselines" / (key + ".json")
    cached = None
    if pointer.exists() and not args.refresh_greedy:
        try:
            ref = report.read_json(pointer)
            previous = RESULTS / ref["run"] / dest.name
            if file_hash(previous / "captures.json") != ref["captures_sha256"]:
                raise ValueError("baseline capture manifest changed")
            old = report.read_json(previous / "captures.json")
            if (old["key"] != key or old["repeat"] < 1 or old.get("validation") != report.VALIDATION
                    or old["order"] != list(report.ORDER)
                    or [item["file"] for item in old["greedy"]] != ["cycles-10.bin", "cycles-13.bin"]):
                raise ValueError("baseline key mismatch")
            raw = [report.checked_file(previous, f) for f in old["greedy"]]
            report.arm_values(raw, args.suite, dest.name, report.VALIDATION)
            cached = (ref["run"], old, raw)
        except (ValueError, OSError, KeyError, TypeError) as e:
            print(f"{dest.name}: baseline invalid, remeasuring ({e})", flush=True)
    rec = dict(validation=report.VALIDATION, key=key, order=list(report.ORDER), greedy=[], flow=[], repeat=1)
    if cached:
        source, old, raw = cached
        print(f"{dest.name}: Greedy cache hit ({source})", flush=True)
        rec.update(repeat=old["repeat"], greedy_source=source)
        for item, data in zip(old["greedy"], raw):
            (dest / item["file"]).write_bytes(data)
            rec["greedy"].append(item)
    elif args.suite == "beebs" and dest.name in BEEBS_REFERENCE_REPEATS:
        rec["repeat"] = BEEBS_REFERENCE_REPEATS[dest.name]
    elif metas["greedy"]["repeat"] is not None:
        progress("Greedy 보정")
        probe = record_capture(args.board, images, dest, "greedy", 1, 1, lease)
        ticks, _, _ = report.sample(report.checked_file(dest, probe))
        rec["repeat"] = max(1, min(2000 if args.board=="h533" else 400, 200000 // min(ticks)))
    captures = 2 if cached else len(report.ORDER)
    capture = 0
    for i, mode in enumerate(report.ORDER, 10):
        if mode == "greedy" and cached:
            continue
        capture += 1
        progress("측정", arm=mode, capture=capture, captures=captures, cached=bool(cached))
        rec[mode].append(record_capture(args.board, images, dest, mode, i, rec["repeat"], lease))
    if probe_identity(args.board) != common["probe_session"]:
        raise ValueError("USB probe changed during capture")
    progress("결과 검증")
    save(dest / "captures.json", rec)
    row = report.case_result(dest, args.suite)
    if not cached:
        pointer.parent.mkdir(exist_ok=True)
        save(pointer, {"run": dest.parent.name, "captures_sha256": file_hash(dest / "captures.json")})
    return row


def protocol(board):
    import measure_campaign as hw
    exe = Path(shutil.which("openocd")) if board == "h533" and shutil.which("openocd") else hw.DEBUG/"bin/openocd"
    if board == "h533" and not shutil.which("openocd"):
        raise ValueError("missing H533 openocd")
    scripts = [CORPUS/"measure_campaign.py", TOOLS/"ra.py", TOOLS/"ra_report.py", TOOLS/"ra_progress.py"]
    # Include the resolved OpenOCD board/target/interface scripts, even if the binary version stays the same.
    if board == "c6":
        tcl = hw.DEBUG / "share/openocd/scripts"
    else:
        cfg = subprocess.check_output([str(exe), "-c", 'echo [find board/st_nucleo_h5.cfg]; shutdown'],
                                      stderr=subprocess.STDOUT, text=True)
        found = next((Path(s.strip()) for s in cfg.splitlines() if s.strip().endswith("/board/st_nucleo_h5.cfg")), None)
        if not found or not found.is_file():
            raise ValueError("could not resolve H533 OpenOCD scripts")
        tcl = found.parent.parent
    inputs = {path: digest for path, digest in report.read_json(pinned.STAMP).items()
              if path.startswith("research/")}
    return dict(probe_session=probe_identity(board), openocd=file_hash(exe),
                workloads=report.digest(json.dumps(inputs, sort_keys=True).encode()),
                scripts=tree_hash((p for p in tcl.rglob("*") if p.is_file() and p.suffix in (".cfg", ".tcl")), tcl),
                procedure=pinned.measurement_revision(tree_hash(scripts, ROOT)), llc=file_hash(SDK/"bin/llc"),
                libllvm=file_hash((SDK/"lib/libLLVM.dylib").resolve()), board=board)


def execute(args, lease):
    protocol_hash = pinned.verify()
    available = cases(args.suite)
    names = list(available) if args.all else args.cases
    if not names or (args.all and args.cases) or len(set(names)) != len(names) or set(names)-set(available):
        raise ValueError("select known, unique cases or --all (see ./ra list --suite ...)")
    validate_flags(args.flow_opt, args.llc_opt, args.clang_opt)
    run_id = datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + "-" + args.board + "-" + uuid.uuid4().hex[:10]
    folder = RESULTS / run_id
    folder.mkdir(parents=True)
    print(f"run {run_id}", flush=True)
    state = dict(protocol=protocol_hash, command=args.cmd, board=args.board, suite=args.suite, cases=names,
                 llc_options=args.llc_opt, clang_options=args.clang_opt, flow_options=args.flow_opt, status="running")
    with live.run_marker(folder):
        processed = 0
        current_case = None

        def progress(phase, **detail):
            state["progress"] = dict(processed=processed, case=current_case, phase=phase, **detail)
            save(folder/"run.json", state)

        progress("드라이버 준비")
        try:
            with tempfile.TemporaryDirectory(prefix="llvm-ra-") as scratch:
                scratch = Path(scratch)
                state["driver"], drv = snapshot(scratch)
                from build_plugin import build_plugin
                plugin = build_plugin(SDK)
                os.environ["FLOW_PLUGIN"] = str(plugin)
                preset = BOARDS[args.board]
                flags = report.read_json(drv/"presets.json")[args.board]
                # A supplied option replaces its preset value rather than being specified twice.
                by_name = {v.split("=")[0]:v for v in [*flags, *args.flow_opt]}
                flags = list(by_name.values())
                validate_flags(flags, args.llc_opt)
                state.update(preset=preset, allocator_options=flags,
                             plugin=file_hash(plugin), sdk=str(SDK), llc=subprocess.check_output(
                                 [SDK/"bin/llc","--version"],text=True).splitlines()[0])
                common = protocol(args.board) if lease is not None else {}
                state["measurement"] = common
                save(folder/"run.json",state)
                for name in names:
                    if pinned.verify() != protocol_hash:
                        raise RuntimeError("measurement infrastructure changed during this run; retry")
                    current_case = name
                    progress("이미지 빌드")
                    dest = folder / name
                    dest.mkdir()
                    try:
                        with tempfile.TemporaryDirectory(dir=scratch) as case_dir:
                            images = make_pair(args, available[name], name, Path(case_dir), preset, flags)
                            metas = {m:report.read_json(images/m/"manifest.json") for m in MODES}
                            for m, meta in metas.items():
                                if (meta["program"] != name or meta["mode"] != m or meta["report_size"] != 160
                                        or meta["sha256"] != file_hash(images/m/"program.bin")):
                                    raise ValueError(f"{name}/{m}: invalid image manifest")
                            if pinned.verify() != protocol_hash:
                                raise RuntimeError("measurement infrastructure changed while compiling; retry")
                            save(dest/"images.json",metas)
                            if lease is not None:
                                result = measure(args, images, dest, metas, common, lease, progress)
                                print(f"{name}: {result['delta_pct']:+.3f}%", flush=True)
                    except (ValueError, OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
                        state.setdefault("errors", {})[name] = str(error)
                        print(f"{name}: FAILED {error}", file=sys.stderr, flush=True)
                    processed += 1
                state["status"] = "partial" if state.get("errors") else "complete"
        except BaseException as e:
            state.update(status="failed", error=f"{type(e).__name__}: {e}")
            raise
        finally:
            progress(state["status"])
    if lease is not None:
        report.display(report.read_run(folder))
    if state["status"] == "partial":
        raise ValueError(f"{run_id}: {len(state['errors'])} failed case(s)")


def llvm_build(configure_only):
    src = WORK/"toolchains/llvm-nightly-source/llvm"
    build = ROOT/"build/llvm"
    components = "clang;llc;opt;llvm-nm;llvm-objdump;llvm-objcopy;llvm-headers;clang-resource-headers;LLVM"
    subprocess.run(["cmake","-G","Ninja","-S",src,"-B",build,"-DCMAKE_BUILD_TYPE=Release",
                    "-DLLVM_ENABLE_PROJECTS=clang","-DLLVM_TARGETS_TO_BUILD=AArch64;ARM;AVR;RISCV;X86",
                    "-DLLVM_BUILD_LLVM_DYLIB=ON","-DLLVM_LINK_LLVM_DYLIB=ON",
                    "-DLLVM_INCLUDE_TESTS=OFF","-DLLVM_INCLUDE_BENCHMARKS=OFF",
                    "-DCLANG_ENABLE_CIR=OFF", "-DLLVM_INCLUDE_EXAMPLES=OFF", "-DCLANG_INCLUDE_EXAMPLES=OFF",
                    "-DCLANG_ENABLE_STATIC_ANALYZER=OFF", "-DLLVM_ENABLE_BINDINGS=OFF",
                    "-DCLANG_INCLUDE_TESTS=OFF",f"-DCMAKE_INSTALL_PREFIX={LOCAL_SDK}",
                    f"-DLLVM_DISTRIBUTION_COMPONENTS={components}"],check=True)
    if not configure_only:
        subprocess.run(["cmake","--build",build,"--target","install-distribution"],check=True)
        (LOCAL_SDK/".complete").touch()


@contextlib.contextmanager
def build_lock(exclusive=False):
    # Shared by builds/evaluations. Cleanup and SDK installation need exclusive access.
    project = report.digest(os.fsencode(ROOT))[:16]
    path = Path("/tmp") / f"llvm-ra-build-{project}.lock"
    fd = os.open(path, os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600)
    try:
        mode = fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH
        try:
            fcntl.flock(fd, mode | fcntl.LOCK_NB)
        except BlockingIOError:
            print("build directory busy", file=sys.stderr)
            raise SystemExit(os.EX_TEMPFAIL) from None
        yield
    finally:
        os.close(fd)


def clean():
    build = ROOT / "build"
    if build.is_symlink():
        raise ValueError("unexpected symlink at build/")
    if build.exists():
        trash = Path.home() / ".Trash" / ("RA-build-" + uuid.uuid4().hex)
        build.rename(trash)
        print(f"build/ → {trash}")


def driver_build():
    with tempfile.TemporaryDirectory(prefix="llvm-ra-driver-") as workspace:
        revision, _ = snapshot(Path(workspace))
        from build_plugin import build_plugin
        from native_compile import prepare_driver
        for product in (prepare_driver(SDK), build_plugin(SDK), build_plugin(SDK, snapshot=True),
                        build_plugin(SDK, avr=True)):
            print(f"{revision[:12]}  {product}")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    sub = cli.add_subparsers(dest="cmd", required=True)
    for cmd in ("build", "eval"):
        p = sub.add_parser(cmd, help="compile both arms" if cmd=="build" else "compile, measure and validate")
        p.add_argument("board", choices=BOARDS)
        p.add_argument("cases", nargs="*")
        p.add_argument("--suite", choices=SUITES, default="beebs")
        p.add_argument("--all", action="store_true")
        p.add_argument("--clang-opt", action="append", default=[])
        p.add_argument("--llc-opt", action="append", default=[])
        p.add_argument("--flow-opt", action="append", default=[],
                       help="override one Flow preset option, e.g. --flow-opt=-flow-ra-commit-gaps=false (repeatable)")
        if cmd=="eval":
            p.add_argument("--refresh-greedy", action="store_true")
    sub.add_parser("list").add_argument("--suite", choices=SUITES, default="beebs")
    p = sub.add_parser("summary", help="current five-architecture benchmark overview")
    p.add_argument("--board", "--arch", dest="boards", type=str.lower, choices=report.ARCHES,
                   nargs="+", action="extend", help="show only the selected boards")
    p.add_argument("--watch", nargs="?", const=2.0, type=live.watch_interval, metavar="SECONDS",
                   help="refresh until Ctrl-C (default interval: 2 seconds)")
    p.add_argument("--json", action="store_true")
    p = sub.add_parser("report", help="revalidate a saved run without board access")
    p.add_argument("run")
    p.add_argument("--json",action="store_true")
    sub.add_parser("clean", help="move build/ to Trash, keep measurements")
    sub.add_parser("driver-build", help="build the native LLVM driver and its plugins")
    sub.add_parser("llvm-build").add_argument("--configure-only", action="store_true")
    args = cli.parse_args()
    configure_env()
    if args.cmd == "list":
        print("\n".join(cases(args.suite)))
    elif args.cmd == "summary":
        pinned.verify()
        boards = list(dict.fromkeys(args.boards or report.ARCHES))
        live.summary(RESULTS, boards, args.watch, args.json)
    elif args.cmd == "report":
        pinned.verify()
        if Path(args.run).name != args.run:
            raise ValueError("specify a run ID")
        result = report.read_run(RESULTS/args.run)
        if args.json:
            print(json.dumps(result,indent=2))
        else:
            report.display(result)
        if result["status"] == "failed":
            raise ValueError(f"incomplete run: {result['error'] or 'evaluation stopped'}")
        if result["excluded"]:
            raise ValueError("incomplete run")
    elif args.cmd in ("llvm-build", "clean"):
        with build_lock(exclusive=True):
            if args.cmd == "clean":
                clean()
            else:
                llvm_build(args.configure_only)
    elif args.cmd == "driver-build":
        with build_lock():
            driver_build()
    else:
        with board_lock(args.board) if args.cmd=="eval" else contextlib.nullcontext() as lease:
            with build_lock():
                execute(args, lease)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(f"ra: {error}")

"""Rebuild Embench SRAM images with the frozen driver (flow-direct)."""
import hashlib, json, os, re, shutil, subprocess, sys
from pathlib import Path

WORK = Path(__file__).resolve().parents[1]
FD = WORK.parent / "professor-review/first-review/handoff-tool/flow-direct"
SDK = WORK / "toolchains/llvm-nightly-sdk"
EMB = WORK / "ra-publication/embench-iot"
OUT = Path(os.environ.get("EMBENCH_OUT", "/Users/dayo/RA/research/work/bench-extra/embench-full/images"))
HERE = WORK / "ra-publication/embedded"
LOCAL = WORK / "corpus"
DRIVER = FD / "driver"
# Data region sizes follow the real SRAM windows: STM32H533 has 272 KiB at
# 0x20000000, ESP32-C6 has 512 KiB at 0x40800000. The stack keeps the top 32 KiB.
starts = {"h533": 0x20002000, "c6": 0x40810000}
lengths = {"h533": 0x42000, "c6": 0x70000}
ENV = dict(os.environ, LLVM_PREFIX=str(SDK),
           DYLD_FALLBACK_LIBRARY_PATH="/opt/homebrew/opt/zstd/lib")

def run(*args, env=None):
    p = subprocess.run([str(a) for a in args], capture_output=True, text=True,
                       errors="replace", env=env or ENV)
    if p.returncode:
        raise RuntimeError(" ".join(str(a) for a in args) + "\n" + p.stderr[-2500:])
    return p.stdout

def count_slots(path):
    stores = reloads = 0
    for doc in re.split(r"(?m)^---[ \t]*\n(?=name:)", path.read_text())[1:]:
        header, sep, body = doc.partition("body:             |\n")
        if not sep: continue
        slots = set(re.findall(r"id: (\d+),[^\n]*type: spill-slot", header.split("\nstack:",1)[1]))
        ops = {k for k,i in re.findall(r"\b(load|store) \(s\d+\) (?:into|from) %stack\.(\d+)\b", body) if i in slots}
        stores += "store" in ops; reloads += "load" in ops
    return stores, reloads

GAPS = [] if os.environ.get("EMBENCH_NO_COMMIT_GAPS") == "1" else ["-flow-ra-commit-gaps"]
POLICY = json.loads(os.environ["FLOW_POLICY"]) if os.environ.get("FLOW_POLICY") else None


def build(board, program, mode, *, flow_options=None):
    target = "cortex-m33" if board.startswith("h533") else "esp32c6"
    triple = "thumbv8m.main-none-eabi" if board.startswith("h533") else "riscv32-unknown-elf"
    cf = (["-mcpu=cortex-m33","-mthumb","-mfloat-abi=soft"] if board.startswith("h533")
          else ["-march=rv32imac_zicsr_zifencei","-mabi=ilp32"])
    sources = sorted((EMB/"src"/program).glob("*.c"))
    dest = OUT/board/program/mode; dest.mkdir(parents=True, exist_ok=True)
    newlib = Path(run("arm-none-eabi-gcc","-print-sysroot").strip())/"include"
    front = [SDK/"bin/clang","-target",triple,*cf,"-ffreestanding","-ffunction-sections",
             "-fdata-sections","-I",EMB/"support","-isystem",newlib,"-DGLOBAL_SCALE_FACTOR=1","-DNDEBUG"]
    objs=[]; stores=loads=code=0
    for src in sources:
        ll = dest/(src.stem+".ll"); obj = dest/(src.stem+".o"); mir = dest/(src.stem+".mir")
        run(*front,"-O3",*os.environ.get("RA_BENCH_CFLAGS", "").split(),"-emit-llvm","-S",src,"-o",ll)
        extra = os.environ.get("LLC_EXTRA", "").split()
        if mode == "greedy":
            target_opts = (["-mcpu=cortex-m33"] if board.startswith("h533")
                           else ["-mattr=+m,+a,+c,+zicsr,+zifencei","-target-abi=ilp32"]) + extra
            run(SDK/"bin/llc","-O3","-verify-machineinstrs","-function-sections","-data-sections",
                *target_opts,
                "-regalloc=greedy","-filetype=obj",ll,"-o",obj)
            run(SDK/"bin/llc","-O3","-stop-after=stack-slot-coloring","-mcpu="+("cortex-m33" if board.startswith("h533") else "esp32c6"), ll,"-o",mir)
        else:
            flags = [*GAPS, *POLICY[str(board)]] if flow_options is None else flow_options
            target_opts = (["-mcpu=cortex-m33"] if board.startswith("h533")
                           else ["-mattr=+m,+a,+c,+zicsr,+zifencei","-target-abi=ilp32"]) + extra
            run(SDK/"bin/llc","-O3","-verify-machineinstrs","-function-sections","-data-sections",
                *target_opts,
                "-regalloc=project-flow", *flags,
                "-filetype=obj",ll,"-o",obj,
                env=dict(ENV, DYLD_INSERT_LIBRARIES=os.environ["FLOW_PLUGIN"]))
            run(SDK/"bin/llc","-O3",*target_opts,
                "-regalloc=project-flow", *flags,
                "-stop-after=stack-slot-coloring", ll, "-o", mir,
                env=dict(ENV, DYLD_INSERT_LIBRARIES=os.environ["FLOW_PLUGIN"]))
        s,l = count_slots(mir); stores+=s; loads+=l
        text = run(SDK/"bin/llvm-objdump","-h",obj)
        code += sum(int(v,16) for v in re.findall(r"(?m)^\s*\d+\s+\.text(?:\.\S+)?\s+([0-9a-f]+)\b", text))
        objs.append(obj)
    return dest, objs, code, stores, loads


prog_uses_adapter = True


def port_sources(suite, src, work):
    patch = LOCAL / "adapter/ports" / suite / (src.name + ".patch")
    if not patch.is_file():
        return src
    staged = work / "source" / src.name
    staged.parent.mkdir(parents=True, exist_ok=True)
    if staged.exists():
        import tempfile
        staged = Path(tempfile.mkdtemp(dir=staged.parent)) / src.name
    shutil.copytree(src, staged)
    subprocess.run(["/usr/bin/patch", "-F", "0", "-s", "-p1", "-i", patch], cwd=staged, check=True)
    return staged


def link(board, program, mode, dest, objs, code, stores, loads):
    key = "h533" if board.startswith("h533") else "c6"
    origin, size = starts[key], lengths[key]
    ld = dest/"link.ld"
    # Keep only the hardware entry fixed. Resolve every other symbol from this ELF.
    ld.write_text(f"""ENTRY(bench_start)
MEMORY {{ SRAM (rwx) : ORIGIN = {origin:#x}, LENGTH = {size:#x} }}
SECTIONS {{
  .start : {{ KEEP(*(.text.start)) }} > SRAM
  .text : {{ *(.text .text.*) }} > SRAM
  .rodata : {{ *(.rodata .rodata.*) *(.srodata .srodata.*) }} > SRAM
  .data : ALIGN(16) {{ data_start = .; *(.data .data.*) *(.sdata .sdata.*) data_end = .; }} > SRAM
  /* RISC-V local-exec TLS addresses thread variables off tp with offset 0, so
     the thread block has to live in RAM and tp has to point at it. */
  .tdata : ALIGN(16) {{ tls_start = .; *(.tdata .tdata.*) tls_end = .; }} > SRAM
  .tbss (NOLOAD) : ALIGN(16) {{ *(.tbss .tbss.*) tls_bss_end = .; }} > SRAM
  .snapshot (NOLOAD) : {{
    . = ALIGN(16);
    data_snapshot = .;
    . += (data_end - data_start + 15) & ~15;
    data_snapshot_end = .;
    tls_snapshot = .;
    . += (tls_bss_end - tls_start + 15) & ~15;
    tls_snapshot_end = .;
  }} > SRAM
  .bss (NOLOAD) : {{ bss_start = .; *(.bss .bss.* .sbss .sbss.* COMMON) bss_end = .; }} > SRAM
  .repeat (NOLOAD) : {{ KEEP(*(.repeat)) }} > SRAM
  .report (NOLOAD) : {{ KEEP(*(.report)) }} > SRAM
  _end = ALIGN(16);
  end = _end;
  __heap_start = _end;
  bench_stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
  __heap_end = bench_stack_top - 32768;
  ASSERT(_end <= __heap_end, "image and snapshots exceed SRAM reserved for data")
}}
""")

    # BEEBS goes through the fixed-sample adapter, whose report carries 12
    # cycle samples plus return values and state digests (160 bytes). Embench
    # uses the stock harness, whose report is only the 4-word header and 12
    # sample words (64 bytes).
    report_size = 160 if prog_uses_adapter else 64
    support = OUT/board/"support"
    support.mkdir(parents=True, exist_ok=True)
    newlib = Path(run("arm-none-eabi-gcc", "-print-sysroot").strip())/"include"
    cf = (["-mcpu=cortex-m33","-mthumb","-mfloat-abi=soft"] if board.startswith("h533")
          else ["-march=rv32imac_zicsr_zifencei","-mabi=ilp32"])
    front = [SDK/"bin/clang","-target",("thumbv8m.main-none-eabi" if board.startswith("h533") else "riscv32-unknown-elf"),
             *cf,"-ffreestanding","-ffunction-sections","-fdata-sections",
             "-I",EMB/"support","-isystem",newlib,"-DGLOBAL_SCALE_FACTOR=1","-DNDEBUG"]
    startup = LOCAL/"adapter/c6_start.S" if board.startswith("c6") else HERE/(("h533" if board.startswith("h533") else board)+"-start.S")
    parts = [(startup,"start"),(LOCAL/"adapter/harness.c","harness"),
             (HERE/"memory.c","memory"),(EMB/"support/beebsc.c","beebsc")]
    if board.startswith("c6"):
        parts.append((LOCAL/"adapter/c6_support.c","c6-support"))
    for file, name in parts:
        built = support/(name+".o")
        if not built.is_file() or built.stat().st_mtime_ns < file.stat().st_mtime_ns:
            run(*front,"-fno-builtin","-O2","-c",file,"-o",built)
    elf, image = dest/"program.elf", dest/"program.bin"
    linker = (["arm-none-eabi-gcc","-nostdlib","-mthumb","-mcpu=cortex-m33"] if board.startswith("h533")
              else ["/opt/ST/STM32CubeCLT_1.21.0/st-arm-clang/bin/ld.lld","-m","elf32lriscv","--no-relax"])
    names = ["start","harness","memory","beebsc"] + (["c6-support"] if board.startswith("c6") else [])
    objects = [support/(n+".o") for n in names]
    if board.startswith("h533"):
        libraries = ["-lm","-lgcc","-lc","-lnosys","-lgcc"]
    else:
        libc = WORK / "ra-publication/expanded-mcu/rv32-runtime/libc.a"
        libgcc = Path(run("riscv64-elf-gcc",*cf,"-print-libgcc-file-name").strip())
        libraries = ["--undefined=_ctype_b","--defsym=_ctype_=_ctype_b+127",libc,libgcc]
    run(*linker,"-T",ld,*objects,*objs,*libraries,"-o",elf)
    run(SDK/"bin/llvm-objcopy","-O","binary",elf,image)
    syms = {m[2]: int(m[1],16) for m in re.finditer(
        r"(?m)^([a-f0-9]+) \w (\w+)$", run(SDK/"bin/llvm-nm",elf))}
    if syms["bench_start"] != origin:
        raise ValueError("startup does not match the board load address")
    result = dict(board=board, program=program, mode=mode,
                  sha256=hashlib.sha256(image.read_bytes()).hexdigest(), origin=origin,
                  entry=syms["bench_start"], benchmark=syms["benchmark"],
                  callback=syms.get("pjpeg_need_bytes_callback"), stop=syms.get("bench_done"), report=syms["report"], report_size=report_size,
                  repeat=syms.get("flow_repeat"),
                  data_start=syms["data_start"], bss_end=syms["bss_end"],
                  image_size=image.stat().st_size, code_bytes=code,
                  spill_stores=stores, spill_reloads=loads)
    (dest/"manifest.json").write_text(json.dumps(result, indent=2)+"\n")
    return result

def plugin_path():
    """Newest flow plugin the driver built; the driver hashes its sources.

    Resolved lazily: importing this module must not require the plugin, because
    the hosted campaign imports it only for the board-style linker helpers and
    never runs an image link.
    """
    suffix = "flow.dylib" if sys.platform == "darwin" else "flow.so"
    found = sorted(Path.home().joinpath(".cache/flow-ra").glob(f"*/{suffix}"),
                   key=lambda p: p.stat().st_mtime)
    if not found:
        raise SystemExit(f"run the driver once to build {suffix}")
    return found[-1]

if __name__ == "__main__":
    board, program, mode = sys.argv[1], sys.argv[2], sys.argv[3]
    prog_uses_adapter = False
    try:
        dest, objs, code, stores, loads = build(board, program, mode)
        row = link(board, program, mode, dest, objs, code, stores, loads)
        print(board, program, mode, "code=%d image=%d" % (code, row["image_size"]))
    except Exception as e:
        print(board, program, mode, "FAIL", str(e)[-400:])

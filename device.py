"""Link the benchmark harness for a real board, flash it, and read back cycles.

Cortex-M33 (STM32H533) and ESP32-C6 images are SRAM images: they are written
with OpenOCD `load_image`, started at `bench_start`, and halted at a hardware
breakpoint on `bench_done`; the report struct is then read over the debug bus.
The Uno (ATmega328P) image is a flash image that prints `RESULT` lines on UART.

Everything here is process orchestration around LLVM/OpenOCD/avrdude; the code
under test is only what LLVM emitted for the two allocators.
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
HARNESS = HERE / "harness"

MAGIC = 0x52415055
CYCLES_OFFSET = 20
CHECKSUMS_OFFSET = CYCLES_OFFSET + 4 * 8


class DeviceError(RuntimeError):
    pass


def _run(command, **kwargs):
    result = subprocess.run([str(part) for part in command], text=True,
                            capture_output=True, **kwargs)
    if result.returncode:
        detail = (result.stderr or result.stdout or "").strip()
        raise DeviceError(f"failed: {' '.join(str(c) for c in command[:2])}\n{detail}")
    # OpenOCD writes its script output to stderr, so keep both streams.
    return result.stdout + result.stderr


def _llvm(prefix: Path, tool: str) -> Path:
    path = prefix / "bin" / tool
    if not path.is_file():
        raise DeviceError(f"missing {path}")
    return path


def _symbols(llvm: Path, elf: Path) -> dict:
    out = _run([_llvm(llvm, "llvm-nm"), elf])
    table = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            table[parts[2]] = int(parts[0], 16)
    return table


def _compile_object(source: Path, target: str, compiler, llvm: Path, outdir: Path,
                    extra=(), name: str = "bench") -> Path:
    """Compile the harness for the bare-metal target with clang."""
    obj = outdir / f"{name}-{target}.o"
    command = [_llvm(llvm, "clang"), "-x", "c", "-target", compiler["triple"],
               *compiler["clang"], "-O3", "-ffreestanding",
               "-ffunction-sections", "-fdata-sections", "-c", source, "-o", obj,
               *extra]
    _run(command)
    return obj


def _link_arm(prefix: dict, outdir: Path, kernel: Path) -> Path:
    llvm, compiler, tools = prefix["llvm"], prefix["compiler"], prefix["tools"]
    gcc = _tool("arm-none-eabi-gcc", tools.get("arm_gcc"))
    bench = _compile_object(HARNESS / "bench.c", "cortex-m33", compiler, llvm, outdir)
    start = outdir / "start-m33.o"
    _run([_llvm(llvm, "clang"), "-x", "assembler", "-target", compiler["triple"],
          "-mcpu=cortex-m33", "-mthumb", "-c", HARNESS / "start-m33.S", "-o", start])
    elf = outdir / "image.elf"
    _run([gcc, "-nostdlib", "-mthumb", "-mcpu=cortex-m33", "-T",
          HARNESS / "link-m33.ld", start, bench, kernel, "-o", elf,
          "-lc", "-lgcc", "-lnosys"])
    return elf


def _link_riscv(prefix: dict, outdir: Path, kernel: Path) -> Path:
    llvm, compiler = prefix["llvm"], prefix["compiler"]
    linker = _tool("ld.lld", tools.get("lld"), str(llvm / "bin" / "ld.lld"))
    bench = _compile_object(HARNESS / "bench.c", "esp32c6", compiler, llvm, outdir)
    start = outdir / "start-riscv.o"
    _run([_llvm(llvm, "clang"), "-x", "assembler", "-target", compiler["triple"],
          "-march=rv32imac_zicsr_zifencei", "-mabi=ilp32", "-c",
          HARNESS / "start-riscv.S", "-o", start])
    elf = outdir / "image.elf"
    _run([linker, "-m", "elf32lriscv", "--no-relax", "-T", HARNESS / "link-riscv.ld",
          start, bench, kernel, "-o", elf])
    return elf


def _tool(name: str, *hints) -> str:
    """Find a cross tool on PATH or in the usual Homebrew/Arduino locations."""
    for candidate in (shutil.which(name), *hints):
        if candidate and Path(candidate).is_file():
            return str(candidate)
    raise DeviceError(f"{name} not found; add it to PATH or pass --toolchain")


def _link_avr(prefix: dict, outdir: Path, kernel: Path) -> Path:
    llvm, compiler, tools = prefix["llvm"], prefix["compiler"], prefix["tools"]
    ld = _tool("avr-ld",
               tools.get("avr_ld"),
               tools.get("toolchain", "") and Path(tools["toolchain"]) / "avr-binutils" / "bin" / "avr-ld")
    bench = _compile_object(HARNESS / "bench.c", "uno", compiler, llvm, outdir)
    runtime = _compile_object(HARNESS / "avr-runtime.c", "uno", compiler, llvm, outdir,
                              extra=("-O2",), name="avr-runtime")
    crt = outdir / "avr-crt.o"
    _run([_llvm(llvm, "clang"), "-x", "assembler", "-target", "avr",
          "-mmcu=atmega328p", "-c", HARNESS / "avr-crt.S", "-o", crt])
    elf = outdir / "image.elf"
    # Some Homebrew avr-binutils builds carry an @loader_path reference to
    # libzstd; expose the Homebrew copy when it is the only one present.
    env = dict(os.environ)
    zstd = Path("/opt/homebrew/opt/zstd/lib")
    if zstd.is_dir():
        env.setdefault("DYLD_FALLBACK_LIBRARY_PATH", str(zstd))
    _run([ld, "-m", "avr5", "-T", HARNESS / "avr.ld", crt, bench, runtime,
          kernel, "-o", elf], env=env)
    return elf


def link_image(prefix: dict, target: str, kernel: Path, outdir: Path) -> Path:
    outdir.mkdir(parents=True, exist_ok=True)
    device = prefix["spec"]["device"]
    if device == "arm":
        return _link_arm(prefix, outdir, kernel)
    if device == "riscv":
        return _link_riscv(prefix, outdir, kernel)
    return _link_avr(prefix, outdir, kernel)


# ---------------------------------------------------------------- OpenOCD

def _openocd_command(spec: dict) -> tuple:
    """Return (executable, arguments) for the board's OpenOCD."""
    board = spec.get("openocd_board", "")
    if spec["device"] == "riscv":
        candidates = [
            Path("/Users/dayo/RA/research/work/ra-publication/ra-mcu-nightly"
                 "/esp32c6/openocd-esp32/bin/openocd"),
            Path.home() / "RA/research/work/ra-publication/ra-mcu-nightly"
                         "/esp32c6/openocd-esp32/bin/openocd",
        ]
        for path in candidates:
            if path.is_file():
                scripts = path.parent.parent / "share" / "openocd" / "scripts"
                return path, ["-s", scripts, "-c", "set ESP_FLASH_SIZE 0",
                              "-f", f"board/{board}.cfg"]
        raise DeviceError("ESP32-C6 needs the esp-openocd build; pass --openocd")
    return Path("/usr/local/bin/openocd"), ["-f", f"board/{board}.cfg"]


def _capture_report(spec: dict, elf: Path, outdir: Path, board: str,
                    board_cfg: Path | None, openocd: Path | None) -> list:
    llvm = spec["llvm"]
    symbols = _symbols(llvm, elf)
    for name in ("bench_start", "bench_report"):
        if name not in symbols:
            raise DeviceError(f"{elf.name}: missing symbol {name}")
    start, report = symbols["bench_start"], symbols["bench_report"]
    report_size = 20 + 4 * 8 + 4 * 8
    image = outdir / "image.bin"
    _run([_llvm(llvm, "llvm-objcopy"), "-O", "binary", elf, image])

    executable, arguments = _openocd_command(spec)
    if openocd is not None:
        executable = Path(openocd)
    if not Path(executable).is_file():
        raise DeviceError(f"openocd not found at {executable}")
    if board_cfg is not None:
        arguments = [*arguments[:arguments.index("-f")], "-f", str(board_cfg)]

    halt = "wait_halt 5000\n" if spec["device"] == "riscv" else ""
    breakpoint = (f"bp {symbols['bench_done']:#x} 4 hw\n" if spec["device"] == "riscv"
                  else "")
    script = outdir / "run.cfg"
    script.write_text(f"""gdb_port disabled
tcl_port disabled
telnet_port disabled
adapter speed 10000
init
reset halt
{halt}load_image {image.name} {start:#x} bin
mww {report:#x} 0
{breakpoint}resume {start:#x}
wait_halt 20000
echo "STATUS\\n"
echo [read_memory {report:#x} 32 5]
echo "SUM\\n"
echo [read_memory {report + CYCLES_OFFSET:#x} 32 8]
echo "CHK\\n"
echo [read_memory {report + CHECKSUMS_OFFSET:#x} 32 4]
{"rbp " + hex(symbols["bench_done"]) + chr(10) if breakpoint else ""}shutdown
""")
    command = [executable, *arguments, "-f", str(script)]
    try:
        out = _run(command, cwd=outdir, timeout=120)
    except subprocess.TimeoutExpired:
        raise DeviceError("OpenOCD timed out")
    except DeviceError:
        log = outdir / "openocd.log"
        raise
    words = {}
    section = None
    for line in out.splitlines():
        if line.strip() in ("STATUS", "SUM", "CHK"):
            section = line.strip()
            words[section] = []
        elif section and line.strip().startswith("0x"):
            words[section] += [int(v, 16) for v in line.split()]
    status = words.get("STATUS", [])
    if len(status) < 4 or status[0] != MAGIC or status[1] != 2 or status[3] != 0:
        raise DeviceError(f"board reported status {status} (magic/status/failed)")
    cycles = words.get("SUM", [])[:4]
    checks = words.get("CHK", [])[:4]
    if len(cycles) != 4 or len(checks) != 4:
        raise DeviceError(f"short report: cycles={cycles} checksums={checks}")
    return list(zip(cycles, checks))


# -------------------------------------------------------------------- AVR

def _avrdude() -> str:
    return _tool("avrdude", "/opt/homebrew/bin/avrdude")


def _flash_and_read_avr(prefix: dict, elf: Path, outdir: Path, port: str) -> list:
    llvm = prefix["llvm"]
    hexfile = outdir / "image.hex"
    _run([_llvm(llvm, "llvm-objcopy"), "-O", "ihex", elf, hexfile])
    _run([_avrdude(), "-c", "arduino", "-p", "atmega328p", "-P", port,
          "-b", "115200", "-U", f"flash:w:{hexfile}:i"])
    import termios
    import tty
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        tty.setraw(fd)
        attributes = termios.tcgetattr(fd)
        attributes[4:6] = [termios.B9600, termios.B9600]
        termios.tcsetattr(fd, termios.TCSANOW, attributes)
        termios.tcflush(fd, termios.TCIFLUSH)
        import select
        data = b""
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline and b"DONE" not in data:
            if select.select([fd], [], [], 0.3)[0]:
                try:
                    data += os.read(fd, 4096)
                except BlockingIOError:
                    pass
    finally:
        os.close(fd)
    text = data.decode("ascii", "replace")
    if "DONE" not in text:
        raise DeviceError(f"Uno produced no complete run: {text[:200]!r}")
    rows = []
    for line in text.splitlines():
        match = re.match(r"RESULT\s+(\S+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
        if match:
            rows.append((int(match.group(2), 16), int(match.group(4), 16)))
    if len(rows) != 4:
        raise DeviceError(f"expected 4 RESULT lines, saw {len(rows)}")
    return rows


# ------------------------------------------------------------------ public

def measure(spec: dict, device: str, name: str, kernel: Path, outdir: Path,
            port: str | None = None, board_cfg: Path | None = None,
            openocd: Path | None = None, tools: dict | None = None) -> list:
    """Return [(cycles, checksum), ...] for the four kernels, in KERNELS order."""
    prefix = {"llvm": spec["llvm"], "compiler": spec["compiler"], "spec": spec,
              "tools": tools or {}}
    elf = link_image(prefix, device, kernel, outdir)
    if spec["device"] == "avr":
        chosen = port or spec.get("default_port")
        if not chosen:
            raise DeviceError("pass --port for the Uno (e.g. /dev/cu.usbmodem21101)")
        return _flash_and_read_avr(prefix, elf, outdir, chosen)
    return _capture_report(spec, elf, outdir, device, board_cfg, openocd)

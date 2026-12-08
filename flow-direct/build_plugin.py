"""Build the matching LLVM 24.0.0git host plugin once per source/toolchain revision."""
from hashlib import sha256
from pathlib import Path
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent


def llvm_prefix():
    override = os.environ.get("LLVM_PREFIX")
    search = [Path(override)] if override else [
        ROOT / ".llvm19", Path("/opt/homebrew/opt/llvm", ),
        Path("/usr/local/opt/llvm"), Path("/usr/lib/llvm-24")]
    for path in search:
        if all((path / "bin" / tool).is_file() for tool in ("llc", "clang")):
            return path.resolve()
    raise SystemExit("Set LLVM_PREFIX to an LLVM 24.0.0git installation with clang, llc and headers.")


def build_plugin(prefix, *, snapshot=False, avr=False):
    native = ROOT / "native"
    if avr:
        native /= "avr-fallback"
        compile_sources = [native / "FlowRA.cpp", native / "SpillResidency.cpp"]
        sources = [*compile_sources, *sorted(native.rglob("*.h"))]
        host_tools = [prefix / "bin/clang", prefix / "bin/llc"]
        library = "flow-avr"
    elif snapshot:
        sources = [native / "PressureSchedule.cpp"]
        compile_sources = sources
        host_tools = [prefix / "bin/opt"]
        library = "pressure-schedule"
    else:
        sources = [native / "FlowRA.cpp", native / "BlockGapPlan.h", native / "LoopResidency.h", native / "AllocationHints.h", native / "GapFlow.h",
                   native / "LoopEdgeCosts.h", native / "EncodingCosts.h", native / "RISCVFetchCosts.h",
                   native / "ThumbEncodingCosts.h",
                   native / "UndefInputCosts.h", native / "CopyHints.h", native / "SpillSlotLiveness.h",
                   native / "llvm19/RegAllocBase.h"]
        host_tools = [prefix / "bin/clang", prefix / "bin/llc"]
        library = "flow"
        compile_sources = sources[:1]
    for tool in host_tools:
        if not tool.is_file():
            raise SystemExit(f"LLVM 24.0.0git program required: {tool}")
    include = prefix / "include"
    config = include / "llvm/Config/llvm-config.h"
    abi = include / "llvm/Config/abi-breaking.h"
    # A release build of the same revision reports "24.0.0" without the git
    # suffix, and the packaged nightly SDKs are release builds.
    if not config.is_file() or not abi.is_file() or not re.search(
            r'^#define LLVM_VERSION_STRING "24\.0\.0(?:git)?(?:[-+][^"]*)?"', config.read_text(), re.M):
        raise SystemExit("LLVM 24 development headers are required.")
    compiler = shutil.which(os.environ.get("CXX", "c++"))
    if not compiler:
        raise SystemExit("Set CXX to a C++17 host compiler.")
    key = sha256()
    for path in [Path(__file__), *sources, config, abi]:
        key.update(path.read_bytes())
    for tool in [*host_tools, Path(compiler)]:
        key.update(str((tool.resolve(), tool.stat().st_mtime_ns)).encode())
    key.update(platform.machine().encode())
    base = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "flow-ra"
    cache = Path(os.environ.get("FLOW_CACHE_DIR", base)) / key.hexdigest()[:24]
    plugin = cache / (library + (".dylib" if sys.platform == "darwin" else ".so"))
    if plugin.is_file():
        return plugin
    for tool in host_tools:
        version = subprocess.check_output([tool, "--version"], text=True)
        if not re.search(r"\bversion 24\.0\.0(?:git)?\b", version):
            raise SystemExit(f"{tool} and the development headers must be LLVM 24.")
    link = ["-dynamiclib", "-Wl,-undefined,dynamic_lookup"] if sys.platform == "darwin" else ["-shared"]
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cache) as tmp:
        binary = Path(tmp) / plugin.name
        subprocess.run([compiler, "-pipe", "-std=c++17", "-O2", "-DNDEBUG", "-fno-rtti",
                        "-fno-exceptions", "-fPIC", "-I", include, *link,
                        *compile_sources, "-o", binary], check=True)
        binary.replace(plugin)
    return plugin

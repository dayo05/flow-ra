#!/usr/bin/env python3
"""Locate LLVM, prepare the native driver and plugins, then replace this process."""

from hashlib import sha256
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

from build_plugin import build_plugin


HERE = Path(__file__).resolve().parent


def prepare_driver(prefix):
    native = HERE / "native"
    tools = native / "tools"
    sources = [native / "AArch64AssemblyCost.cpp", tools / "ToolProcess.cpp",
               tools / "StaticCost.cpp", tools / "AArch64Placement.cpp",
               tools / "ThumbPlacement.cpp",
               tools / "flow-native-compile.cpp",
               *sorted((native / "avr").glob("*.cpp"))]
    headers = [native / "AArch64AssemblyCost.h", *sorted(tools.glob("*.h")),
               *sorted((native / "avr").glob("*.h"))]
    compiler = shutil.which(os.environ.get("CXX", "c++"))
    if not compiler:
        raise ValueError("Set CXX to a C++17 host compiler")
    shared = prefix / "lib" / ("libLLVM.dylib" if sys.platform == "darwin" else "libLLVM.so")
    if not shared.is_file():
        raise ValueError(f"The selected LLVM SDK needs the shared library {shared}")
    key = sha256()
    for path in [Path(__file__), *sources, *headers]:
        key.update(path.read_bytes())
    for tool in [Path(compiler), shared, prefix / "bin/llc"]:
        key.update(str((tool.resolve(), tool.stat().st_mtime_ns)).encode())
    base = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "flow-ra"
    folder = Path(os.environ.get("FLOW_CACHE_DIR", base)) / key.hexdigest()[:24]
    binary = folder / "flow-native-compile"
    if binary.is_file():
        return binary
    folder.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=folder) as scratch:
        output = Path(scratch) / binary.name
        # libLLVM is built with NDEBUG. MCSchedClassDesc changes layout when
        # assertions are on, so the driver must match the library exactly.
        subprocess.run([compiler, "-std=c++17", "-O2", "-DNDEBUG", "-idirafter", prefix / "include",
                        "-L", prefix / "lib", f"-Wl,-rpath,{prefix / 'lib'}", *sources,
                        "-lLLVM", "-o", output], check=True)
        output.replace(binary)
    return binary


def main():
    default = HERE.parent / "research/work/toolchains/llvm-nightly-sdk"
    if (HERE / ".llvm19").is_dir():
        default = HERE / ".llvm19"
    sdk = Path(os.environ.get("LLVM_PREFIX", default)).resolve()
    compiler = prepare_driver(sdk)
    allocation = build_plugin(sdk)
    pressure = build_plugin(sdk, snapshot=True)
    os.environ["FLOW_AVR_PLUGIN"] = str(build_plugin(sdk, avr=True))
    os.execv(compiler, [str(compiler), str(sdk), str(allocation), str(pressure), *sys.argv[1:]])


if __name__ == "__main__":
    main()

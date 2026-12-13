# FlowRA on STM32H533 and ESP32-C6

The local release tag is `h533-c6-20261213.1`. The frozen driver is `2d71bee68e11435125cceb3138ecdd6dded9738de87aa42645f5920159c0713a`. Start with the [flag guide](driver/FLAGS.md) for the compiler and allocator options, the [complete benchmark tables](driver/BENCHMARKS.md) for individual cycle counts, or the [actual presets](driver/presets.json) for the ordered arguments.

| Board | Tasks | Win / Draw / Loss | Geometric mean vs Greedy | Worst | Above +3% |
|---|---:|---:|---:|---:|---:|
| H533 | 148 | 38 / 89 / 21 | −1.035% | +2.825% | 0 |
| C6 | 149 | 47 / 83 / 19 | −1.506% | +2.966% | 0 |

A draw includes both endpoints of ±1%. The cap is an observation for these workloads. It is checked per task against Greedy using unrounded counts. BEEBS `ud` used fewer cycles on both boards. The only exclusion was H533 TACLeBench `mpeg2`, which exceeded SRAM by 11,080 bytes during the Greedy link at normal `-O3`. C6 ran the full TACLeBench suite.

## Standalone H533 and C6 compilation

[compile.py](compile.py) compiles one C file without a board. The checkout contains the [sample kernels](kernels/kernels.c), [preset lists](driver/presets.json), LLVM 24 SDK and the exact [Flow plugin](reproduction/flow.dylib) used for the board experiments. Run the following commands from the root of this release on Apple silicon macOS with Homebrew zstd and Python 3.11 or newer.

```text
python3 compile.py h533
python3 compile.py c6
python3 compile.py cortex-m33 kernels/kernels.c --outdir build/m33
python3 compile.py esp32c6 kernels/kernels.c --outdir build/esp32c6
```

Substitute any freestanding C source for `kernels/kernels.c`. Use repeated `-I` and `-D` options for extra include directories and definitions. The default output directory is `build/h533` or `build/c6`. Each invocation emits one optimized `.ll` file and two objects, `<stem>-greedy.o` and `<stem>-flow.o`. Both objects use the same IR. Only Flow loads the plugin and receives the board's preset options. This standalone path omits the suite adapters, runtime link, device access and timing. It uses `-fomit-frame-pointer` like the BEEBS and TACLeBench frontends.

Use `--dry-run` to inspect the compiler arguments without running LLVM. `--flow-root` selects another checkout of this layout. Supply `--llvm` and `--plugin` together to use a different matched macOS toolchain and plugin pair. The interface tests exercise both presets, aliases, file handling, failure paths and compiler invocations with simulated subprocesses.

```text
python3 compile.py h533 --dry-run
python3 compile.py c6 --dry-run
python3 -IB reproduction/test_compile.py -v
```

For benchmark builds and measurements use [tools/ra-agent](tools/ra-agent) with its [sandbox profile](tools/ra-agent.sb) and the commands below. The helper compiles the driver from source and validates the benchmark protocol. The standalone script uses the bundled plugin by default, so editing the C++ source requires a new matching plugin to change its behavior.

## Verify a checkout without boards

Clone the Git bundle into a new directory with ordinary Git, preserving symlinks and executable bits. The source checkout and Git bundle are interchangeable. From the root of the checkout, run the commands on separate lines. The offline verifier needs Python 3.11 or later and a Unix-like system.

```text
git describe --tags --exact-match HEAD
git fsck --full
python3 -IB reproduction/verify.py
```

The verifier checks [file hashes, executable bits and link destinations](reproduction/files.json), the existing RA driver and protocol fingerprints, the SDK, the measured plugin, the C6 board tool and the two preset lists recorded in the six full evaluations and six independent repeats. The verifier does not run a compiler or access a board.

From the checkout's `driver/` directory, each command below replays a full suite with the original official helper. It rechecks the capture hashes, sample format, program results and agreement between allocators before computing cycle ratios.

```text
../ra report 20261213-085318-h533-bc780bbf4f
../ra report 20261213-090521-h533-adf780824b
../ra report 20261213-091605-h533-642a316c29
../ra report 20261213-085321-c6-77f1e52690
../ra report 20261213-090146-c6-7914932857
../ra report 20261213-090946-c6-cb709b12ea
```

Use `../ra summary --board h533 c6` for the board overview. It includes historical comparisons and may show new evaluations too. The six IDs above define the frozen tables. [freeze.json](reproduction/freeze.json) indexes all 34 included evaluations and [reports](reproduction/reports/) contains the corresponding official JSON output. Each report's original absolute source path records provenance. The helper resolves the local data by run ID in the new checkout.

## Rebuild and measure

The hardware workflow targets Apple silicon macOS. It was measured with macOS 27.2, Xcode and Command Line Tools 27.2. Use a fresh checkout in a compatible environment. The paths below match the original installation at `/Users/dayo/RA`. Preserve an existing checkout. For a separate installation, use its actual absolute helper path from its own `driver/` directory. Managed agent environments must already permit the helper at that location.

| Requirement | Details |
|---|---|
| Included | The `ra` launcher, `tools/ra-agent`, `tools/ra-agent.sb`, Python helper modules, locks, measurement protocol, all pinned workload inputs, adapters, link support, RV32 libc, and the project C6 OpenOCD binary and scripts. |
| LLVM SDK | The Apple silicon LLVM 24 tools, headers, runtime libraries and Clang resource headers are in `research/work/toolchains/llvm-nightly-sdk`. The original SDK's host-specific directory links have been materialized. The SDK revision is `63b30c97f6082ebf34b31bdd81bb50df7672b67b`. |
| Common external tools | The launcher uses `/opt/homebrew/bin/python3` (3.15.2 here), macOS sandbox-exec, system C++17 tools and patch, and Homebrew zstd 1.5.7. Arm GNU Toolchain 15.2.rel1 must provide `arm-none-eabi-gcc` on the launcher's PATH for both boards' newlib headers. |
| H533 external tools | Arm GNU linker and libraries, plus the system OpenOCD executable at `/usr/local/bin/openocd` with `board/st_nucleo_h5.cfg` and matching target scripts. |
| C6 external tools | Homebrew `riscv64-elf-gcc` 16.2.0 supplies libgcc. STM32CubeCLT 1.21.0 supplies `/opt/ST/STM32CubeCLT_1.21.0/st-arm-clang/bin/ld.lld`. |
| Hardware | Connect the target with a single identifiable probe for that board. The helper acquires the board lock and checks probe continuity. A busy board returns exit code 75. |

[Host tool fingerprints](reproduction/host-tools.json) record the external executable identities. The measurement manifests record script hashes. The snapshot contains the project SDK and its licenses. System packages and the full LLVM source tree are external. Use `driver-build` with the included SDK. A different SDK in `build/llvm-sdk` with a `.complete` marker takes precedence and changes the experiment. The exact measured [Flow plugin](reproduction/flow.dylib) is kept as a reference. The helper builds its own plugin from the frozen driver in its normal cache.

Run each line separately from `/Users/dayo/RA/driver` with the project installed at its original location. These checks need the build tools and can run without a board.

```text
/Users/dayo/RA/tools/ra-agent driver-build
/Users/dayo/RA/tools/ra-agent build h533 --suite beebs ud
/Users/dayo/RA/tools/ra-agent build c6 --suite beebs ud
```

For a full hardware pass, run each suite once. H533 TACLeBench uses the explicit 49-case list because `--all` would also select `mpeg2`. The C6 command uses all 50. These commands keep the measured board settings and request fresh measurements of both allocators. Omitting `--refresh-greedy` permits validated Greedy capture reuse on an unchanged board session.

```text
/Users/dayo/RA/tools/ra-agent eval h533 --suite beebs --all --refresh-greedy
/Users/dayo/RA/tools/ra-agent eval h533 --suite tacle binarysearch bitcount bitonic bsort complex_updates countnegative crc fac fft filterbank fir2dim iir insertsort jfdctint lms ludcmp matrix1 md5 minver pm prime quicksort recursion sha st adpcm_dec adpcm_enc ammunition anagram audiobeam cjpeg_transupp cjpeg_wrbmp dijkstra epic fmref g723_enc gsm_dec gsm_encode h264_dec huff_dec huff_enc ndes petrinet rijndael_dec rijndael_enc statemate susan lift powerwindow --refresh-greedy
/Users/dayo/RA/tools/ra-agent eval h533 --suite embench --all --refresh-greedy
/Users/dayo/RA/tools/ra-agent eval c6 --suite beebs --all --refresh-greedy
/Users/dayo/RA/tools/ra-agent eval c6 --suite tacle --all --refresh-greedy
/Users/dayo/RA/tools/ra-agent eval c6 --suite embench --all --refresh-greedy
```

The board harness measures cycles per window. The fresh capture order is Greedy, Flow, Flow, Greedy. Each capture has 12 samples. The helper validates return values and state digests and reduces valid samples. For each task the percentage change is `100 × (Flow / Greedy − 1)`. Across tasks the geometric mean is `100 × (exp(mean(log(Flow / Greedy))) − 1)`. A win means more than 1% fewer cycles. A loss means more than 1% more cycles.

The [driver notes](driver/README.md) contain the experiment history. The [source build failure](reproduction/diagnostics/20261213-055810-h533-7c4414eb21/run.json) and the separate H533 no-unroll diagnostic are kept outside the six scored runs. Each completed run includes its manifest, image metadata, capture manifests and raw cycle buffers, including copies of any reused Greedy samples. The archive omits baseline pointers, temporary build products, device logs and unrelated experiments. Historical comparison runs preserve their measurements and recorded parameters. The committed source is the final driver.

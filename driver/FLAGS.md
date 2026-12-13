# H533 and ESP32-C6 compiler and allocator guide

This guide describes the six full-suite runs of driver `2d71bee68e11` on 2026-12-13. [Benchmark results](BENCHMARKS.md) gives every cycle count and run ID. [presets.json](presets.json) contains the exact ordered Flow arguments. The tables below explain all 36 H533 entries and all 27 C6 entries, including explicit off switches.

| Setting | STM32H533 | ESP32-C6 |
|---|---|---|
| Board selector and build label | `h533` → `h533tr` | `c6` → `c6dy` |
| ISA and ABI | Armv8-M Mainline, Thumb, software floating point | RV32IMAC with Zicsr and Zifencei, ILP32 |
| Core allocation strategy | Thumb encoding cost, pressure-sensitive ordering and spill forwarding | Loop residency, dynamic spill cost and compressed instruction placement |
| Early reload limit | 3 independent instructions | 1 independent instruction |
| Default coverage | 80 BEEBS, 49 TACLeBench, 19 Embench | 80 BEEBS, 50 TACLeBench, 19 Embench |
| Measured worst change against Greedy | +2.825% on Embench `aha-mont64` | +2.966% on TACLeBench `bitonic` |

## Which configuration runs

`ra-agent eval` and `ra-agent build` select the board list from the driver's [presets.json](presets.json). The helper replaces entries with the same option name if given `--flow-opt`. It records the final list as `allocator_options` in each `run.json`. The three override lists `flow_options`, `clang_options`, and `llc_options` were empty in every full run. The board labels select the target and ABI. The historical arrays in the campaign scripts and the standalone native compiler have separate defaults. For these results use the helper and the board preset.

Clang emits optimized LLVM IR. LLVM's `llc` then emits objects for two arms of the comparison. Greedy uses `-regalloc=greedy`. Flow loads the matching plugin and uses `-regalloc=project-flow` plus the board settings below. Both use the same input, target flags, optimization level, startup support and linker setup. The allocator makes decisions from machine instructions, live ranges and estimated execution frequencies. The +3% cutoff is a check on measured results. It does not select code at compile time.

## Target and compiler flags

| Scope | Flag | Purpose |
|---|---|---|
| H533 Clang | `-target thumbv8m.main-none-eabi` | Emit bare-metal Thumb code for the Armv8-M Mainline architecture and embedded ABI. |
| H533 Clang and llc | `-mcpu=cortex-m33` | Select Cortex-M33 instructions and scheduling. This CPU also gates the Thumb encoding model. |
| H533 Clang | `-mthumb` | Use Thumb instruction encodings, which can be 16 or 32 bits wide. |
| H533 Clang | `-mfloat-abi=soft` | Use software floating-point operations and the corresponding calling convention. |
| C6 Clang | `-target riscv32-unknown-elf` | Select the 32-bit bare-metal RISC-V ELF target. |
| C6 Clang | `-march=rv32imac_zicsr_zifencei` | Enable the integer base ISA, multiply/divide, atomics, compressed instructions, CSR access and instruction-fetch fences. |
| C6 Clang | `-mabi=ilp32` | Use 32-bit integers, longs and pointers with the integer calling convention. |
| C6 llc | `-mattr=+m,+a,+c,+zicsr,+zifencei` | Enable the matching extensions in code generation. The C extension permits 16-bit encodings. |
| C6 llc | `-target-abi=ilp32` | Match the frontend's register passing and data layout when producing objects. |
| Both, Clang and llc | `-O3` | Enable aggressive IR and machine optimization. Loop unrolling follows LLVM's normal heuristics. |
| Both, Clang | `-ffreestanding` | Compile for the board runtime without assuming a hosted C environment. |
| Both, Clang | `-ffunction-sections`, `-fdata-sections` | Request separate sections for functions and data. Section layout can affect instruction addresses. |
| Both, Clang | `-DNDEBUG` | Disable standard C assertions. The benchmark's return and state checks still run. |
| Both, Clang | `-S -emit-llvm` | Write text IR for the code generator. |
| Both, llc | `-verify-machineinstrs` | Check machine instruction consistency during code generation. |
| Both, llc | `-function-sections`, `-data-sections`, `-filetype=obj` | Preserve section separation and produce linkable objects. |
| Both, llc | `-regalloc=greedy` | LLVM's Greedy allocator supplies the reference cycle count for each task. |
| Both, llc | `-regalloc=project-flow` | Use Flow's residency, assignment, spill handling and physical register placement. |

### Suite and support differences

| Scope | Flags or step | Purpose |
|---|---|---|
| All suites | `-I`, `-isystem` | Select the suite and adapter headers and the Arm GNU sysroot's newlib headers. Both boards use these headers. |
| BEEBS and TACLeBench | `-fomit-frame-pointer` | Allow the compiler to free the frame pointer where legal. Embench does not explicitly request this flag. |
| BEEBS and TACLeBench | `-DHAVE_BOARDSUPPORT_H=1`, `-DHAVE_CHIPSUPPORT_H=1` | Enable the supplied board and chip interfaces. |
| BEEBS | `-Dbenchmark=flow_benchmark_body` | Give the original body a separate name so the adapter controls repetition and checks. Source-specific defines come from the benchmark Makefile. |
| BEEBS when hooks exist | `-DFLOW_ADAPTER_EXTERNAL_HOOKS=1` | Use the workload's initialization, warm-up and verification hooks. |
| TACLeBench | `-std=gnu11`, `-w`, `-Dmain=tacle_orig_main` | Select GNU C11, silence source warnings and let the adapter invoke the renamed program entry. |
| Embench and shared support | `-DGLOBAL_SCALE_FACTOR=1` | Use the suite's unit scale. The harness separately sets repetitions per measurement window. |
| BEEBS and TACLeBench, Flow | `-flow-ra-report=<path>` | Write allocator diagnostics. The temporary output path has no allocation policy. |
| Embench diagnostics | `-stop-after=stack-slot-coloring` | Produce a separate machine IR dump for spill accounting. Only the object-producing invocation supplies measured code. |
| Startup and harness | `-fno-builtin -O2 -c` | Compile fixed support objects without builtin substitutions. Each arm uses the same support code. |
| H533 link | `arm-none-eabi-gcc -nostdlib -mthumb -mcpu=cortex-m33` | Supply the project's startup, SRAM linker script and explicit libraries in order `-lm -lgcc -lc -lnosys -lgcc`. |
| C6 link | `ld.lld -m elf32lriscv --no-relax` | Link 32-bit RISC-V objects without linker relaxation, preserving the code generator's layout choices. |
| C6 runtime | `--undefined=_ctype_b`, `--defsym=_ctype_=_ctype_b+127` | Resolve the character table for the bundled RV32 libc and link the matching RISC-V libgcc. |
| Both boards | `-T <link.ld>`, `llvm-objcopy -O binary` | Place startup, code, data and snapshots in SRAM and extract the flat image. The linker reserves 32 KiB for the stack. |

Only H533 TACLeBench `mpeg2` is excluded. Its default Greedy image exceeded SRAM by 11,080 bytes. A separate diagnostic used `--clang-opt=-fno-unroll-loops` on both arms to reduce code size. No full-suite result uses that flag. The C6 run includes `mpeg2` at the default `-O3`.

## Reading the allocator tables

A **live interval** spans the points where a value must be available. Overlapping values compete for physical registers. A **spill** saves a value to a private stack slot. A **reload** brings it back. **Rematerialization** recreates a cheap value, such as a constant, from its inputs. **Recoloring** changes an existing physical assignment to free a register or improve an encoding.

Flow builds a minimum-cost flow problem over gaps between uses. Keeping a value through a gap consumes register capacity and saves a later recovery. Mandatory uses and physical constraints take precedence. The allocator orders live intervals, checks register interference, and tries moves, eviction or splitting when registers run out. Later passes can remove redundant traffic and select cheaper encodings. These costs are estimates. Actual cycle measurements come from the boards.

A bare boolean flag means enabled. An explicit `false` pins it off. A setting can be present while its parent optimization is disabled. Every row below uses the full option name. The board columns give preset values.

## Options shared by both presets

| Flow flag | H533 | C6 | What it does and when it helps |
|---|---|---|---|
| `-flow-ra-commit-gaps` | false | on | Apply selected block-level splits to an original spillable interval before assigning it. C6 reserves the capacity that the plan predicts other values need. H533 keeps more freedom to assign whole intervals and recover later. |
| `-flow-ra-local-order` | on | on | Prioritize constrained and global ranges, then consider local definitions in target order. Earlier operands can guide later copies. H533 can switch to spill weights for a whole function. |
| `-flow-ra-target-priority` | on | on | Use LLVM register-class priorities, target hints and local assignment direction in the queue. With local order and eviction retry enabled, try the target assignment path first. A later pass can reconcile broken copy hints. |
| `-flow-ra-evict-retry` | on | on | Requeue a displaced interval for another assignment attempt. This can avoid a stack spill at the cost of additional allocator work. |
| `-flow-ra-copy-cost` | on | on | Reward assignments that let copies disappear and charge for opening a new callee-saved register. Saving a move can lose its benefit if it requires extra prologue and epilogue instructions. |
| `-flow-ra-repair` | on | on | Try to move interfering live ranges to other legal registers before spilling. This expands the search when a class is crowded. |
| `-flow-ra-stable-load` | on | on | Allow a displaced value to be loaded again from an unchanged original memory location. This can avoid an extra spill store. An uncertain or conflicting write prevents reuse. |
| `-flow-ra-retain-spill-reloads` | on | on | Reuse a loaded value for subsequent reads of the same unchanged private stack slot. Keeping it live consumes a register. The RISC-V path also enables plain reload merging independently. |
| `-flow-ra-recolor-reload-windows` | on | on | Move interfering assignments if the saved reload traffic pays for it. Check liveness and avoid opening an additional saved register for the reload window. |
| `-flow-ra-loop-address-remat` | on | on | Let the loop residency planner compare rebuilding a symbolic address with restoring a stack value. The dedicated planner runs on C6. H533 handles symbolic addresses separately through Thumb address windows. |
| `-flow-ra-loop-literal-remat` | on | on | Consider rebuilding constants instead of loading them from the stack. C6 can also hoist eligible constants that use the zero register. H533's loop residency planner is off. |
| `-flow-ra-loop-retain-reloads` | on | on | Use spare loop capacity to share a recovery across groups of uses. This option feeds the loop residency planner, which runs on C6. General spill reload sharing remains separate on both boards. |
| `-flow-ra-hoist-loop-recoveries` | on | on | Move eligible repeated reloads or invariant computations into a loop preheader. Doing the work once per loop entry can save instructions each iteration but extends the value's lifetime. |
| `-flow-ra-cache-mutable-loop-spills` | on | on | Keep a private spill slot's changing value in a register across loop blocks when the access pattern permits. This saves repeated stack traffic while occupying a register through the loop. |
| `-flow-ra-write-back-loop-spills` | on | on | Delay writing a cached value to memory until an exit path needs it. This saves in-loop stores when all affected uses can be accounted for. |
| `-flow-ra-loop-carry` | on | on | Increase the spill cost of hot values needed on the next iteration. The model considers header frequency and how many blocks consume the value. This protects recurring pointers, counters and other values that would need repeated transfers. |
| `-flow-ra-spill-reload-lead` | 3 | 1 | Move a spill reload whose next instruction consumes it up to this many independent instructions earlier. Stop at hazards, invalid stack-slot lifetimes or interference. A larger limit can hide latency but extends live ranges. |

## H533 options

| Flow flag | H533 | What it does and when it helps |
|---|---|---|
| `-flow-ra-thumb16` | on | Enable Cortex-M33 placement that estimates how register choices affect 16-bit versus 32-bit Thumb encodings. Reassignments must remain legal for the operands and their live intervals. |
| `-flow-ra-thumb-gap-reads` | 5 | Enable address simplification in eligible deep loop nests. At least five loop-reading instructions are required to split a single-definition value across a child loop that only carries it through. The threshold applies to the split, while address transformations have their own legality checks. |
| `-flow-ra-thumb-pressure-order` | on | Choose the queue and physical assignment path per function using block count, register pressure indicators, loop lengths and operation mix. This avoids applying one priority rule to all functions. The exact decisions appear below. |
| `-flow-ra-price-thumb-immediates` | false | Control whether the encoding model also scores immediate ADD and SUB forms. This is explicitly off. The instructions themselves remain available to LLVM. |
| `-flow-ra-price-thumb-address-windows` | on | Group nearby uses of a symbolic address into one recovery decision. For example, a MOVW/MOVT pair can be shared or hoisted instead of being rebuilt for each use. |
| `-flow-ra-weight-thumb-encodings` | on | Weight encoding size by estimated block frequency. Saving bytes in a hot loop can outweigh a larger instruction on a cold path. |
| `-flow-ra-thumb-low-loop-carried` | on | Allow the encoding pass to move values live across iterations into r0–r7 when it finds a cheaper encoding. Scarce low registers must still be shared with other constrained values. |
| `-flow-ra-order-global-by-spill-traffic` | on | Within the target queue, rank global intervals by frequency-weighted spill traffic normalized by interval size. Expensive uses can outweigh length alone. The pressure rule can select length or a different queue. |
| `-flow-ra-forward-spill-stores` | on | Forward a stored value directly through a free physical register to later consumers of the same private slot. A clobber or conflicting assignment limits how far it can travel. |
| `-flow-ra-restore-stable-spill-sources` | on | Recover an isolated spilled value across control-flow edges from a source proven unchanged. This can remove a stack round trip even when the uses are in different blocks. |
| `-flow-ra-forward-spill-aliases` | on | Follow allocated register copies of a spilled value. A surviving copy can satisfy a reload even after the original register is overwritten. |
| `-flow-ra-forward-tied-spills` | on | Allow forwarding in the presence of tied input and output operands while preserving their required register relationship. This avoids an illegal rename of a two-address instruction. |
| `-flow-ra-drop-overwritten-spills` | on | Delete a spill store if another write replaces it before any remaining read can observe it. Forwarding earlier reads can expose such dead stores. |
| `-flow-ra-promote-private-spills` | on | Replace profitable accesses to a nonescaping private spill slot with a physical register. Promotion must have enough available register capacity to cover the required interval. |
| `-flow-ra-loop-carry-recurrences` | on | Extend the arithmetic latch scan to recurrences defined by the loop itself. A qualifying counter or accumulator can receive the carry price even without a definition before the loop. |
| `-flow-ra-replan-spill-windows` | on | When assignment fails, use actual physical interference to find shorter groups of uses that can remain in registers. The benefit depends on the additional stores, copies and reloads at group boundaries. |
| `-flow-ra-share-dominated-reloads` | on | Reuse a load of a private slot for dependent branches reached through that load, when the value remains valid. A shared register may have to stay live across several blocks. |
| `-flow-ra-forward-reread-copies` | on | Replace a repeated spill load with a register copy if the value is already available in another register. This can shorten the dependency on memory even if the move remains. |
| `-flow-ra-forward-rereads-across-edges` | on | Extend repeated-load reuse over a qualifying single-predecessor layout edge. A join with ambiguous incoming values stops propagation. |

### How H533 selects the allocation order

The Thumb cost path requires a Cortex-M33 target. With local order and pressure order on, [ThumbLoopPressure.h](native/ThumbLoopPressure.h) chooses once per function before queuing intervals. Inline assembly, exception-handling funclets and functions without loops keep the original order.

1. A function with calls, at least 64 blocks, at least 512 virtual registers and a loop block with at least 16 non-meta instructions uses spill weights. This rule takes priority.
2. Otherwise, consider functions whose maximum loop depth is one and whose longest loop block contains at least 64 non-meta instructions. For multiply, multiply-accumulate or carry arithmetic, use spill weights unless the function also contains saturating operations. Saturating arithmetic retains the ordinary order.
3. In the same long, shallow loop category, mixed byte and word loads without that arithmetic select length-based global ordering. Local ranges still follow definition order.
4. Other functions keep target priority and global spill-traffic ordering. The spill-weight path clears local order and can use `cheapestFree` to score available physical registers by copy, loop and first-save cost. It bypasses the local `tryTargetAssign` path.

The separate `thumb-gap-reads` pass acts before spill weights are computed. It requires a call-free function with at least two loops at depth three or greater and skips debug subprograms, inline assembly and exception-handling funclets. It can rebuild induction-derived addresses, share a base between related loads and split live-through values at the boundaries of a nested single-block loop. The two copies at a split must be worth the register pressure saved. On BEEBS `ud`, many inner products are too short to execute the four-element body. Reducing address updates and spills on those short paths helped more than counting instructions only in the deepest loop. The final result was 196,215 → 192,757 cycles per window (−1.762%).

## C6 options

| Flow flag | C6 | What it does and when it helps |
|---|---|---|
| `-flow-ra-loop-residency` | on | Solve a capacity-constrained choice for eligible values live across loop blocks. Compare keeping a value in a register with paying for restorations. This enables the loop grouping, lead, source, rematerialization and retention settings. |
| `-flow-ra-loop-defer-all-hot-spills` | on | When the loop solution keeps no candidate, defer forced eviction of candidates used inside the loop. This lets ordinary allocation try a different placement before introducing repeated reloads. |
| `-flow-ra-loop-group-distance` | 48 | Group same-block uses up to approximately 48 machine instructions from the first use in a loop group. Larger groups need fewer restorations but keep the temporary live longer. The plugin default is 4. |
| `-flow-ra-loop-reload-lead` | 1 | Start a planned loop restoration up to one eligible instruction before the first use of its group. This is an early planning decision. The separate spill reload lead applies to actual stack reloads later. |
| `-flow-ra-loop-source-reload` | on | Restore an invariant value from its original memory source when the address is available and alias checks exclude interference. Reusing the source can avoid a spill slot or store but can keep the base register live. |
| `-flow-ra-riscv-fetch-cost` | 18 | Select placement mode 18. Score register choices by estimated issue and fetch cost, then frequency-weighted bytes and total size. Search hot values first, including swaps, compressed operand pairs, copy elimination and permutations of saved registers. More detail follows below. |
| `-flow-ra-riscv-compact-depth` | 3 | For a call-free function containing a loop at depth 3 or deeper, switch the entire function to mode 1. That search favors compressed instruction size when a single predicted fetch layout poorly represents the paths through a deep nest. |
| `-flow-ra-riscv-align-hot-targets` | on | Align selected hot loop branch destinations to 4 bytes before scoring register placement. This can reduce fetch penalties from unaligned 32-bit instructions. Selectivity limits extra padding and changes to later addresses. |
| `-flow-ra-loop-carry-min-frequency` | 8 | Require a loop header frequency of at least 8 relative to function entry for carry pricing. The plugin default is 32, used on H533. The lower C6 threshold protects more moderately hot loops. |
| `-flow-ra-price-dynamic-spills` | on | Use estimated execution frequency to price stores, reloads, cheap recomputations and loads that depend on a reload. A short interval on a hot path can cost more to evict than a longer cold one. |

### How C6 balances code size and fetches

The RISC-V placement pass in [RISCVFetchCosts.h](native/RISCVFetchCosts.h) requires compressed instructions and a loop, and skips inline assembly and exception-handling funclets. A 32-bit instruction starting two bytes into a 4-byte word can cross into a second fetch word. Shrinking one instruction can also move a later branch target. Mode 18 is a **policy number**, not a cost of 18 cycles. For an entry without guaranteed word alignment, the model checks offsets 0 and 2 and compares the larger estimated cycle cost. It uses average weighted bytes and the larger size to break ties. Guaranteed word alignment leaves one offset to score.

Hot-target alignment runs first. Candidate blocks must be in loops, execute at least as often as function entry according to the frequency estimate, have a non-fallthrough incoming edge and contain no calls. Further filters avoid excessive padding in size-sensitive functions, deep straight-line nests, dense branch chains and selected memory or arithmetic patterns. The pass also avoids functions with recursive or indirect call traffic that the local model cannot price reliably. This is selective 4-byte alignment. No global loop-alignment override was passed.

The compact-depth rule then checks the function. Mode 1 reduces the objective to weighted encoded bytes and size, with a smaller search that omits the swaps and saved-register permutations of mode 18. The rule is based on loop depth and calls. The resulting BEEBS `ud` measurement was 196,477 → 194,642 cycles per window (−0.934%). This is a draw at the requested 1% tolerance.

## Important defaults outside the presets

These come from [FlowRA.cpp](native/FlowRA.cpp). They explain behavior that the explicit preset list alone does not show.

| Setting | H533 | C6 | Role |
|---|---|---|---|
| `-flow-ra-loop-residency` | off | on explicitly | The dedicated [loop planner](native/LoopResidency.h) is separate from general spill recovery and loop-carry pricing. |
| `-flow-ra-loop-carry-min-frequency` | 32 | 8 explicitly | Header executions relative to function entry required before pricing a carry. |
| `-flow-ra-loop-carry-min-blocks` | 2 | 2 | Minimum number of distinct consuming blocks for eligible carried values. |
| `-flow-ra-loop-carry-units` | 1.0 | 1.0 | Add one unit of the value's relative transfer cost. The usual weighted spill-cost formula doubles the base cost of a qualifying carry. |
| `-flow-ra-loop-carry-executed` | off | off | Use relative carry pricing. The alternative adds a term based on executed reads. |
| `-flow-ra-first-callee-save-cost` | 2.0 | 2.0 | The free-register cost path charges for first use of a callee-saved register to account for saving and restoring it. |
| `-flow-ra-split-entry-call-prefixes` | on | on | Keep a qualifying incoming argument in its ABI register on a short call-free path. Split before the call when an early return can avoid a save. |
| `-flow-ra-entry-prefix-max-region` | 12 | 12 | Limit that entry region to 12 non-meta, non-terminator instructions. Loops and complex branches disqualify it. |
| `-flow-ra-entry-prefix-min-exit-frequency` | 0.15 | 0.15 | Require estimated call-free return frequency of at least 15% of entry frequency. |
| `-flow-ra-entry-prefix-max-crossings` | 1 | 1 | Do not add entry splits to an argument crossing too many calls. |
| `-flow-ra-thumb-local-order-blocks` | 1 | n/a | Restrict the Thumb-specific register reuse heuristic that avoids another PUSH/POP register to single-block functions. This is separate from queue ordering. |
| `-flow-ra-tiered-flow` | off | n/a | The optional two-stage low/high register solver is off. The Thumb encoding pass can still favor low registers after assignment. |
| `-flow-ra-riscv-cold-callee-budget` | n/a | −1 | Disable the optional hard cap on callee-saved registers for cold calls. Ordinary copy and save costs still apply. |

The dynamic spill traffic estimator starts with **2 units for a reload and 1 for a store**, with an extra unit for a reload feeding a load. It weights accesses by block frequency and can price a trivially reproducible constant by its reconstruction cost. H533 uses this estimate to order global intervals in its normal queue. C6 also selects dynamic pricing for spill and eviction decisions. The units guide comparisons inside the compiler. They are independent of the measured cycle counter.

## Checking a change

From the project driver directory, run one line at a time. The first two commands use the defaults. The last two are single-switch controls. They are separate from the full-suite results.

```text
/Users/dayo/RA/tools/ra-agent eval h533 --suite beebs ud
/Users/dayo/RA/tools/ra-agent eval c6 --suite beebs ud
/Users/dayo/RA/tools/ra-agent eval h533 --suite beebs fdct --flow-opt=-flow-ra-thumb-pressure-order=false
/Users/dayo/RA/tools/ra-agent eval c6 --suite beebs stringsearch1 --flow-opt=-flow-ra-riscv-align-hot-targets=false
```

Use `--refresh-greedy` to repeat both arms on the board. A normal run may reuse a validated, matching Greedy capture. Use `../ra report RUN_ID` to validate the saved captures. The six full runs and the independent repeat IDs are in [BENCHMARKS.md](BENCHMARKS.md).

## Source map

| Question | Source in the project |
|---|---|
| Which arguments reach llc? | [Preset selection](../tools/ra.py), [BEEBS](../research/work/corpus/build_campaign.py), [TACLeBench](../research/work/corpus/build_tacle.py), [Embench and linking](../research/work/corpus/link_embench.py) |
| Which values stay in registers? | [Gap solver](native/GapFlow.h), [block plan](native/BlockGapPlan.h), [loop planner](native/LoopResidency.h) |
| How are ordering, eviction and recovery implemented? | [FlowRA.cpp](native/FlowRA.cpp), [loop edges](native/LoopEdgeCosts.h) |
| How are physical registers and encodings selected? | [Thumb pressure](native/ThumbLoopPressure.h), [Thumb encoding](native/ThumbEncodingCosts.h), [RISC-V fetch and placement](native/RISCVFetchCosts.h) |
| What is compared after execution? | [Capture validation and reduction](../tools/ra_report.py) |

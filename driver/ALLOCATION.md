# How FlowRA assigns registers

A value may be expensive to reload yet cheap to recompute. It may also fit in a free register whose first use adds a save and restore to the function. FlowRA answers three questions at different points in the allocator.

1. **Should the value stay in a register until its next use?** A flow problem allocates limited register capacity across the instructions of a block.
2. **Which value can be displaced at a conflict?** Spill weights, the cost of recovering a value and the priority queue influence this choice.
3. **Which physical register should hold it?** A legal assignment has to respect fixed operands, aliases, interference and call clobbers. It can also change the cost of copies, instruction encodings and the function frame.

| Target in the [results](../README.md#development-results) | Driver fingerprint prefix | Source coverage |
|---|---|---|
| [H533](#h533) and [C6](#c6) | `2d71bee68e11` | This checkout contains the frozen driver and its [board presets](presets.json). |
| [Apple Silicon ARM64](#arm64) | `2b79cbbf8bbe` | A separate local build produced the published results. This checkout contains earlier AArch64 code and only the two board presets. |

The fingerprints identify driver builds. For the full values, see the [development results](../README.md#development-results). The board sections below describe the frozen presets. The ARM64 section describes the measured build and identifies the parts missing here. The LNT programs were held out of tuning.

## Where the costs come from

LLVM supplies the instruction operands, register classes, call masks and estimated block frequencies. The target ABI determines which registers the function must preserve. FlowRA then uses fixed rules for the relative price of a read, a write, a copy or a new save pair. Heuristic thresholds such as the minimum loop depth select a policy. The resulting code is evaluated against Greedy on the development workloads.

## From a machine instruction to a register

The shared code starts at [`runOnMachineFunction`](native/FlowRA.cpp#L13647) in FlowRA.cpp. Before computing costs, FlowRA can change where values are defined, copied and consumed. For example, [`splitCallEntryArgumentHomes`](native/FlowRA.cpp#L3892) can divide an argument's lifetime at a call so that an early return leaves callee-saved registers untouched.

### Keeping a value between uses

[BlockGapPlan.h](native/BlockGapPlan.h) builds a timeline of reads and definitions. Each group of overlapping register classes has limited capacity. Fixed registers, aliasing and instructions that need several operands at once reduce what is available. [GapFlow.h](native/GapFlow.h) sends one unit of flow per available register along the timeline. A shortcut across a gap reserves one register for that value. Mandatory occupancy takes priority over the savings from optional shortcuts.

The compiler estimates a block's frequency relative to function entry using LLVM's `MachineBlockFrequencyInfo`. The gap planner scales that number by 1,024, clamps it to the range 1 through 10,000,000 and uses the integer weight. It counts a baseline instruction as four units.

| Example at entry frequency | Store avoided | Read avoided | Benefit before adjustments |
|---|---:|---:|---:|
| Ordinary board spill | 4 | 4 | 8,192 |
| ARM64 spill with a separate load | 4 | 8 | 12,288 |

A value that can be reconstructed may need no store. These numbers rank alternatives within the planner. Only the benchmark harness measures cycles or nanoseconds.

### Choosing an interval and assigning it

- [`spillCost`](native/FlowRA.cpp#L1793) estimates the loss of an entire live interval. The generic path reverses LLVM's length normalization to estimate total weighted uses and definitions. The traffic model instead visits the instructions that read or define the value. Eligible values carried across loop edges can incur an extra transfer cost.
- [`planClass`](native/FlowRA.cpp#L1224) sorts intervals by end point and visits physical registers in class order. For each register, a dynamic program finds the nonoverlapping intervals that maximize estimated spill savings and loop gains among the remaining candidates. The allocator records a preference and removes those intervals from later rounds.
- [`enqueueImpl`](native/FlowRA.cpp#L4501) sets the processing order. [`selectOrSplit`](native/FlowRA.cpp#L13128) combines [target hints](native/AllocationHints.h) with the legal register order and checks LLVM's `LiveRegMatrix`. A preference can lose to a fixed operand, an overlapping register, a call mask or a better placement. If no register is free, the allocator can compare the cost of displacing the occupants with the cost of spilling the incoming interval, retry a placement or split the interval.
- After assignment, FlowRA can [repair copies](native/CopyHints.h), free a callee-saved register and simplify stack accesses. LLVM emits the final prologue and epilogue later. A successful assignment can therefore change the cost of an early return even when the number of spills stays the same.

## H533

The STM32H533 runs Thumb-2 on a Cortex-M33. A register number can decide whether the target can encode an instruction in 16 bits.

### Estimating cost

For an interval spanning multiple blocks, the default queue estimates the cost of its reads and definitions, weights them by execution frequency and normalizes the total by interval length. Eviction uses a different quantity. It starts from LLVM's spill weight, removes the length normalization and can add a loop transfer charge. [ThumbLoopPressure.h](native/ThumbLoopPressure.h) examines the loop structure and instruction mix. It can select LLVM spill weights or order global intervals by length.

In eligible deep loop nests, `thumb-gap-reads=5` means a value must have at least five reads in loops to become a split candidate. The pre-allocation pass can also rebuild induction addresses and share a base between loads.

### Assigning registers

The H533 preset sets `commit-gaps=false`. FlowRA tries to place the interval first and can still use the gap plan if it needs to spill. On the spill-weight path, [`cheapestFree`](native/FlowRA.cpp#L11953) compares copy and loop savings against the first use of a callee-saved register. The default charge of two represents a save and a restore. The local assignment path can accept a legal hint first.

### After assignment

[ThumbEncodingCosts.h](native/ThumbEncodingCosts.h) tests exchanges between registers. For some indexed loads the destination, base and index must all be in `r0–r7` and the index must be unshifted. Moving one operand alone may leave the instruction unchanged.

The pass can move several related intervals together. It accepts a legal exchange only if frequency-weighted encoding cost falls, total size does not grow and copy cost does not increase. The preset also forwards values from stores and can move eligible reloads up to three instructions earlier.

## C6

The ESP32-C6 runs RV32IMAC. Reusing a register can save an access inside a loop. Changing its number can also enable a compressed instruction and shift later instructions by two bytes.

### Estimating cost

For an ordinary value, [`estimateDynamicSpillCost`](native/FlowRA.cpp#L1412) adds the block frequency times two for a read and one for a definition. A read by an instruction that already loads from memory costs one extra unit. For example, at ten executions per function entry, losing a normal arithmetic input costs 20 units. Losing the base register for a load costs 30.

A trivially reconstructible constant instead costs the estimated instruction size divided by four and rounded up per use, with a fallback of two when the size is unknown. The board preset also prices transfers across qualifying loop backedges.

### Assigning registers

[LoopResidency.h](native/LoopResidency.h) groups nearby uses and decides which values to carry through a loop. The C6 preset sets `commit-gaps=true`, which allows FlowRA to apply a planned cut in an eligible local interval before it looks for a free register. It retries displaced intervals, reuses valid reloads and can reconstruct addresses and literals.

### After assignment

[RISCVFetchCosts.h](native/RISCVFetchCosts.h) tries moves into the compressed register subset `x8–x15`, swaps, paired operand moves and permutations of saved registers. The setting `riscv-fetch-cost=18` selects a search policy. Mode 18 compares candidates in the following order.

1. Add the frequency-weighted instruction count after accounting for removable copies and a fetch estimate. A nonempty instruction uses one slot, or two if it is at least four bytes long and starts at offset 2 within a four-byte word. The extra term for each block is `taken entry frequency × max(0, slots − ceil(block bytes / 4))`. Fallthrough edges do not contribute to that frequency.
2. Break ties by frequency-weighted bytes, then by total span. If the entry alignment is uncertain, check start offsets 0 and 2. Use the larger primary score, the mean weighted bytes and the larger span.

Before this search, `alignHotTargets` can request four-byte alignment for selected loop blocks. In a leaf function with a loop at depth three or greater the preset can switch to a search that scores only weighted bytes and span.

For example, a two-byte instruction followed by a four-byte instruction occupies six bytes. Starting at offset 0 puts the second instruction across a word boundary. Starting at offset 2 puts it on a word boundary. The total stays at six bytes, but the two sequences score three and two slots respectively. Final linked addresses still depend on surrounding code and padding.

## ARM64

The measured Mac build used the Darwin calling convention. The frozen board source already prices AArch64 general-purpose registers in [`firstArm64SaveCost`](native/FlowRA.cpp#L1894) and considers the link register separately in [`buildGapPlan`](native/FlowRA.cpp#L1916). The measured build added a policy for save pairs, more ways to split arguments, address and vector transformations, and an automatic pressure policy. Reproducing the results requires the separate ARM64 driver and preset.

### Before allocation

The driver shortens live ranges around calls, loops and return values. It can rebuild an address after a call, share an address base or avoid carrying a wide vector when only part of it is needed. This changes the set of values competing for registers.

### Estimating cost

A read costs two units and a definition one, weighted by relative block frequency. The measured preset selects the pressure policy automatically with `arm64-pressure-order=5`. The normal mode gives total traffic more weight for general-purpose registers in functions with calls and uses density for SIMD registers and leaf functions.

If excess demand across calls exceeds the register class capacity, a conflict can add `2 / (1 + d / (4 × w))`, where `d` is the approximate distance to the next read and `w` is the issue width, at least one. An immediate consumer therefore makes a value more expensive to evict.

### Assigning registers

The ARM64 cost path defers planned cuts until actual pressure requires them, even with `commit-gaps` enabled. Among free candidates FlowRA subtracts one unit from the first-save charge if a register matches an allocation hint.

| Candidate | Incremental cost in the measured model |
|---|---|
| `x19–x28` | Two units for the first use of a saved register. Reusing a register already saved costs zero extra instructions. |
| Aliases of `d8–d15` | Charge the preserved low 64 bits. The upper half of a 128-bit vector can still be clobbered by a call. |
| The other half of an occupied save pair | No extra save or restore instruction is charged. The number of bytes moved can still grow. Pairing follows the calling convention's save list. |
| `x30` in an eligible leaf function | Compare the gap plan with LR reserved against the plan with LR available plus `2 × 4 × 1024`. Keep LR reserved on a tie. |

The preset combines three controls in `arm64-price-preserved=7`. The mask values are 1 for preserved SIMD registers, 2 for a second attempt to free an entire pair and 4 for the discount on an occupied pair. The LR decision has its own comparison.

For example, if making LR available avoids just one ordinary ARM64 store and reload at entry frequency, the estimated benefit is 12,288 units against 8,192 for the frame. If that block runs once every two calls, the benefit falls to 6,144. The decision reverses.

### After assignment

FlowRA tests whether it can vacate an entire saved pair without spilling. It accepts the move only when the reduced preservation cost outweighs any extra copies and lost loop transfers. It can also reconsider LR and share reloads that still refer to the same stored value. Counting active pairs alone cannot tell how many calls will actually build a frame.

## What tarai shows

For one evaluation of `tarai(9, 6, 3)`, ten of the 19 entries return immediately. Only nine call the function again. The counts below follow the linked instructions for those paths. They exclude the caller and include both saves and restores.

| Target | Frames built, Greedy → Flow | Saved per frame | Bytes transferred | Peak stack depth |
|---|---:|---:|---:|---:|
| H533 | 19 → 9 | 6 → 7 words | 912 → 504 | 144 → 160 B |
| ARM64 | 9 → 9 | 4 → 3 pairs | 1,152 → 864 | 320 → 240 B |

On H533, Greedy saves the incoming value of `r7` before copying an argument into it. Flow keeps the argument in its original register through the early return. That split lets LLVM move the frame below the comparison. The first instructions of the two linked functions show where the frame begins.

```asm
@ Greedy
push.w  {r4, r5, r6, r7, r8, lr}
mov     r7, r1
cmp     r0, r1
itt     le
movle   r0, r7
pople.w {r4, r5, r6, r7, r8, pc}

@ Flow
cmp     r0, r1
itt     le
movle   r0, r1
bxle    lr
push.w  {r4, r5, r6, r7, r8, r9, lr}
sub     sp, #4
```

On ARM64, both versions compare the arguments before saving any registers. Both save `x29, x30`. Greedy additionally saves `x19–x24`, while Flow needs only `x19–x22`. Disabling loop-argument splitting in a separate build brought back the fourth pair. Disabling entry-argument splitting instead moved the three pairs ahead of the comparison.

The ARM64 entry sequences below use labels for the two return targets.

```asm
// Greedy
cmp  w0, w1
b.le .Lgreedy_return
stp  x24, x23, [sp, #-0x40]!
stp  x22, x21, [sp, #0x10]
stp  x20, x19, [sp, #0x20]
stp  x29, x30, [sp, #0x30]

// Flow
cmp  w0, w1
b.le .Lflow_return
stp  x22, x21, [sp, #-0x30]!
stp  x20, x19, [sp, #0x10]
stp  x29, x30, [sp, #0x20]
```

Both binaries from the H533 rebuild matched their recorded fingerprints. The ARM64 disassembly came from a rebuild with the same executable fingerprints as the development run.

The path counts explain differences in stack traffic. They do not isolate a cycle cost for any single instruction. Both targets show zero spill and reload instructions for this case in the [published tables](../README.md#per-benchmark-results). H533 measured 192,949 → 139,495 cycles per window. ARM64 measured 27.829 → 27.790 ns per call, a draw on the reported score.

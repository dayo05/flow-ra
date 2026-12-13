// Target-independent LLVM 24.0.0git register allocator.
// LLVM owns target constraints, live ranges, spill insertion and final
// rewriting.
#include "AllocationHints.h"
#include "llvm19/RegAllocBase.h"
#include "BlockGapPlan.h"
#include "LoopResidency.h"
#include "SpillSlotLiveness.h"
#include "LoopEdgeCosts.h"
#include "EncodingCosts.h"
#include "RISCVFetchCosts.h"
#include "ThumbEncodingCosts.h"
#include "ThumbLoopPressure.h"
#include "UndefInputCosts.h"
#include "CopyHints.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/CalcSpillWeights.h"
#include "llvm/CodeGen/LiveDebugVariables.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LiveRangeEdit.h"
#include "llvm/CodeGen/LiveRegMatrix.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/LiveStacks.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineDomTreeUpdater.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineInstrBundle.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/RegAllocRegistry.h"
#include "llvm/CodeGen/Spiller.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/IR/PassInstrumentation.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <tuple>
#include <vector>

using namespace llvm;

namespace {
cl::opt<std::string> ReportPath("flow-ra-report", cl::Hidden, cl::init(""));
cl::opt<std::string> ReportFunctions(
    "flow-ra-report-functions", cl::Hidden, cl::init(""),
    cl::desc("Allocate only the listed functions in a report-only pipeline"));

cl::opt<bool> FlowLoopResidency(
    "flow-ra-loop-residency", cl::Hidden, cl::init(false),
    cl::desc("Include cross-block loop invariants in minimum-cost residency"));
cl::opt<unsigned> LoopUseGroupDistance("flow-ra-loop-group-distance", cl::Hidden,
                                     cl::init(4));
cl::opt<unsigned> AlternateLoopGroupDistance(
    "flow-ra-alternate-loop-group-distance", cl::Hidden, cl::init(0));
cl::opt<std::string> AlternateLoopGroupFunctions(
    "flow-ra-alternate-loop-group-functions", cl::Hidden, cl::init(""));
cl::opt<unsigned> LoopCapacityReserve("flow-ra-loop-capacity-reserve", cl::Hidden,
                                     cl::init(0));
cl::opt<std::string> LoopCapacityReserveFunctions(
    "flow-ra-loop-capacity-reserve-functions", cl::Hidden, cl::init(""));

cl::opt<bool> X86SplitHotLoopDefinitions(
    "flow-ra-x86-split-hot-loop-definitions", cl::Hidden, cl::init(false),
    cl::desc("Isolate a repeatedly used definition from its surrounding live range"));

cl::opt<unsigned> LoopReloadLead("flow-ra-loop-reload-lead", cl::Hidden,
                                cl::init(0));
cl::opt<unsigned> SpillReloadLead(
    "flow-ra-spill-reload-lead", cl::Hidden, cl::init(0),
    cl::desc("Place dependent spill reloads in earlier independent instruction slots"));

cl::opt<bool> LoopSourceReload("flow-ra-loop-source-reload", cl::Hidden,
                              cl::init(false));

cl::opt<bool> PriceThumbRematUnits("flow-ra-price-thumb-remat-units", cl::Hidden,
                                   cl::init(false),
                                   cl::desc("Price symbolic address rematerialization by its Thumb instruction count"));

cl::opt<bool> PriceThumbAddressWindows(
    "flow-ra-price-thumb-address-windows", cl::Hidden, cl::init(false),
    cl::desc("Plan Thumb symbolic address residency as one grouped rematerialization"));
// RISC-V materializes a global as lui plus an offset load, the same two-slot
// pattern Thumb uses for movw/movt. The residency model treats it the same way.
cl::opt<bool> PriceRISCVAddressWindows(
    "flow-ra-price-riscv-address-windows", cl::Hidden, cl::init(false),
    cl::desc("Plan RISC-V symbolic address residency as one grouped rematerialization"));

cl::opt<bool> PriceGapRematUnits("flow-ra-price-gap-remat-units", cl::Hidden,
                                 cl::init(false),
                                 cl::desc("Price gap residency against the real instruction count of a rematerialization"));

cl::opt<bool> LoopAddressRemat("flow-ra-loop-address-remat", cl::Hidden,
                              cl::init(false),
                              cl::desc("Price target-approved symbolic address rematerialization"));
cl::opt<bool> LoopLiteralRemat("flow-ra-loop-literal-remat", cl::Hidden,
                              cl::init(false),
                              cl::desc("Compare recreating literals with a stack reload"));

cl::opt<bool> LoopRetainReloads("flow-ra-loop-retain-reloads", cl::Hidden,
                               cl::init(false),
                               cl::desc("Use spare loop capacity to share spill restorations"));

cl::opt<bool> PriceAdditionalLoopResidency(
    "flow-ra-price-additional-loop-residency", cl::Hidden, cl::init(false),
    cl::desc("Reserve a resident value only outside its mandatory loop use windows"));
cl::opt<bool> CutAtLoopBoundary(
    "flow-ra-cut-at-loop-boundary", cl::Hidden, cl::init(false),
    cl::desc("Offer a store and restoration at the boundaries of an unused loop"));
cl::opt<bool> LoopOwnedResidency(
    "flow-ra-loop-owned-residency", cl::Hidden, cl::init(false),
    cl::desc("Also price a value defined inside a loop for whole-loop residency, "
             "using its per-iteration store and reload cost"));
cl::opt<bool> PriceDynamicSpills(
    "flow-ra-price-dynamic-spills", cl::Hidden, cl::init(false),
    cl::desc("Rank evictions by weighted stores and reloads, including dependent memory uses"));
cl::opt<bool> PriceAVRSpillBytes(
    "flow-ra-price-avr-spill-bytes", cl::Hidden, cl::init(false),
    cl::desc("Price each byte of an AVR stack transfer and the register-save instructions"));
cl::opt<unsigned> AVRGroupedSpillCost(
    "flow-ra-avr-grouped-spill-cost", cl::Hidden, cl::init(0),
    cl::desc("Price one restore and writeback for nearby AVR accesses without a call"));
cl::opt<std::string> AVRGroupedSpillCostFunctions(
    "flow-ra-avr-grouped-spill-cost-functions", cl::Hidden, cl::init(""),
    cl::desc("Read AVR access distances selected from estimated code cost"));
cl::opt<unsigned> AVRSpillTrafficOrder(
    "flow-ra-avr-spill-traffic-order", cl::Hidden, cl::init(0),
    cl::desc("Order AVR allocation by weighted spill cycles (1) or cycles per range length (2), "
             "with cost before assignment hints (3/4)"));
cl::opt<bool> GroupAVRSpillByteUpdates(
    "flow-ra-group-avr-spill-byte-updates", cl::Hidden, cl::init(false),
    cl::desc("Use one word home across consecutive AVR byte updates"));
cl::opt<std::string> AVRSpillTrafficOrderFunctions(
    "flow-ra-avr-spill-traffic-order-functions", cl::Hidden, cl::init(""),
    cl::desc("Read AVR functions selected for weighted spill-cycle ordering"));
cl::opt<std::string> AVRSpillByteUpdateFunctions(
    "flow-ra-avr-spill-byte-update-functions", cl::Hidden, cl::init(""),
    cl::desc("Read AVR functions selected for grouping byte updates in spill windows"));
cl::opt<bool> NormalizeDynamicEvictions(
    "flow-ra-normalize-dynamic-evictions", cl::Hidden, cl::init(false),
    cl::desc("Price weighted spill traffic per live-range length during eviction"));
cl::opt<bool> OrderGlobalBySpillTraffic(
    "flow-ra-order-global-by-spill-traffic", cl::Hidden, cl::init(false),
    cl::desc("Assign the costliest cross-block values first within a register class"));
cl::opt<std::string> SpillTrafficFunctions(
    "flow-ra-spill-traffic-functions", cl::Hidden, cl::init(""),
    cl::desc("Read the functions selected for traffic-based assignment and eviction"));
cl::opt<std::string> GlobalTrafficOrderDisabledFunctions(
    "flow-ra-global-traffic-order-disabled-functions", cl::Hidden, cl::init(""),
    cl::desc("Use the normal class ordering for the listed functions"));
cl::opt<bool> Arm64RecolorPromotionBlocker(
    "flow-ra-arm64-recolor-promotion-blocker", cl::Hidden, cl::init(false),
    cl::desc("Try another physical home for one range blocking spill-slot promotion"));
cl::opt<bool> Arm64PromotionAtStore(
    "flow-ra-arm64-promotion-at-spill-store", cl::Hidden, cl::init(false),
    cl::desc("Use the original spill-store slot when testing register promotion"));
cl::opt<bool> Arm64PreferIncomingSpills(
    "flow-ra-arm64-prefer-incoming-spills", cl::Hidden, cl::init(false),
    cl::desc("Restrict the extra reload residency search to immutable incoming arguments"));
cl::opt<bool> Arm64KeepLoopReloadGroups(
    "flow-ra-arm64-keep-loop-reload-groups", cl::Hidden, cl::init(false),
    cl::desc("Consider recoloring and call restores for groups of private loop reloads"));
cl::opt<unsigned> Arm64ReuseInvariantReloads(
    "flow-ra-arm64-reuse-invariant-reloads", cl::Hidden, cl::init(0),
    cl::desc("Share dominated reloads of invariant spill slots using this physical-home policy"));
cl::opt<bool> Arm64RequireLoopCallRestores(
    "flow-ra-arm64-require-loop-call-restores", cl::Hidden, cl::init(false),
    cl::desc("Only add a hot single-reload plan when it moves reloads to calls"));
cl::opt<unsigned> Arm64HotSingleLoopReload(
    "flow-ra-arm64-hot-single-loop-reload", cl::Hidden, cl::init(0),
    cl::desc("Keep a private loop reload when its estimated executions exceed this preheader ratio"));
cl::opt<unsigned> Arm64ResidentLoopReloadRecolor(
    "flow-ra-arm64-resident-loop-reload-recolor", cl::Hidden, cl::init(0),
    cl::desc("Try moving up to this many blockers to reuse a register for a hot loop reload"));
cl::opt<unsigned> Arm64LoopReloadCallRestores(
    "flow-ra-arm64-loop-reload-call-restores", cl::Hidden, cl::init(0),
    cl::desc("Restore an immutable spill after at most this many call sites in a resident loop range"));
cl::opt<bool> Arm64HoistOnlyReloadGroups(
    "flow-ra-arm64-hoist-only-reload-groups", cl::Hidden, cl::init(false),
    cl::desc("Only hoist a shared private reload if it replaces multiple loads"));
cl::opt<bool> Arm64HoistPrivateLoopReloads(
    "flow-ra-arm64-hoist-private-loop-reloads", cl::Hidden, cl::init(false),
    cl::desc("Plan reloads from private spill slots at the loop entry"));
cl::opt<bool> HoistRepeatedLoopRecoveries(
    "flow-ra-hoist-loop-recoveries", cl::Hidden, cl::init(false),
    cl::desc("Share invariant register recoveries by placing them at the loop entry"));
cl::opt<bool> HoistFrameAddressRecoveries(
    "flow-ra-hoist-frame-address-recoveries", cl::Hidden, cl::init(false),
    cl::desc("Keep repeated Thumb frame address materializations in a register"));
cl::opt<bool> HoistX86FrameAddressRecoveries(
    "flow-ra-x86-hoist-frame-addresses", cl::Hidden, cl::init(false),
    cl::desc("Reuse a loop-invariant x86 frame address in a physical register"));
cl::opt<bool> RebaseX86FrameLoads(
    "flow-ra-x86-rebase-frame-loads", cl::Hidden, cl::init(false),
    cl::desc("Use a resident x86 frame address for compatible loop loads"));
cl::opt<bool> JoinX86FrameRestores(
    "flow-ra-x86-join-frame-restores", cl::Hidden, cl::init(false),
    cl::desc("Extend an existing frame address into its dominated loop"));
cl::opt<bool> ShareFrameSpillRecoveries(
    "flow-ra-share-frame-spill-recoveries", cl::Hidden, cl::init(false),
    cl::desc("Share only frame address rematerializations introduced by register allocation"));
cl::opt<bool> ShareDominatedReloads(
    "flow-ra-share-dominated-reloads", cl::Hidden, cl::init(false),
    cl::desc("Share reloads of a private slot across dominated branches"));
cl::opt<bool> PromotePrivateSpills(
    "flow-ra-promote-private-spills", cl::Hidden, cl::init(false),
    cl::desc("Replace a private spill slot with a profitable physical register"));
cl::opt<unsigned> ThumbGapReads(
    "flow-ra-thumb-gap-reads", cl::Hidden, cl::init(0),
    cl::desc("Plan Thumb nested-loop addresses and split live-through values with at least this many loop reads"));
cl::opt<bool> ThumbPressureOrder(
    "flow-ra-thumb-pressure-order", cl::Hidden, cl::init(false),
    cl::desc("Select the Thumb allocation queue from loop size and instruction mix"));
cl::opt<bool> RISCVAlignHotTargets(
    "flow-ra-riscv-align-hot-targets", cl::Hidden, cl::init(false),
    cl::desc("Word-align hot taken targets before compressed register placement"));
cl::opt<unsigned> RISCVCompactDepth(
    "flow-ra-riscv-compact-depth", cl::Hidden, cl::init(0),
    cl::desc("Prefer compressed encoding size alone at this loop nesting depth"));
cl::opt<bool> ReplanSpillWindows(
    "flow-ra-replan-spill-windows", cl::Hidden, cl::init(false),
    cl::desc("Use physical interference to keep groups of uses after allocation fails"));
cl::opt<bool> ReplanSpillRegions(
    "flow-ra-replan-spill-regions", cl::Hidden, cl::init(false),
    cl::desc("Permit a spill window to span dominated blocks"));
cl::opt<bool> FoldIsolatedReplans(
    "flow-ra-fold-isolated-replans", cl::Hidden, cl::init(false),
    cl::desc("Fold isolated uses of a replanned spill slot into their consumers"));
cl::opt<bool> FoldReplannedDefinitions(
    "flow-ra-fold-replanned-definitions", cl::Hidden, cl::init(false),
    cl::desc("Also fold isolated definitions and tied updates of replanned spill slots"));
cl::opt<bool> ReplanCFGSpillWindows(
    "flow-ra-replan-cfg-spill-windows", cl::Hidden, cl::init(false),
    cl::desc("Check register availability only on control-flow paths within a spill window"));
cl::opt<bool> CompareReplannedEviction(
    "flow-ra-compare-replanned-eviction", cl::Hidden, cl::init(false),
    cl::desc("Compare the cost of spilling a planned region with spilling its blockers"));
cl::opt<bool> ReplanBlockVersions(
    "flow-ra-replan-block-versions", cl::Hidden, cl::init(false),
    cl::desc("Keep connected defs and uses together when spilling a multi-def interval"));
cl::opt<std::string> BlockVersionFunctions(
    "flow-ra-block-version-functions", cl::Hidden, cl::init(""),
    cl::desc("Read the functions selected for multi-def splitting"));
cl::opt<bool> ReplanVictimVersions(
    "flow-ra-replan-victim-versions", cl::Hidden, cl::init(false),
    cl::desc("Replan displaced multi-def ranges around the incoming register"));
cl::opt<bool> KeepVersionRemainder(
    "flow-ra-keep-version-remainder", cl::Hidden, cl::init(false),
    cl::desc("Allocate the complement of each multi-def split before writing it to the stack"));
cl::opt<bool> ReplanVersionRegions(
    "flow-ra-replan-version-regions", cl::Hidden, cl::init(false),
    cl::desc("Keep the same reaching version across dominated uses in multiple blocks"));
cl::opt<bool> DeferSpillReplan(
    "flow-ra-defer-spill-replan", cl::Hidden, cl::init(false),
    cl::desc("Finish the initial allocation queue before replanning spilled ranges"));
cl::opt<bool> DeferLeafSpillReplans(
    "flow-ra-defer-leaf-spill-replans", cl::Hidden, cl::init(false),
    cl::desc("Settle call-preserved assignments before considering late spill replans"));
cl::opt<std::string> LoopResidencyDisabledFunctions(
    "flow-ra-loop-residency-disabled-functions", cl::Hidden, cl::init(""),
    cl::desc("Read the functions that use only the late Flow allocation"));
cl::opt<std::string> SpillDensityFunctions(
    "flow-ra-spill-density-functions", cl::Hidden, cl::init(""),
    cl::desc("Read the functions that use execution-weighted spill density"));
cl::opt<std::string> RegionalSpillFunctions(
    "flow-ra-regional-spill-functions", cl::Hidden, cl::init(""),
    cl::desc("Read the functions that use regional spill splitting and writeback"));
cl::opt<bool> RecolorReloadWindows(
    "flow-ra-recolor-reload-windows", cl::Hidden, cl::init(false),
    cl::desc("Move interfering intervals when a weighted reload can be eliminated"));
cl::opt<bool> RepairAVRFixedReloads(
    "flow-ra-repair-avr-fixed-reloads", cl::Hidden, cl::init(false),
    cl::desc("Free an AVR hard-register reload by relocating a blocker and spilling flexible ranges"));
cl::opt<bool> ReserveAVROperandHomes(
    "flow-ra-reserve-avr-operand-homes", cl::Hidden, cl::init(false),
    cl::desc("Reserve singleton AVR register homes for simultaneous reads"));
cl::opt<bool> AvoidAVRFutureFixedHomes(
    "flow-ra-avoid-avr-future-fixed-homes", cl::Hidden, cl::init(false),
    cl::desc("Price overlap with pending AVR ranges that have only one legal home"));

cl::opt<bool> ForwardSpillStores("flow-ra-forward-spill-stores", cl::Hidden,
                                cl::init(false),
                                cl::desc("Forward private spill stores through free physical registers"));
cl::opt<bool> ForwardTiedSpills(
    "flow-ra-forward-tied-spills", cl::Hidden, cl::init(false),
    cl::desc("Forward spill stores without renaming tied operands"));
cl::opt<bool> ForwardAVRSubregisterSpills(
    "flow-ra-forward-avr-subregister-spills", cl::Hidden, cl::init(false),
    cl::desc("Forward AVR spill values after proving liveness of each byte"));
cl::opt<bool> ForwardAVRArgumentCopies(
    "flow-ra-forward-avr-argument-copies", cl::Hidden, cl::init(false),
    cl::desc("Use an unchanged incoming AVR register for a constrained use"));
cl::opt<bool> RecolorAVRRepeatedReloads(
    "flow-ra-recolor-avr-repeated-reloads", cl::Hidden, cl::init(false),
    cl::desc("Move an AVR spill reload to a free home to reuse it within its block"));
cl::opt<bool> RecolorAVRNeighborReloads(
    "flow-ra-recolor-avr-neighbor-reloads", cl::Hidden, cl::init(false),
    cl::desc("Reassign nearby virtual ranges to reuse an AVR spill reload"));
cl::opt<bool> RematerializeAVRSpillImmediates(
    "flow-ra-rematerialize-avr-spill-immediates", cl::Hidden, cl::init(false),
    cl::desc("Recover a private AVR spill slot from its unique immediate definition"));
cl::opt<bool> RematerializeAVRBorrowedImmediates(
    "flow-ra-rematerialize-avr-borrowed-immediates", cl::Hidden, cl::init(false),
    cl::desc("Recognize a constant spilled word when its input borrow is known"));
cl::opt<bool> RecolorAVRSpillStoreSource(
    "flow-ra-recolor-avr-spill-store-source", cl::Hidden, cl::init(false),
    cl::desc("Try a free register position for a stored AVR value before its next read"));
cl::opt<bool> RetainAVRSpillStoreVersions(
    "flow-ra-retain-avr-spill-store-versions", cl::Hidden, cl::init(false),
    cl::desc("Keep a spilled AVR value in a free home until its local reloads"));
cl::opt<bool> ReconcileAVRLateCopies(
    "flow-ra-reconcile-avr-late-copies", cl::Hidden, cl::init(false),
    cl::desc("Recheck physical placement for copies introduced during AVR spill resolution"));
cl::opt<unsigned> AVRCopyRecolorDepth(
    "flow-ra-avr-copy-recolor-depth", cl::Hidden, cl::init(0),
    cl::desc("Try moving neighboring AVR ranges to coalesce hot copies"));
cl::opt<bool> DropDeadPhysicalAVRSpillStores(
    "flow-ra-drop-dead-physical-avr-spill-stores", cl::Hidden, cl::init(false),
    cl::desc("Erase unread AVR stack stores from fixed registers and recompute unit liveness"));
cl::opt<bool> ForwardAVRSpillsAcrossCalls(
    "flow-ra-forward-avr-spills-across-calls", cl::Hidden, cl::init(false),
    cl::desc("Keep known private AVR spill contents across calls with register masks"));
cl::opt<bool> SinkAVRForwardedSpills(
    "flow-ra-sink-avr-forwarded-spills", cl::Hidden, cl::init(false),
    cl::desc("Write back a spill on loop exit from an already resident AVR copy"));
cl::opt<bool> CacheAVRLoopSpills(
    "flow-ra-cache-avr-loop-spills", cl::Hidden, cl::init(false),
    cl::desc("Keep an AVR loop-carried spill value across block boundaries"));
cl::opt<bool> CacheRISCVLoopSpills(
    "flow-ra-cache-riscv-loop-spills", cl::Hidden, cl::init(false),
    cl::desc("Keep RISC-V loop-carried spills in a register across blocks"));
cl::opt<bool> CacheMultipleAVRLoopSpills(
    "flow-ra-cache-multiple-avr-loop-spills", cl::Hidden, cl::init(false),
    cl::desc("Try other private spill slots after successfully caching one in an AVR loop"));
cl::opt<bool> CacheThumbLoopSpills(
    "flow-ra-cache-thumb-loop-spills", cl::Hidden, cl::init(false),
    cl::desc("Keep a Thumb loop-carried spill value in a register across blocks"));
cl::opt<bool> RecolorAVRSpillCache(
    "flow-ra-recolor-avr-spill-cache", cl::Hidden, cl::init(false),
    cl::desc("Reassign interfering ranges when a profitable AVR spill cache has no free home"));
cl::opt<bool> ForwardSpillAliases(
    "flow-ra-forward-spill-aliases", cl::Hidden, cl::init(false),
    cl::desc("Forward a spilled value through its allocated register copies"));
cl::opt<bool> DropOverwrittenSpills(
    "flow-ra-drop-overwritten-spills", cl::Hidden, cl::init(false),
    cl::desc("Remove an overwritten spill store after forwarding its reads"));
cl::opt<bool> DropDeadCFGSpills(
    "flow-ra-drop-dead-cfg-spills", cl::Hidden, cl::init(false),
    cl::desc("Remove private spill stores when no path reads the stored value"));

cl::opt<bool> RetainSpillReloads(
    "flow-ra-retain-spill-reloads", cl::Hidden, cl::init(false),
    cl::desc("Share repeated reloads of an unchanged private slot"));
cl::opt<bool> ReuseX86FoldedReloads(
    "flow-ra-reuse-x86-folded-reloads", cl::Hidden, cl::init(false),
    cl::desc("Use a resident spill value for x86 instructions with folded reloads"));
cl::opt<bool> ReuseX86FoldedReloadsAcrossEdges(
    "flow-ra-reuse-x86-folded-reloads-across-edges", cl::Hidden, cl::init(false),
    cl::desc("Keep a known x86 spill value when the next block has one predecessor"));
cl::opt<bool> ForwardRereadCopies(
    "flow-ra-forward-reread-copies", cl::Hidden, cl::init(false),
    cl::desc("Replace repeated spill loads with copies when the original value is available"));
cl::opt<bool> Arm64ForwardCallRereads(
    "flow-ra-arm64-forward-call-rereads", cl::Hidden, cl::init(false),
    cl::desc("Reuse private spill reloads across calls when the assigned home survives"));
cl::opt<unsigned> Arm64ShortRereadCopies(
    "flow-ra-arm64-short-reread-copies", cl::Hidden, cl::init(0),
    cl::desc("Price a register copy in place of a closely repeated complete spill load"));
cl::opt<bool> ForwardRereadsAcrossEdges(
    "flow-ra-forward-rereads-across-edges", cl::Hidden, cl::init(false),
    cl::desc("Keep a reused spill load across a single-predecessor layout edge"));

cl::opt<bool> RestoreStableSpillSources(
    "flow-ra-restore-stable-spill-sources", cl::Hidden, cl::init(false),
    cl::desc("Restore isolated spills from an unchanged source across CFG edges"));

cl::opt<bool> SplitConstrainedOperands(
    "flow-ra-split-constrained-operands", cl::Hidden, cl::init(false),
    cl::desc("Use short constrained register copies for ranges crossing register masks"));
cl::opt<bool> SplitX86HighByteOperands(
    "flow-ra-split-x86-high-byte-operands", cl::Hidden, cl::init(false),
    cl::desc("Isolate x86 high-byte reads from the full-width live range"));
cl::opt<bool> SplitX86CheckedArguments(
    "flow-ra-split-x86-checked-arguments", cl::Hidden, cl::init(false),
    cl::desc("Retain checked incoming values in short entry ranges before entering x86 loops"));
cl::opt<bool> SplitX86DeferredArguments(
    "flow-ra-split-x86-deferred-arguments", cl::Hidden, cl::init(false),
    cl::desc("Split incoming values at loop entries that can be bypassed by a return"));
cl::opt<bool> X86SinkGuardedArgumentSpills(
    "flow-ra-x86-sink-guarded-argument-spills", cl::Hidden, cl::init(false),
    cl::desc("Delay private spills of untouched arguments past an early return"));
cl::opt<bool> X86SinkArgumentSpillPartialReads(
    "flow-ra-x86-sink-argument-spill-partial-reads", cl::Hidden, cl::init(false),
    cl::desc("Prove narrow and folded private reads when delaying argument spills"));
cl::opt<bool> X86SinkArgumentSpillUpdates(
    "flow-ra-x86-sink-argument-spill-updates", cl::Hidden, cl::init(false),
    cl::desc("Delay argument spill initialization before its downstream updates"));
cl::opt<bool> X86SinkIncomingArgumentCopies(
    "flow-ra-x86-sink-incoming-argument-copies", cl::Hidden, cl::init(false),
    cl::desc("Model physical and narrowed argument copies when sinking private spills"));
cl::opt<bool> X86DeferArgumentCopyForSpill(
    "flow-ra-x86-defer-argument-copy-for-spill", cl::Hidden, cl::init(false),
    cl::desc("Defer a conflicting incoming copy until after a sunk spill"));
cl::opt<bool> X86UnfoldReadOnlyLoopCompares(
    "flow-ra-x86-unfold-read-only-loop-compares", cl::Hidden, cl::init(false),
    cl::desc("Avoid advancing the comparison read in loops that also store"));
cl::opt<bool> X86UnfoldNestedLoopCompares(
    "flow-ra-x86-unfold-nested-loop-compares", cl::Hidden, cl::init(false),
    cl::desc("Only unfold a latch comparison when its loop is nested"));
cl::opt<unsigned> X86UnfoldLoopCompareLead(
    "flow-ra-x86-unfold-loop-compare-lead", cl::Hidden, cl::init(0),
    cl::desc("Advance the spill read that feeds the comparison at a loop latch"));
cl::opt<bool> X86RematerializeOffsetCounter(
    "flow-ra-x86-rematerialize-offset-counter", cl::Hidden, cl::init(false),
    cl::desc("Rematerialize a narrow loop counter with a fixed offset from a wider counter"));
cl::opt<bool> X86RecoverSpillOnEqualityEdge(
    "flow-ra-x86-recover-spill-on-equality-edge", cl::Hidden, cl::init(false),
    cl::desc("Reuse a value proven equal to a spill on a compare's exit edge"));
cl::opt<bool> X86ShareShiftedSpillLowWord(
    "flow-ra-x86-share-shifted-spill-low-word", cl::Hidden, cl::init(false),
    cl::desc("Store a shifted integer once when its low word is spilled separately"));
cl::opt<bool> X86DeferLoopCounterWriteback(
    "flow-ra-x86-defer-loop-counter-writeback", cl::Hidden, cl::init(false),
    cl::desc("Keep a private loop counter update in a register until the backedge"));
cl::opt<bool> X86ReuseBackedgeSpillValues(
    "flow-ra-x86-reuse-backedge-spill-values", cl::Hidden, cl::init(false),
    cl::desc("Use a still-available local reload for a private spill update on the backedge"));
cl::opt<bool> X86DeferDeadExitSpillUpdates(
    "flow-ra-x86-defer-dead-exit-spill-updates", cl::Hidden, cl::init(false),
    cl::desc("Keep private spill updates off the loop exit path"));
cl::opt<bool> X86RegisterSpillShifts(
    "flow-ra-x86-register-spill-shifts", cl::Hidden, cl::init(false),
    cl::desc("Compute a shifted spill value before writing its stack home"));
cl::opt<bool> X86ForwardGuardedArgumentReads(
    "flow-ra-x86-forward-guarded-argument-reads", cl::Hidden, cl::init(false),
    cl::desc("Forward local reads from an argument after sinking its spill"));
cl::opt<bool> TraceX86LoopReloads(
    "flow-ra-trace-x86-loop-reloads", cl::Hidden, cl::init(false),
    cl::desc("Trace peak physical pressure around a loop reload trial"));
cl::opt<bool> X86RecolorLoopReloads(
    "flow-ra-x86-recolor-loop-reloads", cl::Hidden, cl::init(false),
    cl::desc("Reassign interfering ranges to preserve a private loop-invariant reload"));
cl::opt<bool> X86PriceLateLoopEncoding(
    "flow-ra-x86-price-late-loop-encoding", cl::Hidden, cl::init(false),
    cl::desc("Re-evaluate x86 hot instruction encodings after argument forwarding"));
cl::opt<unsigned> X86RetainHighByteHomes(
    "flow-ra-retain-high-byte-homes", cl::Hidden, cl::init(0),
    cl::desc("Keep selected x86 high-byte ranges in their original class under a pressure budget"));
cl::opt<std::string> X86HighByteFunctions(
    "flow-ra-x86-high-byte-functions", cl::Hidden, cl::init(""),
    cl::desc("Read the functions selected for x86 high-byte splitting"));
cl::opt<bool> X86ForwardHighByteSpills(
    "flow-ra-forward-x86-high-byte-spills", cl::Hidden, cl::init(false),
    cl::desc("Forward spill traffic in functions with x86 high-byte splits"));
cl::opt<bool> SplitContestedAVROperands(
    "flow-ra-split-contested-avr-operands", cl::Hidden, cl::init(false),
    cl::desc("Isolate narrow AVR operands competing for the same preserved byte registers"));
cl::opt<bool> SplitScarceAVROperands(
    "flow-ra-split-scarce-avr-operands", cl::Hidden, cl::init(false),
    cl::desc("Separate short AVR immediate operations from call-preserved word lifetimes"));
cl::opt<std::string> ScarceAVROperandFunctions(
    "flow-ra-scarce-avr-operand-functions", cl::Hidden, cl::init(""),
    cl::desc("Read functions selected for splitting scarce AVR operand classes"));
cl::opt<std::string> ContestedAVROperandFunctions(
    "flow-ra-contested-avr-operand-functions", cl::Hidden, cl::init(""),
    cl::desc("Read the functions selected for contested AVR operand splitting"));

cl::opt<bool> LoopDeferAllHotSpills("flow-ra-loop-defer-all-hot-spills", cl::Hidden,
                                   cl::init(false));

cl::opt<bool> TieredFlow(
    "flow-ra-tiered-flow", cl::Hidden, cl::init(false),
    cl::desc("Solve the Cortex-M33 narrow and wide register tiers in two flow passes"));

cl::opt<bool> CommitGaps(
    "flow-ra-commit-gaps", cl::Hidden, cl::init(false),
    cl::desc("Realize the block flow plan before assigning its original intervals"));

cl::opt<bool> RepairPressure(
    "flow-ra-repair", cl::Hidden, cl::init(false),
    cl::desc("Try recoloring crowded live ranges"));

cl::opt<bool> EvictRetry("flow-ra-evict-retry", cl::Hidden, cl::init(false),
                         cl::desc("Retry displaced live ranges before spilling"));
cl::opt<bool> UseStableLoads(
    "flow-ra-stable-load", cl::Hidden, cl::init(false),
    cl::desc("Reuse a proven unchanged source location after eviction"));
cl::opt<bool> GapStableLoad("flow-ra-gap-stable-load", cl::Hidden, cl::init(false),
                            cl::desc("Price and reload unchanged source memory at dropped gaps"));

cl::opt<bool>
    UseCopyCost("flow-ra-copy-cost", cl::Hidden, cl::init(false),
                cl::desc("Price copy affinity and first-use callee saves"));
cl::opt<bool> PropagateLoopEntryCopies(
    "flow-ra-propagate-loop-entry-copies", cl::Hidden, cl::init(false),
    cl::desc("Use the incoming loop value directly while it is unchanged"));
cl::opt<bool> RematRISCVLoopCopies(
    "flow-ra-remat-riscv-loop-copies", cl::Hidden, cl::init(false),
    cl::desc("Recreate single-use base-plus-offset loop inputs in the destination"));

cl::opt<bool> LocalOrder("flow-ra-local-order", cl::Hidden, cl::init(false),
                         cl::desc("Prioritize target hints, global ranges and local definition order"));
cl::opt<std::string> LocalOrderDisabledFunctions(
    "flow-ra-local-order-disabled-functions", cl::Hidden, cl::init(""),
    cl::desc("Read functions that skip the local-order queue from a JSON array file"));
cl::opt<unsigned> PriceCallSurvival(
    "flow-ra-price-call-survival", cl::Hidden, cl::init(0),
    cl::desc("Price caller-saved spill traffic across calls at this weight"));
cl::opt<bool> DebugCalleeOpen(
    "flow-ra-debug-callee-open", cl::Hidden, cl::init(false),
    cl::desc("Trace the callee-open cost decision"));
cl::opt<double> CalleeOpenCost(
    "flow-ra-callee-open-cost", cl::Hidden, cl::init(0.0),
    cl::desc("Penalize opening a further callee-saved home instead of taking a free caller-saved one"));
cl::opt<double> FirstCalleeSaveCost(
    "flow-ra-first-callee-save-cost", cl::Hidden, cl::init(2.0),
    cl::desc("Fixed cycle cost charged for opening one more callee-saved register"));
cl::opt<std::string> CallSurvivalDisabledFunctions(
    "flow-ra-call-survival-disabled-functions", cl::Hidden, cl::init(""));
cl::opt<bool> EncodingCost("flow-ra-encoding-cost", cl::Hidden, cl::init(false),
                           cl::desc("Price x86 register encodings and branch positions"));
cl::opt<bool> HotCompareEncoding(
    "flow-ra-hot-compare-encoding", cl::Hidden, cl::init(false),
    cl::desc("Prefer shorter register encodings for loop compares preceding a branch"));
cl::opt<bool> HotLoopEncoding(
    "flow-ra-hot-loop-encoding", cl::Hidden, cl::init(false),
    cl::desc("Prefer shorter register encodings across loop instructions"));
cl::opt<bool> SplitCallConstants(
    "flow-ra-split-call-constants", cl::Hidden, cl::init(false),
    cl::desc("Recreate inexpensive constants in the regions that use them across calls"));
cl::opt<bool> SplitConditionalCallSaves(
    "flow-ra-split-conditional-call-saves", cl::Hidden, cl::init(false),
    cl::desc("Split call-live values after the path that bypasses the call has branched off"));
cl::opt<unsigned> SplitDisjointCallSaves(
    "flow-ra-split-disjoint-call-saves", cl::Hidden, cl::init(0),
    cl::desc("Split incoming register saves when their combined call frequency is below this percentage"));
cl::opt<unsigned> Arm64CopyCallWindows(
    "flow-ra-arm64-copy-call-windows", cl::Hidden, cl::init(0),
    cl::desc("Use short call-preserved homes for frequently read incoming values"));
cl::opt<unsigned> Arm64LateCopyRecolor(
    "flow-ra-arm64-late-copy-recolor", cl::Hidden, cl::init(0),
    cl::desc("Coalesce call spill bridges (1) or also hot integer copies (2/3)"));
cl::opt<bool> Arm64CoalesceReturnBridges(
    "flow-ra-arm64-coalesce-return-bridges", cl::Hidden, cl::init(false),
    cl::desc("Search shared physical homes for the copies around return-register clobbers"));
cl::opt<unsigned> Arm64PriceReturnHomes(
    "flow-ra-arm64-price-return-homes", cl::Hidden, cl::init(0),
    cl::desc("Price each return piece's ABI copies (1), and compare all free homes (2)"));
cl::opt<unsigned> Arm64NarrowReturnWindows(
    "flow-ra-arm64-narrow-return-windows", cl::Hidden, cl::init(0),
    cl::desc("Split the actual call/physical-register window, including local reaching values (2)"));
cl::opt<unsigned> Arm64ReturnHomeWindows(
    "flow-ra-arm64-return-home-windows", cl::Hidden, cl::init(0),
    cl::desc("Allow the return register outside infrequently executed clobbering windows"));
cl::opt<bool> Arm64RematReturnConstants(
    "flow-ra-arm64-remat-return-constants", cl::Hidden, cl::init(false),
    cl::desc("Recreate a known incoming constant instead of preserving it across a call"));
cl::opt<int> RISCVColdCalleeBudget(
    "flow-ra-riscv-cold-callee-budget", cl::Hidden, cl::init(-1),
    cl::desc("Cap how many RISC-V saved registers a cold-call function opens"));
cl::opt<int> Arm64ColdCalleeBudget(
    "flow-ra-arm64-cold-callee-budget", cl::Hidden, cl::init(-1),
    cl::desc("Compare a smaller preserved bank in functions with infrequent calls"));
cl::opt<bool> SplitLoopCallLiveOuts(
    "flow-ra-split-loop-call-live-outs", cl::Hidden, cl::init(false),
    cl::desc("Keep values resident within a loop when only the exit range crosses a call"));
cl::opt<std::string> AVRLoopCallLiveOutFunctions(
    "flow-ra-avr-loop-call-live-out-functions", cl::Hidden, cl::init(""),
    cl::desc("Read AVR functions selected for loop-exit call-boundary splitting"));
cl::opt<bool> SplitCallFreeLoopRegions(
    "flow-ra-split-call-free-loop-regions", cl::Hidden, cl::init(false),
    cl::desc("Separate a call-free loop from register-mask constraints outside its region"));
cl::opt<bool> SplitRISCVCallFreePartialHomes(
    "flow-ra-split-riscv-call-free-partial-homes", cl::Hidden, cl::init(false),
    cl::desc("Offer caller-saved homes for hot RISC-V loop pieces with limited preserved homes"));
cl::opt<bool> SplitAVRCallFreePartialHomes(
    "flow-ra-split-avr-call-free-partial-homes", cl::Hidden, cl::init(false),
    cl::desc("Separate call-free AVR loop ranges when a surrounding call limits their word homes"));
cl::opt<unsigned> SplitAVRCallWindows(
    "flow-ra-split-avr-call-windows", cl::Hidden, cl::init(0),
    cl::desc("Split consecutive AVR loop accesses between register-mask clobbers"));
cl::opt<bool> AVRForwardReturnReloads(
    "flow-ra-forward-avr-return-reloads", cl::Hidden, cl::init(false),
    cl::desc("Forward AVR spill reloads into fixed registers in a return block"));
cl::opt<bool> AVRForwardExitReloads(
    "flow-ra-forward-avr-exit-reloads", cl::Hidden, cl::init(false),
    cl::desc("Reuse an unchanged AVR spill value along a unique edge into a return block"));
cl::opt<unsigned> AVRExitReloadSources(
    "flow-ra-avr-exit-reload-sources", cl::Hidden, cl::init(0),
    cl::desc("Allow short copies (1) and store sources (2) for AVR exit reloads"));
cl::opt<unsigned> AVRReturnCopySearch(
    "flow-ra-avr-return-copy-search", cl::Hidden, cl::init(0),
    cl::desc("Compare simultaneous copy placements within an AVR return block"));
cl::opt<unsigned> EntryPrefixMaxRegion(
    "flow-ra-entry-prefix-max-region", cl::Hidden, cl::init(12),
    cl::desc("Only split an incoming argument when the call-free entry region is this small"));
cl::opt<double> EntryPrefixMinExitFrequency(
    "flow-ra-entry-prefix-min-exit-frequency", cl::Hidden, cl::init(0.15),
    cl::desc("Require the shrunken entry region to reach a return at this frequency"));
cl::opt<bool> SplitEntryCallPrefixes(
    "flow-ra-split-entry-call-prefixes", cl::Hidden, cl::init(true),
    cl::desc("Keep an incoming argument in its entry register until the first call"));
cl::opt<unsigned> EntryPrefixMaxCrossings(
    "flow-ra-entry-prefix-max-crossings", cl::Hidden, cl::init(1),
    cl::desc("Split an incoming argument only when it crosses this many call blocks"));
cl::opt<bool> SplitCallLiveEntryDefs(
    "flow-ra-split-call-live-entry-defs", cl::Hidden, cl::init(false),
    cl::desc("Keep repeated entry memory operands separate from their call-live ranges"));
cl::opt<bool> SplitCallLiveEntryVersions(
    "flow-ra-split-call-live-entry-versions", cl::Hidden, cl::init(false),
    cl::desc("Keep multiple entry value definitions separate from their call-live result"));
cl::opt<bool> SplitLocalCallLiveAddresses(
    "flow-ra-split-local-call-live-addresses", cl::Hidden, cl::init(false),
    cl::desc("Share an address across repeated accesses before its first call clobber"));
cl::opt<bool> SplitHotLiveOutDefs(
    "flow-ra-split-hot-live-out-defs", cl::Hidden, cl::init(false),
    cl::desc("Isolate frequently reused definitions before transferring their live-out value"));
cl::opt<bool> SinkLoopSpillStores(
    "flow-ra-sink-loop-spill-stores", cl::Hidden, cl::init(false),
    cl::desc("Write private spill slots on the exit edge when the loop no longer reads them"));
cl::opt<bool> CacheMutableLoopSpills(
    "flow-ra-cache-mutable-loop-spills", cl::Hidden, cl::init(false),
    cl::desc("Reuse a register across blocks for a private spill slot updated by a loop"));
cl::opt<bool> CacheOuterLoopSpills(
    "flow-ra-cache-outer-loop-spills", cl::Hidden, cl::init(false),
    cl::desc("Consider enclosing loops and initialized spills defined before their preheaders"));
cl::opt<bool> WriteBackLoopSpills(
    "flow-ra-write-back-loop-spills", cl::Hidden, cl::init(false),
    cl::desc("Write a loop-resident spill value back on the exit that can read it"));
cl::opt<bool> Thumb16("flow-ra-thumb16", cl::Hidden, cl::init(false),
                      cl::desc("Prefer short encodings in Cortex-M33 physical placement"));
cl::opt<bool> ThumbLowLoopCarried(
    "flow-ra-thumb-low-loop-carried", cl::Hidden, cl::init(false),
    cl::desc("Let the Thumb byte model move loop-carried values into r0-r7"));
cl::opt<bool> DebugThumbLocalOrder(
    "flow-ra-debug-thumb-local-order", cl::Hidden, cl::init(false),
    cl::desc("Trace Thumb local-order eligibility"));
cl::opt<unsigned> ThumbLocalOrderBlocks(
    "flow-ra-thumb-local-order-blocks", cl::Hidden, cl::init(1),
    cl::desc("Apply Thumb local-order placement to multi-block functions (2)"));
cl::opt<bool> WeightThumbEncodings(
    "flow-ra-weight-thumb-encodings", cl::Hidden, cl::init(false),
    cl::desc("Prefer shorter Thumb encodings in frequently executed blocks"));
cl::opt<unsigned> RISCVFetchCost(
    "flow-ra-riscv-fetch-cost", cl::Hidden, cl::init(0),
    cl::desc("Price compressed encodings (1), entry phases 0/2 (2/3), or both phases (4); "
             "phases 0/2 with swaps (5/6), hot values first (7/8), compact operand pairs (9/10), "
             "copy removal and issue cost (11/12), compact memory operands (13), "
             "return fetch across both phases (14) and at phase 0/2 (15/16), or "
             "callee-save permutations (17-20), commutative encodings (21-24), or "
             "enumerated callee-save permutations (25-30)"));
cl::opt<std::string> RISCVFunctionPlacements(
    "flow-ra-riscv-function-placements", cl::Hidden, cl::init(""),
    cl::desc("Read per-function physical placement modes chosen for the default link"));
cl::opt<bool> PriceThumbImmediateEncodings(
    "flow-ra-price-thumb-immediates", cl::Hidden, cl::init(false),
    cl::desc("Include immediate ADD and SUB in the Thumb encoding cost"));
cl::opt<unsigned> ThumbImmediateLoopDepth(
    "flow-ra-thumb-immediate-loop-depth", cl::Hidden, cl::init(0),
    cl::desc("Limit immediate narrowing incentives to loops of this depth"));
cl::opt<std::string> ThumbImmediateUnrestrictedFunctions(
    "flow-ra-thumb-immediate-unrestricted-functions", cl::Hidden, cl::init(""),
    cl::desc("Use zero minimum loop depth for the listed Thumb functions"));
cl::opt<std::string> ThumbImmediateDisabledFunctions(
    "flow-ra-thumb-immediate-disabled-functions", cl::Hidden, cl::init(""),
    cl::desc("Use zero minimum depth and omit arithmetic immediate costs for these functions"));
cl::opt<bool> UndefReady("flow-ra-undef-ready", cl::Hidden, cl::init(false),
                         cl::desc("Choose early-ready registers for unconstrained x86 inputs"));

cl::opt<bool> TargetQueue("flow-ra-target-priority", cl::Hidden, cl::init(false));
cl::opt<std::string> TargetQueueDisabledFunctions(
    "flow-ra-target-priority-disabled-functions", cl::Hidden, cl::init(""));

cl::opt<bool> Arm64Costs(
    "flow-ra-arm64-costs", cl::Hidden, cl::init(false),
    cl::desc("Price Darwin arm64 save/restore and spill reloads"));
cl::opt<bool> Arm64ReplanSpills(
    "flow-ra-arm64-replan-spills", cl::Hidden, cl::init(false),
    cl::desc("Compare late flow windows with whole-range spills on Darwin arm64"));
cl::opt<bool> Arm64GroupReloads(
    "flow-ra-arm64-group-reload-cost", cl::Hidden, cl::init(false),
    cl::desc("Price close consumers as a group when reloading spilled AArch64 values"));
cl::opt<bool> Arm64CoalesceCallSplitJoin(
    "flow-ra-arm64-coalesce-call-split-join", cl::Hidden, cl::init(false),
    cl::desc("Try the chosen home for an incoming spill value when it removes a copy"));
cl::opt<bool> Arm64CallSplitSpillJoin(
    "flow-ra-arm64-call-split-spill-join", cl::Hidden, cl::init(false),
    cl::desc("Keep incoming spill values in a register outside the calls that need a save and restore"));
cl::opt<bool> Arm64RepairSpillJoinHome(
    "flow-ra-arm64-repair-spill-join-home", cl::Hidden, cl::init(false),
    cl::desc("Move one interfering interval when joining two incoming spilled values"));
cl::opt<bool> Arm64RegisterSpillJoin(
    "flow-ra-arm64-register-spill-join", cl::Hidden, cl::init(false),
    cl::desc("Join incoming spilled values in a common register when their single reload has a legal home"));
cl::opt<bool> Arm64ForwardLoopHeaderSpill(
    "flow-ra-arm64-forward-loop-header-spill", cl::Hidden, cl::init(false),
    cl::desc("Forward private loop-header reloads from both incoming stores"));
cl::opt<unsigned> Arm64PairHeaderSpillStores(
    "flow-ra-arm64-pair-header-spill-stores", cl::Hidden, cl::init(0),
    cl::desc("Group nearby spill stores in a loop header after a spill merge"));
cl::opt<bool> Arm64MergeLoopHeaderStores(
    "flow-ra-arm64-merge-loop-header-stores", cl::Hidden, cl::init(false),
    cl::desc("Share incoming private spill stores at a loop header"));
cl::opt<bool> Arm64UseCallSpillRegister(
    "flow-ra-arm64-use-call-spill-register", cl::Hidden, cl::init(false),
    cl::desc("Replace short private call save/restore pairs with register copies"));
cl::opt<unsigned> Arm64VersionedReloadHomes(
    "flow-ra-arm64-versioned-reload-homes", cl::Hidden, cl::init(0),
    cl::desc("Keep the anchor home (1), or require all reload homes to match (2)"));
cl::opt<unsigned> Arm64VersionedSpillReloads(
    "flow-ra-arm64-versioned-spill-reloads", cl::Hidden, cl::init(0),
    cl::desc("Share spill reloads without speculating across a slot write, within this dominator depth"));
cl::opt<unsigned> Arm64LateAddressRematWindow(
    "flow-ra-arm64-late-address-remat-window", cl::Hidden, cl::init(0),
    cl::desc("Reuse spill rematerializations across short, allocated address intervals"));
cl::opt<unsigned> Arm64AddressRematWindows(
    "flow-ra-arm64-address-remat-windows", cl::Hidden, cl::init(0),
    cl::desc("Share symbolic address rematerializations locally (1) or in dominated blocks (2)"));
cl::opt<unsigned> Arm64RematerializationLead(
    "flow-ra-arm64-rematerialization-lead", cl::Hidden, cl::init(4),
    cl::desc("Limit the distance of an allocated spill rematerialization move"));
cl::opt<unsigned> Arm64AdvanceRematerializations(
    "flow-ra-arm64-advance-rematerializations", cl::Hidden, cl::init(0),
    cl::desc("Start immediate-use spill rematerializations earlier when their physical homes permit it"));
cl::opt<unsigned> Arm64JoinRematerializedValues(
    "flow-ra-arm64-join-rematerialized-values", cl::Hidden, cl::init(0),
    cl::desc("Reuse identical recovery values reaching from existing predecessors"));
cl::opt<unsigned> Arm64HoistLoopAddressRecoveries(
    "flow-ra-arm64-hoist-loop-address-recoveries", cl::Hidden, cl::init(0),
    cl::desc("Keep a rematerialized address in a register when its loop is sufficiently hot"));
cl::opt<unsigned> Arm64HoistLoopLiteralRecoveries(
    "flow-ra-arm64-hoist-loop-literal-recoveries", cl::Hidden, cl::init(0),
    cl::desc("Keep a rematerialized integer constant in an available register across a hot loop"));
cl::opt<unsigned> Arm64RecurrenceTransferCost(
    "flow-ra-arm64-recurrence-transfer-cost", cl::Hidden, cl::init(3),
    cl::desc("Price spills of a value carried back around a loop"));
cl::opt<bool> LoopCarryCost(
    "flow-ra-loop-carry", cl::Hidden, cl::init(false),
    cl::desc("Price a hot loop-carried value by one target transfer (store plus "
             "reload) per iteration"));
cl::opt<double> CarryTransferUnits(
    "flow-ra-loop-carry-units", cl::Hidden, cl::init(1.0),
    cl::desc("Relative price of one loop-carried transfer, as a multiple of the "
             "value's own reload cost"));
cl::opt<unsigned> LoopCarryMinBlocks(
    "flow-ra-loop-carry-min-blocks", cl::Hidden, cl::init(2),
    cl::desc("Minimum number of loop blocks consuming a priced loop carry"));
cl::opt<double> LoopCarryMinFrequency(
    "flow-ra-loop-carry-min-frequency", cl::Hidden, cl::init(32.0),
    cl::desc("Minimum loop-header frequency for a priced loop-carried value"));
cl::opt<bool> LoopCarryRecurrences(
    "flow-ra-loop-carry-recurrences", cl::Hidden, cl::init(false),
    cl::desc("Price values defined in the latch and carried around the loop, "
             "not only values defined before the loop"));
cl::opt<bool> LoopCarryExecuted(
    "flow-ra-loop-carry-executed", cl::Hidden, cl::init(false),
    cl::desc("Scale the loop-carry price by the value's own executed reload count "
             "instead of a constant multiple"));
cl::opt<bool> Arm64ForwardStoreRecolor(
    "flow-ra-arm64-forward-store-recolor", cl::Hidden, cl::init(false),
    cl::desc("Try the reload's assigned register for a value just spilled in the same block"));
cl::opt<bool> Arm64RecurrenceTrafficOrder(
    "flow-ra-arm64-recurrence-traffic-order", cl::Hidden, cl::init(false),
    cl::desc("Order loop recurrences by estimated traffic before interval length"));
cl::opt<bool> Arm64MultipleRecurrenceLatches(
    "flow-ra-arm64-multiple-recurrence-latches", cl::Hidden, cl::init(false),
    cl::desc("Inspect all backedge blocks for AArch64 loop recurrences"));
cl::opt<unsigned> Arm64RecurrenceMinBlocks(
    "flow-ra-arm64-recurrence-min-blocks", cl::Hidden, cl::init(5),
    cl::desc("Minimum number of blocks using a prioritized loop recurrence"));
cl::opt<unsigned> Arm64AddressRematCost(
    "flow-ra-arm64-address-remat-cost", cl::Hidden, cl::init(0),
    cl::desc("Price repeated symbolic address rematerializations by instruction count"));
cl::opt<unsigned> Arm64BranchFlagReloadCost(
    "flow-ra-arm64-branch-flag-reload-cost", cl::Hidden, cl::init(0),
    cl::desc("Price reloads feeding flags used by an imminent conditional branch"));
cl::opt<unsigned> Arm64DependentReloadCost(
    "flow-ra-arm64-dependent-reload-cost", cl::Hidden, cl::init(0),
    cl::desc("Increase the price when a reload delays a branch or another load"));
cl::opt<unsigned> Arm64SinkColdSpills(
    "flow-ra-arm64-sink-cold-spills", cl::Hidden, cl::init(0),
    cl::desc("Delay private stores until their dominated uses at this execution-frequency ratio"));
cl::opt<std::string> Arm64ColdSpillFunctions(
    "flow-ra-arm64-cold-spill-functions", cl::Hidden, cl::init(""),
    cl::desc("Apply cold store placement only to functions that pass the cost comparison"));
cl::opt<unsigned> Arm64SinkSpillHomes(
    "flow-ra-arm64-sink-spill-homes", cl::Hidden, cl::init(0),
    cl::desc("Prefer reload destinations or the target register order for delayed stores"));
cl::opt<std::string> Arm64RestorePlanFunctions(
    "flow-ra-arm64-restore-plan-functions", cl::Hidden, cl::init(""),
    cl::desc("Use the measured-cost restore plan only for the selected machine functions"));
cl::opt<unsigned> Arm64CallRestoreCut(
    "flow-ra-arm64-call-restore-cut", cl::Hidden, cl::init(0),
    cl::desc("Choose minimum-cost restore sites following call clobbers"));
cl::opt<unsigned> Arm64CutConstantCallEdges(
    "flow-ra-arm64-cut-constant-call-edges", cl::Hidden, cl::init(0),
    cl::desc("Resolve a pure loop constant after a call if the uses cost more"));
cl::opt<unsigned> Arm64VectorConstantWindows(
    "flow-ra-arm64-vector-constant-windows", cl::Hidden, cl::init(0),
    cl::desc("Share native AArch64 vector constants through local flow windows"));
cl::opt<unsigned> X86PoolCallRestoreCut(
    "flow-ra-x86-pool-call-restore-cut", cl::Hidden, cl::init(0),
    cl::desc("Price restores of a native vector constant after call clobbers"));
cl::opt<bool> Arm64ReplanNarrowReads(
    "flow-ra-arm64-replan-narrow-reads", cl::Hidden, cl::init(false),
    cl::desc("Group narrow reads of a single, full-width AArch64 definition"));
cl::opt<bool> Arm64ForwardSubregCopies(
    "flow-ra-arm64-forward-subreg-copies", cl::Hidden, cl::init(false),
    cl::desc("Read an adjacent narrow copy directly from the assigned full-width source"));
cl::opt<bool> Arm64PairLoopSpillStores(
    "flow-ra-arm64-pair-loop-spill-stores", cl::Hidden, cl::init(false),
    cl::desc("Keep an invariant spill in its register until an adjacent spill can share the store"));
cl::opt<unsigned> Arm64PressureOrder(
    "flow-ra-arm64-pressure-order", cl::Hidden, cl::init(0),
    cl::desc("Rank pressure decisions by density (1), traffic (2), or next use (3)"));
cl::opt<bool> Arm64LoopPointerRematScope(
    "flow-ra-arm64-loop-pointer-remat-scope", cl::Hidden, cl::init(false),
    cl::desc("Share address rematerializations in functions with priced loop pointers"));
cl::opt<unsigned> Arm64LoopPointerCost(
    "flow-ra-arm64-loop-pointer-cost", cl::Hidden, cl::init(0),
    cl::desc("Price repeated reads of loop-invariant selected addresses"));
cl::opt<bool> Arm64LoopPointerPriority(
    "flow-ra-arm64-loop-pointer-priority", cl::Hidden, cl::init(false),
    cl::desc("Give loop-invariant selected addresses priority in the allocation queue"));
cl::opt<bool> Arm64PrioritizeLoopRecurrences(
    "flow-ra-arm64-prioritize-loop-recurrences", cl::Hidden, cl::init(false),
    cl::desc("Price and prioritize loop-carried integer values consumed across blocks"));
cl::opt<unsigned> Arm64ReloadLead(
    "flow-ra-arm64-reload-lead", cl::Hidden, cl::init(0),
    cl::desc("Extend spill reloads into earlier free register slots"));
cl::opt<bool> Arm64ReloadRecolor(
    "flow-ra-arm64-reload-recolor", cl::Hidden, cl::init(false),
    cl::desc("Try another already-used register for an earlier spill reload"));
enum class Arm64LinkMode { Model, Reserved, Available };
cl::opt<Arm64LinkMode> Arm64LinkSelection(
    "flow-ra-arm64-link-mode", cl::Hidden, cl::init(Arm64LinkMode::Model),
    cl::desc("Select how Darwin arm64 considers the link-register capacity"),
    cl::values(clEnumValN(Arm64LinkMode::Model, "model", "Compare the two flow solutions"),
               clEnumValN(Arm64LinkMode::Reserved, "reserved", "Try without the link register"),
               clEnumValN(Arm64LinkMode::Available, "available", "Try with the link register")));
cl::opt<std::string> Arm64LinkOverrides(
    "flow-ra-arm64-link-overrides", cl::Hidden, cl::init(""),
    cl::desc("Load function-specific Darwin arm64 link-register choices"));
struct Candidate {
  const LiveInterval *range;
  double benefit;
  SmallVector<MCPhysReg, 2> fixedPeerHomes;
};

struct QueueEntry {
  bool required, anchored, planned;
  double weight;
  unsigned reg;
  const LiveInterval *range;
  bool operator<(const QueueEntry &other) const {
    return std::tie(required, anchored, planned, weight, reg) <
           std::tie(other.required, other.anchored, other.planned, other.weight,
                    other.reg);
  }
};

// One snapshot of the target facts every member function needs. Computing it
// once at the top of a function keeps the architecture decision visible there
// instead of spread across scattered Triple comparisons lower down.
struct ArchPolicy {
  bool x86 = false;
  bool arm64 = false;
  bool riscv = false;
  bool avr = false;
  bool thumb = false;
};

class FlowRA final : public MachineFunctionPass,
                     private RegAllocBase,
                     private LiveRangeEdit::Delegate {
  MachineFunction *function = nullptr;
  bool useThumbCosts = false;
  bool useArm64Costs = false;
  bool reserveAVROperandHomes = false;
  SmallVector<std::pair<Register, MCRegister>, 16> avrFutureFixed;
  bool groupArm64ReloadCost = false;
  unsigned arm64PressureOrder = 0;
  unsigned arm64ReloadLead = 0;
  bool arm64ReloadRecolor = false;
  bool arm64PressureRepair = false;
  DenseMap<Register, double> loopCarryCosts;
  DenseMap<Register, double> arm64LoopPointerCosts;
  MapVector<Register, MCRegister> arm64ReturnHomes;
  SmallSetVector<Register, 8> arm64ReturnBridges;
  SmallSetVector<Register, 8> arm64SpillBridges;
  unsigned coalescedArm64BridgeCopies = 0;
  unsigned arm64ReturnWindows = 0;
  unsigned arm64ReturnRemats = 0;
  unsigned arm64MaxRecurrenceConsumerBlocks = 0;
  int arm64CalleeBudget = -1;
  int riscvCalleeBank = -1;
  MCRegister arm64LinkRegister, excludedArm64Register;
  bool comparedArm64Link = false;
  std::int64_t arm64ClosedCost = 0, arm64OpenCost = 0;
  DenseSet<Register> sharedConsumerRegisters;
  MachineBlockFrequencyInfo *frequencies = nullptr;
  std::unique_ptr<Spiller> writer;
  VirtRegAuxInfo *weights = nullptr;
  mutable DenseMap<Register, double> dynamicSpillCosts;
  std::priority_queue<QueueEntry> pending;
  SetVector<Register> brokenHints;
  unsigned hintsRecolored = 0;
  DenseMap<Register, unsigned> evictionCascade;
  DenseSet<Register> spillProducts;
  DenseSet<Register> arm64Deferred;
  DenseSet<Register> deferredSpillReplans;
  unsigned nextCascade = 1, intervalsRequeued = 0;
  DenseMap<Register, MCRegister> preferred;
  project_flow::BlockGapPlan gapPlan;
  project_flow::LoopResidency::Stats residency;
  project_flow::LoopEdgeCosts loopEdges;
  const BitVector *bannedLocations = nullptr;
  // During a shrink-wrapping trial, only block-local values may use a
  // preserved register. Rollback restores the original legal assignment.
  const MachineBasicBlock *saveRegion = nullptr;
  SmallVector<const MachineBasicBlock *, 32> localBlock;
  bool permitsArm64Register(MCRegister p) const {
    if (excludedArm64Register && TRI->regsOverlap(excludedArm64Register, p))
      return false;
    if (riscvCalleeBank >= 0) {
      // Same idea on RISC-V: s0-s11 are the preserved bank, and a cold call
      // still pays the whole bank at entry.
      const MCRegister group = RegClassInfo->getLastCalleeSavedAlias(p);
      if (group && !MRI->isPhysRegModified(group)) {
        StringRef name = StringRef(TRI->getName(group)).drop_front();
        unsigned number = 0;
        if (!name.getAsInteger(10, number) && number >= 8 && number <= 20)
          return number < unsigned(8 + riscvCalleeBank);
      }
    }
    if (arm64CalleeBudget < 0)
      return true;
    const MCRegister group = RegClassInfo->getLastCalleeSavedAlias(p);
    if (!isArm64PreservedGPR(group) || MRI->isPhysRegModified(group))
      return true;
    unsigned number = 0;
    StringRef(TRI->getName(group)).drop_front().getAsInteger(10, number);
    return number < unsigned(19 + arm64CalleeBudget);
  }
  bool permitsLocation(Register v, MCRegister p) const {
    return permitsArm64Register(p) && (!bannedLocations || !bannedLocations->test(p)) &&
           (!saveRegion || !(*RegClassInfo).getLastCalleeSavedAlias(p) ||
            localBlock[v.virtRegIndex()] == saveRegion);
  }

  unsigned accepted = 0, gapSplits = 0, stableLoads = 0;
  unsigned sourceReloads = 0;
  unsigned forwardedSpillReloads = 0, removedSpillStores = 0;
  unsigned restoredSpillSources = 0, retainedSpillReloads = 0;
  unsigned reusedX86FoldedReloads = 0;
  unsigned constrainedOperandSplits = 0;
  unsigned forwardedAVRArgCopies = 0;
  unsigned propagatedLoopCopies = 0;
  unsigned rematerializedLoopCopies = 0;
  unsigned forwardedSubregCopies = 0;
  unsigned hotCompareRecolors = 0;
  unsigned hotLoopRecolors = 0;
  unsigned riscvFetchRecolors = 0;
  unsigned callConstantPieces = 0;
  unsigned conditionalCallPieces = 0;
  unsigned loopCallLiveOutPieces = 0;
  unsigned callFreeLoopPieces = 0;
  unsigned callLiveEntryPieces = 0;
  unsigned localCallAddressPieces = 0;
  unsigned hotLiveOutPieces = 0;
  unsigned sunkLoopSpillStores = 0;
  unsigned cachedLoopReloads = 0;
  unsigned deferredLoopStores = 0;
  unsigned hoistedLoopRecoveries = 0;
  SmallPtrSet<const MachineInstr *, 16> originalFrameAddressDefs;
  std::set<std::pair<int, std::int64_t>> originalFrameAddresses;
  unsigned sharedFrameSpillRecoveries = 0;
  unsigned sharedDominatedReloads = 0;
  unsigned promotedPrivateSpills = 0;
  unsigned replannedSpillGroups = 0;
  unsigned replannedAddressGroups = 0;
  unsigned reusedAddressRematerializations = 0;
  mutable unsigned thumbAddressPriced = 0;
  unsigned hoistedArm64AddressRecoveries = 0;
  unsigned advancedArm64Rematerializations = 0;
  unsigned hoistedArm64LiteralRecoveries = 0;
  unsigned reusedVersionedSpillReloads = 0;
  unsigned registerSpillJoins = 0;
  unsigned splitSpillJoinCalls = 0;
  unsigned hoistedHotSingleReloads = 0;
  unsigned residentLoopCallRestores = 0;
  unsigned replannedVersionGroups = 0;
  unsigned replannedVersionRegions = 0;
  bool replanVersions = false;
  bool priceAVRSpillBytes = false;
  unsigned avrGroupedSpillCost = 0;
  bool groupAVRByteUpdates = false;
  unsigned avrSpillOrder = 0;
  unsigned fixedReloadRepairs = 0;
  unsigned replannedSpillRegions = 0;
  unsigned replannedSpillReads = 0;
  unsigned forwardedSpillCopies = 0;
  unsigned advancedSpillReloads = 0;
  unsigned arm64MergedReloads = 0;
  unsigned arm64GroupedReloads = 0;
  unsigned arm64AdvancedReloads = 0;
  double arm64SpillTradeSavings = 0.0;
  project_flow::EncodingCosts::Result encoding{};
  project_flow::ThumbEncodingCosts::Result thumbEncoding{};
  unsigned thumbNarrowPlacements = 0;
  unsigned undefInputsChanged = 0;
  unsigned x86SaveRecolors = 0;
  bool priceDynamicSpills = false;
  bool orderGlobalBySpillTraffic = false;
  bool normalizeDynamicEvictions = false;
  bool loopCarryExecuted = false;
  bool useTargetQueue = false;
  bool localOrder = false;
  bool priceCallSurvival = false;
  double firstCalleeSaveCost = 2.0;
  double calleeOpenCost = 0.0;
  DenseMap<Register, float> callSurvivalCosts;
  bool forwardSpillAliases = false;
  bool dropOverwrittenSpillStores = false;

  static ArchPolicy archPolicyFor(const Triple &triple) {
    ArchPolicy policy;
    policy.x86 = triple.getArch() == Triple::x86_64;
    policy.arm64 = triple.getArch() == Triple::aarch64;
    policy.riscv = triple.getArch() == Triple::riscv32 ||
                   triple.getArch() == Triple::riscv64;
    policy.avr = triple.getArch() == Triple::avr;
    policy.thumb = triple.isThumb();
    return policy;
  }

  ArchPolicy archPolicy() const {
    return archPolicyFor(function->getTarget().getTargetTriple());
  }

  static StringSet<> readFunctionChoices(StringRef path) {
    const auto source = MemoryBuffer::getFile(path);
    if (!source)
      report_fatal_error("could not read Flow function choices");
    auto parsed = json::parse((*source)->getBuffer());
    if (!parsed || !parsed->getAsArray())
      report_fatal_error("Flow function choices must contain a JSON array");
    StringSet<> result;
    for (const auto &item : *parsed->getAsArray()) {
      const auto name = item.getAsString();
      if (!name)
        report_fatal_error("each Flow choice must be a function name");
      result.insert(*name);
    }
    return result;
  }

  struct RISCVPlacement {
    unsigned fetch;
    bool remat;
    bool partialCallFree;
  };

  RISCVPlacement riscvPlacementOptions() const {
    const RISCVPlacement defaults{RISCVFetchCost, RematRISCVLoopCopies, SplitRISCVCallFreePartialHomes};
    if (RISCVFunctionPlacements.empty())
      return defaults;
    static const auto choices = [] {
      const auto file = MemoryBuffer::getFile(RISCVFunctionPlacements.getValue());
      if (!file)
        report_fatal_error("could not read RISC-V placement choices");
      auto parsed = json::parse((*file)->getBuffer());
      if (!parsed || !parsed->getAsObject())
        report_fatal_error("RISC-V placement choices must contain a JSON object");
      for (const auto &entry : *parsed->getAsObject()) {
        const auto *row = entry.second.getAsObject();
        const auto cost = row ? row->getInteger("fetch") : std::nullopt;
        if (!cost || *cost < 0 || *cost > 30 || !row->getBoolean("remat") ||
            (row->get("partial_call_free") && !row->getBoolean("partial_call_free")))
          report_fatal_error("invalid RISC-V placement choice");
      }
      return std::move(*parsed);
    }();
    const auto *row = choices.getAsObject()->getObject(function->getName());
    if (!row)
      return defaults;
    return {static_cast<unsigned>(*row->getInteger("fetch")), *row->getBoolean("remat"),
            row->getBoolean("partial_call_free").value_or(defaults.partialCallFree)};
  }

  bool useLoopResidency() const {
    if (!FlowLoopResidency || LoopResidencyDisabledFunctions.empty())
      return FlowLoopResidency;
    static const auto disabled = readFunctionChoices(LoopResidencyDisabledFunctions);
    return !disabled.contains(function->getName());
  }

  unsigned loopCapacityReserve() const {
    if (!LoopCapacityReserveFunctions.empty()) {
      static const auto selected = readFunctionChoices(LoopCapacityReserveFunctions);
      return selected.contains(function->getName()) ? LoopCapacityReserve.getValue() : 0;
    }
    return LoopCapacityReserve;
  }

  unsigned loopGroupDistance() const {
    if (!AlternateLoopGroupDistance || AlternateLoopGroupFunctions.empty())
      return LoopUseGroupDistance;
    static const auto selected = readFunctionChoices(AlternateLoopGroupFunctions);
    return selected.contains(function->getName()) ? AlternateLoopGroupDistance.getValue()
                                                  : LoopUseGroupDistance.getValue();
  }

  bool useSpillDensity() const {
    if (SpillDensityFunctions.empty())
      return false;
    static const auto selected = readFunctionChoices(SpillDensityFunctions);
    return selected.contains(function->getName());
  }

  bool useSpillTraffic() const {
    if (SpillTrafficFunctions.empty())
      return false;
    static const auto selected = readFunctionChoices(SpillTrafficFunctions);
    return selected.contains(function->getName());
  }

  bool useGlobalTrafficOrder() const {
    if (!OrderGlobalBySpillTraffic || GlobalTrafficOrderDisabledFunctions.empty())
      return OrderGlobalBySpillTraffic;
    static const auto disabled = readFunctionChoices(GlobalTrafficOrderDisabledFunctions);
    return !disabled.contains(function->getName());
  }

  bool useContestedAVROperands() const {
    if (!function->getTarget().getTargetTriple().isAVR())
      return false;
    if (ContestedAVROperandFunctions.empty())
      return SplitContestedAVROperands;
    static const auto selected = readFunctionChoices(ContestedAVROperandFunctions);
    return selected.contains(function->getName());
  }

  bool useRegionalSpillPolicy() const {
    if (RegionalSpillFunctions.empty())
      return false;
    static const auto selected = readFunctionChoices(RegionalSpillFunctions);
    return selected.contains(function->getName());
  }

  bool useVersionSpillPolicy() const {
    if (ReplanBlockVersions || BlockVersionFunctions.empty())
      return ReplanBlockVersions;
    static const auto selected = readFunctionChoices(BlockVersionFunctions);
    return selected.contains(function->getName());
  }

  static bool reportFunction(const MachineFunction &mf) {
    if (ReportFunctions.empty())
      return true;
    static const auto selected = [&mf] {
      PassInstrumentationCallbacks callbacks;
      auto config = cantFail(TargetPassConfig::getStartStopInfo(mf.getTarget(), callbacks));
      if (!config.StartPass.empty() || !config.StopAfter || config.StopPass != "project-flow-ra" ||
          config.StopInstanceNum != 1 || ReportPath.empty() || mf.getTarget().Options.EnableIPRA)
        report_fatal_error("Flow function trials require a report, no IPRA, and a stop after allocation");
      return readFunctionChoices(ReportFunctions);
    }();
    return selected.contains(mf.getName());
  }

  SmallVector<MCPhysReg, 2> fixedPeerReadHomes(Register reg) const {
    SmallVector<MCPhysReg, 2> homes;
    if (!reserveAVROperandHomes)
      return homes;
    for (const auto &use : MRI->use_nodbg_operands(reg)) {
      const auto &mi = *use.getParent();
      if (!use.readsReg() || use.getSubReg() || mi.isPHI() || mi.isInlineAsm() || mi.isBundled())
        continue;
      for (const auto &peer : mi.all_uses()) {
        const Register other = peer.getReg();
        if (other == reg || !other.isVirtual() || !peer.readsReg() || peer.getSubReg())
          continue;
        const auto order = RegClassInfo->getOrder(MRI->getRegClass(other));
        if (order.size() == 1 && !llvm::is_contained(homes, order.front()))
          homes.push_back(order.front());
      }
    }
    return homes;
  }

  bool overlapsFixedPeer(MCRegister physical, ArrayRef<MCPhysReg> homes) const {
    return llvm::any_of(homes, [&](MCRegister fixed) {
      return TRI->regsOverlap(physical, fixed);
    });
  }

  // For one physical register, consecutive time positions have zero-cost arcs.
  // An interval adds an arc (start, end) with cost -benefit. A single cheapest
  // path picks compatible intervals. This is the compressed DAG recurrence.
  // Each successive register plans the unclaimed intervals of its class.
  void planClass(std::vector<Candidate> &group, const TargetRegisterClass *rc) {
    std::sort(group.begin(), group.end(), [](const auto &a, const auto &b) {
      if (a.range->endIndex() != b.range->endIndex())
        return a.range->endIndex() < b.range->endIndex();
      return a.range->reg() < b.range->reg();
    });
    for (MCRegister physical : (*RegClassInfo).getOrder(rc)) {
      if (group.empty())
        break;
      if (!permitsArm64Register(physical))
        continue;
      std::vector<SlotIndex> ends;
      std::vector<double> best(1, 0);
      std::vector<size_t> parent(1, 0);
      std::vector<bool> take(1, false);
      for (const Candidate &c : group) {
        size_t previous =
            std::upper_bound(ends.begin(), ends.end(), c.range->beginIndex()) -
            ends.begin();
        double through = best[previous] + c.benefit +
                         loopGain(c.range->reg(), physical);
        bool use = through > best.back() &&
                   !overlapsFixedPeer(physical, c.fixedPeerHomes) &&
                   Matrix->checkInterference(*c.range, physical) ==
                       LiveRegMatrix::IK_Free;
        parent.push_back(use ? previous : ends.size());
        best.push_back(use ? through : best.back());
        take.push_back(use);
        ends.push_back(c.range->endIndex());
      }
      for (size_t i = group.size(); i; i = parent[i])
        if (take[i])
          preferred[group[i - 1].range->reg()] = physical;
      group.erase(std::remove_if(group.begin(), group.end(),
                                 [&](const auto &c) {
                                   return preferred.count(c.range->reg());
                                 }),
                  group.end());
    }
  }

  bool closeArm64Reloads(const MachineInstr &first, const MachineInstr &last) const {
    if (first.getParent() != last.getParent())
      return false;
    const auto &model = function->getSubtarget().getSchedModel();
    const unsigned window = std::max(4u, unsigned(model.LoadLatency * model.IssueWidth));
    unsigned distance = 0;
    for (auto it = first.getIterator(); &*it != &last; ++it)
      if (!it->isMetaInstruction() && ++distance > window)
        return false;
    return true;
  }

  std::pair<unsigned, unsigned> spillTransferCosts(Register reg) const {
    if (!priceAVRSpillBytes)
      return {2, 1};
    const unsigned bytes = TRI->getSpillSize(*MRI->getRegClass(reg));
    return {2 * bytes, 2 * bytes};
  }

  double estimateAVRGroupedSpillCost(Register reg, unsigned reload,
                                     unsigned store) const {
    struct Access {
      const MachineBasicBlock *block;
      SlotIndex index;
      bool reads, writes;
    };
    const auto &range = LIS->getInterval(reg);
    SmallVector<Access, 16> accesses;
    for (const auto &mi : MRI->reg_nodbg_instructions(reg)) {
      if (!LIS->getSlotIndexes()->hasIndex(mi))
        continue;
      const auto [reads, writes] = mi.readsWritesVirtualRegister(reg);
      accesses.push_back({mi.getParent(), LIS->getInstructionIndex(mi), reads, writes});
    }
    llvm::sort(accesses, [](const Access &a, const Access &b) { return a.index < b.index; });
    double cost = 0;
    for (unsigned i = 0; i < accesses.size();) {
      const auto first = accesses[i++];
      const auto masks = LIS->getRegMaskSlotsInBlock(first.block->getNumber());
      const auto clobber = llvm::upper_bound(masks, first.index);
      auto end = first.index;
      bool writes = first.writes;
      // A short series of read-modify-write instructions can reuse the
      // restoration. Never merge uses across an ABI clobber or a CFG edge.
      while (i < accesses.size() && accesses[i].block == first.block &&
             first.index.getApproxInstrDistance(accesses[i].index) <= avrGroupedSpillCost &&
             (clobber == masks.end() || accesses[i].index < *clobber)) {
        writes |= accesses[i].writes;
        end = accesses[i++].index;
      }
      const unsigned transfer = reload * unsigned(first.reads) +
                                store * unsigned(writes && range.liveAt(end.getDeadSlot()));
      cost += frequencies->getBlockFreqRelativeToEntryBlock(first.block) * transfer;
    }
    return cost;
  }

  unsigned arm64AddressInstructions(Register reg, const MachineInstr *def) const {
    if (!useArm64Costs ||
        (!Arm64AddressRematWindows && !Arm64AddressRematCost &&
         !Arm64LateAddressRematWindow && !Arm64HoistLoopAddressRecoveries) ||
        !def || def->isBundled() || def->mayLoadOrStore() ||
        def->hasUnmodeledSideEffects() || def->getNumExplicitDefs() != 1 ||
        def->getNumOperands() != def->getNumExplicitOperands() ||
        def->getNumOperands() < 2 || !def->getOperand(0).isReg() ||
        def->getOperand(0).getReg() != reg || def->getOperand(0).getSubReg())
      return 0;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const StringRef name = tii.getName(def->getOpcode());
    if (!tii.isTriviallyReMaterializable(*def) || !def->getOperand(1).isGlobal())
      return 0;
    if ((name == "ADRP" || name == "ADR") && def->getNumOperands() == 2)
      return 1;
    if (name != "MOVaddr" || def->getNumOperands() != 3)
      return 0;
    const auto &high = def->getOperand(1);
    const auto &low = def->getOperand(2);
    return low.isGlobal() && low.getGlobal() == high.getGlobal() &&
                   low.getOffset() == high.getOffset()
               ? 2 : 0;
  }

  bool isArm64SmallLiteralRecovery(const MachineInstr &mi, Register reg) const {
    if (!useArm64Costs || !Arm64HoistLoopLiteralRecoveries ||
        !spillProducts.contains(reg) || mi.getNumOperands() != 2 ||
        !mi.getOperand(1).isImm())
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto opcode = tii.getName(mi.getOpcode());
    // A single move can materialize this value without any input, clobber,
    // or memory access. Wider immediates use their normal spill path.
    return (opcode == "MOVi32imm" || opcode == "MOVi64imm") &&
           isUInt<16>(mi.getOperand(1).getImm()) &&
           tii.isTriviallyReMaterializable(mi);
  }

  unsigned arm64AddressAccessCost(Register reg, const MachineInstr *def) const {
    if (!Arm64AddressRematCost)
      return 0;
    const unsigned instructions = arm64AddressInstructions(reg, def);
    if (!instructions)
      return 0;
    return instructions * std::min(Arm64AddressRematCost.getValue(), 16u);
  }

  // A Thumb symbolic address is two instructions (movw plus movt). LLVM's
  // default weight halves the density of rematerializable values, so such an
  // address looks like the cheapest thing to evict even when it is read at
  // every use in a large block. Price these values by recreation cost instead.
  bool thumbAddressRemat(Register reg) const {
    if (!reg.isVirtual() || !MRI->hasOneDef(reg))
      return false;
    const auto *def = MRI->getUniqueVRegDef(reg);
    if (!def || def->mayLoadOrStore() || def->isBundled())
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const StringRef name = tii.getName(def->getOpcode());
    return (name == "t2MOVi32imm" || name == "t2MOVi16") &&
           tii.isTriviallyReMaterializable(*def);
  }

  // lui plus an offset load is RISC-V's opaque equivalent of movw/movt: the
  // address constant is two instructions with no live input of their own.
  bool riscvAddressRemat(Register reg) const {
    if (!PriceRISCVAddressWindows || !reg.isVirtual() || !MRI->hasOneDef(reg))
      return false;
    const auto *def = MRI->getUniqueVRegDef(reg);
    if (!def || def->mayLoadOrStore() || def->isBundled() ||
        def->getNumDefs() != 1 || def->getNumOperands() < 2 ||
        !def->getOperand(0).isReg() || def->getOperand(0).getReg() != reg ||
        !def->getOperand(1).isGlobal())
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    return StringRef(tii.getName(def->getOpcode())) == "LUI" &&
           tii.isTriviallyReMaterializable(*def);
  }

  // One predicate covers the targets whose address constants cost a fixed
  // two-instruction recreation.
  bool groupedAddressRemat(Register reg) const {
    return thumbAddressRemat(reg) || riscvAddressRemat(reg);
  }

  bool priceAddressWindows() const {
    return PriceThumbAddressWindows || PriceRISCVAddressWindows;
  }

  double estimateDynamicSpillCost(Register reg) const {
    auto [found, fresh] = dynamicSpillCosts.try_emplace(reg, 0.0);
    if (!fresh)
      return found->second;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto *def = MRI->getUniqueVRegDef(reg);
    const bool constant = def && !def->mayLoadOrStore() &&
        tii.isTriviallyReMaterializable(*def);
    const auto bytes = constant ? tii.getInstSizeInBytes(*def) : 0;
    const unsigned addressCost = arm64AddressAccessCost(reg, def);
    double remat = addressCost ? addressCost :
        (bytes ? llvm::divideCeil(bytes, priceAVRSpillBytes ? 2u : 4u) : 2);
    if (constant && PriceThumbRematUnits && useThumbCosts) {
      // A Thumb symbolic address is movw plus movt. Charging a single unit
      // makes the flow split one shared materialization into a clone per use.
      const StringRef name = tii.getName(def->getOpcode());
      if (name == "t2MOVi32imm")
        remat = 2.0;
      else if (name == "t2MOVi16")
        remat = 1.0;
    }
    const auto [reload, store] = spillTransferCosts(reg);
    if (avrGroupedSpillCost && !constant &&
        LIS->hasInterval(reg) && !LIS->getInterval(reg).hasSubRanges())
      return found->second = estimateAVRGroupedSpillCost(reg, reload, store);
    double cost = 0.0;
    for (const auto &mi : MRI->reg_nodbg_instructions(reg)) {
      const auto access = mi.readsWritesVirtualRegister(reg);
      const double freq = frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());
      if (constant) {
        if (access.first)
          cost += freq * remat;
      } else {
        if (access.first)
          cost += freq * (reload + unsigned(!priceAVRSpillBytes && mi.mayLoad()) +
                          branchFlagReloadCost(mi));
        if (access.second)
          cost += freq * store;
      }
    }
    return found->second = cost;
  }

  bool arm64UsesAsAddress(const MachineInstr &mi, Register reg) const {
    if (!mi.mayLoadOrStore() || mi.isBundled())
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const MachineOperand *base = nullptr;
    int64_t offset = 0;
    bool scalable = false;
    if (tii.getMemOperandWithOffset(mi, base, offset, scalable))
      return base->isReg() && base->readsReg() && base->getReg() == reg && !base->getSubReg();
    const StringRef name = tii.getName(mi.getOpcode());
    // Register-offset loads use destination, base, index, and two immediates.
    // The target's immediate-offset helper does not recognize that form.
    return (name.starts_with("LDR") || name.starts_with("STR")) &&
           (name.ends_with("roX") || name.ends_with("roW")) &&
           mi.getNumExplicitOperands() == 5 && mi.getOperand(1).isReg() &&
           mi.getOperand(1).readsReg() && mi.getOperand(1).getReg() == reg &&
           !mi.getOperand(1).getSubReg();
  }

  bool arm64FeedsMemoryAddress(const MachineInstr &use, Register reg) const {
    if (arm64UsesAsAddress(use, reg))
      return true;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    if (!StringRef(tii.getName(use.getOpcode())).starts_with("ADDX") ||
        use.isBundled() || use.getNumExplicitDefs() != 1 ||
        use.getNumExplicitOperands() < 3 ||
        !use.getOperand(0).isReg() || !use.getOperand(1).isReg() ||
        !use.getOperand(1).readsReg() || use.getOperand(1).getReg() != reg ||
        use.getOperand(1).getSubReg())
      return false;
    const Register address = use.getOperand(0).getReg();
    return address.isVirtual() && MRI->hasOneDef(address) &&
           llvm::any_of(MRI->use_nodbg_instructions(address), [&](const MachineInstr &mem) {
             return arm64UsesAsAddress(mem, address);
           });
  }

  void collectArm64LoopPointerCosts() {
    arm64LoopPointerCosts.clear();
    if (!useArm64Costs || !Arm64LoopPointerCost)
      return;
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    for (const auto &bb : *function)
      for (const auto &def : bb) {
        if (tii.getName(def.getOpcode()) != "CSELXr" || def.isBundled() ||
            !def.getOperand(0).isReg())
          continue;
        const Register reg = def.getOperand(0).getReg();
        if (!reg.isVirtual() || !MRI->hasOneDef(reg) || !LIS->hasInterval(reg))
          continue;
        const auto &range = LIS->getInterval(reg);
        if (!range.isSpillable())
          continue;

        SmallPtrSet<const MachineBasicBlock *, 8> blocks;
        double hottest = 0.0;
        for (const auto &use : MRI->use_nodbg_instructions(reg)) {
          const auto *block = use.getParent();
          if (!arm64FeedsMemoryAddress(use, reg))
            continue;
          for (auto *loop = loops.getLoopFor(block); loop; loop = loop->getParentLoop()) {
            const auto *header = loop->getHeader();
            const auto *entry = loop->getLoopPreheader();
            if (!entry || loop->contains(&bb) || !dom.dominates(&bb, entry) ||
                !range.liveAt(LIS->getMBBStartIdx(header)))
              continue;
            const double freq = frequencies->getBlockFreqRelativeToEntryBlock(header);
            const double entryFreq = frequencies->getBlockFreqRelativeToEntryBlock(entry);
            if (freq < 4.0 * entryFreq)
              continue;
            blocks.insert(block);
            hottest = std::max(hottest, freq - entryFreq);
          }
        }
        if (blocks.size() >= 2 && hottest > 0.0)
          arm64LoopPointerCosts[reg] =
              std::min(Arm64LoopPointerCost.getValue(), 16u) * hottest;
      }
  }

  // A value carried back around a hot loop is read and written on every
  // iteration. LLVM prices the interval by its use density, so a value that
  // spans the whole loop body looks cheap to evict even though evicting it adds
  // a store and a reload to every iteration. Detect the latch recurrence that
  // produces such a value and charge one transfer per iteration. The flow plan
  // and the assignment are untouched: only the price changes, so a carried
  // value stops losing its register to a shorter but less frequently executed
  // range.
  static bool isLoopCarryArith(const MachineInstr &mi, const TargetInstrInfo &tii) {
    if (mi.isBundled() || mi.isCopy() || mi.getDesc().isMoveReg() ||
        mi.getNumExplicitDefs() != 1 || mi.getNumOperands() < 2)
      return false;
    const StringRef name = tii.getName(mi.getOpcode());
    return mi.getDesc().isAdd() || name.starts_with("ADD") ||
           name.starts_with("SUB") || name.starts_with("INC") ||
           name.starts_with("DEC") || name.starts_with("t2ADD") ||
           name.starts_with("t2SUB") || name.starts_with("ADIW") ||
           name.starts_with("SBIW") || name.starts_with("LEA");
  }

  // True when operand 0 defines a value that operand 1 or 2 also reads, the
  // two-address shape every target uses for `i = i + step`.
  static bool isTwoAddressUpdate(const MachineInstr &mi, Register reg) {
    if (!mi.getOperand(0).isReg() || mi.getOperand(0).getReg() != reg ||
        mi.getOperand(0).getSubReg())
      return false;
    for (unsigned i = 1, e = mi.getNumOperands(); i < e; ++i) {
      const auto &operand = mi.getOperand(i);
      if (operand.isReg() && operand.readsReg() && !operand.getSubReg() &&
          operand.getReg() == reg)
        return true;
    }
    return false;
  }

  // The recurrence step must be live: a nonzero immediate or another register.
  static bool hasLiveStep(const MachineOperand &step, Register reg) {
    if (step.isImm())
      return step.getImm() != 0;
    return step.isReg() && step.readsReg() && step.getReg() != reg;
  }

  bool isCarriedAcrossLoop(Register reg, const MachineLoop &loop) const {
    if (!LIS->hasInterval(reg))
      return false;
    const auto &li = LIS->getInterval(reg);
    if (!li.liveAt(LIS->getMBBStartIdx(loop.getHeader())))
      return false;
    const MachineBasicBlock *defBlock = MRI->getVRegDef(reg)->getParent();
    for (const MachineInstr &use : MRI->reg_nodbg_instructions(reg))
      if (use.readsVirtualRegister(reg) && loop.contains(use.getParent()) &&
          use.getParent() != defBlock)
        return true;
    return false;
  }

  void collectLoopCarryCosts() {
    loopCarryCosts.clear();
    arm64MaxRecurrenceConsumerBlocks = 0;
    const bool arm64 = useArm64Costs && Arm64PrioritizeLoopRecurrences;
    const bool shared = LoopCarryCost;
    if (!arm64 && !shared)
      return;
    const unsigned minBlocks = std::max(1u, arm64 ? Arm64RecurrenceMinBlocks.getValue()
                                                  : LoopCarryMinBlocks.getValue());
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    for (const MachineLoop *loop : loops.getLoopsInPreorder()) {
      SmallVector<MachineBasicBlock *, 4> latches;
      if (Arm64MultipleRecurrenceLatches)
        loop->getLoopLatches(latches);
      else if (auto *latch = loop->getLoopLatch())
        latches.push_back(latch);
      const auto *header = loop->getHeader();
      const auto headerStart = LIS->getMBBStartIdx(header);
      const double headerFreq = frequencies->getBlockFreqRelativeToEntryBlock(header);
      for (const auto *latch : latches) {
        for (const MachineInstr &mi : *latch) {
          const auto opcode = tii.getName(mi.getOpcode());
          const bool namedArm64 = opcode == "ADDXri" || opcode == "ADDWri" ||
                                  opcode == "SUBXri" || opcode == "SUBWri";
          if (!namedArm64 && !isLoopCarryArith(mi, tii))
            continue;
          if (mi.getNumOperands() < 3 || !mi.getOperand(0).isReg() ||
              !mi.getOperand(1).isReg())
            continue;
          const Register reg = mi.getOperand(0).getReg();
          if (!hasLiveStep(mi.getOperand(2), reg) ||
              !reg.isVirtual() || !isTwoAddressUpdate(mi, reg) ||
              !LIS->hasInterval(reg) || !LIS->getInterval(reg).liveAt(headerStart))
            continue;
          // An invariant is defined before the loop. A recurrence defines
          // itself in the latch, which is the case this price exists for, so
          // accept it too instead of requiring an out-of-loop definition.
          const bool invariant = llvm::any_of(MRI->def_instructions(reg),
              [&](const MachineInstr &def) { return !loop->contains(def.getParent()); });
          if (!invariant && !Arm64PrioritizeLoopRecurrences && !LoopCarryRecurrences)
            continue;
          SmallPtrSet<const MachineBasicBlock *, 8> consumers;
          for (const MachineInstr &use : MRI->use_nodbg_instructions(reg))
            if (loop->contains(use.getParent()))
              consumers.insert(use.getParent());
          // A recurrence confined to one block can be kept by the regional
          // splitter without a per-iteration transfer.
          if (consumers.size() < minBlocks)
            continue;
          // Opening a callee-saved home costs two instructions once, so the
          // carried values have to be read often enough for the repeated
          // transfer to dominate. A cold loop or a weakly weighted edge would
          // otherwise pay for the save and never earn it back.
          if (headerFreq < LoopCarryMinFrequency)
            continue;
          // Keeping a carried value only pays when the loop actually has to
          // move it in and out. A value that already has a stable home in
          // every iteration is merely recolored, which changes slot indices
          // without changing the instruction count.
          // Count distinct blocks, not instructions: a recurrence keeps one
          // definition site inside the loop, so counting definitions would
          // reject every value this price is meant for.
          SmallPtrSet<const MachineBasicBlock *, 8> reloadBlocks;
          for (const MachineInstr &use : MRI->reg_nodbg_instructions(reg))
            if (loop->contains(use.getParent()))
              reloadBlocks.insert(use.getParent());
          if (reloadBlocks.size() < 2)
            continue;
          // A carried value must actually live across the backedge: it has to
          // be live at the header and have a use in a different block than its
          // definition. Otherwise it is merely a local temporary that got a
          // long interval, and pricing it only recolors the loop.
          if (!isCarriedAcrossLoop(reg, *loop))
            continue;
          // The price is only meaningful for a value the model can spill: an
          // unspillable value cannot be displaced at all, so charging it
          // merely distorts the comparison against its neighbors.
          if (!LIS->getInterval(reg).isSpillable())
            continue;
          arm64MaxRecurrenceConsumerBlocks =
              std::max(arm64MaxRecurrenceConsumerBlocks, unsigned(consumers.size()));
          // Record executions per call. The transfer price is applied later in
          // the units of whichever cost model consumes it, so the two terms
          // stay comparable instead of mixing an absolute constant with a
          // density.
          double &cost = loopCarryCosts[reg];
          cost = std::max(cost, headerFreq);
        }
      }
      // A loop-carried value is not always a counted `i = i + step` in the
      // latch. A pointer walked by `p = p->next`, a head that the body
      // rewrites, and a phi materialized as a copy at the latch are all live
      // at the header, defined inside the loop, and read from several blocks.
      // The latch arithmetic scan above never visits them, so they keep the
      // density price, which makes them look cheap to evict even though
      // losing a home costs a store and a reload on every trip. Price every
      // such carried value in that shape.
      if (shared && !arm64 && headerFreq >= LoopCarryMinFrequency) {
        DenseSet<Register> seen;
        for (const auto *block : loop->blocks()) {
          for (const MachineInstr &mi : *block) {
            if (mi.isBundled() || mi.getNumDefs() != 1 || mi.isPHI())
              continue;
            const MachineOperand &def = mi.getOperand(0);
            if (!def.isReg() || def.getSubReg())
              continue;
            const Register reg = def.getReg();
            if (!reg.isVirtual() || !seen.insert(reg).second || loopCarryCosts.contains(reg))
              continue;
            if (!LIS->hasInterval(reg))
              continue;
            const auto &li = LIS->getInterval(reg);
            if (li.empty() || !li.isSpillable() || !li.liveAt(headerStart))
              continue;
            SmallPtrSet<const MachineBasicBlock *, 8> readBlocks;
            for (const MachineInstr &use : MRI->reg_nodbg_instructions(reg)) {
              if (!loop->contains(use.getParent()) || !use.readsVirtualRegister(reg))
                continue;
              readBlocks.insert(use.getParent());
            }
            if (readBlocks.size() < minBlocks)
              continue;
            loopCarryCosts[reg] = headerFreq;
          }
        }
      }
    }
  }

  unsigned branchFlagReloadCost(const MachineInstr &use) const {
    if (!useArm64Costs || !Arm64BranchFlagReloadCost || use.isBundled() ||
        use.isCall() || use.isTerminator())
      return 0;
    // AArch64 compare aliases can be flag-setting arithmetic instructions.
    // Identify the true machine dependency even when isCompare() is false.
    SmallVector<MCRegister, 2> flags;
    for (const auto &operand : use.implicit_operands())
      if (operand.isReg() && operand.isDef() && !operand.isDead() &&
          operand.getReg().isPhysical() &&
          StringRef(TRI->getName(operand.getReg())).equals_insensitive("nzcv"))
        flags.push_back(operand.getReg().asMCReg());
    if (flags.empty())
      return 0;
    unsigned distance = 0;
    for (auto next = std::next(use.getIterator()); next != use.getParent()->instr_end();
         ++next) {
      if (next->isMetaInstruction())
        continue;
      if (++distance > 4 || next->isBundled() || next->isCall() || next->isInlineAsm())
        break;
      if (next->isConditionalBranch() && llvm::any_of(flags, [&](MCRegister reg) {
            return next->readsRegister(reg, TRI);
          }))
        return llvm::divideCeil(std::min(Arm64BranchFlagReloadCost.getValue(), 64u), distance);
      if (next->isTerminator())
        break;
      llvm::erase_if(flags, [&](MCRegister reg) { return next->modifiesRegister(reg, TRI); });
      if (flags.empty())
        break;
    }
    return 0;
  }

  double arm64DependentUseCost(const MachineInstr &mi, Register reg) const {
    if (!Arm64DependentReloadCost)
      return 0.0;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto feedsLoad = [&](const MachineInstr &load, Register base) {
      unsigned basePos, offsetPos;
      if (!load.mayLoad() || !tii.getBaseAndOffsetPosition(load, basePos, offsetPos))
        return false;
      const auto &address = load.getOperand(basePos);
      return address.isReg() && address.getReg() == base && address.readsReg();
    };
    if (mi.isConditionalBranch() || feedsLoad(mi, reg))
      return Arm64DependentReloadCost;
    if (mi.isCall() || mi.isBundled() || mi.getNumExplicitDefs() != 1 ||
        !mi.getOperand(0).isReg() || !mi.getOperand(0).getReg())
      return 0.0;
    const Register result = mi.getOperand(0).getReg();
    const auto name = tii.getName(mi.getOpcode());
    if (!(name.starts_with("ADD") || name.starts_with("SUB") ||
          name.starts_with("AND") || name.starts_with("EOR")))
      return 0.0;
    for (auto next = std::next(mi.getIterator()); next != mi.getParent()->instr_end();
         ++next) {
      if (next->isMetaInstruction())
        continue;
      if (feedsLoad(*next, result) ||
          (next->isConditionalBranch() &&
           (mi.getDesc().isCompare() || next->readsRegister(result, TRI))))
        return 0.5 * Arm64DependentReloadCost;
      break;
    }
    return 0.0;
  }

  // LLVM's weight is an access density with adjustments for hints and
  // rematerialization. Evicting a whole interval incurs its total cost.
  double spillCost(const LiveInterval &li) const {
    if (!li.isSpillable())
      return std::numeric_limits<double>::infinity();
    if (useArm64Costs) {
      double cost = 0.0;
      const unsigned addressCost = Arm64AddressRematCost
          ? arm64AddressAccessCost(li.reg(), MRI->getUniqueVRegDef(li.reg())) : 0;
      SmallVector<const MachineInstr *, 8> loads;
      const auto useFrequency = [&](const MachineInstr &mi) {
        return frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());
      };
      for (const MachineInstr &mi : MRI->reg_nodbg_instructions(li.reg())) {
        const auto access = mi.readsWritesVirtualRegister(li.reg());
        if (addressCost) {
          cost += useFrequency(mi) * addressCost * access.first;
          continue;
        }
        if (access.first)
          cost += useFrequency(mi) * (arm64DependentUseCost(mi, li.reg()) +
                                      branchFlagReloadCost(mi));
        if (!groupArm64ReloadCost) {
          cost += useFrequency(mi) * (2.0 * access.first + access.second);
          continue;
        }
        cost += useFrequency(mi) * access.second;
        if (!access.first)
          continue;
        if (LIS->getSlotIndexes()->hasIndex(mi))
          loads.push_back(&mi);
        else
          cost += 2.0 * useFrequency(mi);
      }
      llvm::sort(loads, [&](const auto *a, const auto *b) {
        return LIS->getInstructionIndex(*a) < LIS->getInstructionIndex(*b);
      });
      loads.erase(std::unique(loads.begin(), loads.end()), loads.end());
      const MachineInstr *anchor = nullptr;
      for (const MachineInstr *mi : loads) {
        // An AArch64 spill consumer typically requires a separate load.
        // Nearby consumers of the same value can share that reload.
        if (anchor && closeArm64Reloads(*anchor, *mi)) {
          cost += 0.5 * useFrequency(*mi);
          continue;
        }
        cost += 2.0 * useFrequency(*mi);
        anchor = mi;
      }
      const double carry = loopCarryCosts.lookup(li.reg());
      const double scaled = loopCarryExecuted && carry > 0.0
          ? cost + executedReads(li) * CarryTransferUnits
          : cost * (1.0 + (carry > 0.0 ? CarryTransferUnits : 0.0));
      return scaled + arm64LoopPointerCosts.lookup(li.reg());
    }
    if (priceDynamicSpills) {
      const double cost = estimateDynamicSpillCost(li.reg());
      const double carry = loopCarryCosts.lookup(li.reg());
      if (loopCarryExecuted && carry > 0.0)
        return cost + executedReads(li) * CarryTransferUnits;
      return cost * (1.0 + (carry > 0.0 ? CarryTransferUnits : 0.0));
    }
    if (PriceThumbRematUnits && useThumbCosts && thumbAddressRemat(li.reg())) {
      ++thumbAddressPriced;
      return estimateDynamicSpillCost(li.reg());
    }
    // li.weight() is a use density; the division recovers the executed
    // use+def frequency. The carry rate is an execution count, so it scales
    // that same frequency instead of adding an absolute price: a value read
    // once per iteration and carried around the backedge needs one more
    // transfer per iteration, which is proportional to its visit count.
    const double raw = double(li.weight()) / normalizeSpillWeight(1.0f, li.getSize(), 0);
    const double carry = loopCarryCosts.lookup(li.reg());
    if (loopCarryExecuted && carry > 0.0)
      return raw + executedReads(li) * CarryTransferUnits;
    return raw * (1.0 + (carry > 0.0 ? CarryTransferUnits : 0.0));
  }

  double spillCostNear(const LiveInterval &range, const LiveInterval &incoming) const {
    double cost = spillCost(range);
    if (!useArm64Costs || arm64PressureOrder < 3 || !range.isSpillable() ||
        range.empty() || incoming.empty())
      return cost;

    const SlotIndex conflict = std::max(range.beginIndex(), incoming.beginIndex()).getBaseIndex();
    SlotIndex next;
    for (const auto &mi : MRI->reg_nodbg_instructions(range.reg())) {
      if (!LIS->getSlotIndexes()->hasIndex(mi) ||
          !mi.readsWritesVirtualRegister(range.reg()).first)
        continue;
      auto index = LIS->getInstructionIndex(mi).getBaseIndex();
      if (index >= conflict && (!next.isValid() || index < next))
        next = index;
    }
    if (next.isValid()) {
      // A reload directly in front of a waiting consumer is harder to hide.
      const double distance = conflict.getApproxInstrDistance(next);
      const double horizon = 4.0 * std::max(1u, unsigned(function->getSubtarget().getSchedModel().IssueWidth));
      cost += (arm64PressureOrder == 3 ? 2.0 : 4.0) / (1.0 + distance / horizon);
    }
    return cost;
  }

  unsigned firstArm64SaveCost(MCRegister p) const {
    MCRegister saved = (*RegClassInfo).getLastCalleeSavedAlias(p);
    if (arm64LinkRegister && TRI->regsOverlap(arm64LinkRegister, p)) {
      if (!function->getFrameInfo().hasCalls() &&
          !Matrix->isPhysRegUsed(p) && !MRI->isPhysRegModified(p))
        return 2;
      return 0;
    }
    if (!saved || Matrix->isPhysRegUsed(saved) || MRI->isPhysRegModified(saved))
      return 0;
    return isArm64PreservedGPR(saved) ? 2 : 0;
  }

  bool isArm64PreservedGPR(MCRegister p) const {
    if (!p)
      return false;
    StringRef name = TRI->getName(p);
    unsigned number;
    return name.consume_front("X") && !name.getAsInteger(10, number) &&
           number >= 19 && number <= 28;
  }

  void buildGapPlan(MachineFunction &mf) {
    auto stableSource = [&](const LiveInterval &li) -> const VNInfo * {
      if ((!GapStableLoad && !useThumbCosts) || !li.isSpillable())
        return nullptr;
      SmallVector<Register, 0> unchanged;
      LiveRangeEdit inspect(&li, unchanged, mf, *LIS, VRM);
      SourceLoad source;
      analyzeSourceLoad(li, inspect, source);
      return source.value;
    };
    const auto *frame = mf.getSubtarget().getFrameLowering();
    const bool preserveLink = arm64LinkRegister &&
        !mf.getFrameInfo().hasCalls() && !mf.hasInlineAsm() &&
        !mf.hasEHFunclets() && !frame->hasFP(mf) &&
        !MRI->isPhysRegModified(arm64LinkRegister);
    if (preserveLink) {
      Arm64LinkMode mode = Arm64LinkSelection;
      if (!Arm64LinkOverrides.empty()) {
        static const json::Object choices = [] {
          auto file = MemoryBuffer::getFile(Arm64LinkOverrides);
          if (!file)
            report_fatal_error("could not read arm64 link-register choices");
          auto parsed = json::parse((*file)->getBuffer());
          if (!parsed || !parsed->getAsObject())
            report_fatal_error("invalid arm64 link-register choices");
          return std::move(*parsed->getAsObject());
        }();
        if (const auto reserved = choices.getBoolean(mf.getName()))
          mode = *reserved ? Arm64LinkMode::Reserved : Arm64LinkMode::Available;
        if (const auto *choice = choices.getObject(mf.getName())) {
          if (const auto reserved = choice->getBoolean("reserved"))
            mode = *reserved ? Arm64LinkMode::Reserved : Arm64LinkMode::Available;
          groupArm64ReloadCost = choice->getBoolean("grouped").value_or(groupArm64ReloadCost);
          arm64PressureOrder = std::clamp(choice->getInteger("order").value_or(arm64PressureOrder),
                                          int64_t(0), int64_t(4));
          arm64ReloadLead = std::clamp(choice->getInteger("reload_lead").value_or(arm64ReloadLead),
                                        int64_t(0), int64_t(4));
          arm64ReloadRecolor = choice->getBoolean("reload_recolor").value_or(arm64ReloadRecolor);
          arm64PressureRepair = choice->getBoolean("repair").value_or(false);
        }
      }
      gapPlan.build(mf, *LIS, (*RegClassInfo), *VRM, *frequencies, stableSource,
                    true, arm64LinkRegister);
      arm64ClosedCost = gapPlan.SpillCost;
      const bool reserve = mode == Arm64LinkMode::Reserved &&
          arm64ClosedCost != std::numeric_limits<std::int64_t>::max();
      if (reserve || (!arm64ClosedCost && mode == Arm64LinkMode::Model)) {
        excludedArm64Register = arm64LinkRegister;
        return;
      }
      project_flow::BlockGapPlan withLink;
      withLink.build(mf, *LIS, (*RegClassInfo), *VRM, *frequencies, stableSource, true);
      comparedArm64Link = true;
      // Flow prices are in quarter instructions at an entry weight of 1024.
      const std::int64_t saveAndRestore = 2 * 4 * 1024;
      arm64OpenCost = withLink.SpillCost + saveAndRestore;
      if (arm64OpenCost < arm64ClosedCost || mode == Arm64LinkMode::Available)
        gapPlan = std::move(withLink);
      else
        excludedArm64Register = arm64LinkRegister;
      return;
    }
    gapPlan.build(mf, *LIS, (*RegClassInfo), *VRM, *frequencies, stableSource,
                  useArm64Costs, {}, useThumbCosts && TieredFlow,
                  PriceGapRematUnits);
  }

  DenseSet<Register> retainHighByteHomes(MachineFunction &mf) const {
    struct Request {
      const LiveInterval *interval;
      const TargetRegisterClass *regClass;
      double copyWeight;
    };
    struct Reserved {
      const LiveInterval *interval;
      MCRegister home;
    };
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    SmallVector<Request, 16> requests;
    for (unsigned n = 0; n < MRI->getNumVirtRegs(); ++n) {
      const Register reg = Register::index2VirtReg(n);
      if (!LIS->hasInterval(reg))
        continue;
      const auto *rc = MRI->getRegClass(reg);
      const StringRef name = TRI->getRegClassName(rc);
      if (name != "GR32_ABCD" && name != "GR64_ABCD")
        continue;
      SmallSetVector<const MachineInstr *, 4> readers;
      for (const auto &operand : MRI->use_nodbg_operands(reg)) {
        const auto *mi = operand.getParent();
        if (operand.getSubReg() && !operand.isUndef() &&
            StringRef(TRI->getSubRegIndexName(operand.getSubReg())) == "sub_8bit_hi" &&
            loops.getLoopFor(mi->getParent()))
          readers.insert(mi);
      }
      double weight = 0.0;
      for (const auto *mi : readers)
        weight += frequencies->getBlockFreqRelativeToEntryBlock(mi->getParent());
      if (weight > 0.0)
        requests.push_back({&LIS->getInterval(reg), rc, weight});
    }
    llvm::stable_sort(requests, [](const Request &a, const Request &b) {
      return a.copyWeight > b.copyWeight;
    });
    SmallVector<Reserved, 16> reservations;
    DenseSet<Register> result;
    for (const auto &request : requests) {
      if (llvm::count_if(reservations, [&](const Reserved &other) {
            return request.interval->overlaps(*other.interval);
          }) >= std::min(4u, X86RetainHighByteHomes.getValue()))
        continue;
      for (MCRegister phys : RegClassInfo->getOrder(request.regClass)) {
        if (Matrix->checkInterference(*request.interval, phys) != LiveRegMatrix::IK_Free ||
            llvm::any_of(reservations, [&](const Reserved &other) {
              return TRI->regsOverlap(phys, other.home) && request.interval->overlaps(*other.interval);
            }))
          continue;
        reservations.push_back({request.interval, phys});
        result.insert(request.interval->reg());
        break;
      }
    }
    return result;
  }

  void splitX86CheckedArguments(MachineFunction &mf) {
    if (mf.empty() || mf.hasInlineAsm() || mf.hasEHFunclets() ||
        mf.getFunction().getSubprogram() || mf.getFrameInfo().hasCalls())
      return;
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    auto &entry = mf.front();
    if (loops.empty() || loops.getLoopFor(&entry))
      return;

    for (auto &definition : entry) {
      if (!definition.isFullCopy() || definition.isBundled() ||
          !definition.getOperand(1).getReg().isPhysical() ||
          !entry.isLiveIn(definition.getOperand(1).getReg()))
        continue;
      const Register arg = definition.getOperand(0).getReg();
      if (!arg.isVirtual() || !LIS->hasInterval(arg) || LIS->getInterval(arg).hasSubRanges())
        continue;
      SmallVector<MachineOperand *, 8> body;
      SmallVector<const MachineBasicBlock *, 4> checked;
      MachineBasicBlock *cut = nullptr;
      bool valid = true;
      for (auto &operand : MRI->reg_operands(arg)) {
        auto &mi = *operand.getParent();
        if (&mi == &definition)
          continue;
        if (mi.isPHI() || mi.isBundled() || mi.isInlineAsm() ||
            mi.isMetaInstruction() || operand.isDebug()) {
          valid = false;
          break;
        }
        auto *block = mi.getParent();
        const StringRef opcode = tii.getName(mi.getOpcode());
        const bool compare = !operand.isDef() && operand.readsReg() &&
                             (opcode.starts_with("TEST") || opcode.starts_with("CMP")) &&
                             !loops.getLoopFor(block) && block->succ_size() > 1;
        if (compare) {
          checked.push_back(block);
        } else {
          body.push_back(&operand);
          cut = cut ? dom.findNearestCommonDominator(cut, block) : block;
        }
      }
      if (!valid || body.empty() || !cut || cut == &entry ||
          (checked.empty() ? !SplitX86DeferredArguments : !SplitX86CheckedArguments))
        continue;
      const bool unusedInGuard = checked.empty();
      const auto *loop = loops.getLoopFor(cut);
      if (!loop)
        continue;
      while (const auto *outer = loop->getParentLoop())
        loop = outer;
      cut = loop->getLoopPreheader();
      if (!cut || cut == &entry || cut->isEHPad() ||
          llvm::any_of(checked, [&](const MachineBasicBlock *block) {
            return dom.dominates(cut, block) || !dom.dominates(block, cut);
          }) ||
          llvm::any_of(body, [&](const MachineOperand *use) {
            return !dom.dominates(cut, use->getParent()->getParent());
          }))
        continue;

      // Without an early return, splitting an unused incoming value is
      // unlikely to avoid traffic on any path through the function.
      if (unusedInGuard && llvm::none_of(mf, [&](const MachineBasicBlock &block) {
            return block.isReturnBlock() && !dom.dominates(cut, &block);
          }))
        continue;
      const Register loopValue = MRI->cloneVirtualRegister(arg);
      auto copy = BuildMI(*cut, cut->getFirstNonPHI(), definition.getDebugLoc(),
                          tii.get(TargetOpcode::COPY), loopValue).addReg(arg);
      LIS->InsertMachineInstrInMaps(*copy);
      for (auto *operand : body)
        operand->setReg(loopValue);
      MRI->clearKillFlags(arg);
      MRI->clearKillFlags(loopValue);
      LIS->removeInterval(arg);
      LIS->createAndComputeVirtRegInterval(arg);
      LIS->createAndComputeVirtRegInterval(loopValue);
      VRM->grow();
    }
  }

  bool splitConstrainedOperands(MachineFunction &mf) {
    if (mf.getFunction().getSubprogram())
      return false;
    const bool splitContested = useContestedAVROperands();
    bool splitScarce = SplitScarceAVROperands;
    if (!ScarceAVROperandFunctions.empty()) {
      static const auto selected = readFunctionChoices(ScarceAVROperandFunctions);
      splitScarce |= selected.contains(mf.getName());
    }
    const auto arch = archPolicyFor(mf.getTarget().getTargetTriple());
    splitScarce &= arch.avr;
    bool splitHighBytes = SplitX86HighByteOperands && arch.x86;
    if (splitHighBytes && !X86HighByteFunctions.empty()) {
      static const auto selected = readFunctionChoices(X86HighByteFunctions);
      splitHighBytes = selected.contains(mf.getName());
    }
    if (!splitHighBytes && !SplitConstrainedOperands)
      return false;
    bool splitAnyHighByte = false;
    const auto retained = splitHighBytes && X86RetainHighByteHomes
                              ? retainHighByteHomes(mf) : DenseSet<Register>();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < count; ++i) {
      const Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg) || MRI->reg_nodbg_empty(reg))
        continue;
      const auto *original = MRI->getRegClass(reg);
      const StringRef className = TRI->getRegClassName(original);
      const bool splitHighByte = splitHighBytes &&
          (className == "GR32_ABCD" || className == "GR64_ABCD");
      if ((!SplitConstrainedOperands && !splitHighByte) || retained.contains(reg))
        continue;
      const auto *largest = TRI->getLargestLegalSuperClass(original, mf);
      if (largest == original)
        continue;
      BitVector survives;
      const bool hasRegMask = LIS->checkRegMaskInterference(LIS->getInterval(reg), survives);
      if (!hasRegMask && !splitHighByte)
        continue;
      auto survivesCall = [&](MCPhysReg phys) {
        return !hasRegMask || survives.test(phys);
      };
      auto hasAnyHome = [&](const TargetRegisterClass *rc) {
        return rc && llvm::any_of(RegClassInfo->getOrder(rc), survivesCall);
      };
      if (!hasAnyHome(largest))
        continue;
      SmallVector<MCPhysReg, 4> contested;
      if (splitContested || splitScarce) {
        SmallVector<MCPhysReg, 4> homes;
        for (MCPhysReg phys : RegClassInfo->getOrder(original))
          if (survivesCall(phys))
            homes.push_back(phys);
        if (splitScarce && TRI->getSpillSize(*original) == 2 && homes.size() == 1) {
          contested.assign(homes.begin(), homes.end());
        } else if (splitContested && !homes.empty() && homes.size() <= 2) {
          const auto &range = LIS->getInterval(reg);
          for (unsigned j = 0; j < count; ++j) {
            const Register peer = Register::index2VirtReg(j);
            BitVector peerSurvives;
            if (peer == reg || !LIS->hasInterval(peer) || MRI->reg_nodbg_empty(peer) ||
                !range.overlaps(LIS->getInterval(peer)) ||
                !LIS->checkRegMaskInterference(LIS->getInterval(peer), peerSurvives))
              continue;
            SmallVector<MCPhysReg, 4> peerHomes;
            for (MCPhysReg phys : RegClassInfo->getOrder(MRI->getRegClass(peer)))
              if (peerSurvives.test(phys))
                peerHomes.push_back(phys);
            if (!peerHomes.empty() && llvm::all_of(homes, [&](MCPhysReg home) {
                  return llvm::all_of(peerHomes, [&](MCPhysReg other) {
                    return TRI->regsOverlap(home, other);
                  });
                })) {
              contested = std::move(peerHomes);
              break;
            }
          }
        }
      }
      auto hasHome = [&](const TargetRegisterClass *rc) {
        return rc && llvm::any_of(RegClassInfo->getOrder(rc), [&](MCPhysReg phys) {
          return survivesCall(phys) && !overlapsFixedPeer(phys, contested) &&
              (!splitHighByte || !original->contains(phys));
        });
      };
      if (hasHome(original) || !hasHome(largest))
        continue;

      // Isolate instructions whose constraints rule out the new homes.
      SmallSetVector<MachineInstr *, 4> narrow;
      bool valid = true;
      for (auto &op : MRI->reg_operands(reg)) {
        auto &mi = *op.getParent();
        if (op.isDebug() || (op.isUndef() && !splitHighByte)) {
          valid = false;
          break;
        }
        if (hasHome(mi.getRegClassConstraintEffect(mi.getOperandNo(&op), largest, &tii, TRI)))
          continue;
        if (splitHighByte &&
            (op.isUndef() || !op.getSubReg() ||
             StringRef(TRI->getSubRegIndexName(op.getSubReg())) != "sub_8bit_hi" ||
             mi.readsWritesVirtualRegister(reg).second)) {
          valid = false;
          break;
        }
        if (mi.isBundled() || mi.isTerminator() || mi.isCall() || mi.isInlineAsm() ||
            mi.isPHI() || mi.isMetaInstruction() || tii.isPredicated(mi) ||
            !LIS->getSlotIndexes()->hasIndex(mi)) {
          valid = false;
          break;
        }
        narrow.insert(&mi);
      }
      if (!valid || narrow.empty())
        continue;
      if (splitHighByte) {
        const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
        if (llvm::none_of(narrow, [&](const MachineInstr *mi) {
              return loops.getLoopFor(mi->getParent());
            }))
          continue;
        double copyFrequency = 0.0, otherReadFrequency = 0.0;
        for (const auto *mi : narrow)
          copyFrequency += frequencies->getBlockFreqRelativeToEntryBlock(mi->getParent());
        for (const auto &mi : MRI->reg_nodbg_instructions(reg))
          if (!narrow.contains(&mi) && mi.readsWritesVirtualRegister(reg).first)
            otherReadFrequency += frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());
        if (otherReadFrequency <= copyFrequency)
          continue;
      }
      const TargetRegisterClass *home = largest;
      for (auto &op : MRI->reg_operands(reg)) {
        auto &mi = *op.getParent();
        if (narrow.contains(&mi)) {
          if (!op.isDef() || !op.getSubReg())
            continue;
          home = nullptr;
        } else {
          home = mi.getRegClassConstraintEffect(mi.getOperandNo(&op), home, &tii, TRI);
        }
        if (!hasHome(home))
          break;
      }
      if (!hasHome(home))
        continue;
      splitAnyHighByte |= splitHighByte;
      MRI->setRegClass(reg, home);
      MRI->clearKillFlags(reg);
      SmallVector<MachineInstr *, 4> ordered(narrow.begin(), narrow.end());
      if (splitScarce)
        llvm::sort(ordered, [&](const auto *a, const auto *b) {
          return LIS->getInstructionIndex(*a) < LIS->getInstructionIndex(*b);
        });
      for (unsigned begin = 0; begin < ordered.size();) {
        unsigned end = begin + 1;
        while (splitScarce && end < ordered.size() &&
               ordered[end - 1]->getParent() == ordered[end]->getParent() &&
               std::next(ordered[end - 1]->getIterator()) == ordered[end]->getIterator())
          ++end;
        auto *first = ordered[begin], *last = ordered[end - 1];
        auto &bb = *first->getParent();
        bool readsBeforeDef = false, writes = false;
        for (unsigned j = begin; j < end; ++j) {
          const auto [reads, defines] = ordered[j]->readsWritesVirtualRegister(reg);
          readsBeforeDef |= reads && !writes;
          writes |= defines;
        }
        const Register temporary = MRI->createVirtualRegister(original);
        if (readsBeforeDef) {
          auto copy = BuildMI(bb, first->getIterator(), first->getDebugLoc(),
                              tii.get(TargetOpcode::COPY), temporary).addReg(reg);
          LIS->InsertMachineInstrInMaps(*copy);
        }
        for (unsigned j = begin; j < end; ++j)
          for (auto &op : ordered[j]->operands()) {
            if (!op.isReg() || op.getReg() != reg)
              continue;
            op.setReg(temporary);
            if (op.isDef())
              op.setIsDead(false);
          }
        if (writes) {
          auto copy = BuildMI(bb, std::next(last->getIterator()), last->getDebugLoc(),
                              tii.get(TargetOpcode::COPY), reg).addReg(temporary);
          LIS->InsertMachineInstrInMaps(*copy);
        }
        LIS->createAndComputeVirtRegInterval(temporary);
        constrainedOperandSplits += end - begin;
        begin = end;
      }
      LIS->removeInterval(reg);
      auto &widened = LIS->createAndComputeVirtRegInterval(reg);
      SmallVector<LiveInterval *, 4> separated;
      LIS->splitSeparateComponents(widened, separated);
      VRM->grow();
    }
    return splitAnyHighByte;
  }

  void forwardAVRArgumentCopies(MachineFunction &mf) {
    if (mf.empty() || mf.getFunction().getSubprogram())
      return;
    auto &entry = mf.front();
    for (auto &copy : llvm::make_early_inc_range(entry)) {
      if (!copy.isFullCopy() || copy.isBundled() || !copy.getOperand(1).readsReg())
        continue;
      const Register narrow = copy.getOperand(0).getReg();
      const Register wide = copy.getOperand(1).getReg();
      if (!narrow.isVirtual() || !wide.isVirtual() || narrow == wide ||
          MRI->getUniqueVRegDef(narrow) != &copy || !MRI->hasOneUse(narrow) ||
          !LIS->hasInterval(narrow) || !LIS->hasInterval(wide) ||
          MRI->getRegClass(narrow) == MRI->getRegClass(wide))
        continue;
      auto *incoming = MRI->getUniqueVRegDef(wide);
      if (!incoming || incoming->getParent() != &entry || !incoming->isFullCopy() ||
          incoming->isBundled() || !incoming->getOperand(1).readsReg())
        continue;
      const Register source = incoming->getOperand(1).getReg();
      if (!source.isPhysical() || !entry.isLiveIn(source) ||
          !MRI->getRegClass(narrow)->contains(source))
        continue;
      auto &use = *MRI->use_operands(narrow).begin();
      auto *consumer = use.getParent();
      if (consumer->getParent() != &entry || consumer->isBundled() ||
          consumer->isInlineAsm() || consumer->isCall() || consumer->isMetaInstruction() ||
          !use.readsReg() || !use.getSubReg() || use.isDef() || use.isTied())
        continue;
      const MCRegister part = TRI->getSubReg(source, use.getSubReg());
      const auto *tii = mf.getSubtarget().getInstrInfo();
      const auto *required = tii->getRegClass(consumer->getDesc(), consumer->getOperandNo(&use));
      if (!part || !required || !required->contains(part) ||
          LIS->getInstructionIndex(*incoming) >= LIS->getInstructionIndex(copy) ||
          LIS->getInstructionIndex(copy) >= LIS->getInstructionIndex(*consumer))
        continue;
      auto path = make_range(std::next(incoming->getIterator()), consumer->getIterator());
      if (llvm::any_of(path, [&](const MachineInstr &mi) {
            return mi.isCall() || mi.isInlineAsm() || mi.isBundled() ||
                   mi.modifiesRegister(source, TRI);
          }) || consumer->modifiesRegister(part, TRI))
        continue;
      const SlotIndex from = LIS->getInstructionIndex(*incoming).getRegSlot(true);
      const SlotIndex to = LIS->getInstructionIndex(*consumer).getRegSlot();
      SmallVector<std::pair<LiveRange *, LiveRange::Segment>, 2> extensions;
      bool valid = true;
      for (auto unit : TRI->regunits(part)) {
        auto *range = LIS->getCachedRegUnit(unit);
        if (!range) {
          valid = false;
          break;
        }
        auto segment = range->find(from);
        if (segment == range->end() || !segment->contains(from)) {
          valid = false;
          break;
        }
        if (segment->end >= to)
          continue;
        auto next = std::next(segment);
        if (next != range->end() && next->start < to) {
          valid = false;
          break;
        }
        extensions.emplace_back(range, LiveRange::Segment(segment->end, to, segment->valno));
      }
      if (!valid)
        continue;
      // A constrained use can read the argument before its ABI home is
      // overwritten. Keep the saved copy for uses that cross clobbers.
      incoming->getOperand(1).setIsKill(false);
      for (auto &mi : path)
        for (auto &operand : mi.operands())
          if (operand.isReg() && operand.getReg().isPhysical() && operand.isKill() &&
              TRI->regsOverlap(operand.getReg(), part))
            operand.setIsKill(false);
      use.setReg(part);
      use.setSubReg(0);
      use.setIsKill(false);
      LIS->removeInterval(narrow);
      LIS->RemoveMachineInstrFromMaps(copy);
      copy.eraseFromParent();
      LIS->shrinkToUses(&LIS->getInterval(wide));
      for (const auto &[range, segment] : extensions)
        range->addSegment(segment);
      Matrix->invalidateVirtRegs();
      ++forwardedAVRArgCopies;
    }
  }

  void splitCallConstants(MachineFunction &mf) {
    if (mf.getFunction().getSubprogram())
      return;
    SmallVector<MachineInstr *, 8> calls;
    for (auto &bb : mf)
      for (auto &mi : bb)
        if (mi.isCall() && LIS->getSlotIndexes()->hasIndex(mi))
          calls.push_back(&mi);
    if (calls.empty())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const unsigned originalCount = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < originalCount; ++i) {
      Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg) || MRI->reg_nodbg_empty(reg))
        continue;
      auto *def = MRI->getUniqueVRegDef(reg);
      if (!def || def->getNumDefs() != 1 || !def->getOperand(0).isReg() ||
          !def->getOperand(0).isDef() || def->getOperand(0).getReg() != reg ||
          (def->getOperand(0).getSubReg() && !def->getOperand(0).isUndef()) ||
          def->isImplicitDef() || def->isBundled() || def->isNotDuplicable() ||
          def->isConvergent() || def->hasUnmodeledSideEffects() ||
          def->mayStore() || tii.isPredicated(*def))
        continue;
      const bool poolConstant = def->mayLoad() && def->hasOneMemOperand() &&
          !def->hasOrderedMemoryRef() && def->memoperands().front()->getPseudoValue() &&
          def->memoperands().front()->getPseudoValue()->isConstantPool() &&
          llvm::any_of(def->operands(), [](const MachineOperand &op) { return op.isCPI(); });
      if ((!poolConstant && !tii.isTriviallyReMaterializable(*def)) ||
          (def->mayLoad() && !poolConstant) ||
          llvm::any_of(def->operands(), [&](const MachineOperand &op) {
            if (op.isFI() || op.isRegMask())
              return true;
            if (!op.isReg() || !op.getReg() || &op == &def->getOperand(0))
              return false;
            return !poolConstant || !op.isUse() || !op.getReg().isPhysical() ||
                StringRef(TRI->getName(op.getReg())) != "RIP";
          }))
        continue;

      const auto *rc = MRI->getRegClass(reg);
      const auto order = RegClassInfo->getOrder(rc);
      const auto hasHome = [&](const LiveInterval &li) {
        BitVector survives;
        return !LIS->checkRegMaskInterference(li, survives) ||
               llvm::any_of(order, [&](MCPhysReg p) { return survives.test(p); });
      };
      const auto &li = LIS->getInterval(reg);
      if (hasHome(li))
        continue;
      MachineInstr *barrier = nullptr;
      bool spansMultipleCalls = false;
      for (auto *call : calls) {
        if (!li.liveAt(LIS->getInstructionIndex(*call).getRegSlot()))
          continue;
        if (barrier) {
          spansMultipleCalls = true;
          break;
        }
        barrier = call;
      }
      if (!barrier)
        continue;

      struct Region {
        SmallVector<MachineOperand *, 8> uses;
        MachineBasicBlock *block = nullptr;
        MachineInstr *clone = nullptr;
        Register piece;
      };
      SmallVector<Region, 4> regions(spansMultipleCalls ? 0 : 2);
      bool valid = true;
      double repeatedCost = 0;
      for (auto &op : MRI->use_operands(reg)) {
        auto *use = op.getParent();
        if (!op.readsReg() || op.isTied() || op.isDebug() || use->isPHI() ||
            use->isBundled() || use == barrier || !LIS->getSlotIndexes()->hasIndex(*use)) {
          valid = false;
          break;
        }
        auto *block = use->getParent();
        if (!dom.getNode(block)) {
          valid = false;
          break;
        }
        if (spansMultipleCalls) {
          // Re-entering a loop after a call can use a fresh constant on
          // each entry, even when no single call dominates those uses.
          const auto *loop = loops.getLoopFor(block);
          auto *entry = loop ? loop->getLoopPreheader() : nullptr;
          if (!entry) {
            valid = false;
            break;
          }
          auto region = llvm::find_if(regions, [&](const Region &r) { return r.block == entry; });
          if (region == regions.end()) {
            if (regions.size() == 16) {
              valid = false;
              break;
            }
            regions.emplace_back().block = entry;
            region = std::prev(regions.end());
          }
          region->uses.push_back(&op);
        } else {
          auto &region = regions[dom.dominates(barrier, use)];
          region.block = region.block ? dom.findNearestCommonDominator(region.block, block) : block;
          region.uses.push_back(&op);
        }
        repeatedCost += frequencies->getBlockFreqRelativeToEntryBlock(block);
      }
      double placementCost = 0;
      for (const auto &region : regions)
        if (auto *bb = region.block) {
          valid &= !bb->isEHPad() && dom.dominates(def->getParent(), bb);
          placementCost += frequencies->getBlockFreqRelativeToEntryBlock(bb);
        }
      if (!valid || placementCost >= repeatedCost)
        continue;

      auto *indexes = LIS->getSlotIndexes();
      for (auto &region : regions) {
        auto *bb = region.block;
        if (!bb)
          continue;
        auto where = bb->getFirstTerminator();
        for (auto *op : region.uses) {
          auto *use = op->getParent();
          if (use->getParent() == bb && (where == bb->end() ||
              !indexes->hasIndex(*where) ||
              LIS->getInstructionIndex(*use) < LIS->getInstructionIndex(*where)))
            where = use->getIterator();
        }
        region.piece = MRI->createVirtualRegister(rc);
        region.clone = mf.CloneMachineInstr(def);
        region.clone->getOperand(0).setReg(region.piece);
        region.clone->getOperand(0).setIsDead(false);
        bb->insert(where, region.clone);
        LIS->InsertMachineInstrInMaps(*region.clone);
        for (auto *op : region.uses) {
          op->setReg(region.piece);
          op->setIsKill(false);
        }
        valid &= hasHome(LIS->createAndComputeVirtRegInterval(region.piece));
      }
      if (!valid) {
        for (auto &region : regions)
          if (region.clone) {
            for (auto *op : region.uses)
              op->setReg(reg);
            LIS->removeInterval(region.piece);
            LIS->RemoveMachineInstrFromMaps(*region.clone);
            region.clone->eraseFromParent();
          }
        VRM->grow();
        continue;
      }
      LIS->removeInterval(reg);
      LIS->RemoveMachineInstrFromMaps(*def);
      def->eraseFromParent();
      VRM->grow();
      callConstantPieces += llvm::count_if(regions, [](const Region &r) { return r.clone; });
    }
  }

  struct RestoreSite {
    MachineBasicBlock *block;
    MachineInstr *before;

    MachineBasicBlock::iterator iterator() const {
      return before ? before->getIterator() : block->end();
    }
  };

  SmallVector<RestoreSite, 8> planCallRestores(
      const LiveInterval &live, MachineInstr &definition,
      ArrayRef<MachineInstr *> crossings) {
    using Capacity = std::uint64_t;
    const Capacity infinity = std::numeric_limits<Capacity>::max() / 4;
    constexpr unsigned start = 0, demand = 1;
    struct Edge {
      unsigned to, reverse;
      Capacity residual;
    };
    struct Gate {
      unsigned input, output;
      RestoreSite site;
    };
    std::vector<std::vector<Edge>> graph(2);
    SmallVector<Gate, 64> gates;
    auto edge = [&](unsigned from, unsigned to, Capacity capacity) {
      const unsigned incoming = graph[to].size(), outgoing = graph[from].size();
      graph[from].push_back({to, incoming, capacity});
      graph[to].push_back({from, outgoing, 0});
    };
    auto makeGate = [&](MachineBasicBlock &bb, MachineBasicBlock::iterator position,
                        unsigned rank) {
      const unsigned input = graph.size();
      const unsigned output = input + 1;
      graph.resize(output + 1);
      const double frequency = frequencies->getBlockFreqRelativeToEntryBlock(&bb);
      const auto cost = Capacity(std::clamp(4096.0 * frequency, 1.0, 1.0e10));
      // Frequency is the primary cost. One additional instruction and its
      // placement within the block settle equal-frequency choices.
      edge(input, output, cost * 16 + 1 + rank);
      gates.push_back({input, output, {&bb, position == bb.end() ? nullptr : &*position}});
      return gates.back();
    };

    DenseMap<const MachineBasicBlock *, unsigned> entry;
    DenseMap<const MachineBasicBlock *, unsigned> exits;
    const auto reg = live.reg();
    const unsigned afterCallBias = Arm64CallRestoreCut > 1 ? 8 : 0;
    for (auto &bb : *function) {
      auto gate = makeGate(bb, bb.getFirstNonPHI(), 3);
      entry[&bb] = gate.input;
      unsigned tail = gate.output;
      for (auto &mi : bb) {
        if (mi.isDebugInstr())
          continue;
        if (&mi == &definition) {
          tail = 0;
          continue;
        }
        if (tail && mi.readsRegister(reg, TRI)) {
          if (mi.isBundled()) {
            edge(tail, demand, infinity);
          } else {
            auto use = makeGate(bb, mi.getIterator(), 0);
            edge(tail, use.input, infinity);
            edge(use.output, demand, infinity);
            tail = use.output;
          }
        }
        if (llvm::is_contained(crossings, &mi)) {
          auto resume = makeGate(bb, std::next(mi.getIterator()), afterCallBias);
          edge(start, resume.input, infinity);
          tail = resume.output;
        }
      }
      exits[&bb] = tail;
    }
    for (auto &bb : *function)
      if (const unsigned tail = exits.lookup(&bb))
        for (const auto *succ : bb.successors())
          edge(tail, entry.lookup(succ), infinity);

    // An invalidated value can flow from every returning call. Requiring
    // a finite cut before any read makes restored paths converge safely.
    std::vector<int> level(graph.size());
    std::vector<unsigned> next(graph.size());
    auto label = [&] {
      std::fill(level.begin(), level.end(), -1);
      std::queue<unsigned> pending;
      pending.push(start);
      level[start] = 0;
      while (!pending.empty()) {
        const unsigned from = pending.front();
        pending.pop();
        for (const auto &link : graph[from])
          if (link.residual && level[link.to] == -1) {
            level[link.to] = level[from] + 1;
            pending.push(link.to);
          }
      }
      return level[demand] != -1;
    };
    auto push = [&](auto &&self, unsigned from, Capacity amount) -> Capacity {
      if (from == demand)
        return amount;
      for (unsigned &index = next[from]; index < graph[from].size(); ++index) {
        auto &link = graph[from][index];
        if (!link.residual || level[link.to] != level[from] + 1)
          continue;
        if (const auto sent = self(self, link.to, std::min(amount, link.residual))) {
          link.residual -= sent;
          graph[link.to][link.reverse].residual += sent;
          return sent;
        }
      }
      return 0;
    };
    Capacity flow = 0;
    while (label()) {
      std::fill(next.begin(), next.end(), 0);
      while (const auto sent = push(push, start, infinity - flow)) {
        flow += sent;
        if (flow == infinity)
          return {};
      }
    }
    SmallVector<RestoreSite, 8> result;
    for (const auto &gate : gates)
      if (level[gate.input] >= 0 && level[gate.output] < 0 &&
          llvm::none_of(result, [&](const RestoreSite &other) {
            return other.block == gate.site.block && other.before == gate.site.before;
          }))
        result.push_back(gate.site);
    return result;
  }

  bool permitsArm64RestorePlan() const {
    if (Arm64RestorePlanFunctions.empty())
      return true;
    static const auto selected = readFunctionChoices(Arm64RestorePlanFunctions);
    return selected.contains(function->getName());
  }

  void cutArm64ConstantCallEdges(MachineFunction &mf) {
    if (!useArm64Costs || !Arm64CutConstantCallEdges || !permitsArm64RestorePlan() ||
        mf.hasEHFunclets() ||
        mf.getFunction().hasPersonalityFn() || mf.getFunction().getSubprogram() ||
        mf.hasInlineAsm() || !mf.getFrameInfo().hasCalls())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    SmallVector<MachineInstr *, 16> calls;
    for (auto &block : mf)
      if (!block.isEHPad())
        for (auto &mi : block)
          if (mi.isCall() && !mi.isTerminator() && !mi.isBundled() &&
              !tii.isPredicated(mi) && LIS->getSlotIndexes()->hasIndex(mi) &&
              llvm::any_of(mi.operands(), [](const MachineOperand &op) { return op.isRegMask(); }))
            calls.push_back(&mi);
    if (calls.empty())
      return;
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned id = 0; id < count; ++id) {
      const auto reg = Register::index2VirtReg(id);
      if (!LIS->hasInterval(reg) || TRI->getSpillSize(*MRI->getRegClass(reg)) > 8)
        continue;
      const auto &live = LIS->getInterval(reg);
      auto *definition = MRI->getUniqueVRegDef(reg);
      if (live.empty() || live.hasSubRanges() || !definition || definition->getNumDefs() != 1 ||
          definition->getNumExplicitDefs() != 1 || !definition->getOperand(0).isReg() ||
          definition->getOperand(0).getReg() != reg || definition->getOperand(0).getSubReg() ||
          !tii.isTriviallyReMaterializable(*definition) || definition->mayLoadOrStore() ||
          definition->hasUnmodeledSideEffects() || definition->isTerminator() ||
          definition->isBundled() || tii.isPredicated(*definition) ||
          llvm::any_of(definition->operands(), [&](const MachineOperand &op) {
            return (&op != &definition->getOperand(0) && op.isReg()) || op.isFI();
          }))
        continue;
      double consume = 0.0;
      unsigned sites = 0;
      for (const auto &use : MRI->use_nodbg_instructions(reg))
        if (loops.getLoopFor(use.getParent())) {
          ++sites;
          consume += frequencies->getBlockFreqRelativeToEntryBlock(use.getParent());
        }
      if (sites < 2)
        continue;
      SmallVector<MachineInstr *, 8> crossings;
      double recover = 0.0;
      for (auto *call : calls)
        if (live.liveAt(LIS->getInstructionIndex(*call).getDeadSlot())) {
          crossings.push_back(call);
          recover += frequencies->getBlockFreqRelativeToEntryBlock(call->getParent());
        }
      if (crossings.empty())
        continue;
      SmallVector<RestoreSite, 8> points;
      if (Arm64CallRestoreCut) {
        points = planCallRestores(live, *definition, crossings);
        recover = 0.0;
        for (const auto &point : points)
          recover += frequencies->getBlockFreqRelativeToEntryBlock(point.block);
      } else {
        for (auto *call : crossings)
          points.push_back({call->getParent(), call->getNextNode()});
      }
      if (points.empty() || consume < Arm64CutConstantCallEdges * recover)
        continue;
      // Each added definition recreates the same value. A restore before
      // every reachable read permits liveness to release the previous value.
      for (const auto &point : points) {
        auto *restore = mf.CloneMachineInstr(definition);
        restore->getOperand(0).setIsDead(false);
        point.block->insert(point.iterator(), restore);
        LIS->InsertMachineInstrInMaps(*restore);
      }
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      auto &cut = LIS->createAndComputeVirtRegInterval(reg);
      SmallVector<LiveInterval *, 8> components;
      LIS->splitSeparateComponents(cut, components);
      VRM->grow();
      ++callConstantPieces;
    }
  }

  void cutImmutableCallEdges(MachineFunction &mf) {
    const auto arch = archPolicyFor(mf.getTarget().getTargetTriple());
    const bool x86 = arch.x86 && X86PoolCallRestoreCut;
    if ((!x86 && (!useArm64Costs || !Arm64CutConstantCallEdges)) || mf.hasEHFunclets() ||
        mf.getFunction().hasPersonalityFn() || mf.getFunction().getSubprogram() ||
        mf.hasInlineAsm() || !mf.getFrameInfo().hasCalls())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    SmallVector<MachineInstr *, 16> calls;
    for (auto &block : mf)
      if (!block.isEHPad())
        for (auto &mi : block)
          if (mi.isCall() && !mi.isTerminator() && !mi.isBundled() &&
              !tii.isPredicated(mi) && LIS->getSlotIndexes()->hasIndex(mi) &&
              llvm::any_of(mi.operands(), [](const MachineOperand &op) { return op.isRegMask(); }))
            calls.push_back(&mi);
    if (calls.empty())
      return;
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned id = 0; id < count; ++id) {
      const auto reg = Register::index2VirtReg(id);
      if (!LIS->hasInterval(reg))
        continue;
      const auto bytes = TRI->getSpillSize(*MRI->getRegClass(reg));
      if ((x86 && bytes < 16) || (!x86 && bytes > 8))
        continue;
      const auto &live = LIS->getInterval(reg);
      auto *definition = MRI->getUniqueVRegDef(reg);
      if (live.empty() || (!x86 && live.hasSubRanges()) || !definition || definition->getNumDefs() != 1 ||
          definition->getNumExplicitDefs() != 1 || !definition->getOperand(0).isReg() ||
          definition->getOperand(0).getReg() != reg || definition->getOperand(0).getSubReg() ||
          definition->mayStore() || definition->hasUnmodeledSideEffects() ||
          definition->isTerminator() || definition->isBundled() ||
          definition->isNotDuplicable() || tii.isPredicated(*definition))
        continue;
      const bool pool = x86 && definition->mayLoad() && definition->hasOneMemOperand() &&
          !definition->hasOrderedMemoryRef() &&
          definition->memoperands().front()->getPseudoValue() &&
          definition->memoperands().front()->getPseudoValue()->isConstantPool() &&
          llvm::any_of(definition->operands(), [](const MachineOperand &op) { return op.isCPI(); });
      if ((x86 && !pool) || (!x86 && (!tii.isTriviallyReMaterializable(*definition) ||
                                      definition->mayLoadOrStore())) ||
          llvm::any_of(definition->operands(), [&](const MachineOperand &op) {
            if (op.isFI() || op.isRegMask())
              return true;
            if (!op.isReg() || !op.getReg() || &op == &definition->getOperand(0))
              return false;
            return !pool || !op.isUse() || !op.getReg().isPhysical() ||
                   StringRef(TRI->getName(op.getReg())) != "RIP";
          }))
        continue;
      double consume = 0.0;
      unsigned sites = 0;
      for (const auto &use : MRI->use_nodbg_instructions(reg))
        if (loops.getLoopFor(use.getParent())) {
          ++sites;
          consume += frequencies->getBlockFreqRelativeToEntryBlock(use.getParent());
        }
      if (sites < 2)
        continue;
      SmallVector<MachineInstr *, 8> crossings;
      double recover = 0.0;
      for (auto *call : calls)
        if (live.liveAt(LIS->getInstructionIndex(*call).getDeadSlot())) {
          crossings.push_back(call);
          recover += frequencies->getBlockFreqRelativeToEntryBlock(call->getParent());
        }
      if (crossings.empty())
        continue;
      SmallVector<RestoreSite, 8> points;
      if (Arm64CallRestoreCut || x86) {
        points = planCallRestores(live, *definition, crossings);
        recover = 0.0;
        for (const auto &point : points)
          recover += frequencies->getBlockFreqRelativeToEntryBlock(point.block);
      } else {
        for (auto *call : crossings)
          points.push_back({call->getParent(), call->getNextNode()});
      }
      const double multiplier = x86 ? X86PoolCallRestoreCut.getValue() :
                                      Arm64CutConstantCallEdges.getValue();
      if (points.empty() || consume < multiplier * recover)
        continue;
      // Each added definition recreates the same value. A restore before
      // every reachable read permits liveness to release the previous value.
      for (const auto &point : points) {
        auto *restore = mf.CloneMachineInstr(definition);
        restore->getOperand(0).setIsDead(false);
        point.block->insert(point.iterator(), restore);
        LIS->InsertMachineInstrInMaps(*restore);
      }
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      auto &cut = LIS->createAndComputeVirtRegInterval(reg);
      SmallVector<LiveInterval *, 8> components;
      LIS->splitSeparateComponents(cut, components);
      VRM->grow();
      ++callConstantPieces;
    }
  }

  void splitConditionalCallSaves(MachineFunction &mf) {
    if (mf.getFunction().getSubprogram() || mf.hasEHFunclets())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    SmallVector<MachineInstr *, 8> calls;
    SmallVector<MachineBasicBlock *, 4> returns;
    for (auto &bb : mf)
      for (auto &mi : bb) {
        if (mi.isReturn())
          returns.push_back(&bb);
        if (!bb.isEHPad() && mi.isCall() && !mi.isBundled() && !mi.isTerminator() &&
            LIS->getSlotIndexes()->hasIndex(mi) &&
            llvm::any_of(mi.operands(), [](const MachineOperand &op) { return op.isRegMask(); }))
          calls.push_back(&mi);
      }
    if (calls.empty() || returns.empty())
      return;
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < count; ++i) {
      Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg) || MRI->reg_nodbg_empty(reg))
        continue;
      auto &li = LIS->getInterval(reg);
      BitVector survives;
      if (li.hasSubRanges() || MRI->getRegClass(reg)->getCopyCost() < 0 ||
          !LIS->checkRegMaskInterference(li, survives))
        continue;
      auto *definition = MRI->getUniqueVRegDef(reg);
      if (!definition || definition->isPHI() || definition->isImplicitDef() ||
          definition->getParent()->isEHPad())
        continue;
      bool fullDef = llvm::all_of(MRI->def_operands(reg), [](const MachineOperand &op) {
        return !op.getSubReg() && !op.isUndef();
      });
      if (!fullDef)
        continue;
      auto *definedIn = definition->getParent();
      for (auto *call : calls) {
        auto *bb = call->getParent();
        if (bb == definedIn || tii.isPredicated(*call) ||
            !li.liveAt(LIS->getInstructionIndex(*call).getRegSlot()) ||
            !dom.dominates(definedIn, bb) ||
            frequencies->getBlockFreqRelativeToEntryBlock(bb) >=
                frequencies->getBlockFreqRelativeToEntryBlock(definedIn) ||
            llvm::none_of(returns, [&](const auto *ret) { return !dom.dominates(bb, ret); }))
          continue;
        SmallVector<MachineOperand *, 8> downstream;
        bool legal = true;
        for (auto &op : MRI->use_operands(reg)) {
          auto *use = op.getParent();
          if (op.isDebug() || !op.readsReg() || op.isTied() || use->isPHI() ||
              use->isInlineAsm() || use->isBundled()) {
            legal = false;
            break;
          }
          if (use != call && dom.dominates(call, use))
            downstream.push_back(&op);
        }
        if (!legal || downstream.empty())
          continue;

        Register saved = MRI->cloneVirtualRegister(reg);
        auto *copy = BuildMI(*bb, call->getIterator(), call->getDebugLoc(),
                             tii.get(TargetOpcode::COPY), saved).addReg(reg).getInstr();
        LIS->InsertMachineInstrInMaps(*copy);
        MRI->clearKillFlags(reg);
        for (auto *op : downstream)
          op->setReg(saved);
        LIS->removeInterval(reg);
        auto &callerPiece = LIS->createAndComputeVirtRegInterval(reg);
        LIS->createAndComputeVirtRegInterval(saved);
        VRM->grow();
        if (!LIS->checkRegMaskInterference(callerPiece, survives)) {
          ++conditionalCallPieces;
          break;
        }
        for (auto *op : downstream)
          op->setReg(reg);
        LIS->removeInterval(saved);
        LIS->RemoveMachineInstrFromMaps(*copy);
        copy->eraseFromParent();
        LIS->removeInterval(reg);
        LIS->createAndComputeVirtRegInterval(reg);
        // The current candidate's LiveInterval reference was replaced.
        break;
      }
    }
  }

  void splitDisjointCallSaves(MachineFunction &mf) {
    if (!SplitDisjointCallSaves || !mf.getTarget().getTargetTriple().isAArch64() ||
        mf.empty() || !mf.getFrameInfo().hasCalls() || mf.hasEHFunclets() ||
        mf.hasInlineAsm() || mf.getFunction().getSubprogram())
      return;
    auto &entry = mf.front();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    SmallVector<MachineInstr *, 16> calls;
    for (auto &bb : mf) {
      if (bb.isEHPad() || &bb == &entry)
        continue;
      for (auto &mi : bb)
        if (mi.isCall() && !mi.isBundled() && !mi.isTerminator() &&
            !tii.isPredicated(mi) && LIS->getSlotIndexes()->hasIndex(mi) &&
            llvm::any_of(mi.operands(), [](const MachineOperand &op) { return op.isRegMask(); }))
          calls.push_back(&mi);
    }
    if (calls.size() < 2)
      return;

    for (const auto &definition : entry) {
      if (!definition.isFullCopy() || definition.isBundled())
        continue;
      const auto &source = definition.getOperand(1);
      const Register reg = definition.getOperand(0).getReg();
      if (!reg.isVirtual() || !source.getReg().isPhysical() ||
          !entry.isLiveIn(source.getReg()) || !source.readsReg() ||
          MRI->getUniqueVRegDef(reg) != &definition || !LIS->hasInterval(reg) ||
          !StringRef(TRI->getRegClassName(MRI->getRegClass(reg))).starts_with("GPR"))
        continue;
      auto &range = LIS->getInterval(reg);
      BitVector allowed;
      if (range.hasSubRanges() || !LIS->checkRegMaskInterference(range, allowed))
        continue;
      struct Piece {
        MachineInstr *call;
        SmallVector<MachineOperand *, 4> downstream;
        Register saved;
        MachineInstr *copy = nullptr;
      };
      SmallVector<Piece, 8> pieces;
      for (auto *call : calls)
        if (range.liveAt(LIS->getInstructionIndex(*call).getRegSlot()))
          pieces.push_back({call, {}, Register(), nullptr});
      bool legal = true;
      for (auto &op : MRI->use_operands(reg)) {
        auto *use = op.getParent();
        if (op.isDebug() || !op.readsReg() || op.isTied() || use->isPHI() ||
            use->isInlineAsm() || use->isBundled()) {
          legal = false;
          break;
        }
        Piece *first = nullptr;
        for (auto &piece : pieces)
          if (use != piece.call && dom.dominates(piece.call, use) &&
              (!first || dom.dominates(piece.call, first->call)))
            first = &piece;
        if (first)
          first->downstream.push_back(&op);
      }
      if (!legal)
        continue;
      llvm::erase_if(pieces, [](const auto &piece) { return piece.downstream.empty(); });
      if (pieces.size() < 2)
        continue;
      double total = 0;
      for (const auto &piece : pieces)
        total += frequencies->getBlockFreqRelativeToEntryBlock(piece.call->getParent());
      if (100 * total >= SplitDisjointCallSaves)
        continue;

      // Commit all path-local copies together. A copy on one branch does
      // not make the entry interval call-free if another branch still needs it.
      for (auto &piece : pieces) {
        auto &call = *piece.call;
        piece.saved = MRI->cloneVirtualRegister(reg);
        piece.copy = BuildMI(*call.getParent(), call.getIterator(), call.getDebugLoc(),
                             tii.get(TargetOpcode::COPY), piece.saved).addReg(reg).getInstr();
        LIS->InsertMachineInstrInMaps(*piece.copy);
        for (auto *op : piece.downstream)
          op->setReg(piece.saved);
        LIS->createAndComputeVirtRegInterval(piece.saved);
      }
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      auto &caller = LIS->createAndComputeVirtRegInterval(reg);
      VRM->grow();
      if (!LIS->checkRegMaskInterference(caller, allowed)) {
        conditionalCallPieces += pieces.size();
        continue;
      }
      for (auto &piece : pieces) {
        for (auto *op : piece.downstream)
          op->setReg(reg);
        LIS->removeInterval(piece.saved);
        LIS->RemoveMachineInstrFromMaps(*piece.copy);
        piece.copy->eraseFromParent();
      }
      LIS->removeInterval(reg);
      LIS->createAndComputeVirtRegInterval(reg);
    }
  }

  void splitArm64CopyCallWindows(MachineFunction &mf) {
    if (!Arm64CopyCallWindows || !mf.getTarget().getTargetTriple().isAArch64() ||
        mf.empty() || !mf.getFrameInfo().hasCalls() || mf.hasEHFunclets() ||
        mf.hasInlineAsm() || mf.getFunction().getSubprogram() ||
        llvm::any_of(mf, [](const auto &bb) { return bb.isEHPad(); }))
      return;
    auto &entry = mf.front();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    if (loops.empty())
      return;
    SmallVector<MachineInstr *, 16> calls;
    for (auto &bb : mf)
      for (auto &mi : bb)
        if (mi.isCall() && !mi.isBundled() && !mi.isTerminator() &&
            !tii.isPredicated(mi) && LIS->getSlotIndexes()->hasIndex(mi) &&
            llvm::any_of(mi.operands(), [](const MachineOperand &op) { return op.isRegMask(); }))
          calls.push_back(&mi);
    if (calls.empty())
      return;
    SmallVector<Register, 8> inputs;
    for (const auto &mi : entry) {
      if (!mi.isFullCopy() || mi.isBundled())
        continue;
      const Register reg = mi.getOperand(0).getReg();
      const auto &source = mi.getOperand(1);
      if (reg.isVirtual() && source.getReg().isPhysical() && source.readsReg() &&
          entry.isLiveIn(source.getReg()) && MRI->getUniqueVRegDef(reg) == &mi &&
          LIS->hasInterval(reg) &&
          StringRef(TRI->getRegClassName(MRI->getRegClass(reg))).starts_with("GPR"))
        inputs.push_back(reg);
    }
    for (Register reg : inputs) {
      auto &range = LIS->getInterval(reg);
      BitVector available;
      if (range.hasSubRanges() || !range.isSpillable() ||
          !LIS->checkRegMaskInterference(range, available))
        continue;
      double reads = 0.0;
      SmallPtrSet<const MachineBasicBlock *, 8> useBlocks;
      for (const auto &use : MRI->use_nodbg_instructions(reg)) {
        if (!loops.getLoopFor(use.getParent()))
          continue;
        // Count one possible spill recovery per block. A sequence of nearby
        // reads can already use one restored value.
        if (useBlocks.insert(use.getParent()).second)
          reads += frequencies->getBlockFreqRelativeToEntryBlock(use.getParent());
      }
      struct Window {
        MachineInstr *call;
        Register saved;
        MachineInstr *save = nullptr;
        MachineInstr *restore = nullptr;
      };
      SmallVector<Window, 8> windows;
      double preservation = 0.0;
      for (auto *call : calls) {
        if (!range.liveAt(LIS->getInstructionIndex(*call).getRegSlot()))
          continue;
        if (call->readsRegister(reg, TRI) || call->definesRegister(reg, TRI)) {
          windows.clear();
          break;
        }
        preservation += 2 * frequencies->getBlockFreqRelativeToEntryBlock(call->getParent());
        windows.push_back({call, {}});
      }
      if (windows.empty() || reads <= Arm64CopyCallWindows * preservation)
        continue;
      for (auto &window : windows) {
        auto &call = *window.call;
        auto &bb = *call.getParent();
        window.saved = MRI->cloneVirtualRegister(reg);
        window.save = BuildMI(bb, call.getIterator(), call.getDebugLoc(),
                              tii.get(TargetOpcode::COPY), window.saved).addReg(reg).getInstr();
        window.restore =
            BuildMI(bb, std::next(call.getIterator()), call.getDebugLoc(),
                    tii.get(TargetOpcode::COPY), reg).addReg(window.saved).getInstr();
        LIS->InsertMachineInstrInMaps(*window.save);
        LIS->InsertMachineInstrInMaps(*window.restore);
        LIS->createAndComputeVirtRegInterval(window.saved);
      }
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      auto &resident = LIS->createAndComputeVirtRegInterval(reg);
      VRM->grow();
      if (!LIS->checkRegMaskInterference(resident, available)) {
        conditionalCallPieces += windows.size();
        continue;
      }
      for (auto &window : windows) {
        LIS->removeInterval(window.saved);
        LIS->RemoveMachineInstrFromMaps(*window.save);
        LIS->RemoveMachineInstrFromMaps(*window.restore);
        window.save->eraseFromParent();
        window.restore->eraseFromParent();
      }
      LIS->removeInterval(reg);
      LIS->createAndComputeVirtRegInterval(reg);
    }
  }

  void splitArm64ReturnHomeWindows(MachineFunction &mf) {
    if (!useArm64Costs || !Arm64ReturnHomeWindows || mf.hasEHFunclets() ||
        mf.hasInlineAsm() || mf.getFunction().getSubprogram() ||
        llvm::any_of(mf, [](const auto &bb) { return bb.isEHPad(); }))
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    MapVector<Register, MCRegister> returns;
    DenseSet<Register> inconsistent;
    for (auto &bb : mf) {
      auto terminator = bb.getFirstTerminator();
      if (terminator == bb.end() || !terminator->isReturn() ||
          terminator->isBundled())
        continue;
      for (auto &mi : make_range(bb.begin(), terminator)) {
        if (!mi.isFullCopy() || mi.isBundled() || !mi.getOperand(1).readsReg())
          continue;
        const Register to = mi.getOperand(0).getReg();
        const Register from = mi.getOperand(1).getReg();
        if (!to.isPhysical() || !from.isVirtual() ||
            !terminator->readsRegister(to, TRI) ||
            !LIS->hasInterval(from) ||
            !llvm::is_contained(RegClassInfo->getOrder(MRI->getRegClass(from)), to.asMCReg()) ||
            !StringRef(TRI->getRegClassName(MRI->getRegClass(from))).starts_with("GPR"))
          continue;
        auto [found, inserted] = returns.insert({from, to.asMCReg()});
        if (!inserted && found->second != to.asMCReg())
          inconsistent.insert(from);
      }
    }
    for (const auto &[reg, home] : returns) {
      auto &current = LIS->getInterval(reg);
      if (inconsistent.contains(reg) || current.hasSubRanges() || !current.isSpillable())
        continue;
      double copySavings = 0.0;
      for (const auto &mi : MRI->reg_nodbg_instructions(reg))
        if (mi.isFullCopy() && (mi.getOperand(0).getReg() == home ||
                               mi.getOperand(1).getReg() == home))
          copySavings += frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());

      struct Window {
        MachineBasicBlock *block;
        MachineBasicBlock::iterator begin;
        MachineBasicBlock::iterator end;
        SmallVector<MachineOperand *, 8> uses;
        Register bridge;
        const MachineInstr *constant = nullptr;
        MachineInstr *save = nullptr;
        MachineInstr *restore = nullptr;
      };
      SmallVector<Window, 4> windows;
      double bridgeCost = 0.0;
      for (auto &bb : mf) {
        const auto slots = LIS->getRegMaskSlotsInBlock(bb.getNumber());
        const auto masks = LIS->getRegMaskBitsInBlock(bb.getNumber());
        bool crosses = false;
        for (unsigned i = 0; i < slots.size(); ++i)
          crosses |= current.liveAt(slots[i].getRegSlot()) &&
                     MachineOperand::clobbersPhysReg(masks[i], home);
        if (!crosses)
          continue;
        auto first = bb.SkipPHIsAndLabels(bb.begin());
        auto end = bb.getFirstTerminator();
        if (Arm64NarrowReturnWindows) {
          // The home may be consumed by call setup and by a copy of the
          // returned value. Price those physical units as well as the call.
          auto firstConflict = end;
          auto lastConflict = end;
          for (auto it = first; it != end; ++it) {
            if (!LIS->getSlotIndexes()->hasIndex(*it))
              continue;
            const auto slot = LIS->getInstructionIndex(*it);
            const auto begin = slot.getBaseIndex();
            const auto finish = slot.getDeadSlot().getNextSlot();
            // Resolve target requirements that overlap this value.
            if (current.overlaps(begin, finish) &&
                Matrix->checkInterference(begin, finish, home)) {
              if (firstConflict == end)
                firstConflict = it;
              lastConflict = it;
            }
          }
          if (firstConflict == end) {
            bridgeCost = std::numeric_limits<double>::infinity();
            break;
          }
          first = firstConflict;
          end = std::next(lastConflict);
          while (end != bb.end() && !LIS->getSlotIndexes()->hasIndex(*end))
            ++end;
        }
        if (first == end || first->isBundled() ||
            (end != bb.end() && end->isBundled())) {
          bridgeCost = std::numeric_limits<double>::infinity();
          break;
        }
        const auto beginIndex = Arm64NarrowReturnWindows
            ? LIS->getInstructionIndex(*first).getBaseIndex()
            : LIS->getMBBStartIdx(&bb);
        const auto endIndex = end == bb.end() || !LIS->getSlotIndexes()->hasIndex(*end)
            ? LIS->getMBBEndIdx(&bb) : LIS->getInstructionIndex(*end).getBaseIndex();
        const auto *incoming = current.getVNInfoAt(beginIndex);
        const bool local = Arm64NarrowReturnWindows >= 2;
        if ((local && (!incoming || incoming != current.getVNInfoAt(endIndex.getPrevSlot()))) ||
            (!local && (!LIS->isLiveInToMBB(current, &bb) ||
                        !LIS->isLiveOutOfMBB(current, &bb))) ||
            llvm::any_of(MRI->def_operands(reg), [&](const auto &op) {
              auto *def = op.getParent();
              if (def->getParent() != &bb)
                return false;
              if (!local || !LIS->getSlotIndexes()->hasIndex(*def))
                return true;
              const auto at = LIS->getInstructionIndex(*def);
              return beginIndex <= at && at < endIndex;
            })) {
          bridgeCost = std::numeric_limits<double>::infinity();
          break;
        }
        windows.push_back({&bb, first, end, {}, Register()});
        auto &window = windows.back();
        for (auto &op : MRI->use_operands(reg)) {
          auto *use = op.getParent();
          if (use->getParent() != &bb)
            continue;
          if (Arm64NarrowReturnWindows && LIS->getSlotIndexes()->hasIndex(*use)) {
            const auto at = LIS->getInstructionIndex(*use);
            if (at < beginIndex || endIndex <= at)
              continue;
          }
          if (!op.readsReg() || op.isTied() || op.isDebug() || use->isBundled() || use->isPHI()) {
            bridgeCost = std::numeric_limits<double>::infinity();
            break;
          }
          window.uses.push_back(&op);
          if (Arm64NarrowReturnWindows >= 3 && use->isFullCopy() &&
              use->getOperand(0).getReg() == home)
            copySavings -= frequencies->getBlockFreqRelativeToEntryBlock(&bb);
        }
        // The value reaching a block can have a known definition even if
        // the return interval as a whole contains several definitions.
        if (Arm64RematReturnConstants && incoming && !incoming->def.isBlock()) {
          const auto *def = LIS->getInstructionFromIndex(incoming->def);
          const auto isZeroRegister = [&](Register value) {
            if (!value.isPhysical())
              return false;
            const StringRef name = TRI->getName(value);
            return name == "WZR" || name == "XZR";
          };
          if (def && def->getNumDefs() == 1 && def->getOperand(0).isReg() &&
              def->getOperand(0).getReg() == reg && !def->getOperand(0).getSubReg() &&
              !def->isBundled() && !def->isNotDuplicable() && !def->mayLoadOrStore() &&
              !def->hasUnmodeledSideEffects() && !tii.isPredicated(*def) &&
              llvm::none_of(def->operands(), [](const auto &op) {
                return op.isFI() || op.isRegMask();
              }) &&
              (tii.isTriviallyReMaterializable(*def) ||
               (def->isFullCopy() && isZeroRegister(def->getOperand(1).getReg()))) &&
              llvm::all_of(def->all_uses(), [&](const auto &op) {
                return !op.getReg() || (op.readsReg() && !op.getSubReg() &&
                                        isZeroRegister(op.getReg()));
              }))
            window.constant = def;
        }
        bridgeCost += 2.0 * frequencies->getBlockFreqRelativeToEntryBlock(&bb);
      }
      if (windows.empty() || copySavings <= bridgeCost)
        continue;
      for (auto &window : windows) {
        auto &bb = *window.block;
        window.bridge = MRI->cloneVirtualRegister(reg);
        const auto first = window.begin;
        const auto end = window.end;
        if (window.constant) {
          const auto insert = [&](MachineBasicBlock::iterator position, Register to) {
            auto *copy = mf.CloneMachineInstr(window.constant);
            copy->getOperand(0).setReg(to);
            copy->getOperand(0).setIsDead(false);
            bb.insert(position, copy);
            return copy;
          };
          window.save = insert(first, window.bridge);
          window.restore = insert(end, reg);
        } else {
          window.save = BuildMI(bb, first, DebugLoc(), tii.get(TargetOpcode::COPY),
                                window.bridge).addReg(reg).getInstr();
          window.restore = BuildMI(bb, end, DebugLoc(), tii.get(TargetOpcode::COPY),
                                   reg).addReg(window.bridge).getInstr();
        }
        LIS->InsertMachineInstrInMaps(*window.save);
        LIS->InsertMachineInstrInMaps(*window.restore);
        for (auto *op : window.uses)
          op->setReg(window.bridge);
        MRI->clearKillFlags(window.bridge);
        LIS->createAndComputeVirtRegInterval(window.bridge);
      }
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      auto &shortened = LIS->createAndComputeVirtRegInterval(reg);
      Matrix->invalidateVirtRegs();
      VRM->grow();
      if (Matrix->checkInterference(shortened, home) == LiveRegMatrix::IK_Free) {
        SmallVector<LiveInterval *, 8> detached;
        LIS->splitSeparateComponents(shortened, detached);
        VRM->grow();
        const MCRegister abiHome = home;
        auto recordHome = [&](Register piece) {
          const bool hasABICopy = llvm::any_of(
              MRI->reg_nodbg_instructions(piece), [&](const MachineInstr &mi) {
                return mi.isFullCopy() &&
                       (mi.getOperand(0).getReg() == abiHome ||
                        mi.getOperand(1).getReg() == abiHome);
              });
          if (!Arm64PriceReturnHomes || hasABICopy)
            arm64ReturnHomes[piece] = abiHome;
        };
        recordHome(reg);
        for (const auto *component : detached)
          recordHome(component->reg());
        if (Arm64PriceReturnHomes >= 2 || Arm64CoalesceReturnBridges)
          for (const auto &window : windows)
            arm64ReturnBridges.insert(window.bridge);
        Matrix->invalidateVirtRegs();
        arm64ReturnWindows += windows.size();
        arm64ReturnRemats += llvm::count_if(windows,
                                          [](const auto &window) { return window.constant; });
        continue;
      }
      for (auto &window : windows) {
        for (auto *op : window.uses)
          op->setReg(reg);
        LIS->removeInterval(window.bridge);
        LIS->RemoveMachineInstrFromMaps(*window.save);
        LIS->RemoveMachineInstrFromMaps(*window.restore);
        window.save->eraseFromParent();
        window.restore->eraseFromParent();
      }
      LIS->removeInterval(reg);
      LIS->createAndComputeVirtRegInterval(reg);
      Matrix->invalidateVirtRegs();
    }
  }

  void propagateLoopEntryCopies(MachineFunction &mf) {
    if (mf.getFunction().getSubprogram())
      return;
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    for (auto *loop : loops.getLoopsInPreorder()) {
      auto &header = *loop->getHeader();
      if (header.isEHPad())
        continue;
      for (auto &copy : llvm::make_early_inc_range(header)) {
        if (!copy.isFullCopy() || copy.getNumOperands() != 2 || copy.isBundled() ||
            !copy.getOperand(1).readsReg() || !LIS->getSlotIndexes()->hasIndex(copy))
          continue;
        const Register to = copy.getOperand(0).getReg(), from = copy.getOperand(1).getReg();
        if (!to.isVirtual() || !from.isVirtual() || to == from ||
            MRI->getUniqueVRegDef(to) != &copy ||
            MRI->getRegClass(to) != MRI->getRegClass(from) ||
            !LIS->hasInterval(from) || !LIS->hasInterval(to) ||
            LIS->getInterval(from).hasSubRanges() || LIS->getInterval(to).hasSubRanges())
          continue;

        const auto position = LIS->getInstructionIndex(copy);
        SlotIndex last = position;
        SmallVector<MachineOperand *, 8> users;
        bool valid = true;
        for (auto &operand : MRI->use_operands(to)) {
          auto *mi = operand.getParent();
          if (mi->getParent() != &header || operand.isDebug() || !operand.readsReg() ||
              operand.getSubReg() || operand.isTied() || mi->isBundled() ||
              mi->isInlineAsm() || mi->isPHI() || !LIS->getSlotIndexes()->hasIndex(*mi) ||
              mi->readsWritesVirtualRegister(from).first) {
            valid = false;
            break;
          }
          const auto index = LIS->getInstructionIndex(*mi);
          if (index <= position) {
            valid = false;
            break;
          }
          last = std::max(last, index);
          users.push_back(&operand);
        }
        if (!valid || users.empty())
          continue;
        // The loop-carried register may have several definitions. The value
        // at this copy remains available through its last redirected use.
        if (llvm::any_of(MRI->def_operands(from), [&](const MachineOperand &operand) {
              const auto *mi = operand.getParent();
              if (mi->getParent() != &header)
                return false;
              if (!LIS->getSlotIndexes()->hasIndex(*mi))
                return true;
              const auto index = LIS->getInstructionIndex(*mi);
              return position < index && index <= last;
            }))
          continue;

        for (auto *operand : users)
          operand->setReg(from);
        MRI->clearKillFlags(from);
        LIS->removeInterval(to);
        LIS->RemoveMachineInstrFromMaps(copy);
        copy.eraseFromParent();
        LIS->removeInterval(from);
        auto &merged = LIS->createAndComputeVirtRegInterval(from);
        SmallVector<LiveInterval *, 4> separated;
        LIS->splitSeparateComponents(merged, separated);
        VRM->grow();
        ++propagatedLoopCopies;
      }
    }
  }

  void rematerializeRISCVLoopCopies(MachineFunction &mf) {
    if (!mf.getTarget().getTargetTriple().isRISCV() || mf.getFunction().getSubprogram())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    for (auto &block : mf) {
      const auto *loop = loops.getLoopFor(&block);
      if (!loop || block.isEHPad())
        continue;
      for (auto &copy : llvm::make_early_inc_range(block)) {
        if (!copy.isFullCopy() || copy.getNumOperands() != 2 || copy.isBundled() ||
            !copy.getOperand(1).readsReg() || !LIS->getSlotIndexes()->hasIndex(copy))
          continue;
        const Register dst = copy.getOperand(0).getReg(), src = copy.getOperand(1).getReg();
        if (!dst.isVirtual() || !src.isVirtual() || dst == src ||
            !MRI->hasOneNonDBGUse(src) || !LIS->hasInterval(src) || !LIS->hasInterval(dst) ||
            MRI->getRegClass(dst) != MRI->getRegClass(src))
          continue;
        auto *def = MRI->getUniqueVRegDef(src);
        if (!def || def->getNumOperands() != 3 || def->isBundled() ||
            !LIS->getSlotIndexes()->hasIndex(*def) || !dom.dominates(def, &copy))
          continue;
        const auto add = tii.isAddImmediate(*def, src);
        if (!add || !add->Imm || !add->Reg.isVirtual() || !LIS->hasInterval(add->Reg) ||
            !def->getOperand(1).readsReg() || def->getOperand(1).getSubReg())
          continue;
        const Register base = add->Reg;
        const auto original = LIS->getInstructionIndex(*def).getBaseIndex();
        const auto atCopy = LIS->getInstructionIndex(copy).getBaseIndex();
        const auto &baseLive = LIS->getInterval(base);
        const auto *value = baseLive.getVNInfoAt(original);
        if (!value || value != baseLive.getVNInfoAt(atCopy) || baseLive.hasSubRanges() ||
            LIS->getInterval(dst).hasSubRanges())
          continue;

        // The original value occupies a register on a backedge. The input to
        // the replacement already lives at the copy, so its range cannot grow.
        const auto &sourceLive = LIS->getInterval(src);
        bool retained = false;
        for (const auto *region = loop; region && !region->contains(def->getParent());
             region = region->getParentLoop()) {
          SmallVector<MachineBasicBlock *, 4> latches;
          region->getLoopLatches(latches);
          retained |= llvm::any_of(latches, [&](const auto *latch) {
            return sourceLive.liveAt(LIS->getMBBEndIdx(latch).getPrevSlot());
          });
        }
        if (!retained)
          continue;

        auto *replacement = mf.CloneMachineInstr(def);
        replacement->getOperand(0).setReg(dst);
        replacement->getOperand(0).setIsDead(copy.getOperand(0).isDead());
        replacement->getOperand(1).setIsKill(false);
        block.insert(copy.getIterator(), replacement);
        LIS->ReplaceMachineInstrInMaps(copy, *replacement);
        copy.eraseFromParent();
        LIS->removeInterval(src);
        LIS->RemoveMachineInstrFromMaps(*def);
        def->eraseFromParent();
        MRI->clearKillFlags(base);
        LIS->removeInterval(base);
        LIS->createAndComputeVirtRegInterval(base);
        ++rematerializedLoopCopies;
      }
    }
  }

  void splitLoopCallLiveOuts(MachineFunction &mf) {
    if (mf.getFunction().getSubprogram() || mf.hasEHFunclets() ||
        !mf.getFrameInfo().hasCalls())
      return;
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const bool priceCallHomes = archPolicyFor(mf.getTarget().getTargetTriple()).avr;
    const auto blockFrequency = [&](const MachineBasicBlock *block) {
      return frequencies->getBlockFreqRelativeToEntryBlock(block);
    };
    for (auto *loop : loops.getLoopsInPreorder()) {
      auto *exit = loop->getUniqueExitBlock();
      if (!exit || exit->isEHPad() || blockFrequency(loop->getHeader()) <= blockFrequency(exit) ||
          llvm::any_of(exit->predecessors(), [&](const auto *bb) { return !loop->contains(bb); }))
        continue;
      SmallSetVector<Register, 16> candidates;
      for (auto *bb : loop->blocks())
        for (const auto &mi : *bb)
          for (const auto &op : mi.operands())
            if (op.isReg() && op.getReg().isVirtual() && op.readsReg() && !op.isDebug())
              candidates.insert(op.getReg());
      for (Register reg : candidates) {
        if (!LIS->hasInterval(reg) || MRI->getRegClass(reg)->getCopyCost() < 0)
          continue;
        auto &li = LIS->getInterval(reg);
        if (li.hasSubRanges() || !LIS->isLiveInToMBB(li, exit))
          continue;
        const auto available = RegClassInfo->getOrder(MRI->getRegClass(reg));
        const auto callHomes = [&](const LiveInterval &range) -> unsigned {
          BitVector survives;
          if (LIS->checkRegMaskInterference(range, survives))
            return llvm::count_if(available, [&](MCPhysReg p) { return survives.test(p); });
          return available.size();
        };
        const unsigned oldHomes = callHomes(li);
        if (oldHomes && (!priceCallHomes || oldHomes == available.size()))
          continue;
        SmallVector<MachineOperand *, 8> liveOutUses;
        bool valid = true;
        for (auto &op : MRI->reg_operands(reg)) {
          auto *mi = op.getParent();
          if (op.isDebug() || mi->isPHI()) {
            valid = false;
            break;
          }
          if (!dom.dominates(exit, mi->getParent()))
            continue;
          if (!op.isUse() || !op.readsReg() || op.isTied() || mi->isBundled() ||
              mi->isInlineAsm()) {
            valid = false;
            break;
          }
          liveOutUses.push_back(&op);
        }
        if (!valid || liveOutUses.empty())
          continue;

        Register result = MRI->cloneVirtualRegister(reg);
        auto where = exit->SkipPHIsAndLabels(exit->begin());
        auto *copy = BuildMI(*exit, where, DebugLoc(), tii.get(TargetOpcode::COPY), result)
                         .addReg(reg).getInstr();
        LIS->InsertMachineInstrInMaps(*copy);
        MRI->clearKillFlags(reg);
        for (auto *op : liveOutUses)
          op->setReg(result);
        LIS->removeInterval(reg);
        auto &loopRange = LIS->createAndComputeVirtRegInterval(reg);
        LIS->createAndComputeVirtRegInterval(result);
        VRM->grow();
        if (callHomes(loopRange) > oldHomes) {
          ++loopCallLiveOutPieces;
          continue;
        }
        for (auto *op : liveOutUses)
          op->setReg(reg);
        LIS->removeInterval(result);
        LIS->RemoveMachineInstrFromMaps(*copy);
        copy->eraseFromParent();
        LIS->removeInterval(reg);
        LIS->createAndComputeVirtRegInterval(reg);
      }
    }
  }

  void splitCallFreeLoopRegions(MachineFunction &mf, bool widenRISCV) {
    if (!mf.getFrameInfo().hasCalls() || mf.getFunction().getSubprogram() ||
        mf.hasEHFunclets() || mf.hasInlineAsm())
      return;
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    for (const auto *loop : loops.getLoopsInPreorder()) {
      auto *entry = loop->getLoopPreheader();
      auto *exit = loop->getUniqueExitBlock();
      if ((!widenRISCV && !loop->isInnermost()) || !entry || !exit || entry->isEHPad() ||
          exit->isEHPad() ||
          frequencies->getBlockFreqRelativeToEntryBlock(loop->getHeader()) <=
              frequencies->getBlockFreqRelativeToEntryBlock(entry) ||
          llvm::any_of(exit->predecessors(),
                       [&](const auto *pred) { return !loop->contains(pred); }))
        continue;
      SmallSetVector<Register, 16> candidates;
      bool hasCall = false;
      for (const auto *bb : loop->blocks())
        for (const auto &mi : *bb) {
          hasCall |= bb->isEHPad() || mi.isCall();
          for (const auto &op : mi.operands())
            if (op.isReg() && op.getReg().isVirtual() && !op.isDebug())
              candidates.insert(op.getReg());
        }
      if (hasCall)
        continue;
      for (Register reg : candidates) {
        if (!LIS->hasInterval(reg))
          continue;
        auto &range = LIS->getInterval(reg);
        const auto *rc = MRI->getRegClass(reg);
        BitVector survives;
        if (range.hasSubRanges() || rc->getCopyCost() < 0 ||
            !LIS->checkRegMaskInterference(range, survives))
          continue;
        const auto homes = RegClassInfo->getOrder(rc);
        const auto preserved = llvm::count_if(homes, [&](MCPhysReg home) { return survives.test(home); });
        const bool widenAVR = SplitAVRCallFreePartialHomes && mf.getTarget().getTargetTriple().isAVR() &&
                              TRI->getSpillSize(*rc) == 2 && 2 * preserved <= homes.size();
        if (preserved && !widenAVR && (!widenRISCV || 2 * preserved > homes.size()))
          continue;
        const bool incoming = LIS->isLiveInToMBB(range, loop->getHeader());
        const bool outgoing = LIS->isLiveInToMBB(range, exit);
        if (!incoming && !outgoing)
          continue;
        SmallVector<MachineOperand *, 16> local;
        bool valid = true;
        for (auto &op : MRI->reg_operands(reg)) {
          auto *mi = op.getParent();
          if (op.isDebug() || mi->isPHI()) {
            valid = false;
            break;
          }
          if (!loop->contains(mi->getParent()))
            continue;
          if (mi->isBundled() || (op.isDef() && op.getSubReg()) ||
              (op.isTied() &&
               mi->getOperand(mi->findTiedOperandIdx(mi->getOperandNo(&op))).getReg() != reg)) {
            valid = false;
            break;
          }
          local.push_back(&op);
        }
        if (!valid || local.empty())
          continue;
        if (widenRISCV && preserved) {
          SmallPtrSet<const MachineInstr *, 8> consumers;
          double weightedLoads = 0.0;
          for (const auto *op : local)
            if (op->readsReg() && consumers.insert(op->getParent()).second)
              weightedLoads += frequencies->getBlockFreqRelativeToEntryBlock(op->getParent()->getParent());
          const double copies = (incoming ? frequencies->getBlockFreqRelativeToEntryBlock(entry) : 0) +
              (outgoing && llvm::any_of(local, [](const auto *op) { return op->isDef(); })
                   ? frequencies->getBlockFreqRelativeToEntryBlock(exit) : 0);
          if (weightedLoads <= 2 * copies)
            continue;
        }
        Register resident = MRI->cloneVirtualRegister(reg);
        if (incoming) {
          auto *copy = BuildMI(*entry, entry->getFirstTerminator(), DebugLoc(),
                               tii.get(TargetOpcode::COPY), resident).addReg(reg).getInstr();
          LIS->InsertMachineInstrInMaps(*copy);
        }
        // A read-only slice does not require a new definition of the outer value.
        if (outgoing && llvm::any_of(local, [](const auto *op) { return op->isDef(); })) {
          auto *copy = BuildMI(*exit, exit->SkipPHIsAndLabels(exit->begin()), DebugLoc(),
                               tii.get(TargetOpcode::COPY), reg).addReg(resident).getInstr();
          LIS->InsertMachineInstrInMaps(*copy);
        }
        MRI->clearKillFlags(reg);
        for (auto *op : local)
          op->setReg(resident);
        LIS->removeInterval(reg);
        auto &outer = LIS->createAndComputeVirtRegInterval(reg);
        // The value that feeds the loop and the value produced on exit can
        // now be independent. A call on the exit route must not force the
        // entry definition to spill.
        SmallVector<LiveInterval *, 4> components;
        LIS->splitSeparateComponents(outer, components);
        LIS->createAndComputeVirtRegInterval(resident);
        VRM->grow();
        ++callFreeLoopPieces;
      }
    }
  }

  void splitAVRCallWindows(MachineFunction &mf) {
    if (mf.getFunction().getSubprogram() || mf.hasEHFunclets() || mf.hasInlineAsm())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < count; ++i) {
      const Register reg = Register::index2VirtReg(i);
      const auto *rc = MRI->getRegClass(reg);
      if (!LIS->hasInterval(reg) || rc->getCopyCost() < 0 ||
          TRI->getSpillSize(*rc) != 2)
        continue;
      auto &range = LIS->getInterval(reg);
      BitVector survives;
      if (range.empty() || !range.isSpillable() || range.hasSubRanges() ||
          !LIS->checkRegMaskInterference(range, survives))
        continue;
      const auto order = RegClassInfo->getOrder(rc);
      if (2 * llvm::count_if(order, [&](MCPhysReg phys) { return survives.test(phys); }) >= order.size())
        continue;
      using WindowKey = std::pair<unsigned, unsigned>;
      std::map<WindowKey, SmallVector<MachineInstr *, 8>> windows;
      bool valid = true;
      for (auto &op : MRI->reg_operands(reg)) {
        auto &mi = *op.getParent();
        auto &bb = *mi.getParent();
        if (op.isDebug() || op.getSubReg() || op.isUndef() || mi.isPHI() ||
            (op.isTied() && mi.getOperand(mi.findTiedOperandIdx(mi.getOperandNo(&op))).getReg() != reg)) {
          valid = false;
          break;
        }
        if (!loops.getLoopFor(&bb) || bb.isEHPad() || mi.isBundled() ||
            mi.isCall() || mi.isTerminator() || tii.isPredicated(mi) ||
            !LIS->getSlotIndexes()->hasIndex(mi))
          continue;
        const auto masks = LIS->getRegMaskSlotsInBlock(bb.getNumber());
        if (masks.empty())
          continue;
        const auto point = LIS->getInstructionIndex(mi);
        const auto position = llvm::upper_bound(masks, point) - masks.begin();
        windows[{bb.getNumber(), position}].push_back(&mi);
      }
      if (!valid)
        continue;
      for (auto &entry : windows) {
        auto &accesses = entry.second;
        llvm::sort(accesses, [&](const MachineInstr *a, const MachineInstr *b) {
          return LIS->getInstructionIndex(*a) < LIS->getInstructionIndex(*b);
        });
        accesses.erase(std::unique(accesses.begin(), accesses.end()), accesses.end());
        if (accesses.size() < SplitAVRCallWindows || entry.first.second == 0)
          continue;
        auto *first = accesses.front(), *last = accesses.back();
        auto &bb = *first->getParent();
        const auto end = std::next(last->getIterator());
        if (llvm::any_of(make_range(first->getIterator(), end),
                         [&](const MachineInstr &mi) {
                           const auto [read, write] = mi.readsWritesVirtualRegister(reg);
                           return mi.isCall() ||
                                  ((read || write) && !llvm::is_contained(accesses, &mi));
                         }))
          continue;
        bool readsIncoming = false, writes = false;
        for (auto *mi : accesses) {
          const auto [read, write] = mi->readsWritesVirtualRegister(reg);
          readsIncoming |= read && !writes;
          writes |= write;
        }
        const bool writesLive = writes &&
            range.liveAt(LIS->getInstructionIndex(*last).getDeadSlot());
        const Register inside = MRI->cloneVirtualRegister(reg);
        // Local reads and updates can use caller-clobbered homes, even
        // when the remaining part of the value must survive the call.
        if (readsIncoming) {
          auto *copy = BuildMI(bb, first->getIterator(), first->getDebugLoc(),
                               tii.get(TargetOpcode::COPY), inside).addReg(reg).getInstr();
          LIS->InsertMachineInstrInMaps(*copy);
        }
        for (auto *mi : accesses)
          for (auto &op : mi->operands())
            if (op.isReg() && op.getReg() == reg)
              op.setReg(inside);
        if (writesLive) {
          auto *copy = BuildMI(bb, end, last->getDebugLoc(), tii.get(TargetOpcode::COPY), reg)
                           .addReg(inside).getInstr();
          LIS->InsertMachineInstrInMaps(*copy);
        }
        MRI->clearKillFlags(inside);
        MRI->clearKillFlags(reg);
        LIS->createAndComputeVirtRegInterval(inside);
        LIS->removeInterval(reg);
        auto &remainder = LIS->createAndComputeVirtRegInterval(reg);
        SmallVector<LiveInterval *, 4> separated;
        LIS->splitSeparateComponents(remainder, separated);
        VRM->grow();
        ++callFreeLoopPieces;
        break;
      }
    }
  }

  // An incoming argument reaches the body through a COPY out of its ABI
  // register in the entry block. If any part of that range crosses a call,
  // the allocator gives the whole range a callee-saved home, and the save then
  // has to dominate the entry block. That forces the stack frame into every
  // path, so a function whose base case only compares and returns pays the
  // prologue on the hottest edge. Split the range at the block that holds the
  // first call: the entry piece keeps its ABI register, the surviving piece
  // starts from a copy there. This is what a greedy allocator reaches by
  // accident, and it is what restores shrink wrapping. Only a value that
  // crosses a single call site fits that shape: with two or more clobbers the
  // ABI register cannot hold it across the second call, and the extra moves
  // cost more than the save they remove.
  void splitCallEntryArgumentHomes(MachineFunction &mf) {
    if (!SplitEntryCallPrefixes || mf.empty() || !mf.getFrameInfo().hasCalls() ||
        mf.hasEHFunclets() || mf.hasInlineAsm())
      return;
    auto &entry = mf.front();
    if (!LIS->getRegMaskSlotsInBlock(entry.getNumber()).empty())
      return;
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    SmallVector<std::pair<MachineInstr *, MachineBasicBlock *>, 16> calls;
    for (auto &bb : mf)
      for (auto &mi : bb)
        if (mi.isCall() && !mi.isBundled() && !mi.isTerminator() && !bb.isEHPad() &&
            LIS->getSlotIndexes()->hasIndex(mi) &&
            llvm::any_of(mi.operands(), [](const MachineOperand &op) {
              return op.isRegMask();
            }))
          calls.emplace_back(&mi, &bb);
    if (calls.empty())
      return;
    // Shrink wrapping only pays off when the entry region can return without
    // executing a call. Otherwise the save still dominates the whole body and
    // the extra copy is pure cost.
    SmallPtrSet<MachineBasicBlock *, 16> callBlocks;
    for (const auto &entryCall : calls)
      callBlocks.insert(entryCall.second);
    SmallPtrSet<MachineBasicBlock *, 16> reachable;
    SmallVector<MachineBasicBlock *, 16> work{&entry};
    // Only a hot call-free exit justifies the extra copy. The prologue is
    // paid once per call of this function, so the save it removes must sit on
    // a path that returns often enough to be worth one move.
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    double exitFrequency = 0.0;
    unsigned regionSize = 0;
    while (!work.empty()) {
      auto *block = work.pop_back_val();
      if (!reachable.insert(block).second || callBlocks.contains(block))
        continue;
      // A guard region is a handful of compares and a return. If the
      // call-free region holds a loop or a long straight-line body, the save
      // was never the dominant cost and the extra copy only adds pressure.
      if (loops.getLoopFor(block) || block->succ_size() > 2)
        return;
      regionSize += llvm::count_if(*block, [](const MachineInstr &mi) {
        return !mi.isMetaInstruction() && !mi.isTerminator();
      });
      if (llvm::any_of(*block, [](const MachineInstr &mi) { return mi.isReturn(); }))
        exitFrequency += frequencies->getBlockFreqRelativeToEntryBlock(block);
      for (auto *succ : block->successors())
        work.push_back(succ);
    }
    if (exitFrequency < EntryPrefixMinExitFrequency ||
        regionSize > EntryPrefixMaxRegion)
      return;
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < count; ++i) {
      const Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg) || MRI->reg_nodbg_empty(reg))
        continue;
      auto &range = LIS->getInterval(reg);
      if (range.hasSubRanges() || !range.isSpillable())
        continue;
      // The incoming value must be a plain copy of a live-in ABI register.
      // A loop backedge may redefine the same virtual register, and that
      // redefinition is harmless because it sits below the split point. A
      // redefinition in the split block itself is not: the value would have
      // two definitions there, and the entry copy would still have to reach
      // the paths that leave the call subtree.
      MachineInstr *incoming = nullptr;
      SmallVector<MachineInstr *, 2> otherDefs;
      SmallVector<unsigned, 2> otherLanes;
      bool legal = true;
      unsigned lane = 0;
      for (auto &op : MRI->def_operands(reg)) {
        auto *mi = op.getParent();
        if (mi->isPHI()) {
          legal = false;
          break;
        }
        if (mi->getParent() != &entry) {
          if (!mi->isCopy() || (op.isUndef() && !op.getSubReg())) {
            legal = false;
            break;
          }
          otherDefs.push_back(mi);
          otherLanes.push_back(op.getSubReg());
          continue;
        }
        // x86 defines an incoming 32-bit argument on the low lane of a 64-bit
        // register (`undef %v.sub_32bit = COPY $esi`), so the copy is not a
        // "full" copy and its def carries a lane index. Every use then reads
        // that same lane, which is exactly the shape that can be split here.
        if (!mi->isCopy() || incoming || (op.isUndef() && !op.getSubReg())) {
          legal = false;
          break;
        }
        lane = op.getSubReg();
        incoming = mi;
      }
      if (!legal || !incoming)
        continue;
      // A redefinition has to keep the value in the same lane, otherwise the
      // lane-limited copy this pass builds would not describe it.
      if (llvm::any_of(otherLanes, [&](unsigned other) { return other != lane; })) {
        continue;
      }
      const auto &source = incoming->getOperand(1);
      if (!source.isReg() || !source.getReg().isPhysical() || source.getSubReg() ||
          !entry.isLiveIn(source.getReg()))
        continue;
      SmallVector<MachineBasicBlock *, 4> crossing;
      for (const auto &[call, block] : calls)
        if (range.liveAt(LIS->getInstructionIndex(*call).getRegSlot()) &&
            !llvm::is_contained(crossing, block))
          crossing.push_back(block);
      // A value that survives several call sites cannot stay in one ABI
      // register: each clobber forces another move, and the carried range
      // ends up spilling worse than the original. Only a single crossing is
      // the shrink-wrap shape this pass is meant to recover.
      if (crossing.empty() || crossing.size() > EntryPrefixMaxCrossings)
        continue;
      MachineBasicBlock *first = nullptr;
      for (auto *candidate : crossing)
        if (llvm::all_of(crossing, [&](const MachineBasicBlock *other) {
              return other == candidate || dom.dominates(candidate, other);
            })) {
          first = candidate;
          break;
        }
      if (!first || first == &entry)
        continue;
      if (llvm::any_of(otherDefs, [&](const MachineInstr *def) {
            return def->getParent() == first || !dom.dominates(first, def->getParent());
          }))
        continue;
      // Uses under the first call move to a fresh range. Uses that leave the
      // call subtree, and the entry block itself, keep the ABI register.
      SmallVector<MachineOperand *, 32> carriedOps, prefixOps;
      for (auto &op : MRI->reg_nodbg_operands(reg)) {
        auto *mi = op.getParent();
        // A use either reads the same lane or the whole register the lane
        // belongs to (x86 `LEA64_32r %v` reads a 64-bit operand whose low 32
        // bits are the argument). Both keep the split well defined.
        const bool laneUse = op.getSubReg() == lane || op.getSubReg() == 0;
        if (!laneUse || op.isTied() || mi->isPHI() ||
            mi->isInlineAsm() || mi->isBundled()) {
          legal = false;
          break;
        }
        if (&op == &incoming->getOperand(0))
          continue;
        if (dom.dominates(first, mi->getParent()))
          carriedOps.push_back(&op);
        else
          prefixOps.push_back(&op);
      }
      if (!legal || carriedOps.empty())
        continue;
      const Register carried = MRI->cloneVirtualRegister(reg);
      for (auto *op : carriedOps)
        op->setReg(carried);
      auto mib = BuildMI(*first, first->getFirstNonPHI(), incoming->getDebugLoc(),
                         tii.get(TargetOpcode::COPY));
      RegState defFlags = RegState::Define;
      if (lane)
        defFlags = defFlags | RegState::Undef;
      mib.addReg(carried, defFlags, lane);
      mib.addReg(reg, RegState(), lane);
      auto *bridge = mib.getInstr();
      LIS->InsertMachineInstrInMaps(*bridge);
      MRI->clearKillFlags(reg);
      MRI->clearKillFlags(carried);
      LIS->removeInterval(reg);
      auto &prefix = LIS->createAndComputeVirtRegInterval(reg);
      LIS->createAndComputeVirtRegInterval(carried);
      VRM->grow();
      BitVector usable;
      // The prefix may only stay in the ABI register while no call clobbers it.
      const bool touchesMask = LIS->checkRegMaskInterference(prefix, usable);
      if (prefix.liveAt(LIS->getInstructionIndex(*calls.front().first).getRegSlot()) ||
          (touchesMask && !usable.test(source.getReg()))) {
        LIS->RemoveMachineInstrFromMaps(*bridge);
        bridge->eraseFromParent();
        for (auto *op : carriedOps)
          op->setReg(reg);
        LIS->removeInterval(carried);
        LIS->removeInterval(reg);
        LIS->createAndComputeVirtRegInterval(reg);
        continue;
      }
      // The hint is the ABI register the value arrived in. With a lane copy
      // that register is a sub-register (x86 `$esi` into a GR64 low lane), so
      // widen it to the class the virtual register actually belongs to.
      MCRegister home = source.getReg();
      if (lane)
        home = TRI->getMatchingSuperReg(home, lane, MRI->getRegClass(reg));
      if (home)
        preferred[reg] = home;
      ++callFreeLoopPieces;
    }
  }

  void splitCallLiveEntryDefs(MachineFunction &mf) {
    if (mf.empty() || !mf.getFrameInfo().hasCalls() || mf.hasEHFunclets() ||
        mf.getFunction().getSubprogram() || mf.hasInlineAsm())
      return;
    auto &entry = mf.front();
    if (entry.succ_empty() || !LIS->getRegMaskSlotsInBlock(entry.getNumber()).empty())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < count; ++i) {
      const Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg))
        continue;
      auto *definition = MRI->getUniqueVRegDef(reg);
      auto &range = LIS->getInterval(reg);
      if (range.hasSubRanges() || !range.isSpillable() ||
          !LIS->isLiveOutOfMBB(range, &entry) || MRI->getRegClass(reg)->getCopyCost() < 0)
        continue;
      if (definition) {
        if (definition->getParent() != &entry || tii.isTriviallyReMaterializable(*definition))
          continue;
      } else {
        // The value copied out of the entry must cover all downstream
        // uses. A definition elsewhere would require a separate CFG edit.
        if (!SplitCallLiveEntryVersions || MRI->def_empty(reg) ||
            LIS->isLiveInToMBB(range, &entry) ||
            llvm::any_of(MRI->def_operands(reg), [&](const MachineOperand &op) {
              return op.getParent()->getParent() != &entry;
            }))
          continue;
      }
      SmallVector<MachineOperand *, 12> local;
      SmallPtrSet<MachineInstr *, 8> uses;
      SmallPtrSet<MachineInstr *, 8> memoryUses;
      MachineInstr *lastAccess = nullptr;
      SlotIndex lastIndex;
      for (auto &op : MRI->reg_operands(reg)) {
        auto *mi = op.getParent();
        if (mi->getParent() != &entry)
          continue;
        if (op.isDebug() || op.getSubReg() || op.isUndef() || mi->isPHI() ||
            mi->isTerminator() || mi->isBundled() || mi->isMetaInstruction() ||
            tii.isPredicated(*mi) || !LIS->getSlotIndexes()->hasIndex(*mi)) {
          local.clear();
          break;
        }
        local.push_back(&op);
        const auto index = LIS->getInstructionIndex(*mi);
        if (!lastAccess || lastIndex < index) {
          lastAccess = mi;
          lastIndex = index;
        }
        if (op.readsReg()) {
          uses.insert(mi);
          if (mi->mayLoadOrStore())
            memoryUses.insert(mi);
        }
      }
      // A split can add a copy or a spill at the boundary. Consider only
      // entry values with several memory users that can share one register.
      BitVector preserved;
      const bool profitable = definition ? memoryUses.size() >= 3 : uses.size() >= 4;
      if (local.empty() || !profitable ||
          !LIS->checkRegMaskInterference(range, preserved))
        continue;
      const Register entryValue = MRI->cloneVirtualRegister(reg);
      auto *copy = BuildMI(entry, std::next(lastAccess->getIterator()), lastAccess->getDebugLoc(),
                           tii.get(TargetOpcode::COPY), reg).addReg(entryValue).getInstr();
      LIS->InsertMachineInstrInMaps(*copy);
      for (auto *operand : local)
        operand->setReg(entryValue);
      MRI->clearKillFlags(entryValue);
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      LIS->createAndComputeVirtRegInterval(reg);
      LIS->createAndComputeVirtRegInterval(entryValue);
      VRM->grow();
      ++callLiveEntryPieces;
    }
  }

  void splitLocalCallLiveAddresses(MachineFunction &mf) {
    if (!mf.getFrameInfo().hasCalls() || mf.hasInlineAsm() || mf.hasEHFunclets() ||
        mf.getFunction().getSubprogram())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const unsigned count = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < count; ++i) {
      const Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg))
        continue;
      auto *definition = MRI->getUniqueVRegDef(reg);
      auto &range = LIS->getInterval(reg);
      if (!definition || !range.isSpillable() || range.hasSubRanges() ||
          definition->isPHI() || definition->isBundled() || definition->isImplicitDef() ||
          !LIS->getSlotIndexes()->hasIndex(*definition) ||
          MRI->getRegClass(reg)->getCopyCost() < 0 || tii.isTriviallyReMaterializable(*definition))
        continue;
      if (llvm::any_of(definition->operands(), [&](const MachineOperand &op) {
            return op.isReg() && op.getReg() == reg &&
                (op.isUse() || op.getSubReg() || op.isTied());
          }))
        continue;
      auto &block = *definition->getParent();
      const auto def = LIS->getInstructionIndex(*definition);
      const auto masks = LIS->getRegMaskSlotsInBlock(block.getNumber());
      const auto barrier = llvm::upper_bound(masks, def.getRegSlot());
      if (barrier == masks.end() || !range.liveAt(*barrier))
        continue;
      SmallVector<MachineOperand *, 16> beforeCall;
      SmallPtrSet<const MachineInstr *, 8> accesses;
      MachineInstr *last = nullptr;
      SlotIndex lastIndex;
      bool legal = true;
      for (auto &use : MRI->use_nodbg_operands(reg)) {
        auto *mi = use.getParent();
        if (mi->getParent() != &block)
          continue;
        if (!LIS->getSlotIndexes()->hasIndex(*mi)) {
          legal = false;
          break;
        }
        const auto index = LIS->getInstructionIndex(*mi);
        if (index <= def || index.getRegSlot() >= *barrier)
          continue;
        if (!use.readsReg() || use.isTied() || use.getSubReg() || mi->isBundled() ||
            mi->isTerminator()) {
          legal = false;
          break;
        }
        beforeCall.push_back(&use);
        if (mi->mayLoadOrStore())
          accesses.insert(mi);
        if (!last || lastIndex < index) {
          last = mi;
          lastIndex = index;
        }
      }
      if (!legal || accesses.size() < 3)
        continue;
      const Register local = MRI->cloneVirtualRegister(reg);
      auto *copy = BuildMI(block, std::next(last->getIterator()), last->getDebugLoc(),
                           tii.get(TargetOpcode::COPY), reg).addReg(local).getInstr();
      LIS->InsertMachineInstrInMaps(*copy);
      for (auto &op : definition->operands())
        if (op.isReg() && op.isDef() && op.getReg() == reg)
          op.setReg(local);
      for (auto *op : beforeCall)
        op->setReg(local);
      MRI->clearKillFlags(local);
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      LIS->createAndComputeVirtRegInterval(reg);
      LIS->createAndComputeVirtRegInterval(local);
      VRM->grow();
      ++localCallAddressPieces;
    }
  }

  struct LocalLoopValue {
    MachineInstr *definition = nullptr;
    MachineInstr *last = nullptr;
    SmallVector<MachineInstr *, 8> readers;
    double savedTraffic = 0;
  };

  LocalLoopValue findLocalLoopValue(MachineInstr &definition,
                                   double executions) const {
    if (definition.getNumDefs() != 1 || definition.isBundled() ||
        definition.isCall() || definition.isInlineAsm() ||
        definition.isMetaInstruction() || definition.isTerminator() ||
        !definition.getOperand(0).isReg() || definition.getOperand(0).getSubReg() ||
        definition.getOperand(0).isTied())
      return {};
    const Register value = definition.getOperand(0).getReg();
    if (!value.isVirtual() || !LIS->hasInterval(value) ||
        definition.readsWritesVirtualRegister(value).first)
      return {};
    const auto &range = LIS->getInterval(value);
    const auto *block = definition.getParent();
    if (!range.isSpillable() || LIS->isLiveInToMBB(range, block) ||
        LIS->intervalIsInOneMBB(range) || !LIS->isLiveOutOfMBB(range, block))
      return {};

    LocalLoopValue choice;
    choice.definition = choice.last = &definition;
    unsigned nonCopyReaders = 0;
    const auto defined = LIS->getInstructionIndex(definition);
    for (MachineInstr &use : MRI->reg_nodbg_instructions(value)) {
      if (use.getParent() != block || &use == &definition)
        continue;
      if (use.isCall() || use.isTerminator() || use.isInlineAsm() ||
          use.isBundled() || use.isMetaInstruction() ||
          LIS->getInstructionIndex(use) <= defined)
        return {};
      const auto access = use.readsWritesVirtualRegister(value);
      if (!access.first || access.second ||
          llvm::any_of(use.operands(), [&](const MachineOperand &operand) {
            return operand.isReg() && operand.getReg() == value &&
                   (operand.getSubReg() || operand.isTied() || operand.isUndef());
          }))
        return {};
      choice.readers.push_back(&use);
      nonCopyReaders += !use.isCopy();
      if (LIS->getInstructionIndex(*choice.last) < LIS->getInstructionIndex(use))
        choice.last = &use;
    }
    const auto &tii = *function->getSubtarget().getInstrInfo();
    if (nonCopyReaders < 2 || tii.isTriviallyReMaterializable(definition))
      return {};
    if (llvm::any_of(MRI->reg_operands(value), [](const MachineOperand &operand) {
          return operand.isDebug();
        }))
      return {};
    // The regional copy can still become a spill store. Only count the reads
    // it can replace, and charge one transfer at the boundary of the region.
    choice.savedTraffic = executions * (2.0 * nonCopyReaders - 1);
    return choice;
  }

  void isolateLocalLoopValue(const LocalLoopValue &choice) {
    auto &definition = *choice.definition;
    auto &block = *definition.getParent();
    const Register value = definition.getOperand(0).getReg();
    const Register local = MRI->createVirtualRegister(MRI->getRegClass(value));
    definition.getOperand(0).setReg(local);
    definition.getOperand(0).setIsDead(false);
    for (MachineInstr *mi : choice.readers)
      for (MachineOperand &operand : mi->operands())
        if (operand.isReg() && operand.getReg() == value) {
          operand.setReg(local);
          operand.setIsKill(false);
        }
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto *transfer = BuildMI(block, std::next(choice.last->getIterator()),
                             choice.last->getDebugLoc(), tii.get(TargetOpcode::COPY),
                             value)
                         .addReg(local)
                         .getInstr();
    LIS->InsertMachineInstrInMaps(*transfer);
    VRM->grow();
    LIS->removeInterval(value);
    LIS->createAndComputeVirtRegInterval(value);
    LIS->createAndComputeVirtRegInterval(local);
    Matrix->invalidateVirtRegs();
  }

  void splitHotLoopDefinitions(MachineFunction &mf) {
    const auto arch = archPolicyFor(mf.getTarget().getTargetTriple());
    if (!arch.x86 || !X86SplitHotLoopDefinitions)
      return;
    if (mf.getFunction().getSubprogram() || mf.hasInlineAsm() || mf.hasEHFunclets())
      return;
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    for (const MachineLoop *loop : loops.getLoopsInPreorder()) {
      if (loop->getNumBlocks() != 1)
        continue;
      auto *block = loop->getHeader();
      if (block->isEHPad())
        continue;
      const double executions = frequencies->getBlockFreqRelativeToEntryBlock(block);
      LocalLoopValue best;
      for (MachineInstr &mi : *block) {
        LocalLoopValue candidate = findLocalLoopValue(mi, executions);
        if (candidate.savedTraffic > best.savedTraffic)
          best = std::move(candidate);
      }
      if (best.definition)
        isolateLocalLoopValue(best);
    }
  }

  void splitHotLiveOutDefs(MachineFunction &mf) {
    if (mf.getFunction().getSubprogram() || mf.hasEHFunclets())
      return;
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    if (loops.empty())
      return;
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    const unsigned originalCount = MRI->getNumVirtRegs();
    for (unsigned i = 0; i < originalCount; ++i) {
      const Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg) || MRI->hasOneDef(reg) ||
          MRI->getRegClass(reg)->getCopyCost() < 0)
        continue;
      const auto &range = LIS->getInterval(reg);
      if (range.hasSubRanges())
        continue;
      MachineBasicBlock *region = nullptr;
      SmallVector<MachineOperand *, 8> accesses;
      double hottest = 8.0;
      for (auto &def : MRI->def_operands(reg)) {
        auto *instruction = def.getParent();
        auto *bb = instruction->getParent();
        const auto *loop = loops.getLoopFor(bb);
        if (!loop || bb->isEHPad() || instruction->isTerminator() ||
            tii.isPredicated(*instruction) || !LIS->getSlotIndexes()->hasIndex(*instruction) ||
            LIS->isLiveInToMBB(range, bb) ||
            !LIS->isLiveOutOfMBB(range, bb))
          continue;
        const double frequency = frequencies->getBlockFreqRelativeToEntryBlock(bb);
        if (frequency <= hottest)
          continue;
        const auto definition = LIS->getInstructionIndex(*instruction);
        SmallVector<MachineOperand *, 8> local;
        SmallPtrSet<MachineInstr *, 4> consumers;
        bool valid = true;
        for (auto &op : MRI->reg_operands(reg)) {
          auto &mi = *op.getParent();
          if (mi.getParent() != bb)
            continue;
          if (op.isDebug() || op.getSubReg() || op.isUndef() || op.isTied() ||
              mi.isBundled() || mi.isInlineAsm() || mi.isPHI() ||
              (op.isDef() && &op != &def) || !LIS->getSlotIndexes()->hasIndex(mi) ||
              (op.readsReg() && LIS->getInstructionIndex(mi) <= definition)) {
            valid = false;
            break;
          }
          local.push_back(&op);
          if (op.readsReg())
            consumers.insert(&mi);
        }
        if (valid && consumers.size() >= 2) {
          region = bb;
          accesses = std::move(local);
          hottest = frequency;
        }
      }
      if (!region)
        continue;
      const Register local = MRI->cloneVirtualRegister(reg);
      for (auto *op : accesses)
        op->setReg(local);
      MRI->clearKillFlags(local);
      MRI->clearKillFlags(reg);
      auto *copy = BuildMI(*region, region->getFirstTerminator(), DebugLoc(),
                           tii.get(TargetOpcode::COPY), reg).addReg(local).getInstr();
      LIS->InsertMachineInstrInMaps(*copy);
      LIS->removeInterval(reg);
      LIS->createAndComputeVirtRegInterval(reg);
      LIS->createAndComputeVirtRegInterval(local);
      VRM->grow();
      ++hotLiveOutPieces;
    }
  }

  // Both results require both inputs at nearly the same time. Plan this small
  // interference group from its definitions, and reuse its released registers
  // at the next group instead of scattering the intervals across the pool.
  void findSharedConsumers() {
    sharedConsumerRegisters.clear();
    if (!useThumbCosts || function->size() != 1)
      return;
    for (const auto &bb : *function) {
      Register previousA, previousB, previousResult;
      for (const auto &mi : bb) {
        if (mi.isMetaInstruction())
          continue;
        SmallVector<Register, 2> inputs;
        Register def;
        if (mi.getNumDefs() == 1 && !mi.mayLoadOrStore() && !mi.isCall() &&
            !mi.isInlineAsm() && !mi.isBundled() && !mi.hasUnmodeledSideEffects()) {
          if (mi.getOperand(0).isReg())
            def = mi.getOperand(0).getReg();
          for (const auto &op : mi.explicit_uses())
            if (op.isReg() && op.getReg().isVirtual() && op.readsReg())
              inputs.push_back(op.getReg());
        }
        if (!def.isVirtual() || inputs.size() != 2 || inputs[0] == inputs[1]) {
          previousResult = Register();
          continue;
        }
        if (inputs[1] < inputs[0])
          std::swap(inputs[0], inputs[1]);
        if (previousResult && previousA == inputs[0] && previousB == inputs[1] &&
            previousResult != previousA && previousResult != previousB)
          for (Register reg : {previousA, previousB, previousResult, def})
            sharedConsumerRegisters.insert(reg);

        previousA = inputs[0];
        previousB = inputs[1];
        previousResult = def;
      }
    }
  }
  bool hasSharedConsumers(Register reg) const {
    return !sharedConsumerRegisters.empty() &&
           sharedConsumerRegisters.contains(VRM->getOriginal(reg));
  }

  bool prefersThumbLocalOrder(Register reg) const {
    if (DebugThumbLocalOrder) {
      errs() << "  TLO fn=" << function->getName() << " reg=" << reg
             << " useThumb=" << useThumbCosts << " blocks=" << function->size()
             << " plans=" << gapPlan.NumPlans << " shared=" << hasSharedConsumers(reg)
             << "\n";
    }
    if (!useThumbCosts)
      return false;
    // A Thumb PUSH/POP word is a function-wide cost, so the ordering rule that
    // avoids opening a further callee-saved register applies to multi-block
    // bodies as well. `ThumbLocalOrderBlocks` keeps that widening switchable.
    if (function->size() > 1 && ThumbLocalOrderBlocks < 2)
      return false;
    return !gapPlan.NumPlans || hasSharedConsumers(reg);
  }

  void enqueueImpl(const LiveInterval *li) override {
    if (Arm64ReturnHomeWindows > 1 && arm64ReturnHomes.count(li->reg())) {
      pending.push({true, true, true, std::numeric_limits<double>::infinity(),
                    ~li->reg().id(), li});
      return;
    }
    if (deferredSpillReplans.contains(li->reg())) {
      pending.push({false, false, false, -1.0 / (1.0 + estimateDynamicSpillCost(li->reg())),
                    ~li->reg().id(), li});
      return;
    }
    if (useArm64Costs && arm64Deferred.contains(li->reg())) {
      double priority = -double(li->getSize());
      if (arm64PressureOrder == 2)
        priority = -1.0 / (1.0 + spillCost(*li));
      if (arm64PressureOrder == 3 && !li->empty())
        priority = -1.0 - double(li->beginIndex().getApproxInstrDistance(li->endIndex()));
      pending.push({false, false, false, priority, ~li->reg().id(), li});
      return;
    }
    if (prefersThumbLocalOrder(li->reg()) && !li->empty()) {
      const unsigned order = li->beginIndex().getApproxInstrDistance(
          LIS->getSlotIndexes()->getLastIndex());
      pending.push({false, false, false, double(order), ~li->reg().id(), li});
      return;
    }
    if (avrSpillOrder && li->isSpillable() &&
        function->getFrameInfo().hasCalls()) {
      const auto reg = li->reg();
      const auto *rc = MRI->getRegClass(reg);
      const auto homes = RegClassInfo->getOrder(rc);
      auto cost = estimateDynamicSpillCost(reg);
      if (avrSpillOrder == 2 || avrSpillOrder == 4)
        cost = normalizeSpillWeight(cost, li->getSize(), 0);
      BitVector callPreserved;
      const auto preserved = LIS->checkRegMaskInterference(*li, callPreserved)
          ? llvm::count_if(homes, [&](MCPhysReg home) { return callPreserved.test(home); })
          : homes.size();
      // Values without a call-preserved home will need splitting or spilling.
      // Give scarce but feasible values priority over equally expensive ranges.
      if (preserved)
        cost *= 1.0 + double(homes.size() - preserved) / homes.size();
      // A hint can still pick a home when the range is assigned. It need not
      // give the range priority over a more expensive occupant of that home.
      const bool hintFirst = avrSpillOrder <= 2 && VRM->hasKnownPreference(reg);
      pending.push({false, hintFirst, false, cost, ~reg.id(), li});
      return;
    }
    if ((useTargetQueue && localOrder) || useArm64Costs) {
      // Original ranges use LLVM 19's DefaultPriorityAdvisor ordering.
      // Respect target class precedence and local allocation direction.
      const Register reg = li->reg();
      const auto *rc = MRI->getRegClass(reg);
      const bool reverse = TRI->reverseLocalAssignment();
      const bool global = rc->GlobalPriority || li->empty() ||
          !LIS->intervalIsInOneMBB(*li) ||
          (!reverse && li->getSize() / SlotIndex::InstrDist >
                            2 * (*RegClassInfo).getNumAllocatableRegs(rc));
      auto *indexes = LIS->getSlotIndexes();
      unsigned length = li->getSize();
      if (!global)
        length = reverse
            ? indexes->getZeroIndex().getApproxInstrDistance(li->endIndex())
            : li->beginIndex().getApproxInstrDistance(indexes->getLastIndex());
      unsigned priority = std::min(length, 0x00ffffffU);
      double trafficPriority = 0.0;
      if (orderGlobalBySpillTraffic && !useArm64Costs && global) {
        // Target class and known physical constraints keep their precedence.
        // Within global ranges, a longer range can have fewer expensive uses.
        // `traffic/(1+traffic)` saturates within a few hundred executions, so
        // every hot range used to collapse onto the same priority and the
        // ordering degenerated back to the value id. Rank by the traffic
        // density instead, which is the quantity `spillCostNear` compares.
        const double traffic = estimateDynamicSpillCost(reg);
        const double density =
            normalizeSpillWeight(float(traffic), li->getSize(), 0);
        trafficPriority = 0x00ffffffU * (density / (1.0 + density));
        priority = 0;
      }
      if (TRI->regClassPriorityTrumpsGlobalness(*function))
        priority |= unsigned(rc->AllocationPriority) << 25 | unsigned(global) << 24;
      else
        priority |= unsigned(global) << 29 | unsigned(rc->AllocationPriority) << 24;
      const bool loopCarry = useArm64Costs && loopCarryCosts.contains(reg);
      const bool pointerCarry = useArm64Costs && Arm64LoopPointerPriority &&
                                arm64LoopPointerCosts.contains(reg);
      const bool hintCarry = loopCarry || pointerCarry;
      if (Arm64RecurrenceTrafficOrder && loopCarryCosts.contains(reg)) {
        const double traffic = spillCost(*li);
        // Keep the target's register-class priority. Within that class,
        // process the values whose repeated spills would cost more first.
        priority &= ~0x00ffffffU;
        trafficPriority = 0x00ffffffU * (traffic / (traffic + 1.0));
      }
      pending.push({false, VRM->hasKnownPreference(reg) || hintCarry, hintCarry,
                    priority + trafficPriority,
                    ~reg.id(), li});
      return;
    }
    if (localOrder) {
      // Reserve constrained/global homes first. Coloring the remaining local
      // values from their definitions lets target and COPY hints see the
      // registers of earlier operands. The flow plan still chooses dropped gaps.
      const auto *rc = MRI->getRegClass(li->reg());
      const bool global = rc->GlobalPriority || !LIS->intervalIsInOneMBB(*li) ||
                          li->getSize() / SlotIndex::InstrDist >
                              2 * (*RegClassInfo).getNumAllocatableRegs(rc);
      const unsigned order =
          global ? li->getSize() : li->beginIndex().getApproxInstrDistance(
                                       LIS->getSlotIndexes()->getLastIndex());
      pending.push({!li->isSpillable(), VRM->hasKnownPreference(li->reg()), global,
                    static_cast<float>(order), ~li->reg().id(), li});
      return;
    }
    pending.push({!li->isSpillable(),
                  UseCopyCost && MRI->getSimpleHint(li->reg()).isPhysical(),
                  bool(preferred.count(li->reg())), li->weight(),
                  li->reg().id(), li});
  }
  const LiveInterval *dequeue() override {
    if (pending.empty())
      return nullptr;
    auto *li = pending.top().range;
    pending.pop();
    return li;
  }
  Spiller &spiller() override { return *writer; }

  // The existing split edit can replace one instruction. Let InlineSpiller
  // handle target folds that need an additional register transfer.
  template <typename Address>
  MachineInstr *foldSingleInstruction(const TargetInstrInfo &tii,
                                     MachineInstr &instruction,
                                     ArrayRef<unsigned> operands,
                                     Address &&address) {
    MachineInstr *copy = nullptr;
    auto *folded = tii.foldMemoryOperand(instruction, operands, address, copy, LIS);
    if (!copy)
      return folded;
    if (folded)
      folded->eraseFromParent();
    copy->eraseFromParent();
    return nullptr;
  }


  bool LRE_CanEraseVirtReg(Register v) override {
    dynamicSpillCosts.erase(v);
    auto &li = LIS->getInterval(v);
    if (VRM->hasPhys(v)) {
      Matrix->unassign(li);
      return true;
    }
    li.clear(); // RegAllocBase still owns the queue entry.
    return false;
  }
  void LRE_WillShrinkVirtReg(Register v) override {
    dynamicSpillCosts.erase(v);
    if (VRM->hasPhys(v)) {
      auto &li = LIS->getInterval(v);
      Matrix->unassign(li);
      enqueue(&li);
    }
  }
  // Materialize only dropped keep-arcs from the block's capacity-constrained
  // Flow plan. Ordinary assignments which already fit need no stack traffic.
  bool realizeGapPlan(const LiveInterval &li, LiveRangeEdit &edit) {
    Register reg = li.reg();
    if (VRM->getOriginal(reg) != reg || !gapPlan.hasDrops(reg))
      return false;
    const auto *rc = MRI->getRegClass(reg);
    MachineBasicBlock *block = LIS->intervalIsInOneMBB(li);
    if (!block || li.hasSubRanges() || rc->getCopyCost() < 0 ||
        LIS->isLiveInToMBB(li, block) || LIS->isLiveOutOfMBB(li, block))
      return false;

    SmallVector<std::pair<SlotIndex, MachineInstr *>, 16> uses;
    for (const MachineOperand &op : MRI->reg_operands(reg))
      if (op.isDebug() || op.getSubReg() || op.isUndef())
        return false;
    for (auto &mi : MRI->reg_nodbg_instructions(reg)) {
      if (mi.getParent() != block || mi.isInlineAsm() || mi.isMetaInstruction() ||
          mi.isBundled() || mi.isPHI() || mi.isTerminator() || mi.isCall())
        return false;
      uses.emplace_back(LIS->getInstructionIndex(mi).getBaseIndex(), &mi);
    }
    llvm::sort(uses, [](const auto &a, const auto &b) { return a.first < b.first; });
    uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
    struct Cut { unsigned index; const VNInfo *value; };
    SmallVector<Cut, 8> cuts;
    for (unsigned i = 1; i < uses.size(); ++i) {
      SlotIndex left = uses[i-1].first, right = uses[i].first;
      if (!gapPlan.drops(reg, left, right))
        continue;
      // Another allocation may already have folded or replaced a use. Check
      // that the same LLVM value still spans these two planned endpoints.
      const VNInfo *v = li.getVNInfoAt(left.getDeadSlot());
      if (v && v == li.getVNInfoAt(right) &&
          uses[i].second->readsWritesVirtualRegister(reg).first)
        cuts.push_back({i, v});
    }
    if (cuts.empty())
      return false;

    const auto &tii = *function->getSubtarget().getInstrInfo();
    SourceLoad source;
    if (GapStableLoad || useThumbCosts)
      analyzeSourceLoad(li, edit, source);
    // A tied operation may later redefine the same virtual register. Only gaps
    // carrying the proven input value can recover from its original address.
    int slot = -1;
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    if (llvm::any_of(cuts, [&](const Cut &c) { return c.value != source.value; })) {
      Align alignment = TRI->getSpillAlign(*rc);
      if (!TRI->canRealignStack(*function))
        alignment = std::min(alignment, function->getSubtarget().getFrameLowering()->getStackAlign());
      slot = function->getFrameInfo().CreateSpillStackObject(TRI->getSpillSize(*rc), alignment);
    }
    bool deferDefinition = cuts.front().index == 1 && cuts.front().value == source.value;
    SlotIndex firstStore, lastRead;
    const VNInfo *saved = nullptr;
    unsigned begin = 0;
    // Identify target-emitted instructions via their predecessor anchor. AVR
    // and other targets may emit more than one instruction per stack access.
    auto rename = [&](unsigned from, unsigned to, Register replacement) {
      for (unsigned j = from; j < to; ++j)
        for (auto &op : uses[j].second->operands())
          if (op.isReg() && op.getReg() == reg)
            op.setReg(replacement);
    };
    for (unsigned g = 0; g <= cuts.size(); ++g) {
      unsigned end = g < cuts.size() ? cuts[g].index : uses.size();
      auto *first = uses[begin].second;
      if (!g && deferDefinition) {
        begin = end;
        continue;
      }
      bool fromSource = g && cuts[g - 1].value == source.value;
      sourceReloads += fromSource;
      if (g && end == begin + 1) {
        SmallVector<unsigned, 4> ops;
        auto rw = first->readsWritesVirtualRegister(reg, &ops);
        if (rw.first && !rw.second &&
            (!fromSource || source.definition->canFoldAsLoad())) {
          auto *folded = fromSource
              ? foldSingleInstruction(tii, *first, ops, *source.definition)
              : foldSingleInstruction(tii, *first, ops, slot);
          if (folded) {
            auto idx = LIS->ReplaceMachineInstrInMaps(*first, *folded).getDeadSlot();
            if (!fromSource)
              lastRead = idx;
            first->eraseFromParent();
            // A pure use left the saved value unchanged for the next gap.
            begin = end;
            continue;
          }
        }
      }
      Register piece = edit.create();
      rename(begin, end, piece);
      if (fromSource) {
        auto *load = function->CloneMachineInstr(source.definition);
        load->getOperand(0).setReg(piece);
        for (auto &op : load->operands())
          if (op.isReg() && op.isUse())
            op.setIsKill(false);
        block->insert(first->getIterator(), load);
        LIS->InsertMachineInstrInMaps(*load);
      } else if (g) {
        auto insertion = first->getIterator();
        auto previous = std::prev(insertion); // A left endpoint exists in this block.
        tii.loadRegFromStackSlot(*block, insertion, piece, slot, rc, Register());
        LIS->InsertMachineInstrRangeInMaps(std::next(previous), insertion);
        lastRead = LIS->getInstructionIndex(*std::prev(insertion)).getDeadSlot();
      }
      if (g < cuts.size() && cuts[g].value != source.value && saved != cuts[g].value) {
        auto previous = uses[end-1].second->getIterator();
        auto insertion = std::next(previous);
        // The newly added store extends the defining operand's lifetime.
        for (auto &op : previous->operands()) {
          if (op.isReg() && op.getReg() == piece) {
            if (op.isUse()) op.setIsKill(false);
            if (op.isDef()) op.setIsDead(false);
          }
        }
        tii.storeRegToStackSlot(*block, insertion, piece, true, slot, rc, Register());
        LIS->InsertMachineInstrRangeInMaps(std::next(previous), insertion);
        if (!firstStore.isValid())
          firstStore = LIS->getInstructionIndex(*std::next(previous)).getRegSlot();
        saved = cuts[g].value;
      }
      begin = end;
    }
    // Conservatively reserve the stack home through its last (possibly folded)
    // reload so stack-slot coloring cannot overlap it with another live value.
    if (slot >= 0) {
      auto &stackRange = stacks.getOrCreateInterval(slot, rc);
      auto *stackValue = stackRange.getNextValue(SlotIndex(), stacks.getVNInfoAllocator());
      stackRange.addSegment(LiveRange::Segment(firstStore, lastRead, stackValue));
    }
    if (deferDefinition) {
      source.definition->getOperand(0).setIsDead(true);
      DeadRemats.insert(source.definition);
    }
    edit.calculateRegClassAndHint(*function, *weights);
    getAnalysis<LiveDebugVariablesWrapperLegacy>().getLDV().splitRegister(reg, edit.regs(), *LIS);
    gapSplits += cuts.size();
    return true;
  }

  struct SourceLoad {
    MachineInstr *definition = nullptr;
    const VNInfo *value = nullptr;
    SmallVector<MachineInstr *, 16> users;
    SmallVector<MachineInstr *, 16> later;
    bool needsRest = false;
  };

  // A reloaded source can serve a tight group of uses with one memory read.
  // Otherwise the general eviction heuristic may refetch it once per use.
  bool groupedThumbInput(const MachineInstr &def, const SourceLoad &source) const {
    if (!useThumbCosts || source.users.size() < 2 || source.needsRest)
      return false;
    auto &tii = *function->getSubtarget().getInstrInfo();
    StringRef op = tii.getName(def.getOpcode());
    if (!(op == "t2LDRi12" || op == "t2LDRBi12" || op == "t2LDRHi12") ||
        tii.isPredicated(def) || !def.getOperand(1).isReg() ||
        !def.getOperand(1).getReg().isVirtual() || !def.getOperand(2).isImm())
      return false;
    auto first = LIS->getInstructionIndex(*source.users.front());
    auto last = first;
    for (const auto *use : source.users) {
      SlotIndex idx = LIS->getInstructionIndex(*use);
      first = std::min(first, idx);
      last = std::max(last, idx);
    }
    // Check that a single reread can feed an uninterrupted group of consumers.
    for (auto it = LIS->getInstructionFromIndex(first)->getIterator();; ++it) {
      if (!it->isMetaInstruction() && !llvm::is_contained(source.users, &*it))
        return false;
      if (&*it == LIS->getInstructionFromIndex(last))
        return true;
    }
  }

  bool analyzeSourceLoad(const LiveInterval &li, LiveRangeEdit &edit,
                         SourceLoad &source) {
    Register r = li.reg();
    if (VRM->getOriginal(r) != r || li.hasSubRanges() ||
        function->getFunction().getSubprogram())
      return false;
    auto *def = LIS->getInstructionFromIndex(li.beginIndex());
    auto *block = LIS->intervalIsInOneMBB(li);
    if (!def || !block || def->getParent() != block ||
        (!useThumbCosts && !def->canFoldAsLoad()) || !def->mayLoad() || def->mayStore() || def->isBundled() ||
        def->hasUnmodeledSideEffects() || def->memoperands_empty() ||
        def->hasOrderedMemoryRef() || def->getNumDefs() != 1 ||
        !def->getOperand(0).isReg() || def->getOperand(0).getReg() != r ||
        def->getOperand(0).getSubReg())
      return false;
    const auto &frame = function->getFrameInfo();
    const auto isSpillSlot = [&](int index) {
      return index >= 0 && frame.isSpillSlotObjectIndex(index);
    };
    // A compiler spill slot has its own recorded lifetime. Copying a load
    // from it outside that lifetime cannot be treated like rereading an input.
    for (const auto &op : def->operands())
      if (op.isFI() && isSpillSlot(op.getIndex()))
        return false;
    for (auto *mem : def->memoperands())
      if (!mem->isLoad() || mem->isStore() || mem->isAtomic() ||
          mem->isVolatile())
        return false;
      else if (const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue())) {
        if (isSpillSlot(fixed->getFrameIndex()))
          return false;
      }
    for (const auto &mo : def->operands())
      if (mo.isReg() && mo.isDef() && mo.getReg() != r)
        return false;
    // Only operands reading the original loaded value can be folded. Later
    // tied arithmetic definitions may reuse its virtual register number.
    for (const auto &mo : MRI->reg_operands(r))
      if (mo.isDebug() || mo.getSubReg() || mo.isUndef())
        return false;
    auto original = LIS->getInstructionIndex(*def);
    const VNInfo *initial = li.getVNInfoAt(original.getRegSlot());
    if (!initial)
      return false;
    SlotIndex last = original;
    for (auto &mi : MRI->reg_nodbg_instructions(r)) {
      if (&mi == def)
        continue;
      if (mi.getParent() != block || mi.isInlineAsm() ||
          mi.isMetaInstruction() || mi.isBundled() || mi.isTerminator() ||
          mi.isCall())
        return false;
      auto idx = LIS->getInstructionIndex(mi);
      if (idx <= original)
        return false;
      auto access = mi.readsWritesVirtualRegister(r);
      if (!access.first || li.getVNInfoAt(idx) != initial) {
        source.later.push_back(&mi);
        source.needsRest = true;
        continue;
      }
      source.needsRest |= access.second;
      if (!VirtRegAuxInfo::allUsesAvailableAt(def, idx, *LIS, *MRI,
                                               *function->getSubtarget().getInstrInfo()))
        return false;
      last = std::max(last, idx);
      source.users.push_back(&mi);
    }
    if (source.users.empty() || (useThumbCosts && !groupedThumbInput(*def, source)))
      return false;
    // Prove the address still has the same value at each read (checked
    // above), and that no possible memory clobber crosses the reload.
    auto *aa = &getAnalysis<AAResultsWrapperPass>().getAAResults();
    for (auto it = std::next(def->getIterator());; ++it) {
      if (it->isDebugInstr())
        continue;
      if (it->isMetaInstruction() || it->isCall() || it->isInlineAsm() ||
          it->hasUnmodeledSideEffects() || it->hasOrderedMemoryRef() ||
          (it->mayStore() && it->mayAlias(aa, *def, true)))
        return false;
      if (LIS->getInstructionIndex(*it) == last)
        break;
    }
    source.definition = def;
    source.value = initial;
    return true;
  }

  bool rematerializeLocalLoad(const LiveInterval &li, LiveRangeEdit &edit) {
    SourceLoad source;
    if (!analyzeSourceLoad(li, edit, source))
      return false;
    auto *def = source.definition;
    auto *block = def->getParent();
    Register r = li.reg();
    const auto *tii = function->getSubtarget().getInstrInfo();
    Register rest;
    if (source.needsRest)
      rest = edit.create();
    for (auto *mi : source.later)
      for (auto &op : mi->operands())
        if (op.isReg() && op.getReg() == r)
          op.setReg(rest);
    for (auto *mi : source.users) {
      SmallVector<unsigned, 4> indices;
      bool updates = mi->readsWritesVirtualRegister(r, &indices).second;
      if (auto *fold = updates
                           ? nullptr
                           : foldSingleInstruction(*tii, *mi, indices, *def)) {
        LIS->ReplaceMachineInstrInMaps(*mi, *fold);
        mi->eraseFromParent();
      } else {
        Register fresh = updates ? rest : edit.create();
        auto *copy = function->CloneMachineInstr(def);
        copy->getOperand(0).setReg(fresh);
        for (auto &mo : copy->operands())
          if (mo.isReg() && mo.isUse())
            mo.setIsKill(false);
        block->insert(mi->getIterator(), copy);
        LIS->InsertMachineInstrInMaps(*copy);
        for (auto &op : mi->operands())
          if (op.isReg() && op.getReg() == r)
            op.setReg(fresh);
      }
    }
    edit.calculateRegClassAndHint(*function, *weights);
    getAnalysis<LiveDebugVariablesWrapperLegacy>().getLDV().splitRegister(r, edit.regs(), *LIS);
    def->getOperand(0).setIsDead(true);
    DeadRemats.insert(def);
    ++stableLoads;
    return true;
  }

  bool canKeepArm64Reload(const LiveInterval &original, const MachineInstr &first,
                         const MachineInstr &last) {
    const auto begin = LIS->getInstructionIndex(first).getBaseIndex();
    const auto end = LIS->getInstructionIndex(last).getRegSlot();
    LiveInterval probe(original.reg(), 0);
    probe.addSegment({begin, end, probe.getNextValue(begin, LIS->getVNInfoAllocator())});
    Matrix->invalidateVirtRegs();
    const bool fits = llvm::any_of((*RegClassInfo).getOrder(MRI->getRegClass(original.reg())),
                                   [&](MCRegister phys) {
      return permitsArm64Register(phys) && !firstArm64SaveCost(phys) &&
             Matrix->checkInterference(probe, phys) == LiveRegMatrix::IK_Free;
    });
    Matrix->invalidateVirtRegs();
    return fits;
  }

  bool groupArm64Spill(const LiveInterval &li, LiveRangeEdit &edit) {
    const Register r = li.reg();
    if (li.hasSubRanges() || !MRI->hasOneDef(r) ||
        VRM->getOriginal(r) != r || function->getFunction().getSubprogram())
      return false;
    MachineInstr *def = MRI->getUniqueVRegDef(r);
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto *rc = MRI->getRegClass(r);
    if (!def || def->isBundled() || def->isTerminator() ||
        !def->mayLoad() || def->mayStore() || TRI->getSpillSize(*rc) > 8 ||
        tii.isTriviallyReMaterializable(*def) ||
        LIS->intervalIsInOneMBB(li))
      return false;
    if (!groupArm64ReloadCost &&
        (!def->getOperand(0).isReg() || def->getOperand(0).getReg() != r))
      return false;
    for (const auto &operand : MRI->reg_operands(r))
      if (operand.isDebug() || operand.isUndef() || operand.getSubReg() ||
          operand.isTied())
        return false;

    SmallVector<MachineInstr *, 8> uses;
    for (auto &mi : MRI->use_nodbg_instructions(r)) {
      if (mi.isBundled() || mi.isMetaInstruction() || mi.isPHI() ||
          mi.isInlineAsm() || mi.isCall() || mi.isTerminator())
        return false;
      uses.push_back(&mi);
    }
    llvm::sort(uses, [&](const auto *a, const auto *b) {
      return LIS->getInstructionIndex(*a) < LIS->getInstructionIndex(*b);
    });
    uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
    if (uses.size() < 2)
      return false;

    SmallVector<unsigned, 8> groupEnd;
    const auto &model = function->getSubtarget().getSchedModel();
    const unsigned window = std::max(4u, unsigned(model.LoadLatency * model.IssueWidth));
    const auto canShare = [&](const MachineInstr &first, const MachineInstr &last) {
      if (groupArm64ReloadCost)
        return closeArm64Reloads(first, last) && canKeepArm64Reload(li, first, last);
      return first.getParent() == last.getParent() &&
             LIS->getInstructionIndex(first).getApproxInstrDistance(
                 LIS->getInstructionIndex(last)) <= int(window);
    };
    for (unsigned i = 0; i < uses.size();) {
      unsigned end = i + 1;
      while (end < uses.size() && canShare(*uses[i], *uses[end]))
        ++end;
      groupEnd.push_back(end);
      i = end;
    }
    if (groupEnd.size() == uses.size())
      return false;

    Align alignment = TRI->getSpillAlign(*rc);
    if (!TRI->canRealignStack(*function))
      alignment = std::min(alignment, function->getSubtarget().getFrameLowering()->getStackAlign());
    int slot = function->getFrameInfo().CreateSpillStackObject(TRI->getSpillSize(*rc), alignment);
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    auto &range = stacks.getOrCreateInterval(slot, rc);
    range.addSegment({li.beginIndex(), li.endIndex(),
                      range.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});

    Register stored = edit.create();
    for (auto &operand : def->all_defs())
      if (operand.getReg() == r)
        operand.setReg(stored);
    auto defIt = def->getIterator();
    auto after = std::next(defIt);
    tii.storeRegToStackSlot(*def->getParent(), after, stored, true, slot, rc, Register());
    LIS->InsertMachineInstrRangeInMaps(std::next(defIt), after);
    unsigned begin = 0;
    for (unsigned end : groupEnd) {
      Register piece = edit.create();
      auto *first = uses[begin];
      auto where = first->getIterator();
      auto &block = *first->getParent();
      auto predecessor = where == block.begin() ? block.end() : std::prev(where);
      tii.loadRegFromStackSlot(block, where, piece, slot, rc, Register());
      LIS->InsertMachineInstrRangeInMaps(
          predecessor == block.end() ? block.begin() : std::next(predecessor), where);
      for (; begin < end; ++begin)
        for (auto &operand : uses[begin]->operands())
          if (operand.isReg() && operand.isUse() && operand.getReg() == r) {
            operand.setReg(piece);
            operand.setIsKill(false);
          }
    }
    edit.calculateRegClassAndHint(*function, *weights);
    getAnalysis<LiveDebugVariablesWrapperLegacy>().getLDV().splitRegister(r, edit.regs(), *LIS);
    spillProducts.insert(edit.regs().begin(), edit.regs().end());
    arm64GroupedReloads += uses.size() - groupEnd.size();
    return true;
  }

  int createReplannedSlot(const LiveInterval &li, const TargetRegisterClass &rc) {
    Align alignment = TRI->getSpillAlign(rc);
    if (!TRI->canRealignStack(*function))
      alignment = std::min(alignment, function->getSubtarget().getFrameLowering()->getStackAlign());
    int slot = function->getFrameInfo().CreateSpillStackObject(TRI->getSpillSize(rc), alignment);
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    auto &stack = stacks.getOrCreateInterval(slot, &rc);
    stack.addSegment({li.beginIndex(), li.endIndex(),
                      stack.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
    return slot;
  }

  bool foldReplannedUse(MachineInstr &mi, Register reg, int slot, bool liveOut = false) {
    if (!FoldIsolatedReplans || DeadRemats.contains(&mi))
      return false;
    SmallVector<unsigned, 4> operands;
    const auto [reads, writes] = mi.readsWritesVirtualRegister(reg, &operands);
    if (writes ? (!liveOut || !FoldReplannedDefinitions) : !reads)
      return false;
    if (llvm::any_of(operands, [&](unsigned i) {
          const auto &op = mi.getOperand(i);
          return op.isImplicit() || op.getSubReg() || op.isUndef();
        }))
      return false;
    llvm::erase_if(operands, [&](unsigned i) { return mi.isRegTiedToDefOperand(i); });
    if (operands.empty())
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto *replacement = foldSingleInstruction(tii, mi, operands, slot);
    if (!replacement)
      return false;
    bool slotRead = false, slotWrite = false;
    for (const auto *memory : replacement->memoperands()) {
      const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(memory->getPseudoValue());
      if (fixed && fixed->getFrameIndex() == slot) {
        slotRead |= memory->isLoad();
        slotWrite |= memory->isStore();
      }
    }
    if (reads != slotRead || writes != slotWrite ||
        llvm::any_of(replacement->operands(), [&](const auto &op) {
          return op.isReg() && op.getReg() == reg;
        })) {
      replacement->eraseFromParent();
      return false;
    }
    // A memory form can drop a dead physical definition, such as EFLAGS
    // when a zeroing pseudo becomes a store. Keep the regunit ranges in sync.
    SmallVector<MCRegister, 2> deadDefs;
    for (const auto &op : mi.operands()) {
      if (!op.isReg() || !op.isDef() || !op.getReg().isPhysical() ||
          MRI->isReserved(op.getReg()))
        continue;
      const auto phys = op.getReg().asMCReg();
      if (AnalyzePhysRegInBundle(*replacement, phys, TRI).FullyDefined)
        continue;
      if (!op.isDead()) {
        replacement->eraseFromParent();
        return false;
      }
      deadDefs.push_back(phys);
    }
    const auto definition = LIS->getInstructionIndex(mi).getRegSlot();
    for (auto phys : deadDefs)
      LIS->removePhysRegDefAt(phys, definition);
    LIS->ReplaceMachineInstrInMaps(mi, *replacement);
    mi.eraseFromParent();
    return true;
  }

  void appendSpillWindow(const MachineBasicBlock &entry, const MachineBasicBlock &block,
                         SlotIndex start, SlotIndex finish, const MachineDominatorTree &dom,
                         SmallVectorImpl<std::pair<SlotIndex, SlotIndex>> &live) {
    if (&block == &entry) {
      live.emplace_back(start, finish);
      return;
    }
    // The entry defines the resident value. Follow all backwards paths
    // through the uses, including loop backedges, up to that definition.
    live.emplace_back(start, LIS->getMBBEndIdx(&entry));
    live.emplace_back(LIS->getMBBStartIdx(&block), finish);
    SmallVector<const MachineBasicBlock *, 8> pendingBlocks(block.predecessors());
    SmallSet<const MachineBasicBlock *, 16> visited;
    while (!pendingBlocks.empty()) {
      const auto *pred = pendingBlocks.pop_back_val();
      if (pred == &entry || !dom.isReachableFromEntry(pred) ||
          !visited.insert(pred).second)
        continue;
      live.emplace_back(LIS->getMBBStartIdx(pred), LIS->getMBBEndIdx(pred));
      pendingBlocks.append(pred->pred_begin(), pred->pred_end());
    }
  }

  bool replanBlockVersions(const LiveInterval &li, ArrayRef<MCPhysReg> order,
                           SmallVectorImpl<Register> &pieces,
                           double maxTraffic = std::numeric_limits<double>::infinity()) {
    const Register reg = li.reg();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &rc = *MRI->getRegClass(reg);
    const bool canGroupBytes = groupAVRByteUpdates && TRI->getSpillSize(rc) == 2;
    const bool partialRange = li.hasSubRanges();
    if (order.empty() || (partialRange && (!canGroupBytes || !KeepVersionRemainder)) || !li.isSpillable() ||
        VRM->getOriginal(reg) != reg || spillProducts.contains(reg) ||
        MRI->hasOneDef(reg) || rc.getCopyCost() < 0 || function->getFunction().getSubprogram())
      return false;
    bool hasByteUpdates = false;
    for (const auto &op : MRI->reg_operands(reg)) {
      if (op.isDebug() || (op.getSubReg() && !canGroupBytes) || op.isUndef() ||
          (op.isDef() && op.isEarlyClobber()))
        return false;
      hasByteUpdates |= op.getSubReg() != 0;
    }
    const auto wholeWord = [&](SlotIndex index) {
      if (!partialRange)
        return true;
      LaneBitmask live = LaneBitmask::getNone();
      for (const auto &lane : li.subranges())
        if (lane.liveAt(index))
          live |= lane.LaneMask;
      return live == MRI->getMaxLaneMaskForVReg(reg);
    };

    struct Access {
      MachineInstr *mi;
      SlotIndex index;
      const VNInfo *incoming;
      const VNInfo *outgoing;
      bool writes;

      bool storesNewValue() const { return writes && outgoing; }
    };
    SmallVector<Access, 24> accesses;
    for (auto &mi : MRI->reg_nodbg_instructions(reg)) {
      if (mi.isBundled() || mi.isMetaInstruction() || mi.isPHI() || mi.isInlineAsm() ||
          mi.isTerminator() || mi.isCall() || tii.isPredicated(mi) ||
          !LIS->getSlotIndexes()->hasIndex(mi))
        return false;
      const auto index = LIS->getInstructionIndex(mi);
      auto [read, write] = mi.readsWritesVirtualRegister(reg);
      // A byte definition keeps the other byte from the incoming word.
      // A promoted window needs that whole word at its first such edit.
      if (hasByteUpdates && write &&
          llvm::any_of(mi.operands(), [&](const auto &op) {
            return op.isReg() && op.getReg() == reg && op.isDef() && op.getSubReg();
          }))
        read = true;
      const VNInfo *incoming = read ? li.getVNInfoAt(index.getBaseIndex()) : nullptr;
      if (read && !incoming)
        return false;
      accesses.push_back({&mi, index, incoming, li.getVNInfoAt(index.getDeadSlot()), write});
    }
    llvm::sort(accesses, [](const Access &a, const Access &b) { return a.index < b.index; });
    accesses.erase(std::unique(accesses.begin(), accesses.end(),
        [](const Access &a, const Access &b) { return a.mi == b.mi; }), accesses.end());

    std::vector<project_flow::GapArc> arcs;
    SmallVector<MCRegister, 32> homes;
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto [reloadCost, storeCost] = spillTransferCosts(reg);
    const unsigned calleeSave = priceAVRSpillBytes ? reloadCost + storeCost : 3;
    const auto frequency = [&](const MachineBasicBlock *block) {
      return std::int64_t(std::clamp(
          1024.0 * frequencies->getBlockFreqRelativeToEntryBlock(block), 1.0, 1.0e9));
    };
    for (unsigned begin = 0; begin + 1 < accesses.size(); ++begin) {
      const auto &first = accesses[begin];
      if (first.incoming && !wholeWord(first.index.getBaseIndex()))
        continue;
      const auto *block = first.mi->getParent();
      const auto start = first.incoming ? first.index.getBaseIndex().getPrevSlot()
                                        : first.index.getRegSlot();
      const auto entryFrequency = frequency(block);
      SmallVector<MCPhysReg, 32> available(order);
      unsigned stores = first.storesNewValue();
      const Access *definition = first.writes ? &first : nullptr;
      std::int64_t savedReads = 0;
      for (unsigned end = begin + 1; end < accesses.size(); ++end) {
        const auto &last = accesses[end];
        const auto &previous = accesses[end - 1];
        const auto *lastBlock = last.mi->getParent();
        const bool crosses = lastBlock != block;
        const auto *reaches = crosses && !previous.writes ? previous.incoming : previous.outgoing;
        if (!last.incoming || last.incoming != reaches ||
            (crosses && (hasByteUpdates || !ReplanVersionRegions || last.writes ||
                         !dom.dominates(block, lastBlock))))
          break;
        SmallVector<std::pair<SlotIndex, SlotIndex>, 8> live;
        appendSpillWindow(*block, *lastBlock, start, last.index.getDeadSlot(), dom, live);
        llvm::erase_if(available, [&](MCRegister home) {
          return llvm::any_of(live, [&](const auto &segment) {
            return segment.first < segment.second &&
                   Matrix->checkInterference(segment.first, segment.second, home);
          });
        });
        if (available.empty())
          break;
        stores += last.storesNewValue();
        if (last.writes)
          definition = &last;
        savedReads += (reloadCost + branchFlagReloadCost(*last.mi)) *
                      (crosses ? frequency(lastBlock) : entryFrequency);
        const bool leavesValue = definition && (crosses ? definition->outgoing : last.outgoing);
        if (leavesValue && !wholeWord(last.index.getDeadSlot()))
          continue;
        const auto savedStores = storeCost * entryFrequency * (stores - unsigned(leavesValue));
        MCRegister home;
        std::int64_t best = 0;
        for (MCRegister candidate : available) {
          const auto csr = RegClassInfo->getLastCalleeSavedAlias(candidate);
          const bool opens = csr && !Matrix->isPhysRegUsed(csr) && !MRI->isPhysRegModified(csr);
          const auto saving = savedReads + savedStores - (opens ? calleeSave * 1024 : 0);
          if (saving > best) {
            best = saving;
            home = candidate;
          }
        }
        if (home && (begin || end + 1 != accesses.size())) {
          homes.push_back(home);
          arcs.push_back({begin, end + 1, best});
        }
      }
    }
    if (arcs.empty())
      return false;
    const auto plan = project_flow::solveGaps(1, std::vector<unsigned>(accesses.size()), arcs);
    if (!plan.feasible || !plan.savedCost)
      return false;
    if (std::isfinite(maxTraffic)) {
      double traffic = 0.0;
      for (const auto &access : accesses) {
        const double frequency = frequencies->getBlockFreqRelativeToEntryBlock(access.mi->getParent());
        traffic += frequency * ((reloadCost + branchFlagReloadCost(*access.mi)) *
                                     unsigned(bool(access.incoming)) +
                               storeCost * unsigned(access.storesNewValue()));
      }
      if (traffic - double(plan.savedCost) / 1024.0 >= maxTraffic)
        return false;
    }
    std::vector<unsigned> chosen(accesses.size(), arcs.size());
    for (unsigned i = 0; i < arcs.size(); ++i)
      if (plan.keep[i])
        chosen[arcs[i].begin] = i;

    // When creating a private slot, every path writes its latest definition
    // to the same home before later groups read it, including PHI inputs.
    const int slot = KeepVersionRemainder ? -1 : createReplannedSlot(li, rc);
    for (unsigned begin = 0; begin < accesses.size();) {
      const unsigned id = chosen[begin];
      const bool grouped = id != arcs.size();
      const unsigned end = grouped ? arcs[id].end : begin + 1;
      if (KeepVersionRemainder && !grouped) {
        begin = end;
        continue;
      }
      auto &first = *accesses[begin].mi;
      if (!grouped && foldReplannedUse(first, reg, slot, accesses[begin].storesNewValue())) {
        begin = end;
        continue;
      }
      auto &last = *accesses[end - 1].mi;
      auto &block = *first.getParent();
      const Register part = MRI->cloneVirtualRegister(reg);
      VRM->grow();
      const Access *definition = nullptr;
      for (unsigned i = begin; i < end; ++i) {
        if (accesses[i].writes)
          definition = &accesses[i];
        for (auto &op : accesses[i].mi->operands()) {
          if (!op.isReg() || op.getReg() != reg)
            continue;
          op.setReg(part);
          if (op.isUse())
            op.setIsKill(false);
        }
      }
      if (accesses[begin].incoming) {
        auto where = first.getIterator();
        auto previous = where == block.begin() ? block.end() : std::prev(where);
        if (KeepVersionRemainder)
          BuildMI(block, where, first.getDebugLoc(), tii.get(TargetOpcode::COPY), part)
              .addReg(reg);
        else
          tii.loadRegFromStackSlot(block, where, part, slot, &rc, Register());
        LIS->InsertMachineInstrRangeInMaps(
            previous == block.end() ? block.begin() : std::next(previous), where);
      }
      // A use on one arm need not execute. Publish any outgoing definition
      // in its own block when the window also covers another block.
      const bool crosses = last.getParent() != &block;
      if (definition && (crosses ? definition->outgoing : accesses[end - 1].outgoing)) {
        auto &save = crosses ? *definition->mi : last;
        auto where = std::next(save.getIterator());
        if (KeepVersionRemainder)
          BuildMI(block, where, save.getDebugLoc(), tii.get(TargetOpcode::COPY), reg)
              .addReg(part);
        else
          tii.storeRegToStackSlot(block, where, part, true, slot, &rc, Register());
        LIS->InsertMachineInstrRangeInMaps(std::next(save.getIterator()), where);
      }
      auto &range = LIS->createAndComputeVirtRegInterval(part);
      weights->calculateSpillWeightAndHint(range);
      spillProducts.insert(part);
      Matrix->invalidateVirtRegs();
      if (grouped && Matrix->checkInterference(range, homes[id]) == LiveRegMatrix::IK_Free) {
        Matrix->assign(range, homes[id]);
        ++replannedVersionGroups;
        replannedVersionRegions += crosses;
      } else {
        if (grouped)
          preferred[part] = homes[id];
        pieces.push_back(part);
      }
      begin = end;
    }
    LIS->removeInterval(reg);
    if (KeepVersionRemainder && !MRI->reg_nodbg_empty(reg)) {
      MRI->clearKillFlags(reg);
      auto &rest = LIS->createAndComputeVirtRegInterval(reg);
      SmallVector<LiveInterval *, 4> components;
      LIS->splitSeparateComponents(rest, components);
      components.push_back(&rest);
      VRM->grow();
      for (auto *component : components) {
        weights->calculateSpillWeightAndHint(*component);
        spillProducts.insert(component->reg());
        pieces.push_back(component->reg());
      }
    }
    dynamicSpillCosts.clear();
    return true;
  }

  bool isArm64VectorImmediate(Register reg, const MachineInstr *definition) const {
    if (!useArm64Costs || !Arm64VectorConstantWindows || !permitsArm64RestorePlan() ||
        !definition ||
        TRI->getSpillSize(*MRI->getRegClass(reg)) != 16 ||
        definition->getNumExplicitDefs() != 1 || !definition->getNumExplicitOperands() ||
        definition->getNumOperands() != definition->getNumExplicitOperands() ||
        !definition->getOperand(0).isReg() || definition->getOperand(0).getReg() != reg ||
        definition->getOperand(0).getSubReg() ||
        !StringRef(function->getSubtarget().getInstrInfo()->getName(definition->getOpcode()))
             .starts_with("MOVI"))
      return false;
    return llvm::all_of(definition->explicit_uses(),
                        [](const MachineOperand &op) { return op.isImm(); });
  }

  bool replanArm64GlobalAddresses() const {
    return Arm64AddressRematWindows &&
           (!Arm64LoopPointerRematScope || !arm64LoopPointerCosts.empty());
  }

  bool replanSpillWindows(const LiveInterval &li, ArrayRef<MCPhysReg> order,
                          SmallVectorImpl<Register> &pieces,
                          double maxTraffic = std::numeric_limits<double>::infinity()) {
    const Register reg = li.reg();
    const bool allowNarrowReads = useArm64Costs && Arm64ReplanNarrowReads;
    if (order.empty() || (li.hasSubRanges() && !allowNarrowReads) || VRM->getOriginal(reg) != reg ||
        spillProducts.contains(reg) || !MRI->hasOneDef(reg) ||
        function->getFunction().getSubprogram())
      return false;
    auto *definition = MRI->getUniqueVRegDef(reg);
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto *rc = MRI->getRegClass(reg);
    // A Thumb symbolic address is a two-instruction rematerialization whose
    // cost is identical everywhere it appears. Treating each use as an
    // independent materialization therefore invents clones the value never
    // needed: the whole point of the single-unit formulation is that a group
    // of uses shares one home. The arm64 path already groups, so Thumb only
    // has to supply the same cost inputs.
    const bool thumbAddress = priceAddressWindows() && groupedAddressRemat(reg);
    const unsigned addressCost = thumbAddress
        ? 2
        : (replanArm64GlobalAddresses() ? arm64AddressInstructions(reg, definition) : 0);
    const bool constant = addressCost || isArm64VectorImmediate(reg, definition);
    const unsigned rematCost = thumbAddress
        ? 2
        : (addressCost ? std::max(addressCost, arm64AddressAccessCost(reg, definition)) : 1);
    // Thumb addresses are priced as one grouped home across the whole access
    // timeline, so a window may extend into blocks the definition dominates.
    // Only fall back to single-block windows when the caller has not asked for
    // cross-block regions.
    const bool localOnly =
        constant && !(thumbAddress && ReplanSpillRegions) &&
        (thumbAddress || !addressCost || Arm64AddressRematWindows < 2);
    if (!definition || rc->getCopyCost() < 0 || tii.isPredicated(*definition) ||
        (!constant && tii.isTriviallyReMaterializable(*definition)))
      return false;
    for (const auto &op : MRI->reg_operands(reg))
      if (op.isDebug() || (op.getSubReg() && (!allowNarrowReads || op.isDef())) ||
          op.isUndef() || op.isTied() ||
          (op.isDef() && op.isEarlyClobber()))
        return false;

    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    SmallVector<MachineInstr *, 16> accesses;
    for (auto &mi : MRI->reg_nodbg_instructions(reg)) {
      if (mi.isBundled() || mi.isMetaInstruction() || mi.isPHI() || mi.isInlineAsm() ||
          mi.isTerminator() || mi.isCall() || !LIS->getSlotIndexes()->hasIndex(mi) ||
          (&mi != definition && !dom.dominates(definition, &mi)))
        return false;
      accesses.push_back(&mi);
    }
    llvm::sort(accesses, [&](const auto *a, const auto *b) {
      return LIS->getInstructionIndex(*a) < LIS->getInstructionIndex(*b);
    });
    accesses.erase(std::unique(accesses.begin(), accesses.end()), accesses.end());
    if (accesses.size() < 3 || accesses.front() != definition)
      return false;

    // The single unit chooses nonoverlapping groups on the access timeline.
    // A normal edge reloads at the next use. Each shortcut retains the value
    // across several uses only if a particular physical register fits them.
    SmallVector<MCRegister, 32> homes;
    std::vector<project_flow::GapArc> arcs;
    const auto [reloadCost, storeCost] = spillTransferCosts(reg);
    const unsigned calleeSave = priceAVRSpillBytes ? reloadCost + storeCost : 3;
    auto executions = [&](const MachineInstr &mi) {
      return std::int64_t(std::clamp(
          1024.0 * frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent()),
          1.0, 1.0e9));
    };
    for (unsigned begin = 0; begin + 1 < accesses.size(); ++begin) {
      const auto first = LIS->getInstructionIndex(*accesses[begin]);
      const auto start = begin ? first.getBaseIndex().getPrevSlot() : first.getRegSlot();
      const auto *entry = accesses[begin]->getParent();
      SmallVector<MCPhysReg, 32> available(order);
      std::int64_t benefit = 0;
      for (unsigned end = begin + 1; end < accesses.size(); ++end) {
        const auto *block = accesses[end]->getParent();
        if (block != entry && (localOnly || !ReplanSpillRegions || !dom.dominates(entry, block)))
          break;
        const auto finish = LIS->getInstructionIndex(*accesses[end]).getRegSlot();
        SmallVector<std::pair<SlotIndex, SlotIndex>, 8> live;
        if (!ReplanCFGSpillWindows)
          live.emplace_back(start, finish);
        else
          appendSpillWindow(*entry, *block, start, finish, dom, live);
        llvm::erase_if(available, [&](MCRegister home) {
          return llvm::any_of(live, [&](const auto &segment) {
            return segment.first < segment.second &&
                   Matrix->checkInterference(segment.first, segment.second, home);
          });
        });
        if (available.empty())
          break;
        const auto &access = *accesses[end];
        benefit += (constant ? rematCost : reloadCost + branchFlagReloadCost(access)) *
                   executions(access);
        MCRegister home;
        std::int64_t best = 0;
        for (MCRegister candidate : available) {
          const auto csr = RegClassInfo->getLastCalleeSavedAlias(candidate);
          const bool opens = csr && !Matrix->isPhysRegUsed(csr) && !MRI->isPhysRegModified(csr);
          const auto saving = benefit - (opens ? calleeSave * 1024 : 0);
          if (saving > best) {
            best = saving;
            home = candidate;
          }
        }
        // A symbolic address inside one block can always be shared by the
        // whole block: the recreation cost is identical at every use site, so
        // paying it once for the last group as well removes a duplicate the
        // single-unit model would otherwise re-emit. Other values keep the
        // original rule, where a trailing single use gains nothing.
        if (home && (begin || end + 1 != accesses.size())) {
          homes.push_back(home);
          arcs.push_back({begin, end + 1, best});
        }
      }
    }
    if (arcs.empty())
      return false;
    const auto plan = project_flow::solveGaps(1, std::vector<unsigned>(accesses.size()), arcs);
    if (!plan.feasible || !plan.savedCost)
      return false;
    if (std::isfinite(maxTraffic)) {
      // Estimate traffic from one definition store and one reload per use
      // group, weighted by block frequency and the cost of opening a CSR.
      auto traffic = constant ? 0 : storeCost * executions(*definition);
      for (const auto *access : ArrayRef<MachineInstr *>(accesses).drop_front())
        traffic += (constant ? rematCost : reloadCost + branchFlagReloadCost(*access)) *
                   executions(*access);
      if (double(traffic - plan.savedCost) >= 1024.0 * maxTraffic)
        return false;
    }
    std::vector<unsigned> chosen(accesses.size(), arcs.size());
    for (unsigned i = 0; i < arcs.size(); ++i)
      if (plan.keep[i])
        chosen[arcs[i].begin] = i;

    // Recreating the value at every use site is only profitable when each
    // group is actually reached. On Thumb a symbolic address can be shared by
    // the whole group, so charge the retained copy instead of cloning it per
    // use whenever the plan kept several groups.
    // Cloning the definition into every group repeats the whole
    // materialization once per use window. That is only profitable when the
    // plan actually left each use on its own edge; a single retained group
    // already pays for one copy of the value.
    const unsigned keptGroups = std::count_if(
        chosen.begin(), chosen.end(), [&](unsigned id) { return id != arcs.size(); });
    // A clone per window repeats the whole materialization inside the loop
    // body, which costs more than the one home the value would share.
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const bool inLoop = llvm::any_of(accesses, [&](const MachineInstr *mi) {
      return loops.getLoopFor(mi->getParent()) != nullptr;
    });
    const bool recall = !inLoop &&
        (constant && Arm64VectorConstantWindows != 3 && keptGroups != 1);
    const int slot = recall ? -1 : createReplannedSlot(li, *rc);
    bool discardDefinition = false;

    for (unsigned begin = 0; begin < accesses.size();) {
      const unsigned id = chosen[begin];
      const bool grouped = id != arcs.size();
      const unsigned end = grouped ? arcs[id].end : begin + 1;
      auto &first = *accesses[begin];
      if (!begin && recall && !grouped) {
        discardDefinition = true;
        begin = end;
        continue;
      }
      if (begin && !grouped && !recall && foldReplannedUse(first, reg, slot)) {
        begin = end;
        continue;
      }
      auto &block = *first.getParent();
      // The independent definition owns its interval even if it spills later.
      const Register part = MRI->cloneVirtualRegister(reg);
      VRM->grow();
      for (unsigned i = begin; i < end; ++i)
        for (auto &op : accesses[i]->operands()) {
          if (!op.isReg() || op.getReg() != reg)
            continue;
          op.setReg(part);
          if (op.isUse())
            op.setIsKill(false);
          else
            op.setIsDead(false);
        }
      if (recall) {
        if (begin) {
          auto *materialization = function->CloneMachineInstr(definition);
          materialization->getOperand(0).setReg(part);
          materialization->getOperand(0).setIsDead(false);
          block.insert(first.getIterator(), materialization);
          LIS->InsertMachineInstrInMaps(*materialization);
        }
      } else if (!begin) {
        auto where = std::next(first.getIterator());
        tii.storeRegToStackSlot(block, where, part, end == 1, slot, rc, Register());
        LIS->InsertMachineInstrRangeInMaps(std::next(first.getIterator()), where);
      } else {
        auto where = first.getIterator();
        auto previous = where == block.begin() ? block.end() : std::prev(where);
        tii.loadRegFromStackSlot(block, where, part, slot, rc, Register());
        LIS->InsertMachineInstrRangeInMaps(
            previous == block.end() ? block.begin() : std::next(previous), where);
      }
      auto &range = LIS->createAndComputeVirtRegInterval(part);
      weights->calculateSpillWeightAndHint(range);
      spillProducts.insert(part);
      Matrix->invalidateVirtRegs();
      if (grouped && Matrix->checkInterference(range, homes[id]) == LiveRegMatrix::IK_Free) {
        Matrix->assign(range, homes[id]);
        ++replannedSpillGroups;
        replannedAddressGroups += addressCost != 0;
        replannedSpillRegions += accesses[end - 1]->getParent() != first.getParent();
        replannedSpillReads += end - begin - 1;
      } else {
        if (grouped)
          preferred[part] = homes[id];
        pieces.push_back(part);
      }
      begin = end;
    }
    if (discardDefinition) {
      LIS->RemoveMachineInstrFromMaps(*definition);
      definition->eraseFromParent();
    }
    LIS->removeInterval(reg);
    dynamicSpillCosts.clear();
    return true;
  }

  void spill(const LiveInterval &li, SmallVectorImpl<Register> &pieces,
             MCRegister reserved = {}) {
    // Insertion/folding may change the users of more than the chosen value.
    dynamicSpillCosts.clear();
    const bool replanThumbAddress =
        priceAddressWindows() && groupedAddressRemat(li.reg());
    const bool replanConstant =
        replanThumbAddress ||
        (Arm64VectorConstantWindows >= 2 &&
         isArm64VectorImmediate(li.reg(), MRI->getUniqueVRegDef(li.reg()))) ||
        (replanArm64GlobalAddresses() &&
         arm64AddressInstructions(li.reg(), MRI->getUniqueVRegDef(li.reg())));
    if ((reserved && replanVersions && ReplanVictimVersions) || replanConstant) {
      const auto pool = RegClassInfo->getOrder(MRI->getRegClass(li.reg()));
      SmallVector<MCPhysReg, 32> order;
      if (!llvm::project_flow::collectAllocationHints(*TRI, li.reg(), pool, order,
                                                      *function, VRM, Matrix))
        for (MCRegister candidate : pool)
          if (!llvm::is_contained(order, candidate))
            order.push_back(candidate);
      llvm::erase_if(order, [&](MCRegister candidate) {
        return TRI->regsOverlap(candidate, reserved) || !permitsArm64Register(candidate);
      });
      if ((reserved && replanVersions && ReplanVictimVersions &&
           replanBlockVersions(li, order, pieces)) ||
          (replanConstant && replanSpillWindows(li, order, pieces)))
        return;
    }
    LiveRangeEdit edit(&li, pieces, *function, *LIS, VRM, this, &DeadRemats);
    if (UseStableLoads && rematerializeLocalLoad(li, edit))
      return;
    if (realizeGapPlan(li, edit))
      return;
    if (useArm64Costs && groupArm64Spill(li, edit))
      return;
    writer->spill(edit);
    if (EvictRetry || useArm64Costs)
      spillProducts.insert(edit.regs().begin(), edit.regs().end());
  }

  double weightedElidedCopies(Register affected = Register()) const {
    double cost = 0;
    for (const auto &bb : *function)
      for (const auto &mi : bb) {
        if (!mi.isCopy())
          continue;
        if (affected && mi.getOperand(0).getReg() != affected &&
            mi.getOperand(1).getReg() != affected)
          continue;
        const auto home = [&](const MachineOperand &op) {
          if (!op.isReg() || !op.getReg())
            return MCRegister();
          const MCRegister reg = assignedHome(op.getReg());
          return reg && op.getSubReg() ? TRI->getSubReg(reg, op.getSubReg()) : reg;
        };
        const MCRegister dst = home(mi.getOperand(0));
        if (dst && dst == home(mi.getOperand(1)))
          cost += frequencies->getBlockFreqRelativeToEntryBlock(&bb);
      }
    return cost;
  }

  bool mergeSpillReload(MachineInstr &load, Register older, Register newer,
                        bool fromStore = false) {
    if (!older.isVirtual() || !newer.isVirtual() || older == newer ||
        !VRM->hasPhys(older) || !VRM->hasPhys(newer) ||
        MRI->getRegClass(older) != MRI->getRegClass(newer) ||
        !MRI->hasOneDef(older) || !MRI->hasOneDef(newer))
      return false;
    auto &left = LIS->getInterval(older);
    auto &right = LIS->getInterval(newer);
    const auto *leftBlock = LIS->intervalIsInOneMBB(left);
    const auto *rightBlock = LIS->intervalIsInOneMBB(right);
    if (left.hasSubRanges() || right.hasSubRanges() || left.size() != 1 ||
        right.size() != 1 || left.endIndex() >= right.endIndex() ||
        !leftBlock || !rightBlock)
      return false;
    if (fromStore && leftBlock != rightBlock &&
        (leftBlock->getNextNode() != rightBlock || rightBlock->pred_size() != 1 ||
         *rightBlock->pred_begin() != leftBlock))
      return false;
    for (Register r : {older, newer})
      for (const auto &op : MRI->reg_operands(r))
        if (op.isDebug() || op.getSubReg() || op.isTied() || op.isUndef())
          return false;
    const auto end = left.endIndex();
    const auto extended = right.endIndex();
    const MCRegister leftHome = VRM->getPhys(older), rightHome = VRM->getPhys(newer);
    const bool recolor = !fromStore && (gapPlan.SpillCost != 0 || RecolorReloadWindows);
    BitVector forbidden;
    if (recolor) {
      forbidden.resize(TRI->getNumRegs());
      for (unsigned phys = 1; phys < forbidden.size(); ++phys) {
        const auto csr = RegClassInfo->getLastCalleeSavedAlias(phys);
        const bool opens = csr && !Matrix->isPhysRegUsed(csr) && !MRI->isPhysRegModified(csr);
        if (firstArm64SaveCost(phys) || (RecolorReloadWindows && opens))
          forbidden.set(phys);
      }
    }
    const double initialCopies = recolor ? weightedElidedCopies() : 0;
    Matrix->unassign(left);
    Matrix->unassign(right);
    left.addSegment({end, extended, left.begin()->valno});
    Matrix->invalidateVirtRegs();
    const auto raw = (*RegClassInfo).getOrder(MRI->getRegClass(older));
    SmallVector<MCPhysReg, 32> order;
    if (!llvm::project_flow::collectAllocationHints(*TRI, older, raw, order, *function, VRM, Matrix)) {
      order.push_back(leftHome);
      order.push_back(rightHome);
      order.append(raw.begin(), raw.end());
    }
    MCRegister home;
    for (MCRegister candidate : order)
      if (permitsArm64Register(candidate) &&
          (candidate == leftHome || candidate == rightHome ||
           (!fromStore && !firstArm64SaveCost(candidate) &&
            (!RecolorReloadWindows || !forbidden.test(candidate)))) &&
          Matrix->checkInterference(left, candidate) == LiveRegMatrix::IK_Free) {
        home = candidate;
        break;
      }
    if (!home && recolor) {
      unsigned budget = 256;
      SmallVector<Placement, 16> changes;
      SmallVector<Register, 8> locked;
      bannedLocations = &forbidden;
      for (MCRegister candidate : order) {
        if (!budget)
          break;
        if (!place(left, candidate, 2, locked, changes, budget))
          continue;
        // One renamed reload may require moving COPY-related intervals. Accept
        // the new map only when it does not create equally expensive copies.
        const double savedLoad = RecolorReloadWindows
            ? frequencies->getBlockFreqRelativeToEntryBlock(load.getParent()) : 0.75;
        if (weightedElidedCopies() + savedLoad >= initialCopies) {
          home = candidate;
          Matrix->unassign(left);
          break;
        }
        rollback(changes, 0);
      }
      bannedLocations = nullptr;
    }
    if (!home) {
      left.removeSegment(end, extended);
      Matrix->invalidateVirtRegs();
      Matrix->assign(left, leftHome);
      Matrix->assign(right, rightHome);
      return false;
    }
    LIS->RemoveMachineInstrFromMaps(load);
    load.eraseFromParent();
    MRI->replaceRegWith(newer, older);
    MRI->clearKillFlags(older);
    LIS->removeInterval(newer);
    Matrix->invalidateVirtRegs();
    Matrix->assign(left, home);
    if (fromStore)
      ++forwardedSpillReloads;
    else if (useArm64Costs)
      ++arm64MergedReloads;
    else
      ++retainedSpillReloads;
    return true;
  }

  std::optional<int> foldedReloadSlot(const MachineInstr &mi) const {
    if (!mi.mayLoad() || mi.mayStore() || !mi.hasOneMemOperand())
      return std::nullopt;
    const auto *memory = mi.memoperands().front();
    const auto *slot = dyn_cast_or_null<FixedStackPseudoSourceValue>(memory->getPseudoValue());
    const auto &tii = *function->getSubtarget().getInstrInfo();
    unsigned address;
    if (!slot || !memory->isLoad() || memory->getOffset() ||
        !memory->getSize().hasValue() || !memory->getSize().isPrecise() ||
        !tii.getOpcodeAfterMemoryUnfold(mi.getOpcode(), true, false, &address))
      return std::nullopt;
    const int fi = slot->getFrameIndex();
    const auto &frame = function->getFrameInfo();
    if (fi < 0 || !frame.isSpillSlotObjectIndex(fi) ||
        memory->getSize().getValue() > frame.getObjectSize(fi) ||
        address + 4 >= mi.getNumExplicitOperands())
      return std::nullopt;
    // X86 stack memory operands are base, scale, index, displacement, segment.
    const auto ops = mi.explicit_operands();
    auto base = std::next(ops.begin(), address);
    if (!base[0].isFI() || base[0].getIndex() != fi ||
        !base[1].isImm() || base[1].getImm() != 1 ||
        !base[2].isReg() || base[2].getReg() ||
        !base[3].isImm() || base[3].getImm() ||
        !base[4].isReg() || base[4].getReg())
      return std::nullopt;
    auto references = referencedSpillSlots(mi);
    if (references.size() != 1 || !references.contains(fi) ||
        llvm::count_if(mi.operands(), [fi](const MachineOperand &op) {
          return op.isFI() && op.getIndex() == fi;
        }) != 1)
      return std::nullopt;
    return fi;
  }

  bool reuseFoldedReload(MachineInstr &mi, int fi, Register value, SlotIndex loadedAt) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    if (!VRM->hasPhys(value) || !LIS->hasInterval(value) || !MRI->hasOneDef(value))
      return false;
    auto &range = LIS->getInterval(value);
    if (range.hasSubRanges() || range.size() != 1 || !range.begin()->contains(loadedAt))
      return false;
    unsigned operand;
    auto opcode = tii.getOpcodeAfterMemoryUnfold(mi.getOpcode(), true, false, &operand);
    if (!opcode)
      return false;
    auto *required = tii.getRegClass(tii.get(opcode), operand);
    if (!required)
      return false;
    const auto *sourceClass = MRI->getRegClass(value);
    unsigned sub = 0;
    if (!required->hasSubClassEq(sourceClass)) {
      const unsigned bits = TRI->getRegSizeInBits(*required).getFixedValue();
      for (unsigned idx = 1; idx < TRI->getNumSubRegIndices(); ++idx)
        if (TRI->getSubRegIdxSize(idx) == bits && !TRI->getSubRegIdxOffset(idx) &&
            TRI->getMatchingSuperRegClass(sourceClass, required, idx) == sourceClass) {
          sub = idx;
          break;
        }
      if (!sub)
        return false;
    }
    if (mi.memoperands().front()->getSize().getValue() != TRI->getSpillSize(*required))
      return false;
    const auto regSlot = LIS->getInstructionIndex(mi).getRegSlot();
    const MCRegister home = VRM->getPhys(value);
    if (range.endIndex() < regSlot &&
        Matrix->checkInterference(range.endIndex(), regSlot, home))
      return false;

    SmallVector<MachineInstr *, 2> unfolded;
    if (!tii.unfoldMemoryOperand(*function, mi, value, true, false, unfolded))
      return false;
    int originalSlot = -1;
    if (unfolded.size() != 2 || unfolded[1]->mayLoadOrStore() ||
        tii.isLoadFromStackSlot(*unfolded[0], originalSlot) != value || originalSlot != fi ||
        operand >= unfolded[1]->getNumExplicitOperands() ||
        !unfolded[1]->getOperand(operand).isReg() ||
        unfolded[1]->getOperand(operand).getReg() != value ||
        unfolded[1]->getOperand(operand).isDef() || unfolded[1]->getOperand(operand).isTied()) {
      for (auto *instruction : unfolded)
        function->deleteMachineInstr(instruction);
      return false;
    }
    function->deleteMachineInstr(unfolded[0]);
    auto *replacement = unfolded[1];
    if (sub) {
      replacement->getOperand(operand).setSubReg(sub);
      // The x86 unfolder can turn a zero compare into a test of the value twice.
      if (replacement->getOpcode() != opcode)
        for (auto &op : replacement->explicit_operands())
          if (op.isReg() && op.getReg() == value)
            op.setSubReg(sub);
    }
    Matrix->unassign(range);
    if (range.endIndex() < regSlot)
      range.addSegment({range.endIndex(), regSlot, range.begin()->valno});
    replacement->setFlags(mi.getFlags());
    mi.getParent()->insert(mi.getIterator(), replacement);
    LIS->ReplaceMachineInstrInMaps(mi, *replacement);
    mi.eraseFromParent();
    MRI->clearKillFlags(value);
    Matrix->invalidateVirtRegs();
    Matrix->assign(range, home);
    ++reusedX86FoldedReloads;
    return true;
  }

  void combineSpillReloads(bool combinePlainReloads) {
    if (function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &frame = function->getFrameInfo();
    const bool arm64Calls = useArm64Costs && Arm64ForwardCallRereads;
    const auto privateSlots = arm64Calls || archPolicy().riscv
                                  ? privateFullSpillSlots() : privateAVRSpillSlots();
    const bool recolorAVR = RecolorAVRRepeatedReloads &&
                           function->getTarget().getTargetTriple().isAVR();
    const bool forwardShortArm64 = useArm64Costs && Arm64ShortRereadCopies &&
                                   !frame.isFrameAddressTaken() && !function->hasInlineAsm();
    DenseSet<int> escaped;
    const bool reuseFolded = ReuseX86FoldedReloads &&
        archPolicyFor(function->getTarget().getTargetTriple()).x86 &&
        !function->hasInlineAsm() && !function->hasEHFunclets() && !frame.isFrameAddressTaken();
    if (reuseFolded) {
      for (const auto &bb : *function)
        for (const auto &mi : bb)
          for (int fi : referencedSpillSlots(mi)) {
            int actual = -1;
            const bool transfer = (tii.isLoadFromStackSlot(mi, actual) && actual == fi) ||
                                  (tii.isStoreToStackSlot(mi, actual) && actual == fi);
            if (!((transfer && isFullSpillAccess(mi, fi)) || foldedReloadSlot(mi) == fi))
              escaped.insert(fi);
          }
    }
    struct Snapshot {
      Register value;
      SlotIndex read;
      const MachineBasicBlock *block = nullptr;
      bool crossedCall = false;
    };
    DenseMap<int, Snapshot> snapshots, foldedSnapshots;
    for (auto &bb : *function) {
      if (!ForwardRereadsAcrossEdges || bb.isEHPad() || bb.pred_size() != 1 ||
          *bb.pred_begin() != bb.getPrevNode())
        snapshots.clear();
      if (!ReuseX86FoldedReloadsAcrossEdges || bb.isEHPad() || bb.pred_size() != 1 ||
          *bb.pred_begin() != bb.getPrevNode())
        foldedSnapshots.clear();
      for (auto it = bb.begin(); it != bb.end();) {
        auto &mi = *it++;
        // These AVR pseudos adjust the outgoing call frame and do not write
        // the function's spill slots.
        if (recolorAVR && tii.isFrameInstr(mi) && !mi.mayLoadOrStore())
          continue;
        if (filterPrivateSpillsAtCall(mi, privateSlots, snapshots)) {
          if (arm64Calls && mi.isCall())
            for (auto &snapshot : snapshots)
              snapshot.second.crossedCall = true;
          continue;
        }
        // A direct transfer to a known successor cannot modify a private
        // stack slot. Do not treat its branch pseudo as a memory barrier.
        const bool directBranch = ForwardRereadsAcrossEdges && mi.isBranch() &&
                                  !mi.isIndirectBranch() && !mi.mayLoadOrStore();
        if (mi.isCall() || mi.isInlineAsm() || mi.isBundled() ||
            (mi.hasUnmodeledSideEffects() && !directBranch) || mi.hasOrderedMemoryRef()) {
          snapshots.clear();
          foldedSnapshots.clear();
          continue;
        }
        if (mi.mayStore()) {
          if (mi.memoperands_empty()) {
            snapshots.clear();
            foldedSnapshots.clear();
            continue;
          }
          for (const auto *mem : mi.memoperands())
            if (mem->isStore())
              if (auto *slot = dyn_cast_or_null<FixedStackPseudoSourceValue>(
                      mem->getPseudoValue())) {
                snapshots.erase(slot->getFrameIndex());
                foldedSnapshots.erase(slot->getFrameIndex());
              }
          int fi;
          if (reuseFolded && !tii.isPredicated(mi))
            if (Register saved = tii.isStoreToStackSlot(mi, fi);
                saved.isVirtual() && !escaped.contains(fi) && isFullSpillAccess(mi, fi))
              foldedSnapshots[fi] = {saved, LIS->getInstructionIndex(mi).getRegSlot(true), &bb};
        }
        int fi;
        Register value = tii.isLoadFromStackSlot(mi, fi);
        if (arm64Calls && value && isFullSpillAccess(mi, fi)) {
          const auto previous = snapshots.lookup(fi);
          if (previous.value && previous.crossedCall && previous.block == &bb) {
            const auto *first = LIS->getInstructionFromIndex(previous.read);
            if (first && !tii.isPredicated(*first) && isFullSpillAccess(*first, fi) &&
                replaceSpillReloadWithCopy(mi, previous.value, value, previous.read,
                                           /*recolorSource=*/false, /*acrossReturnEdge=*/false,
                                           /*allowFixedDestination=*/true))
              continue;
          }
        }
        if (value.isVirtual() && fi >= 0 && frame.isSpillSlotObjectIndex(fi) &&
            (!ForwardRereadCopies || !tii.isPredicated(mi)) &&
            (useArm64Costs || isFullSpillAccess(mi, fi))) {
          const auto read = LIS->getInstructionIndex(mi).getRegSlot();
          if (combinePlainReloads) {
            if (const auto previous = snapshots.lookup(fi);
                previous.value && !(arm64Calls && previous.crossedCall)) {
              if (previous.value == value && removeRepeatedSpillDef(mi, value, previous.read))
                continue;
              if (previous.block == &bb && mergeSpillReload(mi, previous.value, value))
                continue;
              const bool forwardNearby = forwardShortArm64 && previous.block == &bb &&
                  !tii.isPredicated(mi) && isFullSpillAccess(mi, fi) &&
                  [&] {
                    auto *source = LIS->getInstructionFromIndex(previous.read);
                    if (!source || tii.isPredicated(*source) || !isFullSpillAccess(*source, fi))
                      return false;
                    unsigned gap = 0;
                    for (auto it = std::next(source->getIterator()); it != bb.instr_end(); ++it) {
                      if (&*it == &mi)
                        return true;
                      if (!it->isMetaInstruction() && ++gap >= Arm64ShortRereadCopies)
                        break;
                    }
                    return false;
                  }();
              if (ForwardRereadCopies || forwardNearby)
                replaceSpillReloadWithCopy(mi, previous.value, value, previous.read,
                                           recolorAVR && previous.block == &bb);
            }
            snapshots[fi] = {value, read, &bb};
          }
          if (reuseFolded && !escaped.contains(fi))
            foldedSnapshots[fi] = {value, read, &bb};
        } else if (recolorAVR && combinePlainReloads && value.isPhysical() &&
                   isFullSpillAccess(mi, fi)) {
          const auto previous = snapshots.lookup(fi);
          if (previous.value && previous.block == &bb)
            replaceSpillReloadWithCopy(mi, previous.value, value, previous.read, true);
        } else if (reuseFolded && !tii.isPredicated(mi)) {
          if (auto slot = foldedReloadSlot(mi); slot && !escaped.contains(*slot)) {
            const auto previous = foldedSnapshots.lookup(*slot);
            if (previous.value)
              reuseFoldedReload(mi, *slot, previous.value, previous.read);
          }
        }
      }
    }
  }

  bool isFullSpillAccess(const MachineInstr &mi, int fi) const {
    const auto &frame = function->getFrameInfo();
    if (fi < 0 || !frame.isSpillSlotObjectIndex(fi) || !mi.hasOneMemOperand())
      return false;
    const auto *mem = mi.memoperands().front();
    const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue());
    return fixed && fixed->getFrameIndex() == fi && !mem->getOffset() &&
           mem->getSize() == LocationSize::precise(frame.getObjectSize(fi));
  }

  DenseSet<int> privateAVRSpillSlots(bool includeWithoutCallForwarding = false) const {
    if ((!ForwardAVRSpillsAcrossCalls && !includeWithoutCallForwarding) ||
        !function->getTarget().getTargetTriple().isAVR())
      return {};
    return privateFullSpillSlots();
  }

  // RISC-V reloads that read an unchanged private slot are merged as well.
  // The AVR-only call forwarding above only decides when a slot survives a
  // call; the merge itself needs no call knowledge on RISC-V.
  bool mergesPlainReloads() const {
    return RetainSpillReloads || function->getTarget().getTargetTriple().isRISCV();
  }

  DenseSet<int> privateFullSpillSlots() const {
    DenseSet<int> slots;
    if (function->hasInlineAsm() || function->hasEHFunclets() ||
        function->getFrameInfo().isFrameAddressTaken())
      return slots;
    const auto &frame = function->getFrameInfo();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    for (int fi = 0; fi < frame.getObjectIndexEnd(); ++fi)
      if (!frame.isDeadObjectIndex(fi) && frame.isSpillSlotObjectIndex(fi))
        slots.insert(fi);
    for (const auto &bb : *function)
      for (const auto &mi : bb)
        for (int fi : referencedSpillSlots(mi)) {
          if (!slots.contains(fi))
            continue;
          int other = -1;
          const bool transfer = (tii.isLoadFromStackSlot(mi, other) && other == fi) ||
                                (tii.isStoreToStackSlot(mi, other) && other == fi);
          if (!transfer || !isFullSpillAccess(mi, fi) || mi.hasOrderedMemoryRef() ||
              tii.isPredicated(mi))
            slots.erase(fi);
        }
    return slots;
  }

  static SmallSetVector<int, 2> referencedSpillSlots(const MachineInstr &mi) {
    SmallSetVector<int, 2> indices;
    for (const auto &op : mi.operands())
      if (op.isFI())
        indices.insert(op.getIndex());
    for (const auto *mem : mi.memoperands())
      if (auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue()))
        indices.insert(fixed->getFrameIndex());
    return indices;
  }

  template <class Contents>
  bool filterPrivateSpillsAtCall(const MachineInstr &mi, const DenseSet<int> &slots,
                            DenseMap<int, Contents> &known) const {
    if (slots.empty() || mi.isBundled() || mi.isInlineAsm())
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    if (tii.isFrameInstr(mi) && !mi.mayLoadOrStore())
      return true;
    if (!mi.isCall() || !llvm::any_of(mi.operands(), [](const auto &op) { return op.isRegMask(); }))
      return false;
    SmallVector<int, 8> discard;
    for (const auto &slot : known)
      if (!slots.contains(slot.first))
        discard.push_back(slot.first);
    for (int fi : discard)
      known.erase(fi);
    return true;
  }

  Register spillStoreSource(const MachineInstr &store) const {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    int slot;
    const Register source = tii.isStoreToStackSlot(store, slot);
    const auto *operand = source ? store.findRegisterUseOperand(source, nullptr) : nullptr;
    return operand && operand->readsReg() && !operand->getSubReg() ? source : Register();
  }

  MCRegister recolorResidentLoopReload(LiveInterval &range, ArrayRef<MCPhysReg> order,
                                         ArrayRef<MCPhysReg> hints, bool fixed, double savings) {
    const MCRegister link = TRI->getRARegister();
    BitVector banned(TRI->getNumRegs());
    for (unsigned phys = 1; phys < banned.size(); ++phys)
      if (firstArm64SaveCost(phys) || (link && TRI->regsOverlap(phys, link)))
        banned.set(phys);
    const auto *previousBans = bannedLocations;
    bannedLocations = &banned;
    unsigned budget = 128;
    const unsigned depth = std::min(Arm64ResidentLoopReloadRecolor.getValue(), 2u);
    const double initialCopies = weightedElidedCopies();
    SmallVector<Placement, 8> changes;
    SmallVector<Register, 4> locked;
    MCRegister home;
    for (MCRegister phys : order) {
      if (!budget)
        break;
      if (banned.test(phys) || !permitsArm64Register(phys) ||
          (fixed && !llvm::is_contained(hints, phys)) ||
          Matrix->checkInterference(range, phys) != LiveRegMatrix::IK_VirtReg)
        continue;
      SmallPtrSet<const LiveInterval *, 4> blockers;
      for (const auto unit : TRI->regunits(phys))
        for (const auto *part : Matrix->query(range, unit).interferingVRegs())
          blockers.insert(part);
      if (blockers.size() > depth || !place(range, phys, 1, locked, changes, budget))
        continue;
      if (weightedElidedCopies() + savings > initialCopies) {
        home = phys;
        Matrix->unassign(range);
        break;
      }
      rollback(changes, 0);
    }
    bannedLocations = previousBans;
    return home;
  }

  MCRegister restoreResidentLoopReload(Register reg, LiveInterval *&range,
                                       const MachineInstr &reload, ArrayRef<MCPhysReg> order,
                                       ArrayRef<MCPhysReg> hints, bool fixed, double savings) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    int slot = -1;
    const auto loaded = tii.isLoadFromStackSlot(reload, slot);
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    if (!loaded || !stacks.hasInterval(slot))
      return {};
    const auto &slotRange = stacks.getInterval(slot);

    SmallVector<MachineInstr *, 4> restores;
    const unsigned limit = std::min(Arm64LoopReloadCallRestores.getValue(), 4u);
    for (auto &block : *function)
      for (auto &mi : block) {
        if (!mi.isCall() || !LIS->getSlotIndexes()->hasIndex(mi) ||
            !range->liveAt(LIS->getInstructionIndex(mi).getRegSlot()))
          continue;
        if (restores.size() == limit || mi.isBundled() || mi.isTerminator() ||
            llvm::none_of(mi.operands(), [](const auto &op) { return op.isRegMask(); }))
          return {};
        MachineInstr *destroy = nullptr;
        for (auto it = std::next(mi.getIterator()); it != block.end(); ++it) {
          if (it->isCall() || it->isTerminator() ||
              it->getOpcode() == tii.getCallFrameSetupOpcode())
            break;
          if (it->getOpcode() == tii.getCallFrameDestroyOpcode()) {
            destroy = &*it;
            break;
          }
        }
        if (!destroy || destroy->isBundled() || !LIS->getSlotIndexes()->hasIndex(*destroy))
          return {};
        const auto point = LIS->getInstructionIndex(*destroy).getDeadSlot();
        if (!range->liveAt(point) || !slotRange.liveAt(point))
          return {};
        restores.push_back(destroy);
        savings -= 2.0 * frequencies->getBlockFreqRelativeToEntryBlock(&block);
      }
    if (restores.empty() || savings <= 0.0)
      return {};

    SmallVector<MachineInstr *, 4> added;
    for (auto *destroy : restores) {
      auto *read = function->CloneMachineInstr(&reload);
      read->getOperand(0).setReg(reg);
      read->getOperand(0).setIsDead(false);
      destroy->getParent()->insert(std::next(destroy->getIterator()), read);
      LIS->InsertMachineInstrInMaps(*read);
      added.push_back(read);
    }
    LIS->removeInterval(reg);
    range = &LIS->createAndComputeVirtRegInterval(reg);
    Matrix->invalidateVirtRegs();
    const MCRegister link = TRI->getRARegister();
    for (MCRegister phys : order)
      if (permitsArm64Register(phys) && !firstArm64SaveCost(phys) &&
          (!link || !TRI->regsOverlap(phys, link)) &&
          (!fixed || llvm::is_contained(hints, phys)) &&
          Matrix->checkInterference(*range, phys) == LiveRegMatrix::IK_Free) {
        residentLoopCallRestores += added.size();
        return phys;
      }

    LIS->removeInterval(reg);
    for (auto *read : added) {
      LIS->RemoveMachineInstrFromMaps(*read);
      read->eraseFromParent();
    }
    range = &LIS->createAndComputeVirtRegInterval(reg);
    Matrix->invalidateVirtRegs();
    return {};
  }

  bool tryHoistRecoveries(MachineBasicBlock &entry, ArrayRef<MachineInstr *> defs,
                         MachineInstr *store = nullptr, double savings = 0.0,
                         bool priceCalleeSave = false, MachineInstr *before = nullptr,
                         MCRegister requiredHome = {}, bool hotSingleSpill = false,
                         ArrayRef<MachineOperand *> frameBases = {}, bool recolor = false) {
    const double oldCopies = recolor ? weightedElidedCopies() : 0.0;
    const Register source = store ? spillStoreSource(*store) : Register();
    if (store && !source)
      return false;
    const auto *rc = MRI->getRegClass(defs.front()->getOperand(0).getReg());
    const auto &tii = *function->getSubtarget().getInstrInfo();
    for (const auto *base : frameBases) {
      const auto *memoryClass = tii.getRegClass(base->getParent()->getDesc(), 1);
      if (memoryClass && !(rc = TRI->getCommonSubClass(rc, memoryClass)))
        return false;
    }
    struct Original {
      LiveInterval *interval;
      MCRegister physical;
    };
    struct Read {
      MachineOperand *operand;
      Register old;
      bool kill;
    };
    SmallVector<Original, 8> originals;
    SmallVector<Read, 16> reads;
    for (auto *mi : defs) {
      Register old = mi->getOperand(0).getReg();
      auto &range = LIS->getInterval(old);
      originals.push_back({&range, VRM->getPhys(old)});
      for (auto &op : MRI->use_operands(old))
        reads.push_back({&op, old, op.isKill()});
    }
    const Register result = MRI->createVirtualRegister(rc);
    VRM->grow();
    for (const auto &before : originals)
      Matrix->unassign(*before.interval);
    MachineInstr *restored;
    const auto *originalUse = store ? store->findRegisterUseOperand(source, nullptr) : nullptr;
    const bool reusePosition = useArm64Costs && Arm64PromotionAtStore && originalUse &&
                               !originalUse->getSubReg() && !originalUse->isUndef();
    if (store) {
      auto copy = BuildMI(entry, store->getIterator(), store->getDebugLoc(),
                         tii.get(TargetOpcode::COPY), result);
      if (reusePosition)
        copy.add(*originalUse);
      else
        copy.addReg(source);
      restored = copy.getInstr();
    } else {
      restored = function->CloneMachineInstr(defs.front());
      restored->getOperand(0).setReg(result);
      restored->getOperand(0).setIsDead(false);
      entry.insert(before ? before->getIterator() : entry.getFirstTerminator(), restored);
    }
    if (reusePosition) {
      // Consuming the source at its original slot avoids a false overlap
      // with the soon-to-be-removed store operand in the tentative map.
      LIS->ReplaceMachineInstrInMaps(*store, *restored);
      store->removeFromParent();
    } else {
      LIS->InsertMachineInstrInMaps(*restored);
    }
    for (const auto &read : reads) {
      read.operand->setReg(result);
      read.operand->setIsKill(false);
    }
    const int frameIndex = frameBases.empty() ? 0 : defs.front()->getOperand(1).getIndex();
    const int64_t frameOffset = frameBases.empty() ? 0 : defs.front()->getOperand(4).getImm();
    for (auto *base : frameBases) {
      base->ChangeToRegister(result, false);
      base->getParent()->getOperand(4).setImm(0);
    }
    auto *range = &LIS->createAndComputeVirtRegInterval(result);
    Matrix->invalidateVirtRegs();
    MCRegister home;
    const MCRegister link = TRI->getRARegister();
    const auto order = RegClassInfo->getOrder(rc);
    SmallVector<MCPhysReg, 16> hints;
    const bool fixed = project_flow::collectAllocationHints(*TRI, result, order,
                                                           hints, *function, VRM, Matrix);
    double best = 0.0;
    const bool onlyCallRestore = hotSingleSpill && Arm64RequireLoopCallRestores;
    for (MCRegister phys : order) {
      if (onlyCallRestore || range->empty() || !permitsArm64Register(phys) ||
          (requiredHome && phys != requiredHome) ||
          (fixed && !llvm::is_contained(hints, phys)))
        continue;
      const bool reused = llvm::any_of(originals, [&](const Original &before) {
        return before.physical == phys;
      });
      if ((!reused || store) && link && TRI->regsOverlap(link, phys))
        continue;
      double gain = 1.0;
      const MCRegister saved = RegClassInfo->getLastCalleeSavedAlias(phys);
      const bool opens = !reused && saved && !Matrix->isPhysRegUsed(saved) &&
                         !MRI->isPhysRegModified(saved);
      if (store) {
        const MCRegister src = source.isPhysical() ? source.asMCReg() : VRM->getPhys(source);
        // A register copy costs at most as much as the replaced stack store.
        gain = savings - (opens ? 3.0 : 0.0);
        if (phys == src)
          gain += frequencies->getBlockFreqRelativeToEntryBlock(&entry);
      } else if (priceCalleeSave) {
        gain = savings - (opens ? 3.0 : 0.0);
      } else if (!reused && firstArm64SaveCost(phys)) {
        continue;
      }
      if (gain > best && Matrix->checkInterference(*range, phys) == LiveRegMatrix::IK_Free) {
        home = phys;
        best = gain;
        if (!store && !priceCalleeSave)
          break;
      }
    }
    if (!home && reusePosition && Arm64RecolorPromotionBlocker && !range->empty()) {
      for (MCRegister phys : order) {
        if (!permitsArm64Register(phys) || (fixed && !llvm::is_contained(hints, phys)) ||
            (link && TRI->regsOverlap(link, phys)) || firstArm64SaveCost(phys) ||
            Matrix->checkInterference(*range, phys) != LiveRegMatrix::IK_VirtReg)
          continue;
        SmallPtrSet<const LiveInterval *, 4> conflicts;
        for (auto unit : TRI->regunits(phys))
          for (const auto *part : Matrix->query(*range, unit).interferingVRegs())
            conflicts.insert(part);
        if (conflicts.size() != 1)
          continue;
        const Register blocker = (*conflicts.begin())->reg();
        if (blocker == source || !VRM->hasPhys(blocker))
          continue;
        const auto old = VRM->getPhys(blocker);
        auto &other = LIS->getInterval(blocker);
        const double keptCopies = copyBenefit(other, old);
        const auto alternatives = RegClassInfo->getOrder(MRI->getRegClass(blocker));
        const auto fixedPeers = fixedPeerReadHomes(blocker);
        Matrix->unassign(other);
        if (Matrix->checkInterference(*range, phys) != LiveRegMatrix::IK_Free) {
          Matrix->assign(other, old);
          continue;
        }
        Matrix->assign(*range, phys);
        SmallVector<MCPhysReg, 16> otherHints;
        const bool otherFixed = project_flow::collectAllocationHints(
            *TRI, blocker, alternatives, otherHints, *function, VRM, Matrix);
        for (MCRegister candidate : alternatives) {
          if (candidate == old || (link && TRI->regsOverlap(link, candidate)) ||
              !permitsArm64Register(candidate) || firstArm64SaveCost(candidate) ||
              (otherFixed && !llvm::is_contained(otherHints, candidate)) ||
              overlapsFixedPeer(candidate, fixedPeers) ||
              Matrix->checkInterference(other, candidate) != LiveRegMatrix::IK_Free)
            continue;
          if (savings <= keptCopies - copyBenefit(other, candidate))
            continue;
          Matrix->assign(other, candidate);
          home = phys;
          break;
        }
        Matrix->unassign(*range);
        if (home)
          break;
        Matrix->assign(other, old);
      }
    }
    if (!home && !onlyCallRestore && hotSingleSpill && Arm64ResidentLoopReloadRecolor)
      home = recolorResidentLoopReload(*range, order, hints, fixed, savings);
    const bool tryRestores = !home && hotSingleSpill && Arm64LoopReloadCallRestores;
    if (tryRestores)
      home = restoreResidentLoopReload(result, range, *defs.front(), order, hints, fixed, savings);
    if (recolor && TraceX86LoopReloads && !range->empty()) {
      unsigned occupied = 0, available = 0;
      MachineInstr *peak = nullptr;
      for (MCRegister phys : order)
        available += !fixed || llvm::is_contained(hints, phys);
      for (auto &bb : *function) {
        for (auto &mi : bb) {
          if (!LIS->getSlotIndexes()->hasIndex(mi))
            continue;
          const auto index = LIS->getInstructionIndex(mi);
          for (auto first : {index.getRegSlot(true), index.getRegSlot(), index.getDeadSlot()}) {
            if (!range->liveAt(first))
              continue;
            const auto last = first.getNextSlot();
            unsigned current = 0;
            for (MCRegister phys : order)
              if (!fixed || llvm::is_contained(hints, phys))
                current += Matrix->checkInterference(first, last, phys);
            if (current > occupied) {
              occupied = current;
              peak = &mi;
            }
          }
        }
      }
      errs() << "loop-home " << function->getName() << " entry=" << entry.getNumber()
             << " loop=" << defs.front()->getParent()->getNumber()
             << " n=" << defs.size() << " pressure=" << occupied << "/" << available
             << " free-home=" << home.id() << " reload=" << *defs.front();
      if (peak)
        errs() << "peak " << *peak;
    }
    if (!home && recolor && !range->empty()) {
      BitVector forbidden(TRI->getNumRegs());
      for (unsigned phys = 1; phys < forbidden.size(); ++phys) {
        const MCRegister saved = RegClassInfo->getLastCalleeSavedAlias(phys);
        if ((saved && !Matrix->isPhysRegUsed(saved) && !MRI->isPhysRegModified(saved)) ||
            (link && TRI->regsOverlap(link, MCRegister(phys))))
          forbidden.set(phys);
      }
      unsigned budget = 256;
      SmallVector<Placement, 16> history;
      SmallVector<Register, 8> locked;
      bannedLocations = &forbidden;
      for (MCRegister phys : order) {
        if (!budget)
          break;
        if ((fixed && !llvm::is_contained(hints, phys)) ||
            !place(*range, phys, 2, locked, history, budget))
          continue;
        if (weightedElidedCopies() + savings > oldCopies) {
          home = phys;
          Matrix->unassign(*range);
          break;
        }
        rollback(history, 0);
      }
      bannedLocations = nullptr;
    }
    if (!home) {
      for (auto *base : frameBases) {
        base->ChangeToFrameIndex(frameIndex);
        base->getParent()->getOperand(4).setImm(frameOffset);
      }
      for (const auto &read : reads) {
        read.operand->setReg(read.old);
        read.operand->setIsKill(read.kill);
      }
      LIS->removeInterval(result);
      if (reusePosition) {
        entry.insert(restored->getIterator(), store);
        LIS->ReplaceMachineInstrInMaps(*restored, *store);
      } else {
        LIS->RemoveMachineInstrFromMaps(*restored);
      }
      restored->eraseFromParent();
      Matrix->invalidateVirtRegs();
      for (const auto &before : originals)
        Matrix->assign(*before.interval, before.physical);
      return false;
    }
    for (auto *mi : defs) {
      LIS->removeInterval(mi->getOperand(0).getReg());
      LIS->RemoveMachineInstrFromMaps(*mi);
      mi->eraseFromParent();
    }
    if (reusePosition) {
      function->deleteMachineInstr(store);
    } else if (store) {
      // The same source is consumed at the same program point. Retain this
      // index so its existing virtual and physical intervals stay valid.
      LIS->removeInterval(result);
      LIS->RemoveMachineInstrFromMaps(*restored);
      LIS->ReplaceMachineInstrInMaps(*store, *restored);
      store->eraseFromParent();
      LIS->createAndComputeVirtRegInterval(result);
    }
    Matrix->invalidateVirtRegs();
    auto &final = LIS->getInterval(result);
    SmallVector<LiveInterval *, 4> components;
    if (tryRestores) {
      LIS->splitSeparateComponents(final, components);
      VRM->grow();
      Matrix->invalidateVirtRegs();
    }
    Matrix->assign(final, home);
    for (auto *part : components)
      Matrix->assign(*part, home);
    return true;
  }

  bool canRenameRecovery(const MachineInstr &mi, Register reg,
                         const MachineLoop *scope = nullptr, bool allowSubregs = false) const {
    if (mi.getNumDefs() != 1 || !mi.getNumExplicitOperands() ||
        !mi.getOperand(0).isReg() || !mi.getOperand(0).isDef() ||
        mi.getOperand(0).getReg() != reg || mi.getOperand(0).getSubReg() ||
        !reg.isVirtual() || !VRM->hasPhys(reg) || !MRI->hasOneDef(reg) ||
        !LIS->hasInterval(reg) || (!allowSubregs && LIS->getInterval(reg).hasSubRanges()) ||
        MRI->use_nodbg_empty(reg))
      return false;
    return llvm::all_of(MRI->use_operands(reg), [&](const MachineOperand &op) {
      const auto *use = op.getParent();
      return (!scope || scope->contains(use->getParent())) && op.readsReg() &&
          !op.isTied() && (allowSubregs || !op.getSubReg()) && !op.isDebug() &&
          !use->isPHI() && !use->isBundled() && !use->isInlineAsm();
    });
  }

  // The caller proved that every access to this slot is a full,
  // non-predicated stack access. A successor can discard the incoming
  // value only if its first access overwrites the slot.
  bool overwritesIncomingSpill(const MachineBasicBlock &bb, int slot) const {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    for (const auto &mi : bb) {
      int actual = -1;
      if (tii.isStoreToStackSlot(mi, actual) && actual == slot)
        return true;
      if (tii.isLoadFromStackSlot(mi, actual) && actual == slot)
        return false;
    }
    return false;
  }

  void writeBackLoopSpill(const MachineLoop &loop, int slot, Register cached,
                          MachineInstr *initial,
                          ArrayRef<MachineInstr *> stores) {
    if (stores.empty())
      return;
    const Register saved = spillStoreSource(*stores.front());
    if (!saved)
      return;
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    auto &range = LIS->getInterval(cached);
    const auto *probabilities = frequencies->getMBPI();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    if (!stacks.hasInterval(slot) || !probabilities)
      return;
    SmallVector<MachineLoopInfo::Edge, 8> exits;
    loops.getExitEdges(loop, exits);
    MachineBasicBlock *from = nullptr;
    MachineBasicBlock *to = nullptr;
    for (const auto &[body, exit] : exits) {
      if (overwritesIncomingSpill(*exit, slot))
        continue;
      if (from || !body->canSplitCriticalEdge(exit, &loops) ||
          !range.liveAt(LIS->getMBBEndIdx(body).getPrevSlot()))
        return;
      from = body;
      to = exit;
    }
    if (from) {
      const auto probability = probabilities->getEdgeProbability(from, to);
      const auto previous = frequencies->getBlockFreqRelativeToEntryBlock(from) *
                            probability.getNumerator() / probability.getDenominator();
      double writes = 0.0;
      for (const auto *store : stores)
        writes += frequencies->getBlockFreqRelativeToEntryBlock(store->getParent());
      if (writes <= previous)
        return;

      const MCRegister cachedHome = VRM->getPhys(cached);
      SmallVector<std::pair<Register, MCRegister>, 32> assignments;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        const Register reg = Register::index2VirtReg(i);
        if (!VRM->hasPhys(reg) || !LIS->hasInterval(reg))
          continue;
        assignments.emplace_back(reg, VRM->getPhys(reg));
        Matrix->unassign(LIS->getInterval(reg));
      }
      MachineDomTreeUpdater updater(dom, MachineDomTreeUpdater::UpdateStrategy::Eager);
      auto *edge = from->SplitCriticalEdge(to, *this, &updater);
      assert(edge && "verified critical edge could not be split");
      frequencies->onEdgeSplit(*from, *edge, *probabilities);
      auto *write = function->CloneMachineInstr(stores.front());
      auto *operand = write->findRegisterUseOperand(saved, nullptr);
      operand->setReg(cached);
      operand->setIsKill(false);
      edge->insert(edge->getFirstTerminator(), write);
      const auto point = LIS->InsertMachineInstrInMaps(*write);
      LIS->removeInterval(cached);
      LIS->createAndComputeVirtRegInterval(cached);
      Matrix->invalidateVirtRegs();
      for (const auto &[reg, home] : assignments)
        if (reg != cached)
          Matrix->assign(LIS->getInterval(reg), home);
      if (Matrix->checkInterference(LIS->getInterval(cached), cachedHome) != LiveRegMatrix::IK_Free) {
        LIS->RemoveMachineInstrFromMaps(*write);
        write->eraseFromParent();
        LIS->removeInterval(cached);
        LIS->createAndComputeVirtRegInterval(cached);
        Matrix->invalidateVirtRegs();
        Matrix->assign(LIS->getInterval(cached), cachedHome);
        return;
      }
      Matrix->assign(LIS->getInterval(cached), cachedHome);

      auto &stackRange = stacks.getInterval(slot);
      const auto first = stackRange.empty() ? point : std::min(stackRange.beginIndex(), point);
      const auto last = stackRange.empty() ? point.getDeadSlot()
                                         : std::max(stackRange.endIndex(), point.getDeadSlot());
      stackRange.clear();
      stackRange.addSegment({first, last,
          stackRange.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
    }
    for (auto *store : stores) {
      int actual;
      const Register reg = tii.isStoreToStackSlot(*store, actual);
      eraseSpillStore(*store, reg);
    }
    deferredLoopStores += stores.size();
    if (!initial)
      return;
    auto *preheader = initial->getParent();
    if (preheader->succ_size() != 1 || *preheader->succ_begin() != loop.getHeader())
      return;
    for (auto it = std::next(initial->getIterator()); it != preheader->end(); ++it) {
      int actual = -1;
      if (it->isCall() || it->isInlineAsm() ||
          (tii.isLoadFromStackSlot(*it, actual) && actual == slot))
        return;
    }
    int actual;
    const Register reg = tii.isStoreToStackSlot(*initial, actual);
    eraseSpillStore(*initial, reg);
    ++deferredLoopStores;
  }

  bool canReadCachedSpillAcrossBlocks(const MachineInstr &load, const MachineInstr &use,
                                     ArrayRef<MachineInstr *> stores,
                                     const MachineLoop &loop) const {
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    if (!dom.dominates(&load, &use))
      return false;
    using Position = std::pair<const MachineBasicBlock *, SlotIndex>;
    SmallVector<Position, 8> pending{{use.getParent(), LIS->getInstructionIndex(use)}};
    SmallPtrSet<const MachineBasicBlock *, 8> visited;
    const auto loaded = LIS->getInstructionIndex(load);
    while (!pending.empty()) {
      const auto position = pending.pop_back_val();
      const auto *block = position.first;
      if (llvm::any_of(stores, [&](const MachineInstr *store) {
            if (store->getParent() != block)
              return false;
            const auto index = LIS->getInstructionIndex(*store);
            return index <= position.second && (block != load.getParent() || loaded < index);
          }))
        return false;
      if (block == load.getParent())
        continue;
      for (const auto *pred : block->predecessors()) {
        if (!loop.contains(pred))
          return false;
        if (visited.insert(pred).second)
          pending.emplace_back(pred, LIS->getMBBEndIdx(pred));
      }
    }
    return true;
  }

  double avrAssignedTransferCost() const {
    const TargetRegisterClass *movw = nullptr;
    if (function->getSubtarget().checkFeatures("+movw"))
      for (unsigned i = 0; i < TRI->getNumRegClasses(); ++i) {
        const auto *rc = TRI->getRegClass(i);
        if (StringRef(TRI->getRegClassName(rc)) == "DREGSMOVW") {
          movw = rc;
          break;
        }
      }
    const auto physical = [&](const MachineOperand &operand) {
      const auto home = assignedHome(operand.getReg());
      return home && operand.getSubReg() ? TRI->getSubReg(home, operand.getSubReg()) : home;
    };
    double cost = 0.0;
    for (const auto &block : *function) {
      const auto frequency = frequencies->getBlockFreqRelativeToEntryBlock(&block);
      for (const auto &mi : block) {
        if (!mi.isCopy() || mi.getNumExplicitOperands() != 2)
          continue;
        const auto dst = physical(mi.getOperand(0)), src = physical(mi.getOperand(1));
        if (!dst || !src || dst == src)
          continue;
        const auto bytes = TRI->getSpillSize(*TRI->getMinimalPhysRegClass(dst));
        cost += frequency * (movw && movw->contains(dst) && movw->contains(src) ? 1 : bytes);
      }
    }
    for (const auto *p = TRI->getCalleeSavedRegs(function); p && *p; ++p)
      if (Matrix->isPhysRegUsed(*p) || MRI->isPhysRegModified(*p))
        cost += 4.0; // PUSH and POP once per function entry.
    return cost;
  }

  bool cacheLoopSpillSlot(const MachineLoop &loop, int slot, MachineInstr *initial,
                          ArrayRef<MachineInstr *> stores,
                          ArrayRef<MachineInstr *> reloads, bool acrossBlocks) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto frequency = [&](const MachineInstr &mi) {
      return frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());
    };
    SmallVector<MachineInstr *, 8> writes;
    if (initial)
      writes.push_back(initial);
    writes.append(stores.begin(), stores.end());
    SmallVector<Register, 8> sources;
    const TargetRegisterClass *rc = nullptr;
    for (const auto *store : writes) {
      const Register source = spillStoreSource(*store);
      if (!source.isVirtual() || !VRM->hasPhys(source))
        return false;
      sources.push_back(source);
      const auto *next = MRI->getRegClass(source);
      rc = rc ? TRI->getCommonSubClass(rc, next) : next;
      if (!rc)
        return false;
    }

    struct Read {
      MachineOperand *operand;
      Register original;
      bool kill;
    };
    SmallVector<Read, 16> reads;
    SmallVector<std::pair<MachineInstr *, MCRegister>, 8> removed;
    double gain = 0.0;
    for (auto *load : reloads) {
      const Register reg = load->getOperand(0).getReg();
      if (!canRenameRecovery(*load, reg, &loop, acrossBlocks))
        continue;
      const auto *shared = TRI->getCommonSubClass(rc, MRI->getRegClass(reg));
      if (!shared)
        continue;
      const auto loadIndex = LIS->getInstructionIndex(*load);
      if (llvm::any_of(MRI->use_operands(reg), [&](const MachineOperand &operand) {
            const auto *consumer = operand.getParent();
            if (!LIS->getSlotIndexes()->hasIndex(*consumer))
              return true;
            if (consumer->getParent() != load->getParent())
              return !acrossBlocks || !canReadCachedSpillAcrossBlocks(*load, *consumer, stores, loop);
            const auto useIndex = LIS->getInstructionIndex(*consumer);
            return useIndex <= loadIndex || llvm::any_of(stores, [&](const MachineInstr *store) {
              if (store->getParent() != load->getParent())
                return false;
              const auto index = LIS->getInstructionIndex(*store);
              return loadIndex < index && index <= useIndex;
            });
          }))
        continue;
      rc = shared;
      removed.emplace_back(load, VRM->getPhys(reg));
      for (auto &operand : MRI->use_operands(reg))
        reads.push_back({&operand, reg, operand.isKill()});
      gain += (acrossBlocks ? spillTransferCosts(reg).first : 2) * frequency(*load);
    }
    if (removed.size() < (acrossBlocks ? 1u : 2u))
      return false;
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    if (!initial && !stacks.hasInterval(slot))
      return false;

    const bool tryRecolor = acrossBlocks && RecolorAVRSpillCache;
    const double oldTransfers = tryRecolor ? avrAssignedTransferCost() : 0.0;

    const Register cached = MRI->createVirtualRegister(rc);
    VRM->grow();
    SmallVector<MachineInstr *, 8> copies;
    for (const auto &[load, home] : removed)
      Matrix->unassign(LIS->getInterval(load->getOperand(0).getReg()));
    for (auto [store, source] : llvm::zip_equal(writes, sources)) {
      auto *copy = BuildMI(*store->getParent(), store->getIterator(), store->getDebugLoc(),
                           tii.get(TargetOpcode::COPY), cached)
                       .addReg(source).getInstr();
      LIS->InsertMachineInstrInMaps(*copy);
      copies.push_back(copy);
    }
    if (!initial) {
      auto *entry = loop.getLoopPreheader();
      auto *copy = function->CloneMachineInstr(removed.front().first);
      copy->getOperand(0).setReg(cached);
      copy->getOperand(0).setIsDead(false);
      entry->insert(entry->getFirstTerminator(), copy);
      LIS->InsertMachineInstrInMaps(*copy);
      copies.push_back(copy);
      gain -= (acrossBlocks ? spillTransferCosts(cached).first : 2) * frequency(*copy);
    }
    for (const auto &read : reads) {
      read.operand->setReg(cached);
      read.operand->setIsKill(false);
    }
    auto &range = LIS->createAndComputeVirtRegInterval(cached);
    Matrix->invalidateVirtRegs();
    MCRegister chosen;
    double best = 0.0;
    const MCRegister link = TRI->getRARegister();
    for (const MCRegister home : RegClassInfo->getOrder(rc)) {
      if (!permitsArm64Register(home) || (link && TRI->regsOverlap(home, link)) ||
          Matrix->checkInterference(range, home) != LiveRegMatrix::IK_Free)
        continue;
      const MCRegister saved = RegClassInfo->getLastCalleeSavedAlias(home);
      const bool opens = saved && !Matrix->isPhysRegUsed(saved) &&
                         !MRI->isPhysRegModified(saved);
      double saving = gain - (opens ? 3.0 : 0.0);
      for (auto [store, source] : llvm::zip_equal(writes, sources))
        if (VRM->getPhys(source) != home)
          saving -= frequency(*store);
      if (saving > best) {
        chosen = home;
        best = saving;
      }
    }
    if (!chosen && tryRecolor && gain > 0.0) {
      unsigned budget = 200;
      SmallVector<Register, 4> locked;
      SmallVector<Placement, 16> moves;
      for (const auto home : RegClassInfo->getOrder(rc)) {
        if (!budget)
          break;
        if (!place(range, home, 2, locked, moves, budget))
          continue;
        if (avrAssignedTransferCost() - oldTransfers < gain) {
          chosen = home;
          Matrix->unassign(range);
          break;
        }
        rollback(moves, 0);
      }
    }
    if (!chosen) {
      for (const auto &read : reads) {
        read.operand->setReg(read.original);
        read.operand->setIsKill(read.kill);
      }
      LIS->removeInterval(cached);
      for (auto *copy : copies) {
        LIS->RemoveMachineInstrFromMaps(*copy);
        copy->eraseFromParent();
      }
      Matrix->invalidateVirtRegs();
      for (const auto &[load, home] : removed)
        Matrix->assign(LIS->getInterval(load->getOperand(0).getReg()), home);
      return false;
    }
    for (const auto &[load, home] : removed) {
      LIS->removeInterval(load->getOperand(0).getReg());
      LIS->RemoveMachineInstrFromMaps(*load);
      load->eraseFromParent();
    }
    Matrix->invalidateVirtRegs();
    Matrix->assign(range, chosen);
    if (!initial) {
      auto &stackRange = stacks.getInterval(slot);
      const auto point = LIS->getInstructionIndex(*copies.back());
      if (!stackRange.liveAt(point)) {
        const auto first = stackRange.empty() ? point : std::min(stackRange.beginIndex(), point);
        const auto last = stackRange.empty() ? point.getDeadSlot()
                                            : std::max(stackRange.endIndex(), point.getDeadSlot());
        stackRange.clear();
        stackRange.addSegment({first, last,
            stackRange.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
      }
    }
    cachedLoopReloads += removed.size();
    if ((WriteBackLoopSpills || acrossBlocks) && removed.size() == reloads.size())
      writeBackLoopSpill(loop, slot, cached, initial, stores);
    if (acrossBlocks) {
      // An update can reach a later writeback or a different subset of
      // reads than the value from the preheader. Keep each component legal.
      auto &active = LIS->getInterval(cached);
      SmallVector<LiveInterval *, 4> components;
      Matrix->unassign(active);
      LIS->splitSeparateComponents(active, components);
      VRM->grow();
      Matrix->invalidateVirtRegs();
      Matrix->assign(active, chosen);
      for (const auto *component : components)
        Matrix->assign(*component, chosen);
    }
    return true;
  }

  void cacheMutableLoopSpills(bool acrossBlocks = false) {
    if (function->getFunction().getSubprogram() || function->hasEHFunclets() ||
        (acrossBlocks && (function->hasInlineAsm() || function->getFrameInfo().isFrameAddressTaken())))
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto order = loops.getLoopsInPreorder();
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const bool cacheMultiple = acrossBlocks &&
        (CacheMultipleAVRLoopSpills || (CacheRISCVLoopSpills && function->getTarget().getTargetTriple().isRISCV()));
    for (const auto *loop : llvm::reverse(order)) {
      auto *entry = loop->getLoopPreheader();
      if (!entry || entry->isEHPad() || loop->getNumBlocks() < 2 ||
          (!loop->isInnermost() && !CacheOuterLoopSpills && !acrossBlocks) ||
          frequencies->getBlockFreqRelativeToEntryBlock(entry) >=
              frequencies->getBlockFreqRelativeToEntryBlock(loop->getHeader()))
        continue;
      SmallVector<std::pair<int, MachineInstr *>, 8> candidates;
      SmallSet<int, 8> seen;
      for (auto &initial : *entry) {
        int slot = -1;
        if (!tii.isStoreToStackSlot(initial, slot) || !isFullSpillAccess(initial, slot) ||
            initial.isBundled() || tii.isPredicated(initial) || initial.hasOrderedMemoryRef())
          continue;
        candidates.emplace_back(slot, &initial);
        seen.insert(slot);
      }
      if (CacheOuterLoopSpills || acrossBlocks)
        for (auto &bb : *function) {
          if (&bb == entry || !dom.dominates(&bb, entry))
            continue;
          for (auto &mi : bb) {
            int slot = -1;
            if (tii.isStoreToStackSlot(mi, slot) && isFullSpillAccess(mi, slot) &&
                !mi.isBundled() && !tii.isPredicated(mi) && !mi.hasOrderedMemoryRef() &&
                seen.insert(slot).second)
              candidates.emplace_back(slot, nullptr);
          }
        }
      for (const auto &candidate : candidates) {
        const int slot = candidate.first;
        auto *initial = candidate.second;
        SmallVector<MachineInstr *, 4> writes;
        SmallVector<MachineInstr *, 8> loads;
        bool safe = true;
        for (auto &bb : *function) {
          const bool inLoop = loop->contains(&bb);
          for (auto &mi : bb) {
            const bool unsupportedCall = mi.isCall() &&
                (!(acrossBlocks && RecolorAVRSpillCache) ||
                 llvm::none_of(mi.operands(), [](const MachineOperand &op) { return op.isRegMask(); }));
            if (inLoop && (unsupportedCall || mi.isInlineAsm() || bb.isEHPad())) {
              safe = false;
              break;
            }
            if (&mi == initial)
              continue;
            const bool touches =
                llvm::any_of(mi.operands(), [=](const MachineOperand &op) {
                  return op.isFI() && op.getIndex() == slot;
                }) ||
                llvm::any_of(mi.memoperands(), [=](const MachineMemOperand *mem) {
                  const auto *fixed =
                      dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue());
                  return fixed && fixed->getFrameIndex() == slot;
                });
            if (!touches)
              continue;
            int actual = -1;
            const bool store = bool(tii.isStoreToStackSlot(mi, actual));
            const bool load = !store && bool(tii.isLoadFromStackSlot(mi, actual));
            if ((!load && !store) || actual != slot || !isFullSpillAccess(mi, slot) ||
                mi.hasOrderedMemoryRef() || mi.isBundled() || tii.isPredicated(mi) ||
                (initial && store && &bb == entry &&
                 LIS->getInstructionIndex(*initial) < LIS->getInstructionIndex(mi))) {
              safe = false;
              break;
            }
            if (inLoop && store)
              writes.push_back(&mi);
            if (inLoop && load)
              loads.push_back(&mi);
          }
          if (!safe)
            break;
        }
        if (safe && !writes.empty() && loads.size() >= (acrossBlocks ? 1u : 2u) &&
            cacheLoopSpillSlot(*loop, slot, initial, writes, loads, acrossBlocks) &&
            !cacheMultiple)
          break;
      }
    }
  }

  bool isThumbFrameAddress(const MachineInstr &mi) const {
    if (!archPolicyFor(function->getTarget().getTargetTriple()).thumb)
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    return
           tii.getName(mi.getOpcode()) == "t2ADDri" &&
           mi.getNumExplicitOperands() == 6 && mi.getOperand(1).isFI() &&
           mi.getOperand(2).isImm() && mi.getOperand(3).isImm() &&
           mi.getOperand(4).isReg() && !mi.getOperand(4).getReg() &&
           mi.getOperand(5).isReg() && !mi.getOperand(5).getReg() &&
           !mi.mayLoadOrStore();
  }

  MCRegister splitSpillJoinAtCalls(Register value, LiveInterval *&range,
                                   MachineInstr &load, const MachineInstr &spill,
                                   ArrayRef<MachineInstr *> copies,
                                   ArrayRef<Register> sources,
                                   ArrayRef<MCPhysReg> order, MCRegister oldHome) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    int slot = -1;
    const Register source = tii.isStoreToStackSlot(spill, slot);
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    if (!source || !stacks.hasInterval(slot))
      return {};
    const auto &slotRange = stacks.getInterval(slot);

    struct CallWindow {
      MachineInstr *setup;
      MachineInstr *destroy;
      double weight;
    };
    SmallVector<CallWindow, 2> calls;
    for (auto &block : *function) {
      for (auto &mi : block) {
        if (!mi.isCall() || !LIS->getSlotIndexes()->hasIndex(mi) ||
            !range->liveAt(LIS->getInstructionIndex(mi).getRegSlot()))
          continue;
        if (calls.size() == 2 || mi.isBundled() || mi.isTerminator() ||
            llvm::none_of(mi.operands(), [](const auto &op) { return op.isRegMask(); }))
          return {};

        MachineInstr *setup = nullptr;
        MachineInstr *destroy = nullptr;
        for (auto it = mi.getIterator(); it != block.begin();) {
          --it;
          if (it->isCall() || it->getOpcode() == tii.getCallFrameDestroyOpcode())
            break;
          if (it->getOpcode() == tii.getCallFrameSetupOpcode()) {
            setup = &*it;
            break;
          }
        }
        for (auto it = std::next(mi.getIterator()); it != block.end(); ++it) {
          if (it->isCall() || it->isTerminator() ||
              it->getOpcode() == tii.getCallFrameSetupOpcode())
            break;
          if (it->getOpcode() == tii.getCallFrameDestroyOpcode()) {
            destroy = &*it;
            break;
          }
        }
        if (!setup || !destroy || setup->isBundled() || destroy->isBundled() ||
            !LIS->getSlotIndexes()->hasIndex(*setup) || !LIS->getSlotIndexes()->hasIndex(*destroy))
          return {};
        const auto before = LIS->getInstructionIndex(*setup).getBaseIndex();
        const auto after = LIS->getInstructionIndex(*destroy).getDeadSlot();
        const auto *incoming = range->getVNInfoAt(before);
        // Moving to the frame markers must not cross another definition
        // of this value or extend the stack slot's previously reserved range.
        if (!incoming || range->getVNInfoAt(after) != incoming ||
            !slotRange.liveAt(before) || !slotRange.liveAt(after))
          return {};
        calls.push_back({setup, destroy, frequencies->getBlockFreqRelativeToEntryBlock(&block)});
      }
    }
    if (calls.empty())
      return {};

    double savings = 2.0 * frequencies->getBlockFreqRelativeToEntryBlock(load.getParent());
    for (const auto *copy : copies)
      savings += frequencies->getBlockFreqRelativeToEntryBlock(copy->getParent());
    for (const auto &call : calls)
      savings -= 3.0 * call.weight;
    if (savings <= 0.0)
      return {};

    SmallVector<MachineInstr *, 4> added;
    for (const auto &call : calls) {
      auto &block = *call.setup->getParent();
      auto *save = function->CloneMachineInstr(&spill);
      auto *use = save->findRegisterUseOperand(source, TRI);
      use->setReg(value);
      use->setIsKill(false);
      block.insert(call.setup->getIterator(), save);
      LIS->InsertMachineInstrInMaps(*save);
      added.push_back(save);

      auto *restore = function->CloneMachineInstr(&load);
      restore->getOperand(0).setReg(value);
      restore->getOperand(0).setIsDead(false);
      block.insert(std::next(call.destroy->getIterator()), restore);
      LIS->InsertMachineInstrInMaps(*restore);
      added.push_back(restore);
    }

    LIS->removeInterval(value);
    range = &LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    SmallVector<MCPhysReg, 8> hints;
    const bool fixed = project_flow::collectAllocationHints(*TRI, value, order,
                                                             hints, *function, VRM, Matrix);
    MCRegister bestHome;
    double bestCost = 0.0;
    const MCRegister link = TRI->getRARegister();
    for (MCRegister home : order) {
      if (!permitsArm64Register(home) || firstArm64SaveCost(home) ||
          (link && TRI->regsOverlap(link, home)) ||
          (fixed && !llvm::is_contained(hints, home)) ||
          Matrix->checkInterference(*range, home) != LiveRegMatrix::IK_Free)
        continue;
      double benefit = savings;
      for (auto [copy, original] : llvm::zip_equal(copies, sources))
        if (VRM->getPhys(original) != home)
          benefit -= frequencies->getBlockFreqRelativeToEntryBlock(copy->getParent());
      if (benefit > bestCost || (benefit > 0.0 && benefit == bestCost && home == oldHome)) {
        bestHome = home;
        bestCost = benefit;
      }
    }
    if (bestHome) {
      splitSpillJoinCalls += calls.size();
      return bestHome;
    }
    LIS->removeInterval(value);
    for (auto *mi : added) {
      LIS->RemoveMachineInstrFromMaps(*mi);
      mi->eraseFromParent();
    }
    range = &LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    return {};
  }

  void coalesceCallSplitJoinSources(ArrayRef<Register> sources, MCRegister home) {
    for (Register source : sources) {
      const MCRegister old = VRM->getPhys(source);
      const auto *rc = MRI->getRegClass(source);
      if (home == old || !rc->contains(home))
        continue;
      const auto initial = weightedElidedCopies(source);
      auto &range = LIS->getInterval(source);
      Matrix->unassign(range);
      const auto order = RegClassInfo->getOrder(rc);
      SmallVector<MCPhysReg, 8> hints;
      const bool fixed = project_flow::collectAllocationHints(*TRI, source, order,
                                                               hints, *function, VRM, Matrix);
      if ((fixed && !llvm::is_contained(hints, home)) ||
          Matrix->checkInterference(range, home) != LiveRegMatrix::IK_Free) {
        Matrix->assign(range, old);
        continue;
      }
      Matrix->assign(range, home);
      if (weightedElidedCopies(source) <= initial) {
        Matrix->unassign(range);
        Matrix->assign(range, old);
      }
    }
  }

  bool promoteSpillJoin(MachineInstr &load, ArrayRef<MachineInstr *> stores) {
    const Register old = load.getOperand(0).getReg();
    if (!canRenameRecovery(load, old, nullptr, true))
      return false;
    const auto *regClass = MRI->getRegClass(old);
    SmallVector<Register, 2> sources;
    for (const auto *store : stores) {
      const Register source = spillStoreSource(*store);
      if (!source.isVirtual() || !VRM->hasPhys(source) ||
          !(regClass = TRI->getCommonSubClass(regClass, MRI->getRegClass(source))))
        return false;
      sources.push_back(source);
    }

    const auto &tii = *function->getSubtarget().getInstrInfo();
    const double beforeCopies = Arm64RepairSpillJoinHome ? weightedElidedCopies() : 0.0;
    const MCRegister oldHome = VRM->getPhys(old);
    auto &oldRange = LIS->getInterval(old);
    Matrix->unassign(oldRange);
    const Register value = MRI->createVirtualRegister(regClass);
    VRM->grow();
    SmallVector<MachineInstr *, 2> copies;
    for (auto [store, source] : llvm::zip_equal(stores, sources)) {
      auto *copy = BuildMI(*store->getParent(), store->getIterator(), store->getDebugLoc(),
                           tii.get(TargetOpcode::COPY), value)
                       .add(*store->findRegisterUseOperand(source, TRI)).getInstr();
      LIS->ReplaceMachineInstrInMaps(*store, *copy);
      store->removeFromParent();
      copies.push_back(copy);
    }
    SmallVector<std::pair<MachineOperand *, bool>, 4> reads;
    for (auto &op : llvm::make_early_inc_range(MRI->use_operands(old))) {
      reads.emplace_back(&op, op.isKill());
      op.setReg(value);
      op.setIsKill(false);
    }
    auto *range = &LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    const auto order = RegClassInfo->getOrder(regClass);
    SmallVector<MCPhysReg, 8> hints;
    const bool fixed = project_flow::collectAllocationHints(*TRI, value, order,
                                                             hints, *function, VRM, Matrix);
    MCRegister chosen;
    double best = -1.0;
    for (MCRegister home : order) {
      if (!permitsArm64Register(home) || firstArm64SaveCost(home) ||
          (fixed && !llvm::is_contained(hints, home)) ||
          Matrix->checkInterference(*range, home) != LiveRegMatrix::IK_Free)
        continue;
      double elided = 0;
      for (auto [copy, source] : llvm::zip_equal(copies, sources))
        if (VRM->getPhys(source) == home)
          elided += frequencies->getBlockFreqRelativeToEntryBlock(copy->getParent());
      if (elided > best || (elided == best && home == oldHome)) {
        chosen = home;
        best = elided;
      }
    }
    if (!chosen && Arm64RepairSpillJoinHome) {
      BitVector banned(TRI->getNumRegs());
      for (unsigned phys = 1; phys < banned.size(); ++phys)
        if (firstArm64SaveCost(phys) ||
            (TRI->getRARegister() && TRI->regsOverlap(phys, TRI->getRARegister())))
          banned.set(phys);
      unsigned budget = 120;
      SmallVector<Placement, 8> moves;
      SmallVector<Register, 4> locked;
      const auto *previousBans = bannedLocations;
      bannedLocations = &banned;
      for (MCRegister home : order) {
        if (!budget || banned.test(home) || !permitsArm64Register(home) ||
            (fixed && !llvm::is_contained(hints, home)) ||
            Matrix->checkInterference(*range, home) != LiveRegMatrix::IK_VirtReg)
          continue;
        SmallPtrSet<const LiveInterval *, 4> blockers;
        for (const auto unit : TRI->regunits(home))
          for (const auto *part : Matrix->query(*range, unit).interferingVRegs())
            blockers.insert(part);
        if (blockers.size() != 1 || !place(*range, home, 1, locked, moves, budget))
          continue;
        if (weightedElidedCopies() >= beforeCopies) {
          chosen = home;
          Matrix->unassign(*range);
          break;
        }
        rollback(moves, 0);
      }
      bannedLocations = previousBans;
    }
    const bool tryCallSplit = !chosen && Arm64CallSplitSpillJoin;
    if (tryCallSplit)
      chosen = splitSpillJoinAtCalls(value, range, load, *stores.front(),
                                    copies, sources, order, oldHome);
    if (!chosen) {
      for (auto [op, kill] : reads) {
        op->setReg(old);
        op->setIsKill(kill);
      }
      LIS->removeInterval(value);
      for (auto [store, copy] : llvm::zip_equal(stores, copies)) {
        copy->getParent()->insert(copy->getIterator(), store);
        LIS->ReplaceMachineInstrInMaps(*copy, *store);
        copy->eraseFromParent();
      }
      Matrix->invalidateVirtRegs();
      Matrix->assign(oldRange, oldHome);
      return false;
    }

    for (auto *store : stores)
      function->deleteMachineInstr(store);
    LIS->removeInterval(old);
    LIS->RemoveMachineInstrFromMaps(load);
    load.eraseFromParent();
    Matrix->invalidateVirtRegs();
    SmallVector<LiveInterval *, 4> components;
    if (tryCallSplit) {
      LIS->splitSeparateComponents(*range, components);
      VRM->grow();
      Matrix->invalidateVirtRegs();
    }
    Matrix->assign(*range, chosen);
    for (auto *part : components)
      Matrix->assign(*part, chosen);
    if (tryCallSplit && Arm64CoalesceCallSplitJoin)
      coalesceCallSplitJoinSources(sources, chosen);
    return true;
  }

  void promoteSpillJoins() {
    if (!useArm64Costs || !Arm64RegisterSpillJoin ||
        function->getFunction().getSubprogram())
      return;
    const auto slots = privateFullSpillSlots();
    if (slots.empty())
      return;
    struct Access {
      SmallVector<MachineInstr *, 2> stores;
      SmallVector<MachineInstr *, 2> loads;
    };
    std::map<int, Access> candidates;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    for (auto &block : *function)
      for (auto &mi : block) {
        int fi = -1;
        if (tii.isStoreToStackSlot(mi, fi) && slots.contains(fi))
          candidates[fi].stores.push_back(&mi);
        else if (tii.isLoadFromStackSlot(mi, fi) && slots.contains(fi))
          candidates[fi].loads.push_back(&mi);
      }
    for (auto &[slot, access] : candidates) {
      if (access.loads.size() != 1 || access.stores.size() != 2)
        continue;
      auto &load = *access.loads.front();
      const auto *block = load.getParent();
      if (load.isBundled() || llvm::any_of(access.stores, [&](const auto *store) {
            return store->isBundled() || store->getParent() == block ||
                   !dom.isReachableFromEntry(store->getParent());
          }) || !dom.isReachableFromEntry(block))
        continue;

      // Every route to the reload must carry a value from a store in this
      // iteration or a dominating earlier one. The two definitions can
      // reach the use through different predecessors.
      SmallVector<const MachineBasicBlock *, 8> pending(block->predecessors());
      SmallPtrSet<const MachineBasicBlock *, 8> visited;
      SmallPtrSet<const MachineBasicBlock *, 2> definitions;
      bool safe = !pending.empty();
      while (safe && !pending.empty()) {
        const auto *pred = pending.pop_back_val();
        if (!visited.insert(pred).second)
          continue;
        if (llvm::any_of(access.stores, [&](const auto *store) { return store->getParent() == pred; })) {
          definitions.insert(pred);
          continue;
        }
        if (pred->pred_empty() || pred == &function->front() || pred->isEHPad() ||
            visited.size() > 32) {
          safe = false;
          break;
        }
        pending.append(pred->pred_begin(), pred->pred_end());
      }
      if (safe && definitions.size() == 2 && promoteSpillJoin(load, access.stores))
        ++registerSpillJoins;
    }
  }

  bool forwardLoopHeaderReload(MachineInstr &load,
                               ArrayRef<MachineInstr *> stores) {
    const Register old = load.getOperand(0).getReg();
    if (!canRenameRecovery(load, old))
      return false;
    const auto *rc = MRI->getRegClass(old);
    if (!TRI->isGeneralPurposeRegisterClass(rc))
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto bits = TRI->getRegSizeInBits(*rc).getFixedValue();
    struct Incoming {
      MachineInstr *store;
      MachineOperand *operand;
      Register reg;
      MCRegister home;
      bool kill;
      MachineInstr *copy = nullptr;
    };
    SmallVector<Incoming, 2> incoming;
    DenseMap<Register, MCRegister> sourceHomes;
    for (auto *store : stores) {
      if (store->isBundled())
        return false;
      const Register reg = spillStoreSource(*store);
      if (!reg)
        return false;
      MCRegister home;
      if (reg.isVirtual()) {
        if (!VRM->hasPhys(reg) || !LIS->hasInterval(reg) ||
            LIS->getInterval(reg).hasSubRanges())
          return false;
        rc = TRI->getCommonSubClass(rc, MRI->getRegClass(reg));
        if (!rc)
          return false;
        home = VRM->getPhys(reg);
        sourceHomes[reg] = home;
      } else if ((bits != 64 || StringRef(TRI->getName(reg)) != "XZR") &&
                 (bits != 32 || StringRef(TRI->getName(reg)) != "WZR")) {
        return false;
      }
      auto *operand = store->findRegisterUseOperand(reg, nullptr);
      incoming.push_back({store, operand, reg, home, operand->isKill()});
    }
    const auto oldHome = VRM->getPhys(old);
    Matrix->unassign(LIS->getInterval(old));
    for (auto [reg, home] : sourceHomes)
      Matrix->unassign(LIS->getInterval(reg));

    const Register value = MRI->createVirtualRegister(rc);
    VRM->grow();
    for (auto &src : incoming) {
      src.copy = BuildMI(*src.store->getParent(), src.store->getIterator(),
                         src.store->getDebugLoc(), tii.get(TargetOpcode::COPY),
                         value).addReg(src.reg).getInstr();
      LIS->InsertMachineInstrInMaps(*src.copy);
      src.operand->setReg(value);
      src.operand->setIsKill(false);
    }
    SmallVector<std::pair<MachineOperand *, bool>, 4> reads;
    for (auto &op : llvm::make_early_inc_range(MRI->use_operands(old))) {
      reads.emplace_back(&op, op.isKill());
      op.setReg(value);
      op.setIsKill(false);
    }
    const auto restoreSources = [&] {
      for (auto [reg, home] : sourceHomes) {
        LIS->removeInterval(reg);
        LIS->createAndComputeVirtRegInterval(reg);
      }
      Matrix->invalidateVirtRegs();
      for (auto [reg, home] : sourceHomes)
        Matrix->assign(LIS->getInterval(reg), home);
    };
    restoreSources();
    auto &range = LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    const auto order = RegClassInfo->getOrder(rc);
    SmallVector<MCPhysReg, 8> hints;
    const bool fixed = project_flow::collectAllocationHints(
        *TRI, value, order, hints, *function, VRM, Matrix);
    MCRegister chosen;
    double best = 0;
    const double savedReload =
        2 * frequencies->getBlockFreqRelativeToEntryBlock(load.getParent());
    for (MCRegister home : order) {
      if (!permitsArm64Register(home) || firstArm64SaveCost(home) ||
          (fixed && !llvm::is_contained(hints, home)) ||
          Matrix->checkInterference(range, home) != LiveRegMatrix::IK_Free)
        continue;
      double gain = savedReload;
      for (const auto &src : incoming)
        if (src.home != home)
          gain -= frequencies->getBlockFreqRelativeToEntryBlock(src.store->getParent());
      if (gain > best || (gain == best && gain > 0 && home == oldHome)) {
        chosen = home;
        best = gain;
      }
    }
    if (chosen) {
      for (auto [reg, home] : sourceHomes)
        MRI->clearKillFlags(reg);
      LIS->removeInterval(old);
      LIS->RemoveMachineInstrFromMaps(load);
      load.eraseFromParent();
      Matrix->invalidateVirtRegs();
      Matrix->assign(range, chosen);
      return true;
    }

    for (auto [reg, home] : sourceHomes)
      Matrix->unassign(LIS->getInterval(reg));
    for (auto [op, kill] : reads) {
      op->setReg(old);
      op->setIsKill(kill);
    }
    LIS->removeInterval(value);
    for (auto &src : incoming) {
      src.operand->setReg(src.reg);
      src.operand->setIsKill(src.kill);
      LIS->RemoveMachineInstrFromMaps(*src.copy);
      src.copy->eraseFromParent();
    }
    restoreSources();
    Matrix->assign(LIS->getInterval(old), oldHome);
    return false;
  }

  bool useCallSpillRegister(MachineInstr &store, MachineInstr &load) {
    if (store.getParent() != load.getParent() || store.isBundled() ||
        load.isBundled() || load.getNumDefs() != 1)
      return false;
    const Register from = spillStoreSource(store);
    const Register to = load.getOperand(0).getReg();
    if (!from.isVirtual() || !to.isVirtual() || !VRM->hasPhys(from) ||
        !VRM->hasPhys(to) || load.getOperand(0).getSubReg())
      return false;
    const auto *rc = TRI->getCommonSubClass(MRI->getRegClass(from),
                                            MRI->getRegClass(to));
    if (!rc || !TRI->isGeneralPurposeRegisterClass(rc))
      return false;
    unsigned calls = 0, distance = 0;
    const auto storeAt = LIS->getInstructionIndex(store);
    const auto loadAt = LIS->getInstructionIndex(load);
    if (storeAt >= loadAt)
      return false;
    for (const auto &mi : make_range(std::next(store.getIterator()), load.getIterator())) {
      if (++distance > 24 || mi.isBundled() || mi.isTerminator() || mi.isInlineAsm())
        return false;
      if (mi.isCall()) {
        ++calls;
        if (llvm::none_of(mi.operands(), [](const auto &op) { return op.isRegMask(); }))
          return false;
      }
    }
    if (calls != 1)
      return false;

    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &block = *store.getParent();
    const Register backup = MRI->createVirtualRegister(rc);
    VRM->grow();
    auto *save = BuildMI(block, store.getIterator(), store.getDebugLoc(),
                         tii.get(TargetOpcode::COPY), backup)
                     .add(*store.findRegisterUseOperand(from, nullptr)).getInstr();
    auto *restore = BuildMI(block, load.getIterator(), load.getDebugLoc(),
                            tii.get(TargetOpcode::COPY))
                        .add(load.getOperand(0)).addReg(backup, RegState::Kill).getInstr();
    LIS->ReplaceMachineInstrInMaps(store, *save);
    LIS->ReplaceMachineInstrInMaps(load, *restore);
    store.removeFromParent();
    load.removeFromParent();
    auto &range = LIS->createAndComputeVirtRegInterval(backup);
    Matrix->invalidateVirtRegs();
    MCRegister best;
    unsigned copies = 3;
    const MCRegister link = TRI->getRARegister();
    for (MCRegister candidate : RegClassInfo->getOrder(rc)) {
      if (!permitsArm64Register(candidate) || firstArm64SaveCost(candidate) ||
          (link && TRI->regsOverlap(link, candidate)) ||
          Matrix->checkInterference(range, candidate) != LiveRegMatrix::IK_Free)
        continue;
      unsigned cost = unsigned(candidate != VRM->getPhys(from)) +
                      unsigned(candidate != VRM->getPhys(to));
      if (cost < copies) {
        best = candidate;
        copies = cost;
      }
    }
    if (best) {
      Matrix->assign(range, best);
      if (Arm64LateCopyRecolor)
        arm64SpillBridges.insert(backup);
      function->deleteMachineInstr(&store);
      function->deleteMachineInstr(&load);
      ++forwardedSpillCopies;
      return true;
    }

    LIS->removeInterval(backup);
    block.insert(save->getIterator(), &store);
    block.insert(restore->getIterator(), &load);
    LIS->ReplaceMachineInstrInMaps(*save, store);
    LIS->ReplaceMachineInstrInMaps(*restore, load);
    save->eraseFromParent();
    restore->eraseFromParent();
    Matrix->invalidateVirtRegs();
    return false;
  }

  void useCallSpillRegisters() {
    if (!useArm64Costs || !Arm64UseCallSpillRegister ||
        function->getFunction().getSubprogram())
      return;
    const auto slots = privateFullSpillSlots();
    if (slots.empty())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    struct Pair {
      MachineInstr *store = nullptr;
      MachineInstr *load = nullptr;
      unsigned accesses = 0;
    };
    std::map<int, Pair> pairs;
    for (auto &bb : *function)
      for (auto &mi : bb) {
        int fi = -1;
        if (tii.isStoreToStackSlot(mi, fi) && slots.contains(fi)) {
          auto &pair = pairs[fi];
          pair.store = &mi;
          ++pair.accesses;
        } else if (tii.isLoadFromStackSlot(mi, fi) && slots.contains(fi)) {
          auto &pair = pairs[fi];
          pair.load = &mi;
          ++pair.accesses;
        }
      }
    for (auto &[slot, pair] : pairs)
      if (pair.accesses == 2 && pair.store && pair.load)
        useCallSpillRegister(*pair.store, *pair.load);
  }

  void forwardLoopHeaderSpills() {
    if (!useArm64Costs || !Arm64ForwardLoopHeaderSpill ||
        function->getFunction().getSubprogram())
      return;
    const auto slots = privateFullSpillSlots();
    if (slots.empty())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &info = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    for (auto *loop : info.getLoopsInPreorder()) {
      auto *header = loop->getHeader();
      auto *preheader = loop->getLoopPreheader();
      auto *latch = loop->getLoopLatch();
      if (header->pred_size() != 2 || !preheader || !latch ||
          latch == header || header->isEHPad())
        continue;
      DenseMap<int, MachineInstr *> entryStores, latchStores;
      for (auto [block, stores] : {std::pair{preheader, &entryStores},
                                   std::pair{latch, &latchStores}})
        for (auto &mi : *block) {
          int slot = -1;
          if (tii.isStoreToStackSlot(mi, slot) && slots.contains(slot))
            (*stores)[slot] = &mi;
        }
      DenseSet<int> written;
      for (auto it = header->begin(); it != header->end();) {
        auto &mi = *it++;
        int slot = -1;
        if (tii.isStoreToStackSlot(mi, slot)) {
          written.insert(slot);
          continue;
        }
        if (!tii.isLoadFromStackSlot(mi, slot) || !slots.contains(slot) ||
            written.contains(slot) || mi.isBundled())
          continue;
        auto *entryStore = entryStores.lookup(slot);
        auto *latchStore = latchStores.lookup(slot);
        if (!entryStore || !latchStore)
          continue;
        const auto source = spillStoreSource(*latchStore);
        const auto home = source ? assignedHome(source) : MCRegister();
        if (!home)
          continue;
        // A later load can already reuse the stored register when its home
        // survives. Count the second saving only after that home is overwritten.
        bool clobbered = false;
        bool reread = false;
        const auto end = latch->getFirstTerminator().getInstrIterator();
        for (auto next = std::next(latchStore->getIterator()); next != end; ++next) {
          int reloadSlot = -1;
          if (tii.isLoadFromStackSlot(*next, reloadSlot) && reloadSlot == slot) {
            reread = clobbered;
            break;
          }
          clobbered |= next->modifiesRegister(home, TRI) ||
              llvm::any_of(next->defs(), [&](const MachineOperand &def) {
                if (!def.getReg())
                  return false;
                const auto phys = assignedHome(def.getReg());
                return phys && TRI->regsOverlap(home, phys);
              });
        }
        if (reread && forwardLoopHeaderReload(mi, {entryStore, latchStore})) {
          ++registerSpillJoins;
          written.insert(slot);
        }
      }
    }
  }

  bool moveArm64SpillNextTo(MachineInstr &store, MachineInstr &other, int slot) {
    auto *block = store.getParent();
    auto restore = std::next(store.getIterator());
    if (&*restore == &other)
      return true;
    const Register value = spillStoreSource(store);
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    if (!value.isVirtual() || !LIS->hasInterval(value) || !VRM->hasPhys(value) ||
        !stacks.hasInterval(slot))
      return false;
    auto &range = LIS->getInterval(value);
    if (range.hasSubRanges())
      return false;
    unsigned count = 0;
    for (auto it = restore; it != other.getIterator(); ++it)
      if (++count > 16 || it->isCall() || it->isInlineAsm() || it->isTerminator() ||
          it->isBundled() || it->hasOrderedMemoryRef() || it->hasUnmodeledSideEffects() ||
          it->getFlag(MachineInstr::FrameSetup) || it->getFlag(MachineInstr::FrameDestroy) ||
          referencedSpillSlots(*it).contains(slot) ||
          it->readsWritesVirtualRegister(value).second)
        return false;
    const MCRegister home = VRM->getPhys(value);
    const double oldCopies = weightedElidedCopies();
    Matrix->unassign(range);
    block->splice(other.getIterator(), block, store.getIterator());
    LIS->handleMove(store, true);
    Matrix->invalidateVirtRegs();
    BitVector banned(TRI->getNumRegs());
    const MCRegister link = TRI->getRARegister();
    for (unsigned reg = 1; reg < banned.size(); ++reg)
      if (firstArm64SaveCost(reg) || (link && TRI->regsOverlap(link, MCRegister(reg))))
        banned.set(reg);
    unsigned budget = 96;
    SmallVector<Register, 4> locked;
    SmallVector<Placement, 8> changed;
    const auto *savedBans = bannedLocations;
    bannedLocations = &banned;
    const bool acceptable = place(range, home, 2, locked, changed, budget) &&
                            weightedElidedCopies() >= oldCopies;
    bannedLocations = savedBans;
    if (!acceptable) {
      rollback(changed, 0);
      block->splice(restore, block, store.getIterator());
      LIS->handleMove(store, true);
      Matrix->invalidateVirtRegs();
      Matrix->assign(range, home);
      return false;
    }
    MRI->clearKillFlags(value);
    const auto added = LIS->getInstructionIndex(store).getRegSlot();
    auto &stack = stacks.getInterval(slot);
    if (!stack.liveAt(added)) {
      const auto first = stack.empty() ? added : std::min(stack.beginIndex(), added);
      const auto last = stack.empty() ? added.getDeadSlot()
                                     : std::max(stack.endIndex(), added.getDeadSlot());
      stack.clear();
      stack.addSegment({first, last, stack.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
    }
    return true;
  }

  void groupHeaderSpillStores(MachineInstr &merged, int mergedSlot,
                              const DenseSet<int> &privateSlots) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    struct Position {
      MachineInstr *instruction;
      int slot;
    };
    SmallVector<Position, 3> following;
    for (auto it = std::next(merged.getIterator()); it != merged.getParent()->end(); ++it) {
      if (it->isCall() || it->isTerminator())
        break;
      int slot = -1;
      if (it->getOpcode() != merged.getOpcode() || it->isBundled() ||
          !tii.isStoreToStackSlot(*it, slot) || !privateSlots.contains(slot))
        continue;
      if (slot == mergedSlot || llvm::any_of(following, [slot](const auto &p) {
            return p.slot == slot;
          }))
        break;
      following.push_back({&*it, slot});
      if (following.size() == 3)
        break;
    }
    if (following.empty() ||
        !moveArm64SpillNextTo(merged, *following.front().instruction, mergedSlot))
      return;
    if (Arm64PairHeaderSpillStores >= 2 && following.size() == 3)
      moveArm64SpillNextTo(*following[1].instruction, *following[2].instruction, following[1].slot);
  }

  void mergeLoopHeaderStores() {
    if (!useArm64Costs || !Arm64MergeLoopHeaderStores ||
        function->getFunction().getSubprogram())
      return;
    const auto slots = privateFullSpillSlots();
    if (slots.empty())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    for (const auto *loop : loops.getLoopsInPreorder()) {
      auto *header = loop->getHeader();
      auto *entry = loop->getLoopPreheader();
      auto *latch = loop->getLoopLatch();
      if (!entry || !latch || latch == header || header->isEHPad() ||
          header->pred_size() != 2 || latch->succ_size() != 2)
        continue;
      auto *exit = *llvm::find_if(latch->successors(), [header](auto *bb) { return bb != header; });
      if (loop->contains(exit) || exit->isEHPad())
        continue;

      for (int slot : slots) {
        if (!stacks.hasInterval(slot))
          continue;
        SmallVector<MachineInstr *, 2> stores;
        SmallVector<MachineInstr *, 2> trailingLoads;
        for (auto *block : {entry, latch}) {
          MachineInstr *lastStore = nullptr;
          for (auto &mi : *block) {
            int fi = -1;
            if (tii.isStoreToStackSlot(mi, fi) && fi == slot)
              lastStore = &mi;
          }
          if (lastStore && !lastStore->isBundled())
            stores.push_back(lastStore);
        }
        if (stores.size() != 2)
          continue;
        const Register source = spillStoreSource(*stores.front());
        if (!source.isVirtual() || !VRM->hasPhys(source) || !LIS->hasInterval(source) ||
            spillStoreSource(*stores.back()) != source)
          continue;
        const auto &range = LIS->getInterval(source);
        if (range.hasSubRanges() ||
            !range.liveAt(LIS->getMBBStartIdx(header)))
          continue;

        const auto reaches = [&](MachineInstr &store) {
          const auto first = LIS->getInstructionIndex(store).getRegSlot(true);
          const auto last = LIS->getMBBEndIdx(store.getParent()).getPrevSlot();
          const auto *value = range.getVNInfoAt(first);
          if (!value || range.getVNInfoAt(last) != value) {
            if (!ReportPath.empty())
              errs() << "loop-store different reaching value " << store;
            return false;
          }
          for (auto it = std::next(store.getIterator()); it != store.getParent()->end(); ++it) {
            if (!referencedSpillSlots(*it).contains(slot))
              continue;
            int fi = -1;
            const Register restored = tii.isLoadFromStackSlot(*it, fi);
            if (fi != slot || !restored || restored == source ||
                !canRenameRecovery(*it, restored) ||
                MRI->getRegClass(restored) != MRI->getRegClass(source) ||
                llvm::any_of(MRI->use_operands(restored), [&](const MachineOperand &op) {
                  const auto *consumer = op.getParent();
                  return consumer->getParent() != store.getParent() ||
                         !LIS->getSlotIndexes()->hasIndex(*consumer) ||
                         range.getVNInfoAt(LIS->getInstructionIndex(*consumer).getRegSlot(true)) != value;
                })) {
              if (!ReportPath.empty())
                errs() << "loop-store cannot reuse reaching definition " << *it;
              return false;
            }
            trailingLoads.push_back(&*it);
          }
          return true;
        };
        if (!llvm::all_of(stores, [&](auto *store) { return reaches(*store); })) {
          if (!ReportPath.empty())
            errs() << "loop-store live use rejected " << function->getName()
                   << " " << header->getNumber() << " frame " << slot << '\n';
          continue;
        }

        // The exit must not read the newly stored version before overwriting it.
        SmallVector<const MachineBasicBlock *, 8> pending{exit};
        SmallPtrSet<const MachineBasicBlock *, 8> visited;
        bool observable = false;
        while (!pending.empty() && !observable) {
          auto *block = pending.pop_back_val();
          if (!visited.insert(block).second)
            continue;
          bool overwrites = false;
          for (const auto &mi : *block) {
            if (!referencedSpillSlots(mi).contains(slot))
              continue;
            int fi = -1;
            overwrites = bool(tii.isStoreToStackSlot(mi, fi)) && fi == slot;
            observable = !overwrites;
            break;
          }
          if (!overwrites && !observable)
            pending.append(block->succ_begin(), block->succ_end());
        }
        if (observable) {
          if (!ReportPath.empty())
            errs() << "loop-store exit reads " << function->getName()
                   << " " << header->getNumber() << " frame " << slot << '\n';
          continue;
        }

        for (auto *load : trailingLoads) {
          const Register restored = load->getOperand(0).getReg();
          Matrix->unassign(LIS->getInterval(restored));
          for (auto &op : llvm::make_early_inc_range(MRI->use_operands(restored))) {
            op.setReg(source);
            op.setIsKill(false);
          }
          LIS->removeInterval(restored);
          LIS->RemoveMachineInstrFromMaps(*load);
          load->eraseFromParent();
          ++forwardedSpillReloads;
        }
        MRI->clearKillFlags(source);
        Matrix->invalidateVirtRegs();
        auto *store = function->CloneMachineInstr(stores.front());
        store->findRegisterUseOperand(source, nullptr)->setIsKill(false);
        header->insert(header->SkipPHIsAndLabels(header->begin()), store);
        LIS->InsertMachineInstrInMaps(*store);
        for (auto *old : stores)
          eraseSpillStore(*old, source);
        if (Arm64PairHeaderSpillStores)
          groupHeaderSpillStores(*store, slot, slots);
        const auto added = LIS->getInstructionIndex(*store).getRegSlot();
        auto &stack = stacks.getInterval(slot);
        if (!stack.liveAt(added)) {
          const auto first = stack.empty() ? added : std::min(stack.beginIndex(), added);
          const auto last = stack.empty() ? added.getDeadSlot()
                                         : std::max(stack.endIndex(), added.getDeadSlot());
          stack.clear();
          stack.addSegment({first, last, stack.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
        }
        ++sunkLoopSpillStores;
      }
    }
  }

  bool isArm64IncomingArgumentStore(const MachineInstr &store) const {
    const auto &entry = function->front();
    if (store.getParent() != &entry)
      return false;
    const auto saved = spillStoreSource(store);
    auto incoming = saved;
    const MachineInstr *capture = &store;
    if (saved.isVirtual()) {
      capture = MRI->getUniqueVRegDef(saved);
      if (!capture || capture->getParent() != &entry || !capture->isCopy() ||
          !capture->getOperand(1).isReg() || capture->getOperand(1).isUndef() ||
          capture->getOperand(1).getSubReg())
        return false;
      incoming = capture->getOperand(1).getReg();
    }
    return incoming.isPhysical() && entry.isLiveIn(incoming) &&
           llvm::none_of(make_range(entry.instr_begin(), capture->getIterator()),
                         [&](const auto &mi) { return mi.modifiesRegister(incoming, TRI); });
  }

  void reuseVersionedSpillReloads() {
    if (!useArm64Costs || !Arm64VersionedSpillReloads ||
        function->getFunction().getSubprogram())
      return;
    const auto slots = privateFullSpillSlots();
    if (slots.empty())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const unsigned maxDepth = std::min(Arm64VersionedSpillReloads.getValue(), 8u);
    const auto frequency = [&](const MachineInstr *load) {
      return frequencies->getBlockFreqRelativeToEntryBlock(load->getParent());
    };

    struct SlotAccess {
      SmallVector<MachineInstr *, 8> loads;
      SmallVector<const MachineInstr *, 4> stores;
    };
    std::map<int, SlotAccess> access;
    BitVector unsafe(function->getNumBlockIDs());
    for (auto &block : *function) {
      if (!dom.isReachableFromEntry(&block) || block.isEHPad()) {
        unsafe.set(block.getNumber());
        continue;
      }
      for (auto &mi : block) {
        if (mi.isBundled() || (mi.isCall() &&
            llvm::none_of(mi.operands(), [](const auto &op) { return op.isRegMask(); })))
          unsafe.set(block.getNumber());
        int fi = -1;
        if (const Register load = tii.isLoadFromStackSlot(mi, fi);
            load && slots.contains(fi) && !mi.isBundled() &&
            canRenameRecovery(mi, load, nullptr, true)) {
          access[fi].loads.push_back(&mi);
        } else if (tii.isStoreToStackSlot(mi, fi) && slots.contains(fi)) {
          access[fi].stores.push_back(&mi);
        }
      }
    }
    for (auto &[slot, transfers] : access) {
      const bool invariant = transfers.stores.size() == 1;
      if ((!Arm64ReuseInvariantReloads && invariant) || transfers.stores.empty() ||
          transfers.loads.size() < 2)
        continue;
      if (invariant && Arm64PreferIncomingSpills &&
          !isArm64IncomingArgumentStore(*transfers.stores.front()))
        continue;
      if (invariant && !llvm::all_of(transfers.loads, [&, store = transfers.stores.front()](const auto *load) {
            return dom.dominates(store, load);
          }))
        continue;
      const unsigned homePolicy = invariant ? Arm64ReuseInvariantReloads.getValue() - 1
                                            : Arm64VersionedReloadHomes.getValue();
      const auto &loads = transfers.loads;
      BitVector writes(function->getNumBlockIDs());
      DenseMap<const MachineBasicBlock *, SmallVector<const MachineInstr *, 2>> localStores;
      for (const auto *store : transfers.stores) {
        writes.set(store->getParent()->getNumber());
        localStores[store->getParent()].push_back(store);
      }
      // Stop backward traversal at the source load. A loop may execute
      // the same store with a different value, so matching the store
      // instruction alone would not establish equivalence.
      const auto unchanged = [&](const MachineInstr *anchor, const MachineInstr *load) {
        const auto *from = anchor->getParent();
        const auto *to = load->getParent();
        if (unsafe.test(from->getNumber()) || unsafe.test(to->getNumber()))
          return false;
        if (from == to)
          return llvm::none_of(localStores.lookup(from), [&](const MachineInstr *store) {
            return dom.dominates(anchor, store) && dom.dominates(store, load);
          });
        if (llvm::any_of(localStores.lookup(from), [&](const MachineInstr *store) {
              return dom.dominates(anchor, store);
            }) ||
            llvm::any_of(localStores.lookup(to), [&](const MachineInstr *store) {
              return dom.dominates(store, load);
            }))
          return false;
        SmallVector<const MachineBasicBlock *, 8> pending(to->predecessors());
        SmallPtrSet<const MachineBasicBlock *, 8> visited;
        while (!pending.empty()) {
          const auto *pred = pending.pop_back_val();
          if (pred == from || !visited.insert(pred).second)
            continue;
          // Revisiting the destination means traversing its entire block
          // on a backedge, including writes after the original read.
          if (visited.size() > 32 || unsafe.test(pred->getNumber()) ||
              writes.test(pred->getNumber()))
            return false;
          pending.append(pred->pred_begin(), pred->pred_end());
        }
        return true;
      };

      DenseMap<const MachineBasicBlock *, SmallVector<unsigned, 4>> byBlock;
      for (unsigned i = 0; i < loads.size(); ++i)
        byBlock[loads[i]->getParent()].push_back(i);
      SmallVector<SmallVector<unsigned, 4>, 16> followers(loads.size());
      for (unsigned i = 0; i < loads.size(); ++i) {
        const auto *load = loads[i];
        auto *node = dom.getNode(load->getParent());
        for (unsigned depth = 0; node && depth <= maxDepth; ++depth, node = node->getIDom())
          for (unsigned a : byBlock.lookup(node->getBlock())) {
            if (i == a || !dom.dominates(loads[a], load) ||
                !loads[a]->isIdenticalTo(*load, MachineInstr::IgnoreVRegDefs) ||
                MRI->getRegClass(loads[a]->getOperand(0).getReg()) !=
                    MRI->getRegClass(load->getOperand(0).getReg()) ||
                !unchanged(loads[a], load))
              continue;
            followers[a].push_back(i);
          }
      }
      SmallVector<std::pair<double, unsigned>, 16> priority;
      for (unsigned a = 0; a < loads.size(); ++a) {
        double saving = 0;
        for (unsigned i : followers[a])
          saving += frequency(loads[i]);
        if (saving > 0.0)
          priority.emplace_back(saving, a);
      }
      llvm::stable_sort(priority, [](const auto &a, const auto &b) { return a.first > b.first; });
      BitVector used(loads.size());
      for (const auto &[saving, a] : priority) {
        if (used.test(a))
          continue;
        const MCRegister anchorHome = VRM->getPhys(loads[a]->getOperand(0).getReg());
        SmallVector<unsigned, 8> selected;
        for (unsigned i : followers[a])
          if (!used.test(i) && (homePolicy < 2 ||
              VRM->getPhys(loads[i]->getOperand(0).getReg()) == anchorHome))
            selected.push_back(i);
        llvm::stable_sort(selected, [&](unsigned x, unsigned y) {
          return frequency(loads[x]) > frequency(loads[y]);
        });
        if (selected.size() > 8)
          selected.resize(8);
        SmallVector<MachineInstr *, 8> defs{loads[a]};
        for (unsigned i : selected)
          defs.push_back(loads[i]);
        while (defs.size() > 1) {
          const MCRegister required = homePolicy ? anchorHome : MCRegister();
          if (tryHoistRecoveries(*loads[a]->getParent(), defs, nullptr, 0.0, false,
                                 loads[a], required)) {
            used.set(a);
            for (unsigned i : ArrayRef<unsigned>(selected).take_front(defs.size() - 1))
              used.set(i);
            reusedVersionedSpillReloads += defs.size() - 1;
            break;
          }
          defs.pop_back();
        }
      }
    }
  }

  bool collectArm64RecoveryAnchors(const MachineInstr &target,
                                  MachineBasicBlock &block,
                                  MachineBasicBlock::instr_iterator before,
                                  SmallPtrSetImpl<MachineBasicBlock *> &active,
                                  SmallPtrSetImpl<MachineBasicBlock *> &complete,
                                  SmallSetVector<MachineInstr *, 4> &anchors,
                                  unsigned &budget) const {
    if (!budget || block.isEHPad() || !active.insert(&block).second)
      return false;
    --budget;
    if (complete.contains(&block)) {
      active.erase(&block);
      return true;
    }
    const auto *rc = MRI->getRegClass(target.getOperand(0).getReg());
    for (auto it = before; it != block.instr_begin();) {
      auto &mi = *--it;
      if (mi.isCall() || mi.isInlineAsm() || mi.isBundled())
        return false;
      if (!mi.getNumExplicitOperands() || !mi.getOperand(0).isReg() ||
          !mi.isIdenticalTo(target, MachineInstr::IgnoreVRegDefs))
        continue;
      const Register reg = mi.getOperand(0).getReg();
      if (!canRenameRecovery(mi, reg) || MRI->getRegClass(reg) != rc)
        continue;
      anchors.insert(&mi);
      complete.insert(&block);
      active.erase(&block);
      return anchors.size() <= 4;
    }
    if (block.pred_empty())
      return false;
    for (auto *pred : block.predecessors())
      if (!collectArm64RecoveryAnchors(target, *pred, pred->instr_end(), active,
                                     complete, anchors, budget))
        return false;
    complete.insert(&block);
    active.erase(&block);
    return true;
  }

  bool assignJoinedArm64Recoveries(MachineInstr &discard,
                                   ArrayRef<MachineInstr *> anchors,
                                   double savings) {
    struct Original {
      Register reg;
      MCRegister home;
    };
    struct Operand {
      MachineOperand *operand;
      Register before;
      bool killed;
    };
    SmallVector<Original, 5> originals;
    SmallVector<Operand, 24> operands;
    SmallSetVector<MCRegister, 5> originalHomes;
    for (auto *mi : anchors) {
      const Register v = mi->getOperand(0).getReg();
      originals.push_back({v, VRM->getPhys(v)});
      originalHomes.insert(originals.back().home);
      for (auto &op : MRI->reg_operands(v))
        operands.push_back({&op, v, op.isUse() && op.isKill()});
    }
    const Register removed = discard.getOperand(0).getReg();
    originals.push_back({removed, VRM->getPhys(removed)});
    originalHomes.insert(originals.back().home);
    for (auto &op : MRI->use_operands(removed))
      operands.push_back({&op, removed, op.isKill()});

    const double oldCopies = weightedElidedCopies();
    for (const auto &original : originals)
      Matrix->unassign(LIS->getInterval(original.reg));
    const auto *rc = MRI->getRegClass(removed);
    const Register value = MRI->createVirtualRegister(rc);
    VRM->grow();
    for (const auto &change : operands) {
      change.operand->setReg(value);
      if (change.killed)
        change.operand->setIsKill(false);
    }
    auto &range = LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    const auto order = RegClassInfo->getOrder(rc);
    SmallVector<MCPhysReg, 16> hints;
    const bool fixed = project_flow::collectAllocationHints(*TRI, value, order, hints,
                                                            *function, VRM, Matrix);
    SmallSetVector<MCRegister, 16> homes;
    for (MCRegister home : originalHomes)
      if (llvm::is_contained(order, home))
        homes.insert(home);
    for (MCRegister home : order)
      homes.insert(home);
    const MCRegister link = TRI->getRARegister();
    for (MCRegister home : homes) {
      if ((link && TRI->regsOverlap(home, link)) || firstArm64SaveCost(home) ||
          !permitsArm64Register(home) || (fixed && !llvm::is_contained(hints, home)) ||
          Matrix->checkInterference(range, home) != LiveRegMatrix::IK_Free)
        continue;
      Matrix->assign(range, home);
      if (weightedElidedCopies() + savings >= oldCopies) {
        for (const auto &original : originals)
          LIS->removeInterval(original.reg);
        LIS->RemoveMachineInstrFromMaps(discard);
        discard.eraseFromParent();
        Matrix->invalidateVirtRegs();
        return true;
      }
      Matrix->unassign(range);
    }
    LIS->removeInterval(value);
    for (const auto &change : operands) {
      change.operand->setReg(change.before);
      if (change.killed)
        change.operand->setIsKill(true);
    }
    Matrix->invalidateVirtRegs();
    for (const auto &original : originals)
      Matrix->assign(LIS->getInterval(original.reg), original.home);
    return false;
  }

  void joinArm64RematerializedValues() {
    if (!useArm64Costs || !Arm64JoinRematerializedValues ||
        function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const unsigned modes = Arm64JoinRematerializedValues;
    for (auto &block : *function) {
      if (block.isEHPad() || !dom.isReachableFromEntry(&block))
        continue;
      for (auto it = block.instr_begin(); it != block.instr_end();) {
        auto &mi = *it++;
        if (!mi.getNumExplicitOperands() || !mi.getOperand(0).isReg())
          continue;
        const Register v = mi.getOperand(0).getReg();
        if (!v.isVirtual() || !spillProducts.contains(v) || !canRenameRecovery(mi, v))
          continue;
        unsigned cost = (modes & 1) ? arm64AddressInstructions(v, &mi) : 0;
        if (!cost && (modes & 2) && isArm64SmallLiteralRecovery(mi, v))
          cost = 1;
        if (!cost || tii.isPredicated(mi))
          continue;
        SmallPtrSet<MachineBasicBlock *, 8> active, complete;
        SmallSetVector<MachineInstr *, 4> anchors;
        unsigned budget = 12;
        if (!collectArm64RecoveryAnchors(mi, block, mi.getIterator(), active,
                                        complete, anchors, budget) || anchors.empty())
          continue;
        const double savings = cost * frequencies->getBlockFreqRelativeToEntryBlock(&block);
        if (assignJoinedArm64Recoveries(mi, anchors.getArrayRef(), savings))
          ++reusedAddressRematerializations;
      }
    }
  }

  void advanceArm64Rematerializations() {
    if (!useArm64Costs || !Arm64AdvanceRematerializations ||
        function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const unsigned mode = Arm64AdvanceRematerializations;
    const auto link = TRI->getRARegister();
    for (auto &bb : *function) {
      if (bb.isEHPad())
        continue;
      for (auto it = bb.begin(); it != bb.end();) {
        auto &mi = *it++;
        if (it == bb.end() || !mi.getNumExplicitOperands() || !mi.getOperand(0).isReg())
          continue;
        const Register value = mi.getOperand(0).getReg();
        if (!value.isVirtual() || !spillProducts.contains(value) || !canRenameRecovery(mi, value) ||
            !it->readsWritesVirtualRegister(value).first)
          continue;
        if (!((mode & 1) && arm64AddressInstructions(value, &mi)) &&
            !((mode & 2) && isArm64SmallLiteralRecovery(mi, value)))
          continue;
        if ((mode & 8) && !arm64UsesAsAddress(*it, value))
          continue;
        auto &range = LIS->getInterval(value);
        if (range.size() != 1 || LIS->intervalIsInOneMBB(range) != &bb)
          continue;
        const MCRegister home = VRM->getPhys(value);
        if (link && TRI->regsOverlap(home, link))
          continue;
        auto position = mi.getIterator();
        MCRegister earlierHome = home;
        for (unsigned distance = 0; distance < std::min(Arm64RematerializationLead.getValue(), 12u) &&
                                  position != bb.instr_begin(); ++distance) {
          auto crossed = std::prev(position);
          if (!LIS->getSlotIndexes()->hasIndex(*crossed) || crossed->isCall() ||
              crossed->isInlineAsm() || crossed->isBundled() || crossed->isTerminator() ||
              crossed->hasUnmodeledSideEffects() || crossed->hasOrderedMemoryRef() ||
              crossed->getFlag(MachineInstr::FrameSetup) ||
              crossed->getFlag(MachineInstr::FrameDestroy))
            break;
          const auto start = LIS->getInstructionIndex(*crossed).getBaseIndex().getPrevSlot();
          if (!Matrix->checkInterference(start, range.beginIndex(), home)) {
            earlierHome = home;
          } else {
            if (!(mode & 4))
              break;
            MCRegister alternative;
            const double oldCopies = copyBenefit(range, home);
            SmallVector<MCPhysReg, 16> hints;
            const auto order = RegClassInfo->getOrder(MRI->getRegClass(value));
            const bool fixed = project_flow::collectAllocationHints(*TRI, value, order, hints,
                                                                    *function, VRM, Matrix);
            for (MCRegister phys : order)
              if (!TRI->regsOverlap(home, phys) && permitsArm64Register(phys) &&
                  !firstArm64SaveCost(phys) && (!link || !TRI->regsOverlap(phys, link)) &&
                  (!fixed || llvm::is_contained(hints, phys)) &&
                  !Matrix->checkInterference(start, range.endIndex(), phys) &&
                  copyBenefit(range, phys) >= oldCopies) {
                alternative = phys;
                break;
              }
            if (!alternative)
              break;
            earlierHome = alternative;
          }
          position = crossed;
        }
        if (position == mi.getIterator())
          continue;
        Matrix->unassign(range);
        bb.splice(position, &bb, mi.getIterator());
        LIS->handleMove(mi, true);
        Matrix->invalidateVirtRegs();
        Matrix->assign(range, earlierHome);
        ++advancedArm64Rematerializations;
      }
    }
  }

  void reuseAddressRematerializations() {
    if (!useArm64Costs || !Arm64LateAddressRematWindow ||
        function->getFunction().getSubprogram())
      return;
    const unsigned window = std::min(Arm64LateAddressRematWindow.getValue(), 64u);
    for (auto &block : *function) {
      if (block.isEHPad())
        continue;
      std::map<Register, SmallVector<MachineInstr *, 4>> byOriginal;
      for (auto &mi : block) {
        if (mi.getNumExplicitDefs() != 1 || !mi.getNumExplicitOperands() ||
            !mi.getOperand(0).isReg())
          continue;
        const Register reg = mi.getOperand(0).getReg();
        if (!reg.isVirtual() || !spillProducts.contains(reg) ||
            !arm64AddressInstructions(reg, &mi) || !canRenameRecovery(mi, reg))
          continue;
        const Register original = VRM->getOriginal(reg);
        if (original != reg && llvm::all_of(MRI->use_nodbg_operands(reg), [&](const auto &op) {
              return op.getParent()->getParent() == &block;
            }))
          byOriginal[original].push_back(&mi);
      }
      for (auto &[original, definitions] : byOriginal) {
        for (unsigned begin = 0; begin + 1 < definitions.size();) {
          auto *first = definitions[begin];
          const Register reg = first->getOperand(0).getReg();
          const auto start = LIS->getInstructionIndex(*first);
          unsigned end = begin + 1;
          while (end < definitions.size() && end - begin < 8) {
            const auto *other = definitions[end];
            const Register next = other->getOperand(0).getReg();
            if (MRI->getRegClass(reg) != MRI->getRegClass(next) ||
                !first->isIdenticalTo(*other, MachineInstr::IgnoreVRegDefs) ||
                start.getApproxInstrDistance(LIS->getInterval(next).endIndex()) > int(window))
              break;
            ++end;
          }
          while (end > begin + 1) {
            const auto group = ArrayRef<MachineInstr *>(definitions).slice(begin, end - begin);
            if (tryHoistRecoveries(block, group, nullptr, 0.0, false, first)) {
              reusedAddressRematerializations += group.size() - 1;
              break;
            }
            --end;
          }
          begin = end;
        }
      }
    }
  }

  bool isX86FrameAddress(const MachineInstr &mi) const {
    if (!archPolicyFor(function->getTarget().getTargetTriple()).x86)
      return false;
    const auto &subtarget = function->getSubtarget();
    if (!HoistX86FrameAddressRecoveries ||
        function->hasInlineAsm() || mi.mayLoadOrStore() ||
        subtarget.getInstrInfo()->getName(mi.getOpcode()) != "LEA64r" ||
        mi.getNumExplicitOperands() != 6)
      return false;
    const auto &base = mi.getOperand(1);
    const auto &scale = mi.getOperand(2);
    const auto &index = mi.getOperand(3);
    const auto &offset = mi.getOperand(4);
    const auto &segment = mi.getOperand(5);
    return base.isFI() && scale.isImm() && scale.getImm() == 1 &&
           index.isReg() && !index.getReg() && offset.isImm() &&
           segment.isReg() && !segment.getReg() &&
           !base.getTargetFlags() &&
           !function->getFrameInfo().isVariableSizedObjectIndex(base.getIndex());
  }

  SmallVector<MachineOperand *, 4> matchingX86FrameLoads(
      const MachineLoop &loop, const MachineInstr &address) const {
    SmallVector<MachineOperand *, 4> bases;
    if (!RebaseX86FrameLoads || !isX86FrameAddress(address))
      return bases;
    const int index = address.getOperand(1).getIndex();
    if (function->getFrameInfo().isSpillSlotObjectIndex(index))
      return bases;
    const int64_t offset = address.getOperand(4).getImm();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    for (auto *bb : loop.blocks())
      for (auto &mi : *bb) {
        auto opcode = tii.getName(mi.getOpcode());
        if (mi.getNumExplicitOperands() != 6 || mi.isBundled() ||
            mi.hasOrderedMemoryRef() ||
            !(opcode == "MOV64rm" || opcode == "MOV32rm" || opcode == "MOV16rm"))
          continue;
        auto &base = mi.getOperand(1);
        const auto &scale = mi.getOperand(2);
        const auto &reg = mi.getOperand(3);
        const auto &disp = mi.getOperand(4);
        const auto &segment = mi.getOperand(5);
        if (base.isFI() && base.getIndex() == index && !base.getTargetFlags() &&
            scale.isImm() && scale.getImm() == 1 && reg.isReg() && !reg.getReg() &&
            disp.isImm() && disp.getImm() == offset &&
            segment.isReg() && !segment.getReg())
          bases.push_back(&base);
      }
    return bases;
  }

  std::pair<int, std::int64_t> frameAddressKey(const MachineInstr &mi) const {
    return {mi.getOperand(1).getIndex(), mi.getOperand(2).getImm()};
  }

  void rememberFrameAddressDefs(const MachineFunction &mf) {
    originalFrameAddressDefs.clear();
    originalFrameAddresses.clear();
    if (!ShareFrameSpillRecoveries || !archPolicyFor(mf.getTarget().getTargetTriple()).thumb)
      return;
    for (const auto &bb : mf)
      for (const auto &mi : bb)
        if (isThumbFrameAddress(mi)) {
          originalFrameAddressDefs.insert(&mi);
          originalFrameAddresses.insert(frameAddressKey(mi));
        }
  }

  bool isNewFrameSpillRecovery(const MachineInstr &mi) const {
    return ShareFrameSpillRecoveries && !originalFrameAddressDefs.contains(&mi) &&
           originalFrameAddresses.count(frameAddressKey(mi));
  }

  void hoistRepeatedLoopRecoveries(bool recolorStackOnly = false) {
    // Debug info does not change which values may be recreated: a symbolic
    // address is a pure constant. The Thumb address windows need the same
    // hoisting as the arm64 path even when the build carries DWARF.
    const bool thumbAddressOnly = priceAddressWindows() && !recolorStackOnly;
    if (function->getFunction().getSubprogram() && !thumbAddressOnly)
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    if (loops.empty() && !ShareDominatedReloads && !PromotePrivateSpills)
      return;
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    struct Slot {
      SmallVector<MachineInstr *, 2> stores;
      bool escaped = false;
    };
    DenseMap<int, Slot> slots;
    for (auto &bb : *function)
      for (auto &mi : bb) {
        SmallSetVector<int, 2> refs;
        for (const auto &op : mi.operands())
          if (op.isFI())
            refs.insert(op.getIndex());
        for (const auto *mem : mi.memoperands())
          if (auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue()))
            refs.insert(fixed->getFrameIndex());
        for (int fi : refs) {
          auto &slot = slots[fi];
          int actual = -1;
          if (!isFullSpillAccess(mi, fi) || mi.hasOrderedMemoryRef() || tii.isPredicated(mi))
            slot.escaped = true;
          else if (tii.isStoreToStackSlot(mi, actual) && actual == fi)
            slot.stores.push_back(&mi);
          else if (!tii.isLoadFromStackSlot(mi, actual) || actual != fi)
            slot.escaped = true;
        }
      }
    const auto frequency = [&](const MachineBasicBlock *bb) {
      return frequencies->getBlockFreqRelativeToEntryBlock(bb);
    };
    const bool riscv = function->getTarget().getTargetTriple().isRISCV();
    const bool privateFrame = !function->hasInlineAsm() && !function->hasEHFunclets() &&
                              !function->getFrameInfo().isFrameAddressTaken();
    const auto preorder = recolorStackOnly || HoistRepeatedLoopRecoveries ||
                                  HoistFrameAddressRecoveries || HoistX86FrameAddressRecoveries ||
                                  ShareFrameSpillRecoveries ||
                                  Arm64HoistPrivateLoopReloads || Arm64HoistLoopAddressRecoveries ||
                                  Arm64HoistLoopLiteralRecoveries || thumbAddressOnly
                              ? loops.getLoopsInPreorder()
                              : SmallVector<MachineLoop *, 4>{};
    for (auto *loop : llvm::reverse(preorder)) {
      auto *entry = loop->getLoopPreheader();
      if (!entry || entry->isEHPad() || frequency(entry) >= frequency(loop->getHeader()))
        continue;
      auto safeSlot = [&](int fi) {
        auto it = slots.find(fi);
        if (it == slots.end() || it->second.escaped)
          return false;
        return llvm::none_of(it->second.stores, [&](auto *store) {
                 return loop->contains(store->getParent());
               }) && llvm::any_of(it->second.stores, [&](auto *store) {
                 if (store->getParent() != entry)
                   return dom.dominates(store->getParent(), entry);
                 auto term = entry->getFirstTerminator();
                 return term == entry->end() || dom.dominates(store, &*term);
               });
      };
      struct Recovery {
        SmallVector<MachineInstr *, 4> definitions;
        double restoralFrequency;
        unsigned unitCost;
        bool frameAddress, globalAddress, smallLiteral;
      };
      SmallVector<Recovery, 16> groups;
      for (auto *bb : loop->blocks())
        for (auto &mi : *bb) {
          if (!mi.getNumExplicitOperands() || mi.getNumDefs() != 1 ||
              !mi.getOperand(0).isReg() || !mi.getOperand(0).isDef() ||
              mi.getOperand(0).getSubReg() || mi.isBundled() || mi.isImplicitDef() ||
              mi.isNotDuplicable() || mi.hasUnmodeledSideEffects() || tii.isPredicated(mi))
            continue;
          Register reg = mi.getOperand(0).getReg();
          if (!canRenameRecovery(mi, reg, loop))
            continue;
          int fi = -1;
          unsigned cost;
          const bool thumbFrame = isThumbFrameAddress(mi) &&
              (HoistFrameAddressRecoveries || isNewFrameSpillRecovery(mi));
          const bool frameAddress = thumbFrame || isX86FrameAddress(mi);
          // Only reconsider symbolic address instructions generated by RA.
          // A Thumb movw/movt pair is the same kind of constant: it has no
          // inputs that change inside the loop, so one copy in the preheader
          // replaces every per-iteration recreation.
          const unsigned addressCost =
              priceAddressWindows() && spillProducts.contains(reg) &&
                      groupedAddressRemat(reg)
                  ? 2
                  : (Arm64HoistLoopAddressRecoveries && spillProducts.contains(reg)
                         ? arm64AddressInstructions(reg, &mi) : 0);
          const bool smallLiteral = isArm64SmallLiteralRecovery(mi, reg);
          if (recolorStackOnly) {
            if (tii.isLoadFromStackSlot(mi, fi) != reg ||
                !isFullSpillAccess(mi, fi) || !safeSlot(fi))
              continue;
            cost = 2;
          } else if (addressCost || smallLiteral) {
            cost = smallLiteral ? 1 : addressCost;
          } else if (frameAddress) {
            // A frame index identifies the same object through the entire loop.
            // Computing its address neither reads the object nor updates SP.
            cost = 1;
          } else if (!HoistRepeatedLoopRecoveries && !Arm64HoistPrivateLoopReloads) {
            continue;
          } else if (tii.isLoadFromStackSlot(mi, fi) == reg && isFullSpillAccess(mi, fi) && safeSlot(fi)) {
            cost = 2;
          } else {
            if (!HoistRepeatedLoopRecoveries || mi.mayLoadOrStore() ||
                !tii.isTriviallyReMaterializable(mi) ||
                llvm::any_of(mi.operands(), [&](const MachineOperand &op) {
                  if (op.isFI() || op.isRegMask())
                    return true;
                  if (!op.isReg() || !op.getReg() || &op == &mi.getOperand(0))
                    return false;
                  return !riscv || !LoopLiteralRemat || !op.readsReg() || op.isDef() ||
                         !op.getReg().isPhysical() || op.getSubReg() ||
                         !StringRef(TRI->getName(op.getReg())).equals_insensitive("x0");
                }))
              continue;
            const auto bytes = tii.getInstSizeInBytes(mi);
            cost = bytes ? llvm::divideCeil(bytes, 4u) : 2;
          }
          auto previous = llvm::find_if(groups, [&](const Recovery &candidate) {
            const auto &other = *candidate.definitions.front();
            return candidate.globalAddress == (addressCost != 0) &&
                   candidate.smallLiteral == smallLiteral &&
                   MRI->getRegClass(other.getOperand(0).getReg()) == MRI->getRegClass(reg) &&
                   mi.isIdenticalTo(other, MachineInstr::IgnoreVRegDefs);
          });
          if (previous == groups.end())
            groups.push_back({{&mi}, frequency(bb), cost, frameAddress,
                              addressCost != 0, smallLiteral});
          else {
            previous->definitions.push_back(&mi);
            previous->restoralFrequency += frequency(bb);
          }
        }
      const auto gain = [&](const Recovery &candidate) {
        return (candidate.restoralFrequency - frequency(entry)) * candidate.unitCost;
      };
      llvm::stable_sort(groups, [&](const Recovery &a, const Recovery &b) {
        return gain(a) > gain(b);
      });
      for (const auto &candidate : groups) {
        const double savings = gain(candidate);
        if (savings <= 0)
          continue;
        if (recolorStackOnly) {
          if (tryHoistRecoveries(*entry, candidate.definitions, nullptr, savings,
                                true, nullptr, {}, false, {}, true))
            hoistedLoopRecoveries += candidate.definitions.size();
          continue;
        }
        auto &definition = *candidate.definitions.front();
        const bool needsAddressUse = RebaseX86FrameLoads && isX86FrameAddress(definition);
        const auto memoryBases = matchingX86FrameLoads(*loop, definition);
        if (needsAddressUse && memoryBases.empty())
          continue;
        if (JoinX86FrameRestores && isX86FrameAddress(definition)) {
          MachineBasicBlock *pred = entry->getSinglePredecessor();
          MachineInstr *anchor = nullptr;
          if (pred && !pred->isEHPad() && !loop->contains(pred) &&
              dom.dominates(pred, entry))
            for (auto &mi : *pred)
              if (isX86FrameAddress(mi) && !mi.isBundled() &&
                  definition.isIdenticalTo(mi, MachineInstr::IgnoreVRegDefs) &&
                  canRenameRecovery(mi, mi.getOperand(0).getReg()) &&
                  llvm::all_of(MRI->use_nodbg_instructions(mi.getOperand(0).getReg()),
                               [&](const auto &use) { return dom.dominates(&mi, &use); }))
                anchor = &mi;
          if (anchor) {
            auto combined = candidate.definitions;
            combined.push_back(anchor);
            if (tryHoistRecoveries(*pred, combined, nullptr,
                                   savings + frequency(entry), true, anchor,
                                   {}, false, memoryBases)) {
              hoistedLoopRecoveries += candidate.definitions.size();
              continue;
            }
          }
        }
        bool hotSingleSpill = false;
        if (useArm64Costs && privateFrame && Arm64HoistPrivateLoopReloads &&
            Arm64HotSingleLoopReload &&
            (candidate.definitions.size() == 1 || Arm64KeepLoopReloadGroups)) {
          int slot = -1;
          if (tii.isLoadFromStackSlot(*candidate.definitions.front(), slot) && safeSlot(slot) &&
              (!Arm64PreferIncomingSpills ||
               (slots.find(slot)->second.stores.size() == 1 &&
                isArm64IncomingArgumentStore(*slots.find(slot)->second.stores.front()))) &&
              candidate.restoralFrequency >= Arm64HotSingleLoopReload * frequency(entry)) {
            auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
            const auto point = LIS->getMBBEndIdx(entry).getPrevSlot();
            hotSingleSpill = stacks.hasInterval(slot) && stacks.getInterval(slot).liveAt(point);
          }
        }
        if (candidate.globalAddress || candidate.smallLiteral) {
          const unsigned ratio =
              candidate.smallLiteral ? Arm64HoistLoopLiteralRecoveries
              : thumbAddressOnly   ? 2u
                                   : Arm64HoistLoopAddressRecoveries;
          if (candidate.restoralFrequency < std::max(2u, ratio) * frequency(entry))
            continue;
        } else if (Arm64HoistPrivateLoopReloads && Arm64HoistOnlyReloadGroups &&
                   candidate.definitions.size() < 2 && !hotSingleSpill) {
          continue;
        }
        const bool priceSaves = candidate.frameAddress || candidate.globalAddress ||
                                candidate.smallLiteral || hotSingleSpill;
        const bool sharedFrame = !memoryBases.empty() &&
            tryHoistRecoveries(*entry, candidate.definitions, nullptr, savings, priceSaves,
                               nullptr, {}, hotSingleSpill, memoryBases);
        if (sharedFrame || (!needsAddressUse &&
            tryHoistRecoveries(*entry, candidate.definitions, nullptr, savings, priceSaves,
                               nullptr, {}, hotSingleSpill))) {
          hoistedLoopRecoveries += candidate.definitions.size();
          if (ShareFrameSpillRecoveries && archPolicy().thumb &&
              candidate.frameAddress && !HoistFrameAddressRecoveries)
            sharedFrameSpillRecoveries += candidate.definitions.size();
          hoistedHotSingleReloads += hotSingleSpill;
          if (candidate.globalAddress)
            hoistedArm64AddressRecoveries += candidate.definitions.size();
          if (candidate.smallLiteral)
            hoistedArm64LiteralRecoveries += candidate.definitions.size();
        }
      }
    }
    if (recolorStackOnly)
      return;
    if (PromotePrivateSpills) {
      struct Promotion {
        MachineInstr *store;
        SmallVector<MachineInstr *, 8> loads;
        double savings = 0.0;
        bool valid = true;
      };
      std::map<int, Promotion> candidates;
      for (const auto &[fi, slot] : slots)
        if (!slot.escaped && slot.stores.size() == 1)
          candidates.try_emplace(fi, Promotion{slot.stores.front(), {}});
      for (auto &bb : *function)
        for (auto &mi : bb) {
          int fi;
          const Register reg = tii.isLoadFromStackSlot(mi, fi);
          if (!reg)
            continue;
          const auto found = candidates.find(fi);
          if (found == candidates.end())
            continue;
          auto &choice = found->second;
          if (!canRenameRecovery(mi, reg) || mi.isBundled() ||
              !dom.dominates(choice.store, &mi)) {
            choice.valid = false;
            continue;
          }
          choice.loads.push_back(&mi);
          choice.savings += 2.0 * frequency(&bb);
        }
      SmallVector<Promotion *, 16> ranked;
      for (auto &[fi, choice] : candidates) {
        if (!choice.valid || choice.loads.empty() || choice.store->isBundled())
          continue;
        const Register source = spillStoreSource(*choice.store);
        if (!source)
          continue;
        const auto *rc = MRI->getRegClass(choice.loads.front()->getOperand(0).getReg());
        if (source.isPhysical() ? !rc->contains(source) :
            (!VRM->hasPhys(source) || MRI->getRegClass(source) != rc))
          continue;
        if (llvm::all_of(choice.loads, [&](const auto *load) {
              return MRI->getRegClass(load->getOperand(0).getReg()) == rc;
            }))
          ranked.push_back(&choice);
      }
      llvm::stable_sort(ranked, [](const Promotion *a, const Promotion *b) {
        return a->savings > b->savings;
      });
      for (const auto *choice : ranked) {
        int fi;
        tii.isStoreToStackSlot(*choice->store, fi);
        if (tryHoistRecoveries(*choice->store->getParent(), choice->loads,
                              choice->store, choice->savings)) {
          ++promotedPrivateSpills;
          slots.erase(fi);
        }
      }
    }
    if (!ShareDominatedReloads)
      return;
    struct Proposal {
      MachineBasicBlock *entry;
      SmallVector<MachineInstr *, 4> definitions;
      double savings;
    };
    using Key = std::tuple<int, unsigned, unsigned>;
    std::map<Key, Proposal> proposals;
    for (auto &bb : *function)
      for (auto &mi : bb) {
        int fi = -1;
        Register reg = tii.isLoadFromStackSlot(mi, fi);
        if (!reg || !isFullSpillAccess(mi, fi) || !canRenameRecovery(mi, reg) ||
            mi.isBundled() || mi.hasOrderedMemoryRef() || tii.isPredicated(mi))
          continue;
        const auto &slot = slots.find(fi)->second;
        if (slot.escaped || slot.stores.size() != 1)
          continue;
        const auto *store = slot.stores.front();
        auto *node = dom.getNode(&bb);
        for (unsigned hop = 0; node && hop < 4; ++hop) {
          node = node->getIDom();
          if (!node)
            break;
          auto *entry = node->getBlock();
          if (entry->isEHPad() || !dom.dominates(store->getParent(), entry))
            break;
          if (entry == store->getParent()) {
            auto term = entry->getFirstTerminator();
            if (term != entry->end() && !dom.dominates(store, &*term))
              break;
          }
          auto [p, inserted] = proposals.try_emplace(
              Key{fi, MRI->getRegClass(reg)->getID(), entry->getNumber()},
              Proposal{entry, {}, -frequency(entry)});
          p->second.definitions.push_back(&mi);
          p->second.savings += frequency(&bb);
        }
      }
    SmallVector<Proposal *, 16> ranked;
    for (auto &[key, value] : proposals)
      if (value.savings > 0 && value.definitions.size() >= 2)
        ranked.push_back(&value);
    llvm::stable_sort(ranked, [](const Proposal *a, const Proposal *b) {
      return a->savings > b->savings;
    });
    SmallPtrSet<MachineInstr *, 32> used;
    for (auto *proposal : ranked) {
      SmallVector<MachineInstr *, 4> remaining;
      double savings = -frequency(proposal->entry);
      for (auto *mi : proposal->definitions) {
        if (used.contains(mi))
          continue;
        remaining.push_back(mi);
        savings += frequency(mi->getParent());
      }
      if (remaining.size() >= 2 && savings > 0 &&
          tryHoistRecoveries(*proposal->entry, remaining)) {
        sharedDominatedReloads += remaining.size() - 1;
        used.insert(remaining.begin(), remaining.end());
      }
    }
  }

  bool canCopySpillReload(const MachineInstr &load, Register saved, Register restored,
                          bool allowFixed = false) const {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    if (!saved.isVirtual() || saved == restored || !VRM->hasPhys(saved) ||
        tii.isPredicated(load) || load.isBundled() ||
        load.getNumDefs() != 1 || !load.getNumExplicitOperands() ||
        !load.getOperand(0).isReg() || !load.getOperand(0).isDef() ||
        load.getOperand(0).getReg() != restored || load.getOperand(0).getSubReg())
      return false;
    const auto *sourceClass = MRI->getRegClass(saved);
    if (restored.isPhysical())
      return allowFixed && sourceClass->contains(restored.asMCReg());
    if (!restored.isVirtual() || !VRM->hasPhys(restored))
      return false;
    const auto *destinationClass = MRI->getRegClass(restored);
    if (sourceClass == destinationClass)
      return true;
    if (!forwardSpillAliases ||
        TRI->getRegSizeInBits(*sourceClass) != TRI->getRegSizeInBits(*destinationClass))
      return false;
    const auto *common = TRI->getCommonSubClass(sourceClass, destinationClass);
    if (common && common->contains(VRM->getPhys(saved)) && common->contains(VRM->getPhys(restored)))
      return true;
    if (!archPolicyFor(function->getTarget().getTargetTriple()).avr)
      return false;
    // AVR can copy between all byte registers and between all word pairs.
    // A pointer-only subset does not have to include the other physical home.
    const auto *wide = TRI->getLargestLegalSuperClass(sourceClass, *function);
    return wide == TRI->getLargestLegalSuperClass(destinationClass, *function) &&
           wide->contains(VRM->getPhys(saved)) && wide->contains(VRM->getPhys(restored));
  }

  bool isAdjacentReloadEdge(const MachineBasicBlock *from, const MachineBasicBlock *to) const {
    return ForwardRereadsAcrossEdges && to->pred_size() == 1 && *to->pred_begin() == from &&
           to->getPrevNode() == from && !to->isEHPad();
  }

  bool removeRepeatedSpillDef(MachineInstr &load, Register reg, SlotIndex savedAt) {
    if (!archPolicyFor(function->getTarget().getTargetTriple()).avr)
      return false;
    if (!ForwardRereadsAcrossEdges || !ForwardAVRSubregisterSpills || !ForwardRereadCopies ||
        !VRM->hasPhys(reg) || load.getNumDefs() != 1 || !load.getOperand(0).isReg() ||
        load.getOperand(0).getReg() != reg || load.getOperand(0).getSubReg())
      return false;
    auto *previous = LIS->getInstructionFromIndex(savedAt);
    auto &bb = *load.getParent();
    if (!previous || (previous->getParent() != &bb && !isAdjacentReloadEdge(previous->getParent(), &bb)))
      return false;
    const auto writes = [&](const MachineInstr &mi) {
      return mi.readsWritesVirtualRegister(reg).second;
    };
    const auto from = std::next(previous->getIterator());
    const auto to = load.getIterator();
    if (previous->getParent() == &bb) {
      if (llvm::any_of(make_range(from, to), writes))
        return false;
    } else if (llvm::any_of(make_range(from, previous->getParent()->instr_end()), writes) ||
               llvm::any_of(make_range(bb.instr_begin(), to), writes)) {
      return false;
    }
    const auto home = VRM->getPhys(reg);
    const auto after = std::next(load.getIterator());
    Matrix->unassign(LIS->getInterval(reg));
    LIS->removeInterval(reg);
    LIS->RemoveMachineInstrFromMaps(load);
    load.removeFromParent();
    MRI->clearKillFlags(reg);
    auto &extended = LIS->createAndComputeVirtRegInterval(reg);
    Matrix->invalidateVirtRegs();
    if (Matrix->checkInterference(extended, home) != LiveRegMatrix::IK_Free) {
      bb.insert(after, &load);
      LIS->InsertMachineInstrInMaps(load);
      LIS->removeInterval(reg);
      auto &original = LIS->createAndComputeVirtRegInterval(reg);
      Matrix->invalidateVirtRegs();
      Matrix->assign(original, home);
      return false;
    }
    Matrix->assign(extended, home);
    function->deleteMachineInstr(&load);
    ++forwardedSpillReloads;
    return true;
  }

  bool replaceSpillReloadWithCopy(MachineInstr &load, Register saved,
                                  Register restored, SlotIndex savedAt,
                                  bool recolorSource = false,
                                  bool acrossReturnEdge = false,
                                  bool allowFixedDestination = false) {
    if (!canCopySpillReload(load, saved, restored,
                            recolorSource || acrossReturnEdge || allowFixedDestination))
      return false;
    const auto &tii = *function->getSubtarget().getInstrInfo();

    auto &range = LIS->getInterval(saved);
    const auto restoredAt = LIS->getInstructionIndex(load).getRegSlot();
    const auto *from = LIS->getMBBFromIndex(savedAt);
    const auto *to = load.getParent();
    if (acrossReturnEdge && (from == to || to->pred_size() != 1 ||
                             *to->pred_begin() != from || to->isEHPad()))
      return false;
    SmallVector<std::pair<LiveRange *, LiveRange::Segment>, 3> extensions;
    const auto extendToCopy = [&](LiveRange &part) {
      const auto segment = part.find(savedAt);
      if (segment == part.end() || !segment->contains(savedAt))
        return false;
      if (acrossReturnEdge) {
        // The return block can precede its incoming block in layout. Its
        // live-in and the predecessor's live-out are disjoint intervals.
        const auto exit = LIS->getMBBEndIdx(from);
        const auto entry = LIS->getMBBStartIdx(to);
        if (segment->end < exit) {
          const auto next = std::next(segment);
          if (next != part.end() && next->start < exit)
            return false;
          extensions.emplace_back(&part, LiveRange::Segment(segment->end, exit, segment->valno));
        }
        const auto in = part.find(entry);
        if (in != part.end() && in->start < restoredAt) {
          if (in->start > entry || in->end < restoredAt || in->valno != segment->valno)
            return false;
        } else {
          extensions.emplace_back(&part, LiveRange::Segment(entry, restoredAt, segment->valno));
        }
        return true;
      }
      if (segment->end < restoredAt) {
        // Do not cross another definition, even if it is currently dead.
        const auto next = std::next(segment);
        if (next != part.end() && next->start < restoredAt)
          return false;
        extensions.emplace_back(&part, LiveRange::Segment(segment->end, restoredAt, segment->valno));
      }
      return true;
    };
    if (range.hasSubRanges()) {
      if (!archPolicyFor(function->getTarget().getTargetTriple()).avr)
        return false;
      if (!ForwardAVRSubregisterSpills ||
          (from != to && !acrossReturnEdge && !isAdjacentReloadEdge(from, to)))
        return false;
      LaneBitmask covered = LaneBitmask::getNone();
      for (auto &part : range.subranges()) {
        if (!extendToCopy(part))
          return false;
        covered |= part.LaneMask;
      }
      if (covered != MRI->getMaxLaneMaskForVReg(saved))
        return false;
    }
    if (!extendToCopy(range))
      return false;
    if (!extensions.empty()) {
      const MCRegister original = VRM->getPhys(saved);
      const double oldCopies = recolorSource ? weightedElidedCopies(saved) : 0;
      const double oldTransfers = recolorSource && RecolorAVRNeighborReloads
          ? avrAssignedTransferCost() : 0;
      Matrix->unassign(range);
      // Treat the whole physical register as occupied by any newly extended
      // byte. Reuse the same check for fixed operands and call clobbers.
      const bool conflicts = llvm::any_of(extensions, [&](const auto &extension) {
        return Matrix->checkInterference(extension.second.start, extension.second.end, original);
      });
      if (conflicts && !recolorSource) {
        Matrix->assign(range, original);
        return false;
      }
      for (const auto &[part, segment] : extensions)
        part->addSegment(segment);
      Matrix->invalidateVirtRegs();
      MCRegister home = original;
      if (conflicts) {
        if (useArm64Costs && Arm64ForwardStoreRecolor && from == to && restored.isVirtual()) {
          home = {};
          const auto destination = VRM->getPhys(restored);
          SmallVector<MCPhysReg, 8> hints;
          const auto order = RegClassInfo->getOrder(MRI->getRegClass(saved));
          const bool fixed = project_flow::collectAllocationHints(
              *TRI, saved, order, hints, *function, VRM, Matrix);
          if (llvm::is_contained(order, destination) && permitsLocation(saved, destination) &&
              !firstArm64SaveCost(destination) &&
              (!fixed || llvm::is_contained(hints, destination)) &&
              !overlapsFixedPeer(destination, fixedPeerReadHomes(saved)) &&
              Matrix->checkInterference(range, destination) == LiveRegMatrix::IK_Free) {
            Matrix->assign(range, destination);
            if (weightedElidedCopies(saved) >= oldCopies)
              home = destination;
            Matrix->unassign(range);
          }
        } else {
          home = findAVRReloadHome(range, restored, load, oldCopies, oldTransfers);
        }
        if (!home) {
          for (const auto &[part, segment] : llvm::reverse(extensions))
            part->removeSegment(segment.start, segment.end);
          Matrix->invalidateVirtRegs();
          Matrix->assign(range, original);
          return false;
        }
      }
      Matrix->assign(range, home);
    }

    // Keep the restoring definition and its index so tied uses can keep
    // their own allocation. The rewriter can fold a same-register copy.
    MachineInstr *copy = BuildMI(*load.getParent(), load.getIterator(), load.getDebugLoc(),
                                tii.get(TargetOpcode::COPY), restored).addReg(saved);
    LIS->ReplaceMachineInstrInMaps(load, *copy);
    load.eraseFromParent();
    MRI->clearKillFlags(saved);
    ++forwardedSpillCopies;
    return true;
  }

  MCRegister findAVRReloadHome(LiveInterval &range, Register restored,
                               const MachineInstr &load, double oldCopies,
                               double oldTransfers) {
    const auto *regClass = MRI->getRegClass(range.reg());
    const MCRegister destination = assignedHome(restored);
    const auto beginsAt = LIS->getMBBFromIndex(range.beginIndex());
    if (beginsAt != load.getParent() || LIS->intervalIsInOneMBB(range) != beginsAt)
      return {};
    // An AVR frame reload takes two cycles per byte. Bound a new copy by
    // one cycle per byte and do not open another callee-saved register.
    const double bytes = TRI->getRegSizeInBits(*regClass).getFixedValue() / 8.0;
    const double loadWeight = frequencies->getBlockFreqRelativeToEntryBlock(load.getParent());
    const auto order = RegClassInfo->getOrder(regClass);
    const auto fixedPeers = fixedPeerReadHomes(range.reg());
    MCRegister best;
    double bestGain = 0;
    for (MCRegister candidate : order) {
      const auto csr = RegClassInfo->getLastCalleeSavedAlias(candidate);
      if (!permitsLocation(range.reg(), candidate) || overlapsFixedPeer(candidate, fixedPeers) ||
          (csr && !Matrix->isPhysRegUsed(csr) && !MRI->isPhysRegModified(csr)) ||
          Matrix->checkInterference(range, candidate) != LiveRegMatrix::IK_Free)
        continue;
      Matrix->assign(range, candidate);
      const double gained = loadWeight * (candidate == destination ? 2 : 1) * bytes +
                            (weightedElidedCopies(range.reg()) - oldCopies) * bytes;
      Matrix->unassign(range);
      if (gained > bestGain) {
        best = candidate;
        bestGain = gained;
      }
    }
    if (best || !RecolorAVRNeighborReloads)
      return best;
    SmallVector<Placement, 16> changes;
    SmallVector<Register, 4> locked;
    unsigned budget = 256;
    for (MCRegister candidate : order) {
      if (!budget || !place(range, candidate, 2, locked, changes, budget))
        continue;
      // Include the copies and callee-save costs of all moved ranges. Only
      // the replacement COPY is absent from the instruction list during the trial.
      const double saved = loadWeight * (candidate == destination ? 2 : 1) * bytes;
      if (avrAssignedTransferCost() - oldTransfers < saved) {
        Matrix->unassign(range);
        return candidate;
      }
      rollback(changes, 0);
    }
    return {};
  }

  bool forwardSpillAsCopy(MachineInstr &store, MachineInstr &load,
                          Register saved, Register restored) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    if (store.getParent() != load.getParent() || tii.isPredicated(store) ||
        store.isBundled() || spillStoreSource(store) != saved)
      return false;
    const auto storedAt = LIS->getInstructionIndex(store).getRegSlot(true);
    const bool recolor = (RecolorAVRSpillStoreSource &&
                          function->getTarget().getTargetTriple().isAVR()) ||
                         (useArm64Costs && Arm64ForwardStoreRecolor);
    if (replaceSpillReloadWithCopy(load, saved, restored, storedAt, recolor))
      return true;
    if (!forwardSpillAliases)
      return false;

    struct Alias {
      Register reg;
      const VNInfo *value;
      SlotIndex def;
    };
    const auto *origin = LIS->getInterval(saved).getVNInfoAt(storedAt);
    if (!origin)
      return false;
    SmallVector<Alias, 8> aliases{{saved, origin, storedAt}};
    unsigned inspected = 0;
    for (auto it = std::next(store.getIterator()); &*it != &load && inspected < 8;
         ++it, ++inspected) {
      if (!it->isCopy() || it->isBundled() || tii.isPredicated(*it) ||
          it->getNumOperands() != 2)
        continue;
      const auto &dst = it->getOperand(0);
      const auto &src = it->getOperand(1);
      if (!dst.getReg().isVirtual() || !src.getReg().isVirtual() ||
          dst.getSubReg() || src.getSubReg() || !src.readsReg() ||
          !VRM->hasPhys(dst.getReg()) || !LIS->hasInterval(dst.getReg()) ||
          !LIS->hasInterval(src.getReg()))
        continue;
      const auto slot = LIS->getInstructionIndex(*it);
      const auto *sourceValue = LIS->getInterval(src.getReg()).getVNInfoAt(slot.getRegSlot(true));
      if (llvm::none_of(aliases, [&](const Alias &a) {
            return a.reg == src.getReg() && a.value == sourceValue;
          }))
        continue;
      const auto def = slot.getRegSlot();
      if (const auto *value = LIS->getInterval(dst.getReg()).getVNInfoAt(def))
        aliases.push_back({dst.getReg(), value, def});
    }
    for (const auto &alias : llvm::reverse(ArrayRef(aliases).drop_front()))
      if (replaceSpillReloadWithCopy(load, alias.reg, restored, alias.def, recolor))
        return true;
    return false;
  }

  bool retainAVRSpillVersion(MachineInstr &store, Register source,
                             ArrayRef<MachineInstr *> loads) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto *rc = TRI->getLargestLegalSuperClass(
        TRI->getMinimalPhysRegClass(assignedHome(source)), *function);
    const unsigned bytes = TRI->getSpillSize(*rc);
    for (const auto *load : loads) {
      const auto &def = load->getOperand(0);
      if (load->getNumDefs() != 1 || !def.isReg() || !def.isDef() || !def.getReg() ||
          def.getSubReg() || def.isEarlyClobber() || !assignedHome(def.getReg()) ||
          TRI->getSpillSize(*TRI->getMinimalPhysRegClass(assignedHome(def.getReg()))) != bytes)
        return false;
    }
    const double saved = 2 * bytes * loads.size() *
                         frequencies->getBlockFreqRelativeToEntryBlock(store.getParent());
    const double oldTransfers = avrAssignedTransferCost();
    const Register cached = MRI->createVirtualRegister(rc);
    VRM->grow();
    auto *input = BuildMI(*store.getParent(), store.getIterator(), store.getDebugLoc(),
                          tii.get(TargetOpcode::COPY), cached).addReg(source).getInstr();
    LIS->InsertMachineInstrInMaps(*input);
    SmallVector<MachineInstr *, 4> copies;
    for (auto *load : loads) {
      auto *copy = BuildMI(*load->getParent(), load->getIterator(), load->getDebugLoc(),
                           tii.get(TargetOpcode::COPY)).add(load->getOperand(0))
                                                       .addReg(cached).getInstr();
      LIS->ReplaceMachineInstrInMaps(*load, *copy);
      load->removeFromParent();
      copies.push_back(copy);
    }
    auto &range = LIS->createAndComputeVirtRegInterval(cached);
    Matrix->invalidateVirtRegs();
    MCRegister chosen;
    double best = 0;
    for (MCRegister candidate : RegClassInfo->getOrder(rc)) {
      if (Matrix->checkInterference(range, candidate) != LiveRegMatrix::IK_Free)
        continue;
      Matrix->assign(range, candidate);
      const double benefit = saved - (avrAssignedTransferCost() - oldTransfers);
      Matrix->unassign(range);
      if (benefit > best) {
        best = benefit;
        chosen = candidate;
      }
    }
    if (chosen) {
      Matrix->assign(range, chosen);
      for (auto *load : loads)
        function->deleteMachineInstr(load);
      forwardedSpillCopies += loads.size();
      return true;
    }
    for (const auto &[load, copy] : llvm::zip_equal(loads, copies)) {
      copy->getParent()->insert(copy->getIterator(), load);
      LIS->ReplaceMachineInstrInMaps(*copy, *load);
      copy->eraseFromParent();
    }
    LIS->removeInterval(cached);
    LIS->RemoveMachineInstrFromMaps(*input);
    input->eraseFromParent();
    Matrix->invalidateVirtRegs();
    return false;
  }

  void retainAVRSpillStoreVersions() {
    if (function->getFunction().getSubprogram() || function->hasEHFunclets() ||
        function->hasInlineAsm() || function->getFrameInfo().isFrameAddressTaken())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    struct Version {
      MachineInstr *store;
      Register source;
      SmallVector<MachineInstr *, 4> loads;
    };
    for (auto &bb : *function) {
      if (bb.isEHPad() || !loops.getLoopFor(&bb))
        continue;
      SmallVector<Version, 8> versions;
      DenseMap<int, unsigned> current;
      for (auto &mi : bb) {
        if (tii.isFrameInstr(mi) && !mi.mayLoadOrStore())
          continue;
        if (mi.isCall() || mi.isBundled() || mi.hasUnmodeledSideEffects() ||
            mi.hasOrderedMemoryRef() || (mi.mayStore() && mi.memoperands_empty())) {
          current.clear();
          continue;
        }
        if (mi.mayStore())
          for (int slot : referencedSpillSlots(mi))
            current.erase(slot);
        int slot;
        if (Register src = tii.isStoreToStackSlot(mi, slot);
            src && assignedHome(src) && isFullSpillAccess(mi, slot) &&
            !tii.isPredicated(mi) && spillStoreSource(mi) == src) {
          current[slot] = versions.size();
          versions.push_back({&mi, src, {}});
        }
        if (tii.isLoadFromStackSlot(mi, slot) && isFullSpillAccess(mi, slot) &&
            !tii.isPredicated(mi)) {
          if (const auto hit = current.find(slot); hit != current.end())
            versions[hit->second].loads.push_back(&mi);
        }
      }
      for (const auto &v : versions) {
        auto loads = ArrayRef(v.loads);
        // If the whole version has no common home, keep the earlier reads
        // and let the later ones fall back to the existing frame access.
        while (!loads.empty() && !retainAVRSpillVersion(*v.store, v.source, loads))
          loads = loads.drop_back();
      }
    }
  }

  void eraseSpillStore(MachineInstr &store, Register value) {
    auto &range = LIS->getInterval(value);
    const MCRegister home = VRM->getPhys(value);
    Matrix->unassign(range);
    LIS->RemoveMachineInstrFromMaps(store);
    store.eraseFromParent();
    LIS->shrinkToUses(&range);
    Matrix->invalidateVirtRegs();
    Matrix->assign(range, home);
    ++removedSpillStores;
  }

  void eraseUnreadSpillStores() {
    for (const auto &[store, value] : project_flow::unreadSpillStores(
             *function, [&](const MachineInstr &mi, int fi) { return isFullSpillAccess(mi, fi); }))
      if (VRM->hasPhys(value))
        eraseSpillStore(*store, value);
  }

  void eraseUnreadAVRPhysicalSpillStores() {
    auto dead = project_flow::unreadSpillStores(
        *function, [&](const MachineInstr &mi, int fi) { return isFullSpillAccess(mi, fi); },
        /*includePhysical=*/true);
    bool changed = false;
    for (const auto &[store, value] : dead) {
      if (!value.isPhysical())
        continue;
      LIS->RemoveMachineInstrFromMaps(*store);
      store->eraseFromParent();
      for (auto unit : TRI->regunits(value))
        LIS->removeRegUnit(unit);
      ++removedSpillStores;
      changed = true;
    }
    if (changed)
      Matrix->invalidateVirtRegs();
  }

  void forwardAVRExitReloads() {
    if (function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto privateSlots = privateAVRSpillSlots(/*includeWithoutCallForwarding=*/true);
    if (privateSlots.empty())
      return;

    struct Snapshot {
      Register value;
      SlotIndex point;
    };
    for (auto &exit : *function) {
      if (exit.pred_size() != 1 || !exit.succ_empty() || exit.isEHPad() ||
          !llvm::any_of(exit.terminators(), [](const auto &mi) { return mi.isReturn(); }))
        continue;
      auto &pred = **exit.pred_begin();
      DenseMap<int, Snapshot> contents;
      auto recordWrites = [&](const MachineInstr &mi) {
        const bool directBranch = mi.isBranch() && !mi.isIndirectBranch() && !mi.mayLoadOrStore();
        if (mi.isCall() || mi.isInlineAsm() || mi.isBundled() || mi.hasOrderedMemoryRef() ||
            (mi.mayStore() && mi.memoperands_empty()) ||
            (mi.hasUnmodeledSideEffects() && !directBranch)) {
          contents.clear();
        } else if (mi.mayStore()) {
          for (int slot : referencedSpillSlots(mi))
            contents.erase(slot);
        }
      };
      for (auto &mi : pred) {
        recordWrites(mi);
        int slot;
        Register value = tii.isLoadFromStackSlot(mi, slot);
        bool fromStore = false;
        if (!value && AVRExitReloadSources >= 2) {
          value = tii.isStoreToStackSlot(mi, slot);
          fromStore = bool(value);
        }
        if (value.isVirtual() && VRM->hasPhys(value) && privateSlots.contains(slot))
          contents[slot] = {value, LIS->getInstructionIndex(mi).getRegSlot(fromStore)};
      }
      for (auto it = exit.begin(); it != exit.end();) {
        auto &mi = *it++;
        recordWrites(mi);
        int slot;
        const Register restored = tii.isLoadFromStackSlot(mi, slot);
        if (!restored || !privateSlots.contains(slot))
          continue;
        const auto old = contents.lookup(slot);
        if (!old.value || old.value == restored || !assignedHome(restored) ||
            (!AVRExitReloadSources && assignedHome(old.value) != assignedHome(restored)))
          continue;
        replaceSpillReloadWithCopy(mi, old.value, restored, old.point,
                                   /*recolorSource=*/false, /*acrossReturnEdge=*/true);
      }
    }
  }

  void forwardSpillStores() {
    if (function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto privateSlots = privateAVRSpillSlots();
    struct SpillStore { MachineInstr *instruction; Register value; };
    DenseMap<int, SpillStore> lastStore;
    DenseMap<MachineInstr *, int> forwarded;
    MachineBasicBlock *previous = nullptr;
    for (auto &bb : *function) {
      const bool fixedReturn = AVRForwardReturnReloads &&
          function->getTarget().getTargetTriple().isAVR() && bb.succ_empty() &&
          llvm::any_of(bb.terminators(), [](const auto &mi) { return mi.isReturn(); });
      if (!previous || bb.pred_size() != 1 || *bb.pred_begin() != previous || bb.isEHPad())
        lastStore.clear();
      for (auto it = bb.begin(); it != bb.end();) {
        auto &mi = *it++;
        if (filterPrivateSpillsAtCall(mi, privateSlots, lastStore))
          continue;
        if (mi.isCall() || mi.isInlineAsm() || mi.isBundled() ||
            mi.hasUnmodeledSideEffects() || mi.hasOrderedMemoryRef()) {
          lastStore.clear();
          continue;
        }
        if (mi.mayStore()) {
          if (mi.memoperands_empty()) {
            lastStore.clear();
            continue;
          }
          for (const auto *mem : mi.memoperands())
            if (mem->isStore())
              if (auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue()))
                lastStore.erase(fixed->getFrameIndex());
          int slot;
          const Register value = tii.isStoreToStackSlot(mi, slot);
          if (value.isVirtual() && isFullSpillAccess(mi, slot))
            lastStore[slot] = {&mi, value};
        }
        int slot;
        const Register value = tii.isLoadFromStackSlot(mi, slot);
        if (!value || (!value.isVirtual() && !fixedReturn) || !isFullSpillAccess(mi, slot))
          continue;
        const auto store = lastStore.lookup(slot);
        if (value.isPhysical()) {
          if (store.value && store.instruction->getParent() == &bb &&
              spillStoreSource(*store.instruction) == store.value &&
              replaceSpillReloadWithCopy(mi, store.value, value,
                  LIS->getInstructionIndex(*store.instruction).getRegSlot(true), true))
            forwarded[store.instruction] = slot;
          continue;
        }
        if (store.value && (mergeSpillReload(mi, store.value, value, true) ||
            ((ForwardTiedSpills || forwardSpillAliases ||
              (useArm64Costs && Arm64ForwardStoreRecolor)) &&
             forwardSpillAsCopy(*store.instruction, mi, store.value, value))))
          forwarded[store.instruction] = slot;
      }
      previous = &bb;
    }
    // A store whose reloads were all forwarded can be removed from its
    // private slot. Any remaining use of the frame index keeps it alive.
    if (forwarded.empty())
      return;
    DenseSet<int> needed;
    for (const auto &bb : *function)
      for (const auto &mi : bb) {
        if (forwarded.contains(&mi))
          continue;
        for (const auto &op : mi.operands())
          if (op.isFI())
            needed.insert(op.getIndex());
        for (const auto *mem : mi.memoperands())
          if (auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue()))
            needed.insert(fixed->getFrameIndex());
      }
    for (const auto &[store, slot] : forwarded) {
      if (needed.contains(slot))
        continue;
      int unused;
      const Register value = tii.isStoreToStackSlot(*store, unused);
      eraseSpillStore(*store, value);
    }
  }

  void dropOverwrittenSpills() {
    if (function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    SmallVector<std::pair<MachineInstr *, Register>, 16> dead;
    for (auto &block : *function) {
      DenseMap<int, std::pair<MachineInstr *, Register>> unread;
      for (auto &mi : block) {
        if (mi.isCall() || mi.isInlineAsm() || mi.isBundled() || mi.isTerminator() ||
            mi.hasUnmodeledSideEffects() || mi.hasOrderedMemoryRef() ||
            (mi.mayLoadOrStore() && mi.memoperands_empty())) {
          unread.clear();
          continue;
        }
        int slot;
        const Register value = tii.isStoreToStackSlot(mi, slot);
        if (value.isVirtual() && VRM->hasPhys(value) && !mi.mayLoad() && isFullSpillAccess(mi, slot) &&
            !tii.isPredicated(mi)) {
          if (auto previous = unread.lookup(slot); previous.first)
            dead.push_back(previous);
          unread[slot] = {&mi, value};
          continue;
        }
        // Any read, partial write or other reference to the slot stops the
        // proof that its previous store can be discarded.
        for (const auto &op : mi.operands())
          if (op.isFI())
            unread.erase(op.getIndex());
        for (const auto *mem : mi.memoperands())
          if (const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue()))
            unread.erase(fixed->getFrameIndex());
      }
    }
    for (const auto &[store, value] : dead)
      eraseSpillStore(*store, value);
  }

  Register spillCopyLiveAtExit(MachineInstr &store, Register initial) const {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    SmallVector<std::pair<Register, SlotIndex>, 4> copies{
        {initial, LIS->getInstructionIndex(store).getRegSlot(true)}};
    const auto sameValue = [&](Register reg, SlotIndex from, SlotIndex to) {
      const auto &range = LIS->getInterval(reg);
      const auto staysLive = [&](const LiveRange &part) {
        const auto segment = part.find(from);
        return segment != part.end() && segment->contains(from) && segment->contains(to);
      };
      if (!staysLive(range))
        return false;
      LaneBitmask covered = LaneBitmask::getNone();
      for (const auto &part : range.subranges()) {
        if (!staysLive(part))
          return false;
        covered |= part.LaneMask;
      }
      return !range.hasSubRanges() || covered == MRI->getMaxLaneMaskForVReg(reg);
    };
    auto &bb = *store.getParent();
    const MachineBasicBlock::iterator afterStore = std::next(store.getIterator());
    for (auto &mi : make_range(afterStore, bb.getFirstTerminator())) {
      if (!mi.isFullCopy() || mi.isBundled() || tii.isPredicated(mi) ||
          !mi.getOperand(1).readsReg())
        continue;
      const Register src = mi.getOperand(1).getReg(), dst = mi.getOperand(0).getReg();
      if (!dst.isVirtual() || !VRM->hasPhys(dst))
        continue;
      const auto read = LIS->getInstructionIndex(mi).getRegSlot(true);
      if (llvm::any_of(copies, [&](const auto &copy) {
            return copy.first == src && sameValue(src, copy.second, read);
          }))
        copies.emplace_back(dst, read.getRegSlot());
    }
    const auto *operand = store.findRegisterUseOperand(initial, nullptr);
    const SlotIndex exit = LIS->getMBBEndIdx(&bb).getPrevSlot();
    for (const auto &[reg, point] : copies) {
      const auto *rc = store.getRegClassConstraintEffect(
          store.getOperandNo(operand), MRI->getRegClass(reg), &tii, TRI);
      if (rc && rc->contains(VRM->getPhys(reg)) && sameValue(reg, point, exit))
        return reg;
    }
    return {};
  }

  bool deferArgumentCopyForSpill(LiveInterval &retained, MCRegister home,
                                 MachineInstr &store) {
    if (Matrix->checkInterference(retained, home) != LiveRegMatrix::IK_VirtReg)
      return false;
    SmallPtrSet<const LiveInterval *, 2> blockers;
    for (auto unit : TRI->regunits(home))
      for (const auto *blocker : Matrix->query(retained, unit).interferingVRegs(2))
        blockers.insert(blocker);
    if (blockers.size() != 1)
      return false;
    const Register victim = (*blockers.begin())->reg();
    if (!MRI->hasOneDef(victim) || VRM->getPhys(victim) != home)
      return false;
    auto &entry = function->front();
    auto &sink = *store.getParent();
    auto *definition = MRI->getUniqueVRegDef(victim);
    if (definition->getParent() != &entry || !definition->isFullCopy() ||
        definition->isBundled() || !definition->getOperand(1).readsReg())
      return false;
    auto &incoming = definition->getOperand(1);
    const Register source = incoming.getReg();
    const auto *rc = MRI->getRegClass(victim);
    if (!source.isPhysical() || !entry.isLiveIn(source) ||
        !rc->contains(source.asMCReg()) || MRI->isReserved(source.asMCReg()) ||
        TRI->regsOverlap(source.asMCReg(), home))
      return false;
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    for (auto &use : MRI->use_operands(victim)) {
      auto *mi = use.getParent();
      if (use.isDebug() || mi->isPHI() || mi == &store || !dom.dominates(&store, mi))
        return false;
    }

    Matrix->unassign(LIS->getInterval(victim));
    LIS->removeInterval(victim);
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const Register captured = MRI->createVirtualRegister(rc);
    VRM->grow();
    auto *capture = BuildMI(entry, definition->getIterator(), definition->getDebugLoc(),
                            tii.get(TargetOpcode::COPY), captured).add(incoming).getInstr();
    const bool kill = incoming.isKill();
    LIS->ReplaceMachineInstrInMaps(*definition, *capture);
    definition->removeFromParent();
    incoming.setReg(captured);
    incoming.setIsKill(false);
    sink.insert(std::next(store.getIterator()), definition);
    LIS->InsertMachineInstrInMaps(*definition);
    auto &copyRange = LIS->createAndComputeVirtRegInterval(victim);
    auto &sourceRange = LIS->createAndComputeVirtRegInterval(captured);
    Matrix->invalidateVirtRegs();
    const auto sourceHome = source.asMCReg();
    if (Matrix->checkInterference(retained, home) == LiveRegMatrix::IK_Free &&
        Matrix->checkInterference(sourceRange, sourceHome) == LiveRegMatrix::IK_Free) {
      Matrix->assign(retained, home);
      if (Matrix->checkInterference(copyRange, home) == LiveRegMatrix::IK_Free) {
        Matrix->assign(copyRange, home);
        Matrix->assign(sourceRange, sourceHome);
        return true;
      }
      Matrix->unassign(retained);
    }

    LIS->removeInterval(captured);
    LIS->removeInterval(victim);
    LIS->RemoveMachineInstrFromMaps(*definition);
    definition->removeFromParent();
    incoming.setReg(source);
    incoming.setIsKill(kill);
    entry.insert(capture->getIterator(), definition);
    LIS->ReplaceMachineInstrInMaps(*capture, *definition);
    capture->eraseFromParent();
    auto &original = LIS->createAndComputeVirtRegInterval(victim);
    Matrix->invalidateVirtRegs();
    Matrix->assign(original, home);
    return false;
  }

  bool sinkPhysicalArgumentSpill(MachineInstr &store, Register source,
                                 MachineBasicBlock &sink) {
    auto &entry = *store.getParent();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto *operand = store.findRegisterUseOperand(source, nullptr);
    const auto home = source.asMCReg();
    const auto *rc = store.getRegClassConstraintEffect(
        store.getOperandNo(operand), TRI->getMinimalPhysRegClass(home), &tii, TRI);
    if (!rc || !rc->contains(home))
      return false;
    const Register retained = MRI->createVirtualRegister(rc);
    VRM->grow();
    auto *copy = BuildMI(entry, store.getIterator(), store.getDebugLoc(),
                         tii.get(TargetOpcode::COPY), retained).add(*operand).getInstr();
    const bool kill = operand->isKill();
    LIS->ReplaceMachineInstrInMaps(store, *copy);
    store.removeFromParent();
    operand->setReg(retained);
    operand->setIsKill(false);
    sink.insert(sink.getFirstNonPHI(), &store);
    LIS->InsertMachineInstrInMaps(store);
    auto &range = LIS->createAndComputeVirtRegInterval(retained);
    Matrix->invalidateVirtRegs();
    if (Matrix->checkInterference(range, home) == LiveRegMatrix::IK_Free) {
      Matrix->assign(range, home);
      return true;
    }
    if (X86DeferArgumentCopyForSpill && deferArgumentCopyForSpill(range, home, store))
      return true;
    LIS->removeInterval(retained);
    LIS->RemoveMachineInstrFromMaps(store);
    store.removeFromParent();
    operand->setReg(source);
    operand->setIsKill(kill);
    entry.insert(copy->getIterator(), &store);
    LIS->ReplaceMachineInstrInMaps(*copy, store);
    copy->eraseFromParent();
    Matrix->invalidateVirtRegs();
    return false;
  }

  bool forwardGuardedArgumentRead(MachineInstr &load, Register source, int slot) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    int actual = -1;
    Register dest = tii.isLoadFromStackSlot(load, actual);
    // The target's normal stack-load recognizer excludes subregister defs.
    // Admit the canonical 32-bit move, keeping that def and its undef flag.
    if (!dest && StringRef(tii.getName(load.getOpcode())) == "MOV32rm" &&
        load.getNumExplicitOperands() == 6) {
      const auto ops = load.explicit_operands();
      const auto *first = ops.begin();
      if (first[0].isReg() && first[0].isDef() && first[0].getSubReg() &&
          first[1].isFI() && first[2].isImm() && first[2].getImm() == 1 &&
          first[3].isReg() && !first[3].getReg() &&
          first[4].isImm() && first[4].getImm() == 0 &&
          first[5].isReg() && !first[5].getReg()) {
        dest = first[0].getReg();
        actual = first[1].getIndex();
      }
    }
    if (!dest.isVirtual() || dest == source || actual != slot ||
        !VRM->hasPhys(dest) || load.getNumDefs() != 1 || !load.hasOneMemOperand() ||
        load.getOperand(0).getReg() != dest)
      return false;
    const auto &def = load.getOperand(0);
    const auto *memory = load.memoperands().front();
    const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(memory->getPseudoValue());
    if (!fixed || fixed->getFrameIndex() != slot || memory->getOffset() ||
        !memory->isLoad() || memory->isStore() || !memory->getSize().isPrecise() ||
        !memory->getSize().hasValue() || memory->getSize().getValue().isScalable())
      return false;
    const auto bytes = memory->getSize().getValue().getFixedValue();
    const auto destBits = def.getSubReg() ? TRI->getSubRegIdxSize(def.getSubReg()) :
        TRI->getRegSizeInBits(*MRI->getRegClass(dest)).getFixedValue();
    const auto *rc = MRI->getRegClass(source);
    const auto sourceBits = TRI->getRegSizeInBits(*rc).getFixedValue();
    if (!TRI->isGeneralPurposeRegisterClass(rc) ||
        !TRI->isGeneralPurposeRegisterClass(MRI->getRegClass(dest)) || bytes * 8 != destBits)
      return false;
    unsigned sub = 0;
    const auto home = VRM->getPhys(source);
    if (sourceBits != destBits) {
      if (sourceBits != 64 || destBits != 32)
        return false;
      for (unsigned i = 1; i < TRI->getNumSubRegIndices(); ++i)
        if (StringRef(TRI->getSubRegIndexName(i)) == "sub_32bit") {
          sub = i;
          break;
        }
      if (!sub || !TRI->getSubReg(home, sub))
        return false;
    }

    auto &bb = *load.getParent();
    auto *copy = BuildMI(bb, load.getIterator(), load.getDebugLoc(), tii.get(TargetOpcode::COPY))
                     .add(def).addReg(source, {}, sub).getInstr();
    Matrix->unassign(LIS->getInterval(source));
    LIS->removeInterval(source);
    LIS->ReplaceMachineInstrInMaps(load, *copy);
    load.removeFromParent();
    auto &range = LIS->createAndComputeVirtRegInterval(source);
    Matrix->invalidateVirtRegs();
    if (Matrix->checkInterference(range, home) == LiveRegMatrix::IK_Free) {
      Matrix->assign(range, home);
      MRI->clearKillFlags(source);
      function->deleteMachineInstr(&load);
      ++forwardedSpillCopies;
      return true;
    }

    LIS->removeInterval(source);
    bb.insert(copy->getIterator(), &load);
    LIS->ReplaceMachineInstrInMaps(*copy, load);
    copy->eraseFromParent();
    auto &restored = LIS->createAndComputeVirtRegInterval(source);
    Matrix->invalidateVirtRegs();
    Matrix->assign(restored, home);
    return false;
  }

  void forwardGuardedArgumentReads(MachineInstr &store, int slot) {
    const Register source = spillStoreSource(store);
    if (!source.isVirtual() || !MRI->hasOneDef(source) || !VRM->hasPhys(source))
      return;
    auto &bb = *store.getParent();
    unsigned distance = 0;
    for (auto it = std::next(store.getIterator()); it != bb.instr_end();) {
      auto &mi = *it++;
      if (++distance > 16 || mi.isBundled() || mi.isTerminator() || mi.isCall() ||
          mi.hasOrderedMemoryRef())
        return;
      if (!referencedSpillSlots(mi).contains(slot))
        continue;
      if (mi.mayStore())
        return;
      forwardGuardedArgumentRead(mi, source, slot);
    }
  }

  bool registerSpillShift(MachineInstr &store, MachineInstr &shift, int slot) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto *bb = store.getParent();
    const Register source = spillStoreSource(store);
    if (!source.isVirtual() || !MRI->hasOneDef(source) || !VRM->hasPhys(source) ||
        !LIS->hasInterval(source) || LIS->getInterval(source).hasSubRanges() ||
        LIS->getInterval(source).endIndex() != LIS->getInstructionIndex(store).getRegSlot())
      return false;
    const auto *rc = MRI->getRegClass(source);
    if (!TRI->isGeneralPurposeRegisterClass(rc) || !isFullSpillAccess(shift, slot))
      return false;
    MCRegister flags;
    for (const auto &op : shift.implicit_operands()) {
      if (!op.isReg() || !op.isDef() || !op.isDead() || !op.getReg().isPhysical() || flags)
        return false;
      flags = op.getReg().asMCReg();
    }
    if (!flags)
      return false;
    for (auto it = std::next(store.getIterator()); it != shift.getIterator(); ++it)
      if (it->readsRegister(flags, TRI) || it->modifiesRegister(flags, TRI))
        return false;

    const auto *address = shift.explicit_operands().begin();
    if (shift.getNumExplicitOperands() != 6 || !address[0].isFI() ||
        address[0].getIndex() != slot || !address[1].isImm() || address[1].getImm() != 1 ||
        !address[2].isReg() || address[2].getReg() || !address[3].isImm() ||
        address[3].getImm() != 0 || !address[4].isReg() || address[4].getReg() ||
        !address[5].isImm())
      return false;
    const bool wide = StringRef(tii.getName(shift.getOpcode())) == "SHL64mi";
    const auto nativeName = wide ? "SHL64ri" : "SHL32ri";
    if (TRI->getRegSizeInBits(*rc).getFixedValue() != (wide ? 64u : 32u))
      return false;
    unsigned opcode = 0;
    for (unsigned candidate = 1; candidate < tii.getNumOpcodes(); ++candidate)
      if (StringRef(tii.getName(candidate)) == nativeName) {
        opcode = candidate;
        break;
      }
    if (!opcode)
      return false;
    const Register temp = MRI->createVirtualRegister(rc);
    VRM->grow();
    auto *compute = BuildMI(*function, shift.getDebugLoc(), tii.get(opcode), temp)
                        .addReg(temp).addImm(address[5].getImm()).getInstr();
    compute->setFlags(shift.getFlags());
    auto *deadFlags = compute->findRegisterDefOperand(flags, nullptr);
    if (!deadFlags) {
      function->deleteMachineInstr(compute);
      return false;
    }
    deadFlags->setIsDead();
    auto *input = store.findRegisterUseOperand(source, nullptr);
    const bool killed = input->isKill();
    const MCRegister home = VRM->getPhys(source);
    const auto next = std::next(shift.getIterator());
    Matrix->unassign(LIS->getInterval(source));
    LIS->removeInterval(source);
    LIS->RemoveMachineInstrFromMaps(shift);
    shift.removeFromParent();
    auto *copy = BuildMI(*bb, store.getIterator(), store.getDebugLoc(),
                         tii.get(TargetOpcode::COPY), temp).addReg(source).getInstr();
    bb->insert(store.getIterator(), compute);
    LIS->InsertMachineInstrInMaps(*copy);
    LIS->InsertMachineInstrInMaps(*compute);
    input->setReg(temp);
    input->setIsKill(false);
    auto &original = LIS->createAndComputeVirtRegInterval(source);
    auto &derived = LIS->createAndComputeVirtRegInterval(temp);
    LIS->removeAllRegUnitsForPhysReg(flags);
    Matrix->invalidateVirtRegs();
    assert(Matrix->checkInterference(original, home) == LiveRegMatrix::IK_Free);
    Matrix->assign(original, home);
    if (Matrix->checkInterference(derived, home) == LiveRegMatrix::IK_Free) {
      Matrix->assign(derived, home);
      MRI->clearKillFlags(source);
      function->deleteMachineInstr(&shift);
      return true;
    }

    Matrix->unassign(original);
    LIS->removeInterval(source);
    LIS->removeInterval(temp);
    LIS->RemoveMachineInstrFromMaps(*compute);
    LIS->RemoveMachineInstrFromMaps(*copy);
    compute->eraseFromParent();
    copy->eraseFromParent();
    input->setReg(source);
    input->setIsKill(killed);
    bb->insert(next, &shift);
    LIS->InsertMachineInstrInMaps(shift);
    auto &restored = LIS->createAndComputeVirtRegInterval(source);
    LIS->removeAllRegUnitsForPhysReg(flags);
    Matrix->invalidateVirtRegs();
    Matrix->assign(restored, home);
    return false;
  }

  void registerX86SpillShifts() {
    if (function->hasInlineAsm() || function->hasEHFunclets() ||
        function->getFrameInfo().isFrameAddressTaken() || function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto isShift = [&](const MachineInstr &mi) {
      const StringRef opcode = tii.getName(mi.getOpcode());
      return opcode == "SHL64mi" || opcode == "SHL32mi";
    };
    DenseSet<int> escaped;
    for (const auto &bb : *function)
      for (const auto &mi : bb)
        for (int slot : referencedSpillSlots(mi)) {
          int fi = -1;
          if (!((tii.isLoadFromStackSlot(mi, fi) && fi == slot) ||
                (tii.isStoreToStackSlot(mi, fi) && fi == slot) || foldedReloadSlot(mi) == slot ||
                (isShift(mi) && mi.getOperand(0).isFI() && mi.getOperand(0).getIndex() == slot &&
                 isFullSpillAccess(mi, slot))))
            escaped.insert(slot);
        }
    for (auto &bb : *function) {
      DenseMap<int, MachineInstr *> stores;
      for (auto it = bb.begin(); it != bb.end();) {
        auto &mi = *it++;
        if (mi.isBundled() || mi.hasOrderedMemoryRef() || mi.hasUnmodeledSideEffects() ||
            mi.isCall() || mi.isTerminator()) {
          stores.clear();
          continue;
        }
        bool removed = false;
        for (int slot : referencedSpillSlots(mi)) {
          if (auto *store = stores.lookup(slot); store && isShift(mi) &&
              mi.getOperand(0).isFI() && mi.getOperand(0).getIndex() == slot) {
            stores.erase(slot);
            if (registerSpillShift(*store, mi, slot))
              removed = true;
            break;
          }
          stores.erase(slot);
        }
        if (removed)
          continue;
        int slot = -1;
        if (tii.isStoreToStackSlot(mi, slot) && !escaped.contains(slot) &&
            isFullSpillAccess(mi, slot))
          stores[slot] = &mi;
      }
    }
  }

  Register x86LowWordCopyOrigin(Register reg, unsigned word,
                                const MachineInstr &use) const {
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    for (unsigned step = 0; step < 6; ++step) {
      if (!reg.isVirtual())
        return {};
      const auto *def = MRI->getUniqueVRegDef(reg);
      if (!def || !dom.dominates(def, &use))
        return {};
      if (!def->isCopy())
        return reg;
      const auto &dest = def->getOperand(0);
      const auto &src = def->getOperand(1);
      if ((dest.getSubReg() && dest.getSubReg() != word) ||
          (src.getSubReg() && src.getSubReg() != word) || !src.readsReg())
        return {};
      if (!src.getReg().isVirtual())
        return reg;
      const auto *rc = MRI->getRegClass(src.getReg());
      if (!TRI->isGeneralPurposeRegisterClass(rc) ||
          TRI->getRegSizeInBits(*rc).getFixedValue() < 32)
        return {};
      reg = src.getReg();
    }
    return {};
  }

  bool shareX86ShiftedSpill(MachineInstr &shift, MachineInstr &wideStore,
                            MachineInstr &lowStore, unsigned word,
                            unsigned mov32) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    const Register wideValue = spillStoreSource(wideStore);
    const Register lowValue = spillStoreSource(lowStore);
    auto *lower = lowValue.isVirtual() ? MRI->getUniqueVRegDef(lowValue) : nullptr;
    if (!wideValue.isVirtual() || !lower || !MRI->hasOneNonDBGUse(lowValue) ||
        !VRM->hasPhys(lowValue) || !LIS->hasInterval(lowValue) ||
        tii.getName(lower->getOpcode()) != "LEA64_32r" ||
        lower->getNumExplicitOperands() != 6 || lower->getOperand(0).getSubReg() != word)
      return false;
    const auto *operands = lower->explicit_operands().begin();
    const auto &amount = shift.getOperand(5);
    if (!amount.isImm() || amount.getImm() < 1 || amount.getImm() > 3 ||
        !operands[1].isReg() || operands[1].getReg() ||
        !operands[2].isImm() || operands[2].getImm() != (1 << amount.getImm()) ||
        !operands[3].isReg() || !operands[3].getReg().isVirtual() ||
        operands[3].getSubReg() || !VRM->hasPhys(operands[3].getReg()) ||
        !LIS->hasInterval(operands[3].getReg()) ||
        !operands[4].isImm() || operands[4].getImm() ||
        !operands[5].isReg() || operands[5].getReg() ||
        !dom.dominates(lower, &lowStore))
      return false;
    const Register wide = x86LowWordCopyOrigin(wideValue, word, wideStore);
    if (!wide || wide != x86LowWordCopyOrigin(operands[3].getReg(), word, *lower))
      return false;
    const int wideSlot = shift.getOperand(0).getIndex();
    int lowSlot = -1;
    if (!tii.isStoreToStackSlot(lowStore, lowSlot) || lowSlot == wideSlot ||
        !isFullSpillAccess(lowStore, lowSlot) || !stacks.hasInterval(wideSlot))
      return false;

    SmallVector<MachineInstr *, 4> loads;
    for (auto &bb : *function)
      for (auto &mi : bb) {
        const auto references = referencedSpillSlots(mi);
        if (references.contains(wideSlot) && &mi != &shift && &mi != &wideStore) {
          int fi = -1;
          if (mi.mayStore() || !(tii.isLoadFromStackSlot(mi, fi) ||
                                foldedReloadSlot(mi) == wideSlot))
            return false;
        }
        if (!references.contains(lowSlot) || &mi == &lowStore)
          continue;
        int fi = -1;
        const Register value = tii.isLoadFromStackSlot(mi, fi);
        if (references.size() != 1 || fi != lowSlot || !value.isVirtual() ||
            !VRM->hasPhys(value) || tii.getName(mi.getOpcode()) != "MOV64rm" ||
            !isFullSpillAccess(mi, fi) || mi.hasOrderedMemoryRef() || mi.isBundled() ||
            mi.getNumDefs() != 1 || mi.getOperand(0).getSubReg() ||
            !dom.dominates(&shift, &mi))
          return false;
        loads.push_back(&mi);
      }
    if (loads.empty())
      return false;
    const auto *rc = tii.getRegClass(tii.get(mov32), 0);
    struct Rewrite {
      MachineInstr *original, *load, *extend;
      Register wordValue;
    };
    SmallVector<Rewrite, 4> rewrites;
    for (auto *original : loads) {
      auto &bb = *original->getParent();
      const Register dest = original->getOperand(0).getReg();
      const MCRegister home = TRI->getSubReg(VRM->getPhys(dest), word);
      if (!home || !rc->contains(home))
        break;
      const Register value = MRI->createVirtualRegister(rc);
      VRM->grow();
      auto *memory = function->getMachineMemOperand(
          MachinePointerInfo::getFixedStack(*function, wideSlot), MachineMemOperand::MOLoad,
          uint64_t(4), function->getFrameInfo().getObjectAlign(wideSlot));
      auto *read = BuildMI(bb, original->getIterator(), original->getDebugLoc(), tii.get(mov32), value)
                       .addFrameIndex(wideSlot).addImm(1).addReg(0).addImm(0).addReg(0)
                       .addMemOperand(memory).getInstr();
      auto *extend = BuildMI(bb, original->getIterator(), original->getDebugLoc(),
                             tii.get(TargetOpcode::SUBREG_TO_REG))
                         .add(original->getOperand(0)).addReg(value, RegState::Kill).addImm(word)
                         .getInstr();
      LIS->InsertMachineInstrInMaps(*read);
      LIS->ReplaceMachineInstrInMaps(*original, *extend);
      original->removeFromParent();
      auto &shortRange = LIS->createAndComputeVirtRegInterval(value);
      Matrix->invalidateVirtRegs();
      rewrites.push_back({original, read, extend, value});
      if (Matrix->checkInterference(shortRange, home) != LiveRegMatrix::IK_Free)
        break;
      Matrix->assign(shortRange, home);
    }

    if (rewrites.size() != loads.size() || !VRM->hasPhys(rewrites.back().wordValue)) {
      for (auto [prior, read, extend, value] : llvm::reverse(rewrites)) {
        if (VRM->hasPhys(value))
          Matrix->unassign(LIS->getInterval(value));
        LIS->removeInterval(value);
        extend->getParent()->insert(extend->getIterator(), prior);
        LIS->ReplaceMachineInstrInMaps(*extend, *prior);
        LIS->RemoveMachineInstrFromMaps(*read);
        read->eraseFromParent();
        extend->eraseFromParent();
      }
      Matrix->invalidateVirtRegs();
      return false;
    }

    for (const auto &result : rewrites) {
      coverX86SpillUpdate(stacks, wideSlot, LIS->getInstructionIndex(*result.load).getRegSlot());
      function->deleteMachineInstr(result.original);
    }
    Matrix->unassign(LIS->getInterval(lowValue));
    LIS->removeInterval(lowValue);
    const Register address = lower->getOperand(3).getReg();
    auto &addressRange = LIS->getInterval(address);
    const MCRegister addressHome = VRM->getPhys(address);
    Matrix->unassign(addressRange);
    LIS->RemoveMachineInstrFromMaps(lowStore);
    LIS->RemoveMachineInstrFromMaps(*lower);
    lowStore.eraseFromParent();
    lower->eraseFromParent();
    function->getFrameInfo().RemoveStackObject(lowSlot);
    LIS->shrinkToUses(&addressRange);
    Matrix->invalidateVirtRegs();
    Matrix->assign(addressRange, addressHome);
    return true;
  }

  void shareX86ShiftedSpillLowWords() {
    if (!X86ShareShiftedSpillLowWord || function->hasInlineAsm() ||
        function->hasEHFunclets() || function->getFrameInfo().isFrameAddressTaken() ||
        function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    unsigned word = 0, mov32 = 0;
    for (unsigned i = 1; i < TRI->getNumSubRegIndices(); ++i)
      if (TRI->getSubRegIdxSize(i) == 32 && TRI->getSubRegIdxOffset(i) == 0 &&
          StringRef(TRI->getSubRegIndexName(i)) == "sub_32bit") {
        word = i;
        break;
      }
    for (unsigned i = 1; i < tii.getNumOpcodes(); ++i)
      if (StringRef(tii.getName(i)) == "MOV32rm") {
        mov32 = i;
        break;
      }
    if (!word || !mov32)
      return;
    for (auto &bb : *function)
      for (auto &mi : bb) {
        if (tii.getName(mi.getOpcode()) != "SHL64mi" || mi.getNumExplicitOperands() != 6 ||
            !mi.getOperand(0).isFI() || !mi.getOperand(1).isImm() ||
            mi.getOperand(1).getImm() != 1 || !mi.getOperand(2).isReg() ||
            mi.getOperand(2).getReg() || !mi.getOperand(3).isImm() ||
            mi.getOperand(3).getImm() || !mi.getOperand(4).isReg() ||
            mi.getOperand(4).getReg() || mi.isBundled() || mi.hasOrderedMemoryRef())
          continue;
        const int slot = mi.getOperand(0).getIndex();
        if (!isFullSpillAccess(mi, slot))
          continue;
        MachineInstr *wide = nullptr;
        SmallVector<MachineInstr *, 8> other;
        unsigned steps = 0;
        for (auto it = mi.getIterator(); it != bb.instr_begin() && steps++ < 12;) {
          auto &before = *--it;
          if (before.isCall() || before.isBundled() || before.hasOrderedMemoryRef() ||
              before.hasUnmodeledSideEffects())
            break;
          int fi = -1;
          if (tii.isStoreToStackSlot(before, fi) && isFullSpillAccess(before, fi)) {
            if (fi == slot) {
              wide = &before;
              break;
            }
            other.push_back(&before);
          } else if (referencedSpillSlots(before).contains(slot)) {
            break;
          }
        }
        if (wide)
          for (auto *candidate : other)
            if (shareX86ShiftedSpill(mi, *wide, *candidate, word, mov32))
              break;
      }
  }

  Register x86SpillValueAtUpdate(MachineInstr &update, int slot) const {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto opcode = StringRef(tii.getName(update.getOpcode()));
    if (opcode != "ADD64mi8" && opcode != "ADD64mi32")
      return {};
    auto &latch = *update.getParent();
    for (auto it = update.getIterator(); it != latch.instr_begin();) {
      const auto &mi = *--it;
      if (mi.isCall() || mi.isBundled() || mi.hasOrderedMemoryRef() || mi.isTerminator() ||
          mi.hasUnmodeledSideEffects())
        return {};
      if (!referencedSpillSlots(mi).contains(slot))
        continue;
      int read = -1;
      const Register value = tii.isLoadFromStackSlot(mi, read);
      if (!value.isVirtual() || read != slot || !isFullSpillAccess(mi, slot) ||
          !VRM->hasPhys(value) || !LIS->hasInterval(value) || !MRI->hasOneDef(value) ||
          LIS->getInterval(value).hasSubRanges())
        return {};
      const auto *rc = MRI->getRegClass(value);
      if (!TRI->isGeneralPurposeRegisterClass(rc) || TRI->getRegSizeInBits(*rc).getFixedValue() != 64 ||
          llvm::any_of(MRI->reg_nodbg_instructions(value), [&](const auto &use) {
            return use.getParent() != &latch;
          }))
        return {};
      return value;
    }
    return {};
  }

  void coverX86SpillUpdate(LiveStacks &stacks, int slot, SlotIndex index) {
    auto &stack = stacks.getInterval(slot);
    if (stack.liveAt(index))
      return;
    const auto first = stack.empty() ? index : std::min(stack.beginIndex(), index);
    const auto last = stack.empty() ? index.getDeadSlot()
                                   : std::max(stack.endIndex(), index.getDeadSlot());
    stack.clear();
    stack.addSegment({first, last, stack.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
  }

  bool reuseX86BackedgeSpillValue(MachineInstr &update, int slot, Register value,
                                 MCRegister flags, LiveStacks &stacks) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &edge = *update.getParent();
    const auto *rc = MRI->getRegClass(value);
    const int64_t amount = update.getOperand(5).getImm();
    if (!isInt<32>(amount))
      return false;
    unsigned opcode = 0;
    for (unsigned candidate = 1; candidate < tii.getNumOpcodes(); ++candidate)
      if (StringRef(tii.getName(candidate)) == "LEA64r") {
        opcode = candidate;
        break;
      }
    if (!opcode)
      return false;
    const Register next = MRI->createVirtualRegister(rc);
    VRM->grow();
    auto *address = BuildMI(edge, update.getIterator(), update.getDebugLoc(),
                            tii.get(opcode), next)
                        .addReg(value).addImm(1).addReg(0).addImm(amount).addReg(0).getInstr();
    const auto *base = address->getRegClassConstraintEffect(1, rc, &tii, TRI);
    const auto *dest = address->getRegClassConstraintEffect(0, rc, &tii, TRI);
    const MCRegister home = VRM->getPhys(value);
    if (!base || !dest || !base->contains(home) || !dest->contains(home)) {
      address->eraseFromParent();
      return false;
    }
    tii.storeRegToStackSlot(edge, update.getIterator(), next, true, slot, rc, Register());
    auto *store = &*std::prev(update.getIterator());
    Matrix->unassign(LIS->getInterval(value));
    LIS->removeInterval(value);
    LIS->InsertMachineInstrInMaps(*address);
    LIS->InsertMachineInstrInMaps(*store);
    auto &extended = LIS->createAndComputeVirtRegInterval(value);
    auto &derived = LIS->createAndComputeVirtRegInterval(next);
    Matrix->invalidateVirtRegs();
    const bool fits = Matrix->checkInterference(extended, home) == LiveRegMatrix::IK_Free;
    if (fits) {
      Matrix->assign(extended, home);
      if (Matrix->checkInterference(derived, home) == LiveRegMatrix::IK_Free) {
        Matrix->assign(derived, home);
        MRI->clearKillFlags(value);
        coverX86SpillUpdate(stacks, slot, LIS->getInstructionIndex(*store).getRegSlot());
        LIS->RemoveMachineInstrFromMaps(update);
        update.eraseFromParent();
        LIS->removeAllRegUnitsForPhysReg(flags);
        Matrix->invalidateVirtRegs();
        return true;
      }
      Matrix->unassign(extended);
    }
    LIS->removeInterval(next);
    LIS->removeInterval(value);
    LIS->RemoveMachineInstrFromMaps(*store);
    LIS->RemoveMachineInstrFromMaps(*address);
    store->eraseFromParent();
    address->eraseFromParent();
    auto &original = LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    Matrix->assign(original, home);
    return false;
  }

  void deferX86CounterStore(MachineInstr &update, int slot, MachineBasicBlock &edge,
                            LiveStacks &stacks) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &latch = *update.getParent();
    const auto memoryOpcode = StringRef(tii.getName(update.getOpcode()));
    const auto registerName = memoryOpcode == "ADD64mi8" ? "ADD64ri8" : "ADD64ri32";
    unsigned opcode = 0;
    for (unsigned candidate = 1; candidate < tii.getNumOpcodes(); ++candidate)
      if (StringRef(tii.getName(candidate)) == registerName) {
        opcode = candidate;
        break;
      }
    if (!opcode)
      return;
    const auto &desc = tii.get(opcode);
    const auto *rc = tii.getRegClass(desc, 0);
    if (!rc || !TRI->isGeneralPurposeRegisterClass(rc))
      return;
    const Register value = MRI->createVirtualRegister(rc);
    VRM->grow();
    auto *compute = BuildMI(latch, update.getIterator(), update.getDebugLoc(), desc, value)
                        .addReg(value).addImm(update.getOperand(5).getImm()).getInstr();
    compute->setFlags(update.getFlags());
    tii.loadRegFromStackSlot(latch, compute->getIterator(), value, slot, rc, Register());
    auto *load = &*std::prev(compute->getIterator());
    tii.storeRegToStackSlot(edge, edge.begin(), value, true, slot, rc, Register());
    auto *store = &edge.front();
    LIS->InsertMachineInstrInMaps(*load);
    LIS->ReplaceMachineInstrInMaps(update, *compute);
    LIS->InsertMachineInstrInMaps(*store);
    auto where = std::next(update.getIterator());
    update.removeFromParent();
    auto &range = LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    const auto order = RegClassInfo->getOrder(rc);
    const auto home = llvm::find_if(order, [&](MCRegister phys) {
      const auto saved = RegClassInfo->getLastCalleeSavedAlias(phys);
      return (!saved || Matrix->isPhysRegUsed(saved) || MRI->isPhysRegModified(saved)) &&
             Matrix->checkInterference(range, phys) == LiveRegMatrix::IK_Free;
    });
    if (home != order.end()) {
      Matrix->assign(range, *home);
      coverX86SpillUpdate(stacks, slot, LIS->getInstructionIndex(*store).getRegSlot());
      function->deleteMachineInstr(&update);
      return;
    }

    LIS->removeInterval(value);
    LIS->RemoveMachineInstrFromMaps(*store);
    LIS->RemoveMachineInstrFromMaps(*load);
    latch.insert(where, &update);
    LIS->ReplaceMachineInstrInMaps(*compute, update);
    compute->eraseFromParent();
    load->eraseFromParent();
    store->eraseFromParent();
    Matrix->invalidateVirtRegs();
  }

  bool recoverX86EqualSpill(MachineInstr &compare, MachineInstr &reload,
                             int slot, unsigned mov32, unsigned word) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &source = compare.getOperand(5);
    const Register value = source.getReg();
    const Register narrow = reload.getOperand(0).getReg();
    if (!source.readsReg() || source.getSubReg() || !value.isVirtual() ||
        !narrow.isVirtual() || !LIS->hasInterval(value) || !VRM->hasPhys(value) ||
        !VRM->hasPhys(narrow) || !TRI->getSubReg(VRM->getPhys(value), word) ||
        !reload.hasOneMemOperand())
      return false;
    const auto *mem = reload.memoperands().front();
    const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue());
    if (!fixed || fixed->getFrameIndex() != slot || mem->getOffset() ||
        mem->getSize() != LocationSize::precise(4) || reload.hasOrderedMemoryRef())
      return false;
    if (!compare.hasOneMemOperand() || !isFullSpillAccess(compare, slot) ||
        function->getFrameInfo().getObjectSize(slot) != 8)
      return false;
    // Both instructions must address exactly the same bytes at their low end.
    for (unsigned i = 0; i != 5; ++i)
      if (!compare.getOperand(i).isIdenticalTo(reload.getOperand(i + 1)))
        return false;
    auto &edge = *reload.getParent();
    auto *copy = BuildMI(edge, reload.getIterator(), reload.getDebugLoc(), tii.get(mov32))
                     .add(reload.getOperand(0)).addReg(value, {}, word).getInstr();
    const MCRegister home = VRM->getPhys(value);
    Matrix->unassign(LIS->getInterval(value));
    LIS->removeInterval(value);
    LIS->ReplaceMachineInstrInMaps(reload, *copy);
    reload.removeFromParent();
    auto &extended = LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    if (Matrix->checkInterference(extended, home) == LiveRegMatrix::IK_Free &&
        permitsLocation(value, home)) {
      Matrix->assign(extended, home);
      MRI->clearKillFlags(value);
      function->deleteMachineInstr(&reload);
      return true;
    }
    LIS->removeInterval(value);
    edge.insert(copy->getIterator(), &reload);
    LIS->ReplaceMachineInstrInMaps(*copy, reload);
    copy->eraseFromParent();
    auto &original = LIS->createAndComputeVirtRegInterval(value);
    Matrix->invalidateVirtRegs();
    Matrix->assign(original, home);
    return false;
  }

  void rematerializeX86OffsetCounter() {
    if (!X86RematerializeOffsetCounter || function->hasInlineAsm() ||
        function->hasEHFunclets() || function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto name = [&](const MachineInstr &mi) { return tii.getName(mi.getOpcode()); };
    unsigned word = 0;
    for (unsigned index = 1; index < TRI->getNumSubRegIndices(); ++index)
      if (StringRef(TRI->getSubRegIndexName(index)) == "sub_32bit") {
        word = index;
        break;
      }
    unsigned lea = 0;
    for (unsigned opcode = 1; opcode < tii.getNumOpcodes(); ++opcode)
      if (tii.getName(opcode) == "LEA64_32r") {
        lea = opcode;
        break;
      }
    if (!word || !lea)
      return;
    const auto *addressClass = tii.getRegClass(tii.get(lea), 1);
    if (!addressClass)
      return;

    struct Counter {
      Register reg;
      MachineInstr *update;
      MachineInstr *initial;
      int64_t step;
    };
    struct Use {
      MachineInstr *instruction;
      int64_t displacement;
      bool copy;
    };
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    for (const auto *loop : loops.getLoopsInPreorder()) {
      auto *body = loop->getHeader();
      auto *entry = loop->getLoopPreheader();
      if (!entry || loop->getNumBlocks() != 1 || loop->getLoopLatch() != body ||
          body->isEHPad() || entry->isEHPad() || body->pred_size() != 2 ||
          body->succ_size() != 2 || llvm::any_of(*body, [](const MachineInstr &mi) {
            return mi.isCall() || mi.isBundled() || mi.isInlineAsm();
          }))
        continue;
      const auto buildCounter = [&](MachineInstr &mi, bool wide) -> std::optional<Counter> {
        auto &dst = mi.getOperand(0);
        const auto &src = mi.getOperand(1);
        const Register reg = dst.getReg();
        const unsigned sub = wide ? 0 : word;
        if (!reg.isVirtual() || !VRM->hasPhys(reg) || !LIS->hasInterval(reg) ||
            !src.readsReg() || src.getReg() != reg || src.getSubReg() != sub ||
            dst.getSubReg() != sub || !mi.getOperand(2).isImm() ||
            !mi.getOperand(3).isReg() || !mi.getOperand(3).isDef() ||
            !mi.getOperand(3).isDead())
          return std::nullopt;
        MachineInstr *initial = nullptr;
        for (auto &def : MRI->def_instructions(reg)) {
          if (&def == &mi)
            continue;
          if (initial || def.getParent() != entry ||
              name(def) != (wide ? "MOV32ri64" : "MOV32ri") ||
              def.getOperand(0).getSubReg() != sub || !def.getOperand(1).isImm() ||
              !isUInt<32>(def.getOperand(1).getImm()))
            return std::nullopt;
          initial = &def;
        }
        if (!initial || !isInt<32>(mi.getOperand(2).getImm()))
          return std::nullopt;
        return Counter{reg, &mi, initial, mi.getOperand(2).getImm()};
      };
      SmallVector<Counter, 4> bases, offsets;
      for (auto &mi : *body) {
        const auto op = name(mi);
        if (op != "ADD64ri8" && op != "ADD64ri32" && op != "ADD32ri8" && op != "ADD32ri")
          continue;
        const bool wide = op.starts_with("ADD64");
        if (auto counter = buildCounter(mi, wide))
          (wide ? bases : offsets).push_back(*counter);
      }
      for (const auto &offset : offsets) {
        for (const auto &base : bases) {
          if (base.step != offset.step || base.reg == offset.reg)
            continue;
          const auto *rc = TRI->getCommonSubClass(MRI->getRegClass(base.reg), addressClass);
          const auto home = VRM->getPhys(base.reg);
          if (!rc || !rc->contains(home))
            continue;
          const int64_t delta = offset.initial->getOperand(1).getImm() -
                                base.initial->getOperand(1).getImm();
          SmallVector<Use, 4> uses;
          auto &range = LIS->getInterval(base.reg);
          const auto baseUpdate = LIS->getInstructionIndex(*base.update);
          const auto offsetUpdate = LIS->getInstructionIndex(*offset.update);
          bool legal = true;
          for (auto &operand : MRI->use_nodbg_operands(offset.reg)) {
            auto &mi = *operand.getParent();
            if (&mi == offset.update)
              continue;
            if (mi.getParent() != body || !operand.readsReg() || operand.isImplicit() ||
                mi.getOperandNo(&operand) != 1 || !LIS->getSlotIndexes()->hasIndex(mi)) {
              legal = false;
              break;
            }
            const auto index = LIS->getInstructionIndex(mi);
            const bool copy = name(mi) == "MOV32rr" && operand.getSubReg() == word;
            const bool address = name(mi) == "LEA64_32r" && !operand.getSubReg() &&
                                 mi.getOperand(2).isImm() && mi.getOperand(2).getImm() == 1 &&
                                 mi.getOperand(3).isReg() && !mi.getOperand(3).getReg() &&
                                 mi.getOperand(4).isImm() && isInt<32>(mi.getOperand(4).getImm()) &&
                                 mi.getOperand(5).isReg() && !mi.getOperand(5).getReg();
            const auto displacement = delta + (address ? mi.getOperand(4).getImm() : 0);
            if (index >= baseUpdate || index >= offsetUpdate ||
                !range.liveAt(index.getRegSlot(true)) || (!copy && !address) ||
                !isInt<32>(displacement)) {
              legal = false;
              break;
            }
            uses.push_back({&mi, displacement, copy});
          }
          if (!legal || uses.empty() ||
              llvm::count_if(uses, [](const Use &use) { return use.copy; }) > 1)
            continue;

          // Each use observes the two counters before their updates. LEA32
          // truncates the base and displacement sum to the original word.
          MRI->setRegClass(base.reg, rc);
          Matrix->unassign(LIS->getInterval(offset.reg));
          for (const auto &use : uses) {
            auto &mi = *use.instruction;
            if (!use.copy) {
              mi.getOperand(1).setReg(base.reg);
              mi.getOperand(1).setIsKill(false);
              mi.getOperand(4).setImm(use.displacement);
              continue;
            }
            auto *replacement = BuildMI(*body, mi.getIterator(), mi.getDebugLoc(), tii.get(lea))
                .add(mi.getOperand(0)).addReg(base.reg).addImm(1).addReg(Register())
                .addImm(use.displacement).addReg(Register()).getInstr();
            replacement->setFlags(mi.getFlags());
            LIS->ReplaceMachineInstrInMaps(mi, *replacement);
            mi.eraseFromParent();
          }
          MRI->clearKillFlags(base.reg);
          LIS->removeInterval(offset.reg);
          LIS->RemoveMachineInstrFromMaps(*offset.initial);
          LIS->RemoveMachineInstrFromMaps(*offset.update);
          offset.initial->eraseFromParent();
          offset.update->eraseFromParent();
          Matrix->invalidateVirtRegs();
          break;
        }
      }
    }
  }

  void recoverX86SpillsOnEqualityEdges() {
    if (!X86RecoverSpillOnEqualityEdge || function->hasInlineAsm() ||
        function->hasEHFunclets() || function->getFrameInfo().isFrameAddressTaken() ||
        function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    unsigned word = 0, mov32 = 0;
    for (unsigned i = 1; i < TRI->getNumSubRegIndices(); ++i)
      if (StringRef(TRI->getSubRegIndexName(i)) == "sub_32bit") {
        word = i;
        break;
      }
    for (unsigned i = 1; i < tii.getNumOpcodes(); ++i)
      if (tii.getName(i) == "MOV32rr") {
        mov32 = i;
        break;
      }
    if (!word || !mov32)
      return;
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    for (const auto *loop : loops.getLoopsInPreorder()) {
      auto *latch = loop->getLoopLatch();
      if (!latch || latch->succ_size() != 2 || latch->isEHPad())
        continue;
      const auto term = latch->getFirstTerminator();
      if (term == latch->end() || term == latch->begin() || !term->isConditionalBranch())
        continue;
      auto &compare = *std::prev(term);
      if (tii.getName(compare.getOpcode()) != "CMP64mr" || compare.isBundled() ||
          compare.hasOrderedMemoryRef() || compare.getNumExplicitOperands() != 6)
        continue;
      auto slot = foldedReloadSlot(compare);
      if (!slot)
        continue;
      MachineBasicBlock *taken = nullptr, *fallthrough = nullptr;
      SmallVector<MachineOperand, 2> condition;
      if (tii.analyzeBranch(*latch, taken, fallthrough, condition, false) ||
          condition.size() != 1 || !condition[0].isImm())
        continue;
      // X86::CondCode values for E and NE from X86BaseInfo.h.
      constexpr int equal = 4, notEqual = 5;
      if (condition[0].getImm() != equal && condition[0].getImm() != notEqual)
        continue;
      if (!taken || !latch->isSuccessor(taken))
        continue;
      if (!fallthrough)
        for (auto *successor : latch->successors())
          if (successor != taken)
            fallthrough = successor;
      auto *edge = condition[0].getImm() == equal ? taken : fallthrough;
      if (!edge || !latch->isSuccessor(edge) || loop->contains(edge) ||
          edge->pred_size() != 1 || edge->isEHPad())
        continue;
      auto first = edge->getFirstNonDebugInstr();
      int sourceSlot = -1;
      if (first == edge->end() || first->isBundled() ||
          tii.getName(first->getOpcode()) != "MOV32rm" ||
          first->getNumExplicitOperands() != 6 || !tii.isLoadFromStackSlot(*first, sourceSlot) ||
          sourceSlot != *slot)
        continue;
      recoverX86EqualSpill(compare, *first, *slot, mov32, word);
    }
  }

  bool unfoldX86LoopCompare(MachineInstr &compare, int slot, unsigned limit) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &block = *compare.getParent();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    if (!stacks.hasInterval(slot))
      return false;
    unsigned operand;
    const auto opcode = tii.getOpcodeAfterMemoryUnfold(compare.getOpcode(), true, false, &operand);
    const auto *rc = opcode ? tii.getRegClass(tii.get(opcode), operand) : nullptr;
    if (!rc || !TRI->isGeneralPurposeRegisterClass(rc) ||
        compare.memoperands().front()->getSize().getValue() != TRI->getSpillSize(*rc))
      return false;

    const Register value = MRI->createVirtualRegister(rc);
    VRM->grow();
    SmallVector<MachineInstr *, 2> unfolded;
    if (!tii.unfoldMemoryOperand(*function, compare, value, true, false, unfolded))
      return false;
    int fi = -1;
    if (unfolded.size() != 2 || tii.isLoadFromStackSlot(*unfolded[0], fi) != value ||
        fi != slot || unfolded[1]->mayLoadOrStore()) {
      for (auto *mi : unfolded)
        function->deleteMachineInstr(mi);
      return false;
    }

    auto *load = unfolded[0];
    auto *test = unfolded[1];
    const auto order = RegClassInfo->getOrder(rc);
    SmallVector<MCPhysReg, 16> homes;
    for (MCRegister phys : order) {
      const auto saved = RegClassInfo->getLastCalleeSavedAlias(phys);
      if (!saved || Matrix->isPhysRegUsed(saved) || MRI->isPhysRegModified(saved))
        homes.push_back(phys);
    }

    SmallVector<MachineInstr *, 16> positions;
    auto at = compare.getIterator();
    for (unsigned step = 0; step < std::min(limit, 16u) && at != block.instr_begin(); ++step) {
      auto crossed = std::prev(at);
      if (!LIS->getSlotIndexes()->hasIndex(*crossed) || crossed->isCall() ||
          crossed->isInlineAsm() || crossed->isBundled() || crossed->isTerminator() ||
          crossed->hasUnmodeledSideEffects() || crossed->hasOrderedMemoryRef() ||
          crossed->getFlag(MachineInstr::FrameSetup) ||
          crossed->getFlag(MachineInstr::FrameDestroy) ||
          compare.mayAlias(static_cast<AAResults *>(nullptr), *crossed, false) ||
          !stacks.getInterval(slot).liveAt(
              LIS->getInstructionIndex(*crossed).getBaseIndex().getPrevSlot()))
        break;
      at = crossed;
      if (step > 0)
        positions.push_back(&*at);
    }
    if (positions.empty()) {
      function->deleteMachineInstr(load);
      function->deleteMachineInstr(test);
      return false;
    }
    test->setFlags(compare.getFlags());
    block.insert(compare.getIterator(), test);
    LIS->ReplaceMachineInstrInMaps(compare, *test);
    auto after = std::next(compare.getIterator());
    compare.removeFromParent();
    for (auto *before : llvm::reverse(positions)) {
      block.insert(before->getIterator(), load);
      LIS->InsertMachineInstrInMaps(*load);
      auto &range = LIS->createAndComputeVirtRegInterval(value);
      Matrix->invalidateVirtRegs();
      for (MCRegister phys : homes)
        if (permitsLocation(value, phys) &&
            Matrix->checkInterference(range, phys) == LiveRegMatrix::IK_Free) {
          Matrix->assign(range, phys);
          function->deleteMachineInstr(&compare);
          return true;
        }
      LIS->removeInterval(value);
      LIS->RemoveMachineInstrFromMaps(*load);
      load->removeFromParent();
    }
    block.insert(after, &compare);
    LIS->ReplaceMachineInstrInMaps(*test, compare);
    test->eraseFromParent();
    function->deleteMachineInstr(load);
    Matrix->invalidateVirtRegs();
    return false;
  }

  void unfoldX86LoopCompares() {
    if (!X86UnfoldLoopCompareLead || function->hasInlineAsm() || function->hasEHFunclets() ||
        function->getFrameInfo().isFrameAddressTaken() || function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    for (const auto *loop : loops.getLoopsInPreorder()) {
      if (X86UnfoldNestedLoopCompares && !loop->getParentLoop())
        continue;
      if (X86UnfoldReadOnlyLoopCompares && llvm::any_of(loop->blocks(), [](const auto *bb) {
            return llvm::any_of(*bb, [](const auto &mi) { return mi.mayStore() || mi.isCall(); });
          }))
        continue;
      auto *latch = loop->getLoopLatch();
      if (!latch || latch->isEHPad() || latch->succ_size() != 2)
        continue;
      const auto term = latch->getFirstTerminator();
      if (term == latch->end() || term == latch->begin() || !term->isConditionalBranch())
        continue;
      auto &compare = *std::prev(term);
      const auto op = StringRef(tii.getName(compare.getOpcode()));
      if (!op.starts_with("CMP") || compare.isBundled() || compare.hasOrderedMemoryRef())
        continue;
      if (auto slot = foldedReloadSlot(compare))
        unfoldX86LoopCompare(compare, *slot, X86UnfoldLoopCompareLead);
    }
  }

  void deferX86DeadExitSpillUpdates() {
    if (function->hasInlineAsm() || function->hasEHFunclets() ||
        function->getFrameInfo().isFrameAddressTaken() || function->getFunction().getSubprogram())
      return;
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto *probabilities = frequencies->getMBPI();
    if (!probabilities)
      return;
    MachineDomTreeUpdater updater(dom, MachineDomTreeUpdater::UpdateStrategy::Eager);
    for (auto *loop : loops.getLoopsInPreorder()) {
      auto *header = loop->getHeader();
      auto *latch = loop->getLoopLatch();
      auto *entry = loop->getLoopPreheader();
      if (!entry || !latch || !loop->getUniqueExitBlock() || latch->isEHPad() ||
          header->isEHPad() || latch->succ_size() != 2 ||
          !latch->canSplitCriticalEdge(header, &loops))
        continue;
      struct Update {
        MachineInstr *instruction;
        int slot;
        Register value;
      };
      SmallVector<Update, 4> updates;
      const auto terminator = latch->getFirstTerminator();
      MCRegister flags;
      MachineInstr *counter = nullptr;
      int counterSlot = -1;
      for (auto &mi : make_range(latch->begin(), terminator)) {
        const StringRef opcode = tii.getName(mi.getOpcode());
        if (opcode != "ADD64mi8" && opcode != "ADD64mi32" &&
            opcode != "ADD32mi8" && opcode != "ADD32mi")
          continue;
        const auto *args = mi.explicit_operands().begin();
        if (mi.getNumExplicitOperands() != 6 || !args[0].isFI() ||
            !args[1].isImm() || args[1].getImm() != 1 || !args[2].isReg() || args[2].getReg() ||
            !args[3].isImm() || args[3].getImm() != 0 || !args[4].isReg() || args[4].getReg() ||
            !args[5].isImm() || mi.getNumImplicitOperands() != 1 || mi.isBundled() ||
            mi.hasOrderedMemoryRef() || mi.hasUnmodeledSideEffects())
          continue;
        const auto &def = *mi.implicit_operands().begin();
        if (!def.isReg() || !def.isDef() || !def.getReg().isPhysical() ||
            (flags && flags != def.getReg().asMCReg()))
          continue;
        if (!def.isDead() && (!X86DeferLoopCounterWriteback || counter ||
            (opcode != "ADD64mi8" && opcode != "ADD64mi32")))
          continue;
        const auto fi = args[0].getIndex();
        if (!isFullSpillAccess(mi, fi) || !stacks.hasInterval(fi) ||
            llvm::any_of(referencedSpillSlots(mi), [fi](int slot) { return slot != fi; }))
          continue;
        if (llvm::any_of(make_range(std::next(mi.getIterator()), latch->instr_end()),
                         [&](const MachineInstr &later) {
              return later.isCall() || later.isBundled() || later.hasOrderedMemoryRef() ||
                     (later.hasUnmodeledSideEffects() && !later.isBranch()) ||
                     referencedSpillSlots(later).contains(fi);
            }))
          continue;
        if (llvm::any_of(*function, [&](const MachineBasicBlock &bb) {
              return llvm::any_of(bb, [&](const MachineInstr &access) {
                if (&access == &mi || !referencedSpillSlots(access).contains(fi))
                  return false;
                if (access.isBundled() || access.hasOrderedMemoryRef())
                  return true;
                int actual = -1;
                if (!loop->contains(&bb))
                  return !tii.isStoreToStackSlot(access, actual) || actual != fi ||
                         access.mayLoad() || !isFullSpillAccess(access, fi);
                return !(tii.isStoreToStackSlot(access, actual) && actual == fi) &&
                       !(tii.isLoadFromStackSlot(access, actual) && actual == fi) &&
                       foldedReloadSlot(access) != fi;
              });
            }))
          continue;
        flags = def.getReg().asMCReg();
        if (!def.isDead()) {
          counter = &mi;
          counterSlot = fi;
          continue;
        }
        const Register value = X86ReuseBackedgeSpillValues ? x86SpillValueAtUpdate(mi, fi) : Register();
        updates.push_back({&mi, fi, value});
      }
      if (updates.size() < 2 || header->isLiveIn(flags) ||
          llvm::any_of(TRI->regunits(flags), [&](MCRegUnit unit) {
            return LIS->getRegUnit(unit).liveAt(LIS->getMBBStartIdx(header));
          }))
        continue;
      SmallVector<std::pair<Register, MCRegister>, 32> assignments;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        const Register reg = Register::index2VirtReg(i);
        if (!VRM->hasPhys(reg) || !LIS->hasInterval(reg))
          continue;
        assignments.emplace_back(reg, VRM->getPhys(reg));
        Matrix->unassign(LIS->getInterval(reg));
      }
      auto *edge = latch->SplitCriticalEdge(header, *this, &updater);
      if (edge) {
        frequencies->onEdgeSplit(*latch, *edge, *probabilities);
        for (auto [update, fi, value] : updates) {
          LIS->RemoveMachineInstrFromMaps(*update);
          update->removeFromParent();
          edge->insert(edge->getFirstTerminator(), update);
          const auto index = LIS->InsertMachineInstrInMaps(*update).getRegSlot();
          coverX86SpillUpdate(stacks, fi, index);
        }
        LIS->removeAllRegUnitsForPhysReg(flags);
      }
      Matrix->invalidateVirtRegs();
      for (const auto &[reg, home] : assignments)
        Matrix->assign(LIS->getInterval(reg), home);
      if (edge && X86ReuseBackedgeSpillValues)
        for (auto [update, fi, value] : updates)
          if (value)
            reuseX86BackedgeSpillValue(*update, fi, value, flags, stacks);
      if (edge && counter)
        deferX86CounterStore(*counter, counterSlot, *edge, stacks);
    }
  }

  void sinkGuardedX86ArgumentSpills() {
    auto &mf = *function;
    auto &frame = mf.getFrameInfo();
    if (frame.hasCalls() || frame.isFrameAddressTaken() || mf.hasEHFunclets() ||
        mf.hasInlineAsm() || mf.getFunction().getSubprogram())
      return;
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    auto &entry = mf.front();
    if (loops.getLoopFor(&entry))
      return;

    SmallVector<MachineInstr *, 8> stores;
    for (auto &mi : entry) {
      int slot = -1;
      if (tii.isStoreToStackSlot(mi, slot) && slot >= 0 && frame.isSpillSlotObjectIndex(slot) &&
          isFullSpillAccess(mi, slot) && !mi.isBundled() && !mi.hasOrderedMemoryRef())
        stores.push_back(&mi);
    }
    for (auto *store : stores) {
      const Register source = spillStoreSource(*store);
      const bool physical = X86SinkIncomingArgumentCopies && source.isPhysical() &&
                            entry.isLiveIn(source);
      if (!physical) {
        if (!source.isVirtual() || !MRI->hasOneDef(source) ||
            !LIS->hasInterval(source) || !VRM->hasPhys(source))
          continue;
        const auto *definition = MRI->getUniqueVRegDef(source);
        if (definition->getParent() != &entry ||
            !(X86SinkIncomingArgumentCopies ? definition->isCopy() : definition->isFullCopy()) ||
            !definition->getOperand(1).getReg().isPhysical() ||
            !entry.isLiveIn(definition->getOperand(1).getReg()))
          continue;
      } else if (MRI->isReserved(source.asMCReg())) {
        continue;
      }
      int slot;
      tii.isStoreToStackSlot(*store, slot);
      MachineBasicBlock *sink = nullptr;
      SmallVector<const MachineBasicBlock *, 8> readers;
      bool privateReads = true;
      for (auto &bb : mf) {
        for (const auto &mi : bb) {
          if (&mi == store)
            continue;
          const bool refersToSlot = llvm::any_of(mi.operands(), [&](const MachineOperand &op) {
            return op.isFI() && op.getIndex() == slot;
          }) || llvm::any_of(mi.memoperands(), [&](const MachineMemOperand *op) {
            const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(op->getPseudoValue());
            return fixed && fixed->getFrameIndex() == slot;
          });
          if (!refersToSlot)
            continue;
          int actual = -1;
          const bool direct = tii.isLoadFromStackSlot(mi, actual) && actual == slot;
          bool knownRead = direct && isFullSpillAccess(mi, slot);
          if (!knownRead && X86SinkArgumentSpillPartialReads) {
            const auto folded = foldedReloadSlot(mi);
            knownRead = folded && *folded == slot;
            if (!knownRead && direct && mi.hasOneMemOperand() && !mi.mayStore()) {
              const auto *memory = mi.memoperands().front();
              const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(
                  memory->getPseudoValue());
              const auto size = memory->getSize();
              knownRead = fixed && fixed->getFrameIndex() == slot &&
                          memory->isLoad() && !memory->isStore() &&
                          !memory->getOffset() && size.hasValue() &&
                          size.isPrecise() && size.getValue() <= frame.getObjectSize(slot);
            }
          }
          // The insertion must precede every access, even a later update. A
          // frame-index use with no matching memory operand can expose the
          // slot's address, so do not treat it as a bounded access.
          bool boundedAccess = false;
          if (!knownRead && X86SinkArgumentSpillUpdates &&
              referencedSpillSlots(mi).size() == 1) {
            const auto objectSize = frame.getObjectSize(slot);
            bool allBounded = true;
            for (const auto *memory : mi.memoperands()) {
              const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(
                  memory->getPseudoValue());
              if (!fixed || fixed->getFrameIndex() != slot)
                continue;
              const auto offset = memory->getOffset();
              const auto size = memory->getSize();
              boundedAccess = true;
              allBounded &= (memory->isLoad() || memory->isStore()) &&
                  size.hasValue() && size.isPrecise() && offset >= 0 &&
                  offset < objectSize && size.getValue() <= objectSize - offset;
            }
            boundedAccess &= allBounded;
          }
          if ((!knownRead && !boundedAccess) || mi.isBundled() || mi.hasOrderedMemoryRef()) {
            privateReads = false;
            break;
          }
          sink = sink ? dom.findNearestCommonDominator(sink, &bb) : &bb;
          readers.push_back(&bb);
        }
        if (!privateReads)
          break;
      }
      if (!privateReads || !sink)
        continue;
      if (auto *loop = loops.getLoopFor(sink)) {
        while (loop->getParentLoop())
          loop = loop->getParentLoop();
        sink = loop->getLoopPreheader();
      }
      if (!sink || sink == &entry || sink->isEHPad() ||
          llvm::any_of(readers, [&](const MachineBasicBlock *bb) { return !dom.dominates(sink, bb); }) ||
          llvm::none_of(mf, [&](const MachineBasicBlock &bb) {
            return bb.isReturnBlock() && !dom.dominates(sink, &bb);
          }))
        continue;

      if (physical) {
        if (sinkPhysicalArgumentSpill(*store, source, *sink) &&
            X86ForwardGuardedArgumentReads)
          forwardGuardedArgumentReads(*store, slot);
        continue;
      }
      const MCRegister home = VRM->getPhys(source);
      auto original = std::next(store->getIterator());
      Matrix->unassign(LIS->getInterval(source));
      LIS->removeInterval(source);
      LIS->RemoveMachineInstrFromMaps(*store);
      store->removeFromParent();
      sink->insert(sink->getFirstNonPHI(), store);
      LIS->InsertMachineInstrInMaps(*store);
      auto &range = LIS->createAndComputeVirtRegInterval(source);
      Matrix->invalidateVirtRegs();
      if (Matrix->checkInterference(range, home) == LiveRegMatrix::IK_Free) {
        MRI->clearKillFlags(source);
        Matrix->assign(range, home);
        if (X86ForwardGuardedArgumentReads)
          forwardGuardedArgumentReads(*store, slot);
        continue;
      }

      LIS->removeInterval(source);
      LIS->RemoveMachineInstrFromMaps(*store);
      store->removeFromParent();
      entry.insert(original, store);
      LIS->InsertMachineInstrInMaps(*store);
      auto &restored = LIS->createAndComputeVirtRegInterval(source);
      Matrix->invalidateVirtRegs();
      Matrix->assign(restored, home);
    }
  }

  void sinkLoopSpillStores() {
    if (function->getFunction().getSubprogram() || function->hasEHFunclets())
      return;
    auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    const auto *probabilities = frequencies->getMBPI();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const bool useExitCopy = SinkAVRForwardedSpills &&
                             archPolicyFor(function->getTarget().getTargetTriple()).avr;
    if (!probabilities)
      return;
    MachineDomTreeUpdater updater(dom, MachineDomTreeUpdater::UpdateStrategy::Eager);
    for (auto *loop : loops.getLoopsInPreorder()) {
      if (loop->getNumBlocks() != 1)
        continue;
      auto *body = loop->getHeader();
      auto *exit = loop->getUniqueExitBlock();
      if (!exit || body->isEHPad() || !body->canSplitCriticalEdge(exit, &loops) ||
          probabilities->getEdgeProbability(body, body) < BranchProbability(3, 4))
        continue;
      const auto terminator = body->getFirstTerminator();
      if (terminator == body->begin() || terminator == body->end())
        continue;
      MachineInstr *selected = nullptr;
      Register source;
      Register original;
      int slot = -1;
      const auto isPrivateStore = [&](const MachineInstr &store, int fi) {
        for (const auto &block : *function) {
          for (const auto &mi : block) {
            if (&mi == &store)
              continue;
            if (&block == body && (mi.isCall() || mi.isInlineAsm()))
              return false;
            const bool touchesSlot = llvm::any_of(mi.operands(), [&](const MachineOperand &op) {
              return op.isFI() && op.getIndex() == fi;
            }) || llvm::any_of(mi.memoperands(), [&](const MachineMemOperand *access) {
              auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(access->getPseudoValue());
              return fixed && fixed->getFrameIndex() == fi;
            });
            int actual;
            if (touchesSlot && (&block == body || !isFullSpillAccess(mi, fi) ||
                               mi.hasOrderedMemoryRef() ||
                               (!tii.isLoadFromStackSlot(mi, actual) &&
                                !tii.isStoreToStackSlot(mi, actual)) || actual != fi))
              return false;
          }
        }
        return true;
      };
      const auto firstCandidate = useExitCopy ? body->begin() : std::prev(terminator);
      for (auto &candidate : make_range(firstCandidate, terminator)) {
        int fi = -1;
        const Register saved = tii.isStoreToStackSlot(candidate, fi);
        if (!saved.isVirtual() || !VRM->hasPhys(saved) || !LIS->hasInterval(saved) ||
            !isFullSpillAccess(candidate, fi) || !stacks.hasInterval(fi) ||
            candidate.isBundled() || candidate.hasOrderedMemoryRef() || tii.isPredicated(candidate) ||
            !isPrivateStore(candidate, fi))
          continue;
        Register reaching = saved;
        if (useExitCopy) {
          if (spillStoreSource(candidate) != saved)
            continue;
          reaching = spillCopyLiveAtExit(candidate, saved);
          if (!reaching)
            continue;
        }
        selected = &candidate;
        original = saved;
        source = reaching;
        slot = fi;
        break;
      }
      if (!selected)
        continue;
      auto &store = *selected;
      auto &range = LIS->getInterval(source);
      const auto storeUse = LIS->getInstructionIndex(store).getRegSlot(true);
      const auto end = LIS->getMBBEndIdx(body);
      const auto segment = range.find(storeUse);
      const MCRegister sourceHome = VRM->getPhys(source);
      const MCRegister originalHome = VRM->getPhys(original);
      if (!useExitCopy) {
        if (range.hasSubRanges() || segment == range.end() || !segment->contains(storeUse))
          continue;
        if (segment->end < end &&
            ((std::next(segment) != range.end() && std::next(segment)->start < end) ||
             Matrix->checkInterference(segment->end, end, sourceHome)))
          continue;
      }

      // Splitting the edge changes the endpoints of other live ranges too.
      // Remove them from the physical unions before updating SlotIndexes.
      SmallVector<std::pair<Register, MCRegister>, 32> assignments;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        const Register reg = Register::index2VirtReg(i);
        if (!VRM->hasPhys(reg) || !LIS->hasInterval(reg))
          continue;
        assignments.emplace_back(reg, VRM->getPhys(reg));
        Matrix->unassign(LIS->getInterval(reg));
      }
      auto next = std::next(store.getIterator());
      MachineInstr *restoreBefore = next == terminator ? nullptr : &*next;
      auto *storeOperand = store.findRegisterUseOperand(original, nullptr);
      auto *edge = body->SplitCriticalEdge(exit, *this, &updater);
      assert(edge && "verified critical edge could not be split");
      frequencies->onEdgeSplit(*body, *edge, *probabilities);
      const auto moveStore = [&](MachineBasicBlock &destination, MachineInstr *before, Register value) {
        LIS->RemoveMachineInstrFromMaps(store);
        store.removeFromParent();
        storeOperand->setReg(value);
        storeOperand->setIsKill(false);
        destination.insert(before ? before->getIterator() : destination.getFirstTerminator(), &store);
        const auto index = LIS->InsertMachineInstrInMaps(store);
        MRI->clearKillFlags(source);
        LIS->removeInterval(source);
        LIS->createAndComputeVirtRegInterval(source);
        if (original != source) {
          MRI->clearKillFlags(original);
          LIS->removeInterval(original);
          LIS->createAndComputeVirtRegInterval(original);
        }
        Matrix->invalidateVirtRegs();
        return index;
      };
      const auto newIndex = moveStore(*edge, nullptr, source);
      for (const auto &[reg, home] : assignments)
        if (reg != source && reg != original)
          Matrix->assign(LIS->getInterval(reg), home);
      const bool available = Matrix->checkInterference(LIS->getInterval(source), sourceHome) ==
                             LiveRegMatrix::IK_Free;
      if (!available)
        moveStore(*body, restoreBefore, original);
      Matrix->assign(LIS->getInterval(source), sourceHome);
      if (original != source)
        Matrix->assign(LIS->getInterval(original), originalHome);
      if (!available)
        continue;

      auto &stackRange = stacks.getInterval(slot);
      const auto first = stackRange.empty() ? newIndex : std::min(stackRange.beginIndex(), newIndex);
      const auto last = stackRange.empty() ? newIndex.getDeadSlot()
                                         : std::max(stackRange.endIndex(), newIndex.getDeadSlot());
      stackRange.clear();
      stackRange.addSegment({first, last,
          stackRange.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
      ++sunkLoopSpillStores;
    }
  }

  void sinkArm64ColdSpills() {
    if (!Arm64SinkColdSpills || !useArm64Costs ||
        function->getFunction().getSubprogram() || function->hasEHFunclets() ||
        function->hasInlineAsm() || function->getFrameInfo().isFrameAddressTaken())
      return;
    if (!Arm64ColdSpillFunctions.empty()) {
      static const auto selected = readFunctionChoices(Arm64ColdSpillFunctions);
      if (!selected.contains(function->getName()))
        return;
    }
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    std::map<int, SmallVector<MachineInstr *, 4>> references;
    for (auto &bb : *function)
      for (auto &mi : bb)
        for (int slot : referencedSpillSlots(mi))
          references[slot].push_back(&mi);
    for (const auto &[slot, instructions] : references) {
      if (instructions.size() < 2 || !stacks.hasInterval(slot))
        continue;
      MachineInstr *store = nullptr;
      SmallVector<MachineInstr *, 4> loads;
      bool valid = true;
      for (auto *mi : instructions) {
        if (!isFullSpillAccess(*mi, slot) || mi->isBundled() ||
            mi->hasOrderedMemoryRef() || tii.isPredicated(*mi) ||
            !dom.isReachableFromEntry(mi->getParent())) {
          valid = false;
          break;
        }
        int index = -1;
        if (!store && tii.isStoreToStackSlot(*mi, index) && index == slot)
          store = mi;
        else if (tii.isLoadFromStackSlot(*mi, index) && index == slot)
          loads.push_back(mi);
        else {
          valid = false;
          break;
        }
      }
      if (!valid || !store || loads.empty() ||
          llvm::any_of(loads, [&](auto *load) { return !dom.dominates(store, load); }))
        continue;
      auto *origin = store->getParent();
      const auto reg = spillStoreSource(*store);
      if (!reg.isVirtual() || !MRI->hasOneDef(reg) || !VRM->hasPhys(reg) ||
          !LIS->hasInterval(reg) || LIS->getInterval(reg).hasSubRanges() ||
          llvm::any_of(MRI->reg_operands(reg), [](const auto &op) {
            return op.isTied() || op.getSubReg() || op.isDebug();
          }))
        continue;
      auto *target = loads.front()->getParent();
      for (auto *load : loads)
        target = dom.findNearestCommonDominator(target, load->getParent());
      const auto home = VRM->getPhys(reg);
      const auto oldPosition = std::next(store->getIterator());
      const auto moveStore = [&](MachineBasicBlock &block, MachineBasicBlock::iterator position) {
        LIS->RemoveMachineInstrFromMaps(*store);
        store->removeFromParent();
        block.insert(position, store);
        LIS->InsertMachineInstrInMaps(*store);
        MRI->clearKillFlags(reg);
        LIS->removeInterval(reg);
        LIS->createAndComputeVirtRegInterval(reg);
        Matrix->invalidateVirtRegs();
      };
      const double originalFrequency = frequencies->getBlockFreqRelativeToEntryBlock(origin);
      for (auto *node = dom.getNode(target); node && node->getBlock() != origin;
           node = node->getIDom()) {
        auto &block = *node->getBlock();
        const double targetFrequency = frequencies->getBlockFreqRelativeToEntryBlock(&block);
        if (block.isEHPad() || !dom.dominates(origin, &block) ||
            originalFrequency <= Arm64SinkColdSpills * targetFrequency)
          continue;
        auto insertion = block.SkipPHIsAndLabels(block.begin());
        Matrix->unassign(LIS->getInterval(reg));
        moveStore(block, insertion);
        auto &range = LIS->getInterval(reg);
        MCRegister selected;
        auto order = RegClassInfo->getOrder(MRI->getRegClass(reg));
        SmallVector<MCPhysReg, 16> hints;
        const bool fixed = project_flow::collectAllocationHints(*TRI, reg, order,
                                                               hints, *function, VRM, Matrix);
        MCRegister preferred = home;
        if (Arm64SinkSpillHomes == 1)
          for (const auto *load : loads) {
            int index = -1;
            const Register value = tii.isLoadFromStackSlot(*load, index);
            if (load->getParent() != &block || !value)
              continue;
            preferred = value.isPhysical() ? value.asMCReg() : VRM->getPhys(value);
            break;
          }
        for (MCRegister candidate : order) {
          if (candidate != home &&
              (!permitsArm64Register(candidate) || firstArm64SaveCost(candidate) ||
               (fixed && !llvm::is_contained(hints, candidate))))
            continue;
          if (Matrix->checkInterference(range, candidate) != LiveRegMatrix::IK_Free)
            continue;
          if (!selected || !Arm64SinkSpillHomes || candidate == preferred)
            selected = candidate;
          if (candidate == preferred)
            break;
        }
        if (!selected) {
          moveStore(*origin, oldPosition);
          Matrix->assign(LIS->getInterval(reg), home);
          continue;
        }
        Matrix->assign(range, selected);
        // Keep the original stack lifetime as a conservative envelope for
        // slot coloring, including the moved definition if layout requires it.
        auto &stack = stacks.getInterval(slot);
        const auto index = LIS->getInstructionIndex(*store);
        const auto first = stack.empty() ? index : std::min(index, stack.beginIndex());
        const auto last = stack.empty() ? index.getDeadSlot()
                                       : std::max(index.getDeadSlot(), stack.endIndex());
        stack.clear();
        stack.addSegment({first, last, stack.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
        ++sunkLoopSpillStores;
        break;
      }
    }
  }

  void pairArm64LoopSpillStores() {
    if (function->getFunction().getSubprogram() || function->hasEHFunclets() ||
        function->hasInlineAsm() || function->getFrameInfo().isFrameAddressTaken())
      return;
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    const auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    for (const auto *loop : loops.getLoopsInPreorder()) {
      auto *entry = loop->getLoopPreheader();
      auto *exit = loop->getUniqueExitBlock();
      auto *body = loop->getHeader();
      if (!entry || !exit || loop->getNumBlocks() != 1 || entry->isEHPad() ||
          body->isEHPad() || exit->isEHPad() || exit->pred_size() != 1 ||
          llvm::any_of(*body, [](const MachineInstr &mi) { return mi.isCall(); }))
        continue;
      auto partner = exit->SkipPHIsAndLabels(exit->begin());
      int partnerSlot = -1;
      if (partner == exit->end() || !tii.isStoreToStackSlot(*partner, partnerSlot) ||
          !isFullSpillAccess(*partner, partnerSlot) || partner->isBundled() ||
          partner->hasOrderedMemoryRef() || tii.isPredicated(*partner))
        continue;

      for (auto &store : llvm::make_early_inc_range(*entry)) {
        int slot = -1;
        const auto old = tii.isStoreToStackSlot(store, slot);
        if (!old.isVirtual() || !VRM->hasPhys(old) || spillStoreSource(store) != old ||
            slot == partnerSlot || store.getOpcode() != partner->getOpcode() ||
            !isFullSpillAccess(store, slot) || !stacks.hasInterval(slot) ||
            store.isBundled() || store.hasOrderedMemoryRef() || tii.isPredicated(store))
          continue;
        // Every access to this private spill slot must follow the new store.
        if (llvm::any_of(*function, [&](const auto &bb) {
              return llvm::any_of(bb, [&](const auto &mi) {
                if (&mi == &store || !referencedSpillSlots(mi).contains(slot))
                  return false;
                int fi = -1;
                return !tii.isLoadFromStackSlot(mi, fi) || fi != slot ||
                       !isFullSpillAccess(mi, slot) || !dom.dominates(&*partner, &mi);
              });
            }))
          continue;
        const auto retained = spillCopyLiveAtExit(store, old);
        if (!retained || !LIS->isLiveInToMBB(LIS->getInterval(retained), body) ||
            llvm::any_of(MRI->def_operands(retained), [&](const auto &op) {
              return op.getParent()->getParent() == body;
            }))
          continue;

        const auto retainedHome = VRM->getPhys(retained), oldHome = VRM->getPhys(old);
        auto restore = std::next(store.getIterator());
        auto *value = store.findRegisterUseOperand(old, nullptr);
        const auto move = [&](MachineBasicBlock &destination, MachineBasicBlock::iterator before,
                              Register source) {
          LIS->RemoveMachineInstrFromMaps(store);
          store.removeFromParent();
          value->setReg(source);
          value->setIsKill(false);
          destination.insert(before, &store);
          const auto index = LIS->InsertMachineInstrInMaps(store);
          LIS->removeInterval(retained);
          LIS->createAndComputeVirtRegInterval(retained);
          if (retained != old) {
            LIS->removeInterval(old);
            LIS->createAndComputeVirtRegInterval(old);
          }
          Matrix->invalidateVirtRegs();
          return index;
        };
        Matrix->unassign(LIS->getInterval(retained));
        if (retained != old)
          Matrix->unassign(LIS->getInterval(old));
        const auto index = move(*exit, partner, retained);
        if (retained != old)
          Matrix->assign(LIS->getInterval(old), oldHome);
        const bool available = Matrix->checkInterference(LIS->getInterval(retained), retainedHome) ==
                               LiveRegMatrix::IK_Free;
        if (!available) {
          if (retained != old)
            Matrix->unassign(LIS->getInterval(old));
          move(*entry, restore, old);
          if (retained != old)
            Matrix->assign(LIS->getInterval(old), oldHome);
        }
        Matrix->assign(LIS->getInterval(retained), retainedHome);
        if (!available)
          break;
        MRI->clearKillFlags(retained);
        auto &stack = stacks.getInterval(slot);
        const auto start = stack.empty() ? index : std::min(index, stack.beginIndex());
        const auto end = stack.empty() ? index.getDeadSlot() : std::max(index.getDeadSlot(), stack.endIndex());
        stack.clear();
        stack.addSegment({start, end, stack.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
        ++sunkLoopSpillStores;
        break;
      }
    }
  }

  bool unchangedOnPaths(const MachineInstr &source, const MachineInstr &reload) {
    auto &aa = getAnalysis<AAResultsWrapperPass>().getAAResults();
    using Position = std::pair<const MachineBasicBlock *, MachineBasicBlock::const_iterator>;
    SmallVector<Position, 16> pending{{reload.getParent(), reload.getIterator()}};
    SmallPtrSet<const MachineBasicBlock *, 16> visited;
    unsigned remaining = 512;
    while (!pending.empty()) {
      auto [block, where] = pending.pop_back_val();
      bool reachedSource = false;
      while (where != block->begin()) {
        const auto &mi = *--where;
        if (&mi == &source) {
          reachedSource = true;
          break;
        }
        if (mi.isMetaInstruction())
          continue;
        if (!remaining-- || mi.isCall() || mi.isInlineAsm() || mi.isBundled() ||
            mi.hasOrderedMemoryRef() ||
            (mi.hasUnmodeledSideEffects() && !mi.isBranch()) ||
            (mi.mayStore() && mi.mayAlias(&aa, source, true)))
          return false;
      }
      if (reachedSource)
        continue;
      if (block->pred_empty() || block->isEHPad())
        return false;
      // The first scan of the reload block covers only its prefix. A back
      // edge may require scanning its suffix as part of an earlier iteration.
      for (const auto *pred : block->predecessors())
        if (visited.insert(pred).second)
          pending.emplace_back(pred, pred->end());
    }
    return true;
  }

  void restoreStableSpillSources() {
    if (function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    // Limit this transform to an unambiguous private slot with one store and
    // one reload. Include even unrecognized references in the count.
    std::map<int, SmallVector<MachineInstr *, 2>> users;
    for (auto &bb : *function)
      for (auto &mi : bb) {
        SmallSetVector<int, 2> indices;
        for (const auto &op : mi.operands())
          if (op.isFI())
            indices.insert(op.getIndex());
        for (const auto *mem : mi.memoperands())
          if (auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue()))
            indices.insert(fixed->getFrameIndex());
        for (int fi : indices)
          users[fi].push_back(&mi);
      }
    for (const auto &[fi, refs] : users) {
      if (refs.size() != 2)
        continue;
      MachineInstr *store = nullptr, *reload = nullptr;
      Register saved, result;
      for (auto *mi : refs) {
        int actual;
        if (Register reg = tii.isStoreToStackSlot(*mi, actual);
            reg.isVirtual() && actual == fi && isFullSpillAccess(*mi, fi)) {
          store = mi;
          saved = reg;
        } else if (Register reg = tii.isLoadFromStackSlot(*mi, actual);
                   reg.isVirtual() && actual == fi && isFullSpillAccess(*mi, fi)) {
          reload = mi;
          result = reg;
        }
      }
      if (!store || !reload || store->getParent() == reload->getParent() ||
          store->isBundled() || reload->isBundled() || store->hasOrderedMemoryRef() ||
          reload->hasOrderedMemoryRef() || tii.isPredicated(*store) ||
          tii.isPredicated(*reload) || !dom.dominates(store, reload) ||
          !MRI->hasOneDef(saved) || !MRI->hasOneDef(result) ||
          !MRI->hasOneNonDBGUse(saved) || !VRM->hasPhys(saved) || !VRM->hasPhys(result))
        continue;
      auto *source = MRI->getVRegDef(saved);
      if (!source || !source->mayLoad() || source->mayStore() || source->isBundled() ||
          source->hasOrderedMemoryRef() || source->hasUnmodeledSideEffects() ||
          source->isNotDuplicable() || tii.isPredicated(*source) ||
          !source->hasOneMemOperand() || !source->getNumOperands() || source->getNumDefs() != 1 ||
          !source->getOperand(0).isReg() || source->getOperand(0).getReg() != saved ||
          source->getOperand(0).getSubReg() || !dom.dominates(source, store))
        continue;
      const auto *memory = source->memoperands().front();
      if (!memory->getValue() || !memory->isDereferenceable() ||
          llvm::any_of(source->operands(), [](const auto &op) { return op.isFI() || op.isRegMask(); }) ||
          llvm::any_of(source->all_defs(), [&](const auto &op) { return op.getReg() != saved; }) ||
          llvm::any_of(source->all_uses(), [](const auto &op) {
            return op.getReg() && (!op.getReg().isVirtual() || op.getSubReg() || op.isUndef());
          }))
        continue;
      const auto *destClass = tii.getRegClass(source->getDesc(), 0);
      if (!destClass || !destClass->hasSubClassEq(MRI->getRegClass(result)) ||
          !destClass->contains(VRM->getPhys(result)) ||
          !VirtRegAuxInfo::allUsesAvailableAt(source, LIS->getInstructionIndex(*reload), *LIS, *MRI, tii) ||
          !unchangedOnPaths(*source, *reload))
        continue;
      auto *replacement = function->CloneMachineInstr(source);
      replacement->getOperand(0).setReg(result);
      replacement->getOperand(0).setIsDead(false);
      for (auto &op : replacement->all_uses())
        if (op.getReg()) {
          op.setIsKill(false);
          MRI->clearKillFlags(op.getReg());
        }
      reload->getParent()->insert(reload->getIterator(), replacement);
      LIS->ReplaceMachineInstrInMaps(*reload, *replacement);
      reload->eraseFromParent();
      if (LIS->hasInterval(saved)) {
        Matrix->unassign(LIS->getInterval(saved));
        LIS->removeInterval(saved);
      }
      for (auto *mi : {store, source}) {
        LIS->RemoveMachineInstrFromMaps(*mi);
        mi->eraseFromParent();
      }
      Matrix->invalidateVirtRegs();
      ++restoredSpillSources;
    }
  }

  const MachineInstr *avrSpilledImmediate(Register value,
                                         const MachineInstr &store,
                                         MachineDominatorTree &dom) const {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const MachineInstr *use = &store;
    while (value.isVirtual()) {
      const auto *def = MRI->getUniqueVRegDef(value);
      if (!def || def == use || def->isBundled() || tii.isPredicated(*def) ||
          !dom.dominates(def, use) || !def->getNumExplicitOperands() ||
          !def->getOperand(0).isReg() || def->getOperand(0).getReg() != value ||
          def->getOperand(0).getSubReg())
        return nullptr;
      if (!def->isFullCopy()) {
        const auto opcode = tii.getName(def->getOpcode());
        return (opcode == "LDIWRdK" || opcode == "LDIRdK") &&
                       def->getOperand(1).isImm()
                   ? def
                   : nullptr;
      }
      const auto &source = def->getOperand(1);
      if (source.isUndef())
        return nullptr;
      use = def;
      value = source.getReg();
    }
    return nullptr;
  }

  std::optional<std::pair<const MCInstrDesc *, std::int64_t>>
  avrBorrowedSpillImmediate(Register value, const MachineInstr &store,
                           MachineDominatorTree &dom) const {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto reaching = [&](Register reg, const MachineInstr &use) -> const MachineInstr * {
      if (!reg.isVirtual() || !LIS->hasInterval(reg) ||
          LIS->getInterval(reg).hasSubRanges() || !LIS->getSlotIndexes()->hasIndex(use))
        return nullptr;
      const auto from = LIS->getInstructionIndex(use).getRegSlot(true);
      const auto *version = LIS->getInterval(reg).getVNInfoAt(from);
      const auto *def = version && !version->isPHIDef()
          ? LIS->getInstructionFromIndex(version->def) : nullptr;
      if (!def || def == &use || def->isBundled() || tii.isPredicated(*def) ||
          !dom.dominates(def, &use) || !def->getNumExplicitOperands())
        return nullptr;
      const auto &dst = def->getOperand(0);
      return dst.isReg() && dst.isDef() && dst.getReg() == reg && !dst.getSubReg()
          ? def : nullptr;
    };
    const auto *adjust = reaching(value, store);
    if (!adjust || tii.getName(adjust->getOpcode()) != "SBCIWRdK" ||
        !adjust->getOperand(1).readsReg() || !adjust->getOperand(2).isImm())
      return std::nullopt;
    const MachineInstr *initial = reaching(adjust->getOperand(1).getReg(), *adjust);
    while (initial && initial->isFullCopy() && initial->getOperand(1).readsReg()) {
      const auto &src = initial->getOperand(1);
      initial = !src.isUndef() ? reaching(src.getReg(), *initial) : nullptr;
    }
    if (!initial || tii.getName(initial->getOpcode()) != "LDIWRdK" ||
        !initial->getOperand(1).isImm())
      return std::nullopt;
    Register status;
    for (const auto &op : adjust->implicit_operands())
      if (op.isReg() && op.readsReg() && !op.isUndef() && op.getReg().isPhysical() &&
          StringRef(TRI->getName(op.getReg())).equals_insensitive("sreg"))
        status = op.getReg();
    if (!status)
      return std::nullopt;
    const auto &block = *adjust->getParent();
    for (auto it = adjust->getIterator(); it != block.begin();) {
      const auto &mi = *--it;
      if (mi.isBundled() || mi.isCall() || mi.isInlineAsm())
        break;
      if (!mi.modifiesRegister(status, TRI))
        continue;
      if (tii.isPredicated(mi) || tii.getName(mi.getOpcode()) != "SUBIWRdK" ||
          !mi.getOperand(2).isImm())
        break;
      const auto subtrahend = std::uint16_t(mi.getOperand(2).getImm());
      if (subtrahend) {
        const auto *masked = reaching(mi.getOperand(1).getReg(), mi);
        if (!masked || tii.getName(masked->getOpcode()) != "ANDIWRdK" ||
            !masked->getOperand(2).isImm() ||
            std::uint16_t(masked->getOperand(2).getImm()) >= subtrahend)
          break;
      }
      // SUBI/SBCI propagate a borrow when the unsigned word is smaller
      // than the immediate. ANDI bounds that word by its immediate mask.
      const auto highWord = std::uint16_t(initial->getOperand(1).getImm());
      const auto highSubtrahend = std::uint16_t(adjust->getOperand(2).getImm());
      const auto immediate = std::uint16_t(highWord - highSubtrahend - (subtrahend != 0));
      return std::pair{&initial->getDesc(), std::int64_t(immediate)};
    }
    return std::nullopt;
  }

  void rematerializeAVRSpillImmediates() {
    const auto &frame = function->getFrameInfo();
    if (function->getFunction().getSubprogram() || function->hasInlineAsm() ||
        function->hasEHFunclets() || frame.isFrameAddressTaken())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &dom = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    std::map<int, SmallVector<MachineInstr *, 4>> slots;
    for (auto &bb : *function)
      for (auto &mi : bb)
        for (int fi : referencedSpillSlots(mi))
          if (fi >= 0 && frame.isSpillSlotObjectIndex(fi))
            slots[fi].push_back(&mi);

    for (const auto &[fi, references] : slots) {
      if (references.size() < 2)
        continue;
      MachineInstr *store = nullptr;
      Register source;
      SmallVector<MachineInstr *, 4> loads;
      for (auto *mi : references) {
        if (!isFullSpillAccess(*mi, fi) || mi->hasOrderedMemoryRef() ||
            mi->isBundled() || tii.isPredicated(*mi))
          break;
        int actual;
        if (!store && !mi->mayLoad() && (source = tii.isStoreToStackSlot(*mi, actual)) &&
            actual == fi && source.isVirtual() && VRM->hasPhys(source)) {
          store = mi;
        } else if (!mi->mayStore() && tii.isLoadFromStackSlot(*mi, actual) && actual == fi) {
          loads.push_back(mi);
        } else {
          break;
        }
      }
      if (!store || loads.size() + 1 != references.size())
        continue;
      std::optional<std::pair<const MCInstrDesc *, std::int64_t>> literal;
      if (const auto *definition = avrSpilledImmediate(source, *store, dom))
        literal = std::pair{&definition->getDesc(), definition->getOperand(1).getImm()};
      else if (RematerializeAVRBorrowedImmediates)
        literal = avrBorrowedSpillImmediate(source, *store, dom);
      if (!literal)
        continue;
      const auto &[instruction, immediate] = *literal;
      const auto *required = tii.getRegClass(*instruction, 0);
      if (!required || frame.getObjectSize(fi) != TRI->getSpillSize(*required))
        continue;

      // Replace every read before dropping the store. The occupied physical
      // destination, definition point and existing live range stay the same.
      SmallVector<const TargetRegisterClass *, 4> classes;
      for (auto *load : loads) {
        const auto &definition = load->getOperand(0);
        const Register dest = definition.getReg();
        const auto *common = dest.isVirtual() && VRM->hasPhys(dest)
            ? TRI->getCommonSubClass(MRI->getRegClass(dest), required) : nullptr;
        if (!common || !common->contains(VRM->getPhys(dest)) || definition.getSubReg() ||
            !dom.dominates(store, load))
          break;
        classes.push_back(common);
      }
      if (classes.size() != loads.size())
        continue;
      for (const auto &[load, regClass] : llvm::zip_equal(loads, classes)) {
        const Register dest = load->getOperand(0).getReg();
        MRI->setRegClass(dest, regClass);
        auto *replacement = BuildMI(*load->getParent(), load->getIterator(),
                                    load->getDebugLoc(), *instruction)
                                .add(load->getOperand(0)).addImm(immediate).getInstr();
        LIS->ReplaceMachineInstrInMaps(*load, *replacement);
        load->eraseFromParent();
      }
      eraseSpillStore(*store, source);
    }
  }

  void advanceSpillReloads(unsigned distance) {
    if (function->getFunction().getSubprogram())
      return;
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &frame = function->getFrameInfo();
    const auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    for (auto &bb : *function) {
      for (auto it = bb.begin(); it != bb.end();) {
        auto &load = *it++;
        if (it == bb.end() || load.isBundled() || load.hasOrderedMemoryRef() ||
            (useArm64Costs && load.getNumOperands() != 3) || tii.isPredicated(load))
          continue;
        int slot;
        Register value = tii.isLoadFromStackSlot(load, slot);
        if (!value.isVirtual() || slot < 0 || !frame.isSpillSlotObjectIndex(slot) ||
            !stacks.hasInterval(slot) || !VRM->hasPhys(value) ||
            !MRI->hasOneDef(value) || !it->readsWritesVirtualRegister(value).first ||
            (!useArm64Costs && (!isFullSpillAccess(load, slot) || load.getNumDefs() != 1 ||
                                llvm::any_of(load.all_uses(), [](const auto &op) { return !!op.getReg(); }))))
          continue;
        auto &li = LIS->getInterval(value);
        if (li.hasSubRanges() || li.size() != 1 || LIS->intervalIsInOneMBB(li) != &bb)
          continue;
        MCRegister home = VRM->getPhys(value);
        StringRef name = TRI->getName(home);
        if (useArm64Costs && !name.starts_with("X") && !name.starts_with("W"))
          continue;
        const bool recolor = arm64ReloadRecolor &&
            (!arm64LinkRegister || !TRI->regsOverlap(arm64LinkRegister, home)) &&
            llvm::none_of(MRI->reg_operands(value), [](const MachineOperand &operand) {
              return operand.isDebug() || operand.isUndef() || operand.isTied() ||
                     operand.getSubReg() || operand.getParent()->isCopy() ||
                     operand.getParent()->isInlineAsm();
            });
        MCRegister earlierHome = home;

        auto insertion = load.getIterator();
        for (unsigned i = 0; i < distance && insertion != bb.begin(); ++i) {
          auto crossed = std::prev(insertion);
          if (!LIS->getSlotIndexes()->hasIndex(*crossed) || crossed->isCall() ||
              crossed->isInlineAsm() || crossed->isBundled() || crossed->isTerminator() ||
              crossed->hasUnmodeledSideEffects() || crossed->hasOrderedMemoryRef() ||
              crossed->getFlag(MachineInstr::FrameSetup) ||
              crossed->getFlag(MachineInstr::FrameDestroy) ||
              load.mayAlias(static_cast<AAResults *>(nullptr), *crossed, false))
            break;
          // The inserted slot lies between the preceding instruction and this
          // one. Check that entire prefix and keep the spill slot live there.
          SlotIndex before = LIS->getInstructionIndex(*crossed).getBaseIndex().getPrevSlot();
          if (!stacks.getInterval(slot).liveAt(before))
            break;
          if (!Matrix->checkInterference(before, li.beginIndex(), home)) {
            earlierHome = home;
          } else {
            if (!recolor)
              break;
            MCRegister alternative;
            for (MCRegister p : (*RegClassInfo).getOrder(MRI->getRegClass(value))) {
              if (!permitsLocation(value, p) || TRI->regsOverlap(p, home) ||
                  (arm64LinkRegister && TRI->regsOverlap(p, arm64LinkRegister)) ||
                  !Matrix->isPhysRegUsed(p) || firstArm64SaveCost(p) ||
                  Matrix->checkInterference(before, li.endIndex(), p))
                continue;
              alternative = p;
              break;
            }
            if (!alternative)
              break;
            earlierHome = alternative;
          }
          insertion = crossed;
        }
        if (insertion == load.getIterator())
          continue;
        Matrix->unassign(li);
        bb.splice(insertion, &bb, load.getIterator());
        LIS->handleMove(load, true);
        Matrix->invalidateVirtRegs();
        Matrix->assign(li, earlierHome);
        if (useArm64Costs)
          ++arm64AdvancedReloads;
        else
          ++advancedSpillReloads;
      }
    }
  }

  using Placement = std::pair<LiveInterval *, MCRegister>;

  // Record each old assignment before a move. Trials see actual register-unit
  // interference, including overlaps between different target classes.
  void rollback(SmallVectorImpl<Placement> &history, size_t mark) {
    while (history.size() > mark) {
      auto [li, old] = history.pop_back_val();
      if (VRM->hasPhys(li->reg()))
        Matrix->unassign(*li);
      if (old)
        Matrix->assign(*li, old);
    }
  }

  bool place(LiveInterval &li, MCRegister phys, unsigned depth,
             SmallVectorImpl<Register> &locked,
             SmallVectorImpl<Placement> &history, unsigned &budget) {
    if (!budget || !permitsLocation(li.reg(), phys) ||
        overlapsFixedPeer(phys, fixedPeerReadHomes(li.reg())))
      return false;
    --budget;
    auto kind = Matrix->checkInterference(li, phys);
    if (kind != LiveRegMatrix::IK_Free &&
        (kind != LiveRegMatrix::IK_VirtReg || !depth))
      return false;
    SmallSetVector<Register, 8> blocking;
    if (kind == LiveRegMatrix::IK_VirtReg) {
      for (auto unit : TRI->regunits(phys)) {
        for (auto *r : Matrix->query(li, unit).interferingVRegs()) {
          if (llvm::is_contained(locked, r->reg()))
            return false;
          blocking.insert(r->reg());
        }
      }
    }
    size_t mark = history.size();
    for (Register reg : blocking) {
      auto &other = LIS->getInterval(reg);
      history.emplace_back(&other, VRM->getPhys(reg));
      Matrix->unassign(other);
    }
    history.emplace_back(&li, MCRegister());
    Matrix->assign(li, phys);
    locked.push_back(li.reg());
    for (Register r : blocking) {
      auto &other = LIS->getInterval(r);
      SmallVector<MCPhysReg, 32> pool;
      auto order = (*RegClassInfo).getOrder(MRI->getRegClass(r));
      if (!llvm::project_flow::collectAllocationHints(*TRI, r, order, pool, *function, VRM, Matrix)) {
        for (auto p : order)
          if (!llvm::is_contained(pool, p))
            pool.push_back(p);
      }
      bool found = false;
      const auto fixedHomes = fixedPeerReadHomes(r);
      for (MCRegister p : pool) {
        if (permitsLocation(r, p) &&
            !overlapsFixedPeer(p, fixedHomes) &&
            Matrix->checkInterference(other, p) == LiveRegMatrix::IK_Free) {
          history.emplace_back(&other, MCRegister());
          Matrix->assign(other, p);
          found = true;
          break;
        }
      }
      if (!found) {
        for (MCRegister p : pool) {
          if (place(other, p, depth - 1, locked, history, budget)) {
            found = true;
            break;
          }
        }
      }
      if (!found) {
        locked.pop_back();
        rollback(history, mark);
        return false;
      }
    }
    locked.pop_back();
    return true;
  }
  // Count COPYs that vanish if this range takes P. Both ends may be aliases;
  // only exactly matching subregisters coalesce. Block frequency accounts for
  // copies executed on hot loop edges.
  double copyBenefit(const LiveInterval &li, MCRegister p) const {
    double benefit = 0;
    for (const MachineInstr &mi : MRI->reg_nodbg_instructions(li.reg())) {
      if (!mi.isCopy() || mi.getNumOperands() < 2)
        continue;
      const auto &dst = mi.getOperand(0), &src = mi.getOperand(1);
      const MachineOperand &own = dst.getReg() == li.reg() ? dst : src;
      const MachineOperand &other = dst.getReg() == li.reg() ? src : dst;
      if (own.getReg() != li.reg() || !other.getReg())
        continue;
      Register partner = other.getReg();
      if (partner.isVirtual()) {
        if (!VRM->hasPhys(partner))
          continue;
        partner = VRM->getPhys(partner);
      }
      MCRegister left =
          own.getSubReg() ? TRI->getSubReg(p, own.getSubReg()) : p;
      MCRegister right = other.getSubReg()
                             ? TRI->getSubReg(partner, other.getSubReg())
                             : MCRegister(partner);
      if (left && left == right)
        benefit +=
            frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());
    }
    return benefit;
  }

  MCRegister assignedHome(Register v) const {
    if (v.isPhysical())
      return MCRegister(v);
    return VRM->hasPhys(v) ? VRM->getPhys(v) : MCRegister();
  }

  // A carried value returns one extra transfer per iteration if it loses its
  // home. Express that as an execution count, the unit cheapestFree() already
  // uses for loop gain and first-use saves, so the choice between opening a
  // new callee-saved register and keeping the value compares like with like.
  // Executed reload count of a value: how many times the interval is read in
  // the block-frequency model. This is the quantity a lost register costs, so
  // the carry term can be expressed in the same unit as LLVM's own weight
  // instead of an arbitrary constant.
  double executedReads(const LiveInterval &li) const {
    double total = 0.0;
    for (const MachineInstr &mi : MRI->reg_nodbg_instructions(li.reg())) {
      const auto access = mi.readsWritesVirtualRegister(li.reg());
      if (!access.first)
        continue;
      total += frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());
    }
    return total;
  }

  double loopCarryGain(Register reg) const {
    const double rate = loopCarryCosts.lookup(reg);
    return rate > 0.0 ? CarryTransferUnits * rate : 0.0;
  }

  double loopGain(Register r, MCRegister p, bool skipAssignedCopies = false,
                  bool usePlannedHomes = true) const {
    auto home = [&](Register v) -> MCRegister {
      MCRegister actual = assignedHome(v);
      return actual || !usePlannedHomes ? actual : preferred.lookup(v);
    };
    return loopEdges.gain(r, p, home, [&](Register v) {
      return skipAssignedCopies && assignedHome(v);
    });
  }


  MCRegister priceArm64ReturnPiece(const LiveInterval &li,
                                   ArrayRef<MCPhysReg> order,
                                   MCRegister abiHome) const {
    MCRegister best;
    std::tuple<double, bool, bool> bestScore;
    for (MCRegister phys : order) {
      if (Matrix->checkInterference(li, phys) != LiveRegMatrix::IK_Free)
        continue;
      // Preserve the target's first-use cost, including a possible LR save.
      // Prefer the ABI home only when its transfer cost ties.
      const auto cost = firstArm64SaveCost(phys) - copyBenefit(li, phys) -
                        loopGain(li.reg(), phys, /*skipAssignedCopies=*/true);
      const auto score = std::make_tuple(cost, phys != abiHome,
                                         phys != preferred.lookup(li.reg()));
      if (!best || score < bestScore) {
        best = phys;
        bestScore = score;
      }
    }
    return best;
  }

  // A value kept in a caller-saved register has to be written around every
  // call it survives, while a callee-saved home costs one push and one pop for
  // the whole function. The call mask already knows the surviving ranges, so
  // price only the calls this range actually crosses.
  bool callSurvivalCost(Register reg, MCRegister home, double &cost) const {
    if (!priceCallSurvival || !home || !callSurvivalCosts.contains(reg))
      return false;
    // A callee-saved home pays one push and one pop for the whole function.
    // Any other home must be written around each call the range survives.
    if (const MCRegister saved = (*RegClassInfo).getLastCalleeSavedAlias(home))
      if (Matrix->isPhysRegUsed(saved) || MRI->isPhysRegModified(saved))
        return false;
    cost = double(callSurvivalCosts.lookup(reg)) * double(PriceCallSurvival.getValue());
    return cost > 0.0;
  }

  void computeCallSurvivalCosts() {
    callSurvivalCosts.clear();
    if (!priceCallSurvival)
      return;
    DenseMap<const MachineBasicBlock *, unsigned> calls;
    for (const auto &bb : *function)
      for (const auto &mi : bb)
        if (mi.isCall() && !mi.isInlineAsm())
          calls[&bb] += 1;
    if (calls.empty())
      return;
    for (unsigned i = 0, e = MRI->getNumVirtRegs(); i != e; ++i) {
      const Register reg = Register::index2VirtReg(i);
      if (MRI->reg_nodbg_empty(reg) || !LIS->hasInterval(reg))
        continue;
      const auto &li = LIS->getInterval(reg);
      if (li.empty())
        continue;
      BitVector preserved;
      if (!LIS->checkRegMaskInterference(li, preserved))
        continue;
      double crossed = 0.0;
      for (const auto &bb : *function) {
        const auto found = calls.lookup(&bb);
        if (!found)
          continue;
        const SlotIndex begin = LIS->getMBBStartIdx(&bb);
        const SlotIndex end = LIS->getMBBEndIdx(&bb);
        if (li.endIndex() < begin || li.beginIndex() >= end)
          continue;
        crossed += double(found) * frequencies->getBlockFreqRelativeToEntryBlock(&bb);
      }
      if (crossed > 0.0)
        callSurvivalCosts[reg] = float(crossed);
    }
  }

  MCRegister cheapestFree(const LiveInterval &li, ArrayRef<MCPhysReg> order,
                          size_t hinted) const {
    MCRegister best;
    bool bestSavesTransfer = false;
    std::tuple<double, bool, bool, unsigned> bestScore;
    for (unsigned i = 0; i < order.size(); ++i) {
      MCRegister p = order[i];
      if (Matrix->checkInterference(li, p) != LiveRegMatrix::IK_Free)
        continue;
      MCRegister csr = (*RegClassInfo).getLastCalleeSavedAlias(p);
      bool firstSave =
          csr && !Matrix->isPhysRegUsed(csr) && !MRI->isPhysRegModified(csr);
      double saving = loopGain(li.reg(), p, UseCopyCost);
      if (UseCopyCost)
        saving += copyBenefit(li, p);
      double survival = 0.0;
      callSurvivalCost(li.reg(), p, survival);
      double cost = (firstSave ? firstCalleeSaveCost : 0.0) - saving + survival;
      if (firstSave)
        cost += loopCarryGain(li.reg());
      auto score = std::make_tuple(cost, UseCopyCost && i >= hinted,
                                   p != preferred.lookup(li.reg()), i);
      if (!best || score < bestScore) {
        best = p;
        bestSavesTransfer = saving > 0;
        bestScore = score;
      }
    }
    return UseCopyCost || bestSavesTransfer || priceCallSurvival ? best
                                                                  : MCRegister();
  }

  // Recolor a small caller-saved bank as a unit. Following only a single
  // eviction chain can fix a blocker in a register needed by another blocker.
  using CopyMove = std::pair<MachineInstr *, MachineInstr *>;

  void moveCopy(MachineInstr &copy, MachineInstr &before) {
    auto *bb = copy.getParent();
    bb->splice(before.getIterator(), bb, copy.getIterator());
    LIS->handleMove(copy, true);
    Matrix->invalidateVirtRegs();
  }

  void advanceJoinCopies(MCRegister csr, ArrayRef<Placement> old,
                         SmallVectorImpl<CopyMove> &moves) {
    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto isImmediateDef = [&](const MachineInstr &mi) {
      return mi.getNumOperands() == 2 && mi.getOperand(0).isReg() &&
             mi.getOperand(0).getReg().isVirtual() && mi.getOperand(1).isImm() &&
             tii.isTriviallyReMaterializable(mi);
    };
    auto isVirtualCopy = [](const MachineInstr &mi) {
      return mi.isCopy() && mi.getNumOperands() == 2 &&
             mi.getOperand(0).getReg().isVirtual() &&
             mi.getOperand(1).getReg().isVirtual();
    };
    for (auto &bb : *function) {
      auto end = bb.getFirstTerminator();
      auto first = end;
      for (; first != bb.begin(); --first) {
        const auto &mi = *std::prev(first);
        if (!isVirtualCopy(mi) && !isImmediateDef(mi))
          break;
      }
      for (auto it = first; it != end;) {
        auto &copy = *it++;
        if (!isVirtualCopy(copy))
          continue;
        Register s = copy.getOperand(1).getReg();
        Register d = copy.getOperand(0).getReg();
        auto previous = llvm::find_if(old, [&](const Placement &p) {
          return p.first->reg() == s;
        });
        const bool sourcePreserved =
            previous != old.end() && TRI->regsOverlap(csr, previous->second);
        auto before = copy.getIterator();
        bool passedImmediate = false;
        while (before != first) {
          auto prev = std::prev(before);
          Register prevDef = prev->getOperand(0).getReg();
          if (prevDef == s || prevDef == d ||
              (isVirtualCopy(*prev) && prev->getOperand(1).getReg() == d))
            break;
          passedImmediate |= isImmediateDef(*prev);
          before = prev;
        }
        if (&*before != &copy && (passedImmediate || sourcePreserved)) {
          if (it == bb.end())
            break;
          const bool atFirst = before == first;
          moves.emplace_back(&copy, &*it);
          moveCopy(copy, *before);
          if (atFirst)
            first = copy.getIterator();
        }
      }
    }
  }

  bool recolorCallerSaved(MCRegister csr, SmallVectorImpl<Placement> &history,
                          SmallVectorImpl<CopyMove> &moves, bool reorder,
                          ArrayRef<Register> pieces = {}) {
    struct Range {
      LiveInterval *li;
      SmallVector<MCPhysReg, 12> order;
    };
    SmallVector<Range, 32> ranges;
    for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
      Register v = Register::index2VirtReg(i);
      if (!VRM->hasPhys(v) && !llvm::is_contained(pieces, v))
        continue;
      const auto *rc = MRI->getRegClass(v);
      if (!TRI->isGeneralPurposeRegisterClass(rc))
        continue;
      auto pool = RegClassInfo->getOrder(rc);
      auto &entry = ranges.emplace_back(Range{&LIS->getInterval(v), {}});
      if (!project_flow::collectAllocationHints(*TRI, v, pool, entry.order,
                                                *function, VRM, Matrix)) {
        if (MCRegister old = VRM->getPhys(v); old && !llvm::is_contained(entry.order, old))
          entry.order.push_back(old);
        for (auto p : pool)
          if (!llvm::is_contained(entry.order, p))
            entry.order.push_back(p);
      }
      llvm::erase_if(entry.order, [&](MCRegister p) {
        return !permitsLocation(v, p);
      });
      if (entry.order.empty() || ranges.size() > 48)
        return false;
    }
    for (auto &range : ranges) {
      Register v = range.li->reg();
      if (VRM->hasPhys(v)) {
        history.emplace_back(range.li, VRM->getPhys(v));
        Matrix->unassign(*range.li);
      }
    }
    if (reorder) {
      advanceJoinCopies(csr, history, moves);
      if (moves.empty())
        return false;
    }
    // Choose the most constrained remaining interval at every step.
    unsigned budget = 2048;
    auto assign = [&](auto &&self, unsigned remaining) -> bool {
      if (!remaining)
        return true;
      if (!budget)
        return false;
      --budget;
      LiveInterval *chosen = nullptr;
      SmallVector<MCPhysReg, 12> choices;
      for (auto &range : ranges) {
        if (VRM->hasPhys(range.li->reg()))
          continue;
        SmallVector<MCPhysReg, 12> free;
        for (auto p : range.order)
          if (Matrix->checkInterference(*range.li, p) == LiveRegMatrix::IK_Free)
            free.push_back(p);
        if (free.empty())
          return false;
        if (!chosen || free.size() < choices.size() ||
            (free.size() == choices.size() && range.li->getSize() > chosen->getSize())) {
          chosen = range.li;
          choices = std::move(free);
        }
      }
      llvm::stable_sort(choices, [&](MCRegister p, MCRegister q) {
        return copyBenefit(*chosen, p) > copyBenefit(*chosen, q);
      });
      for (MCRegister p : choices) {
        Matrix->assign(*chosen, p);
        if (self(self, remaining - 1))
          return true;
        Matrix->unassign(*chosen);
        if (!budget)
          break;
      }
      return false;
    };
    return assign(assign, ranges.size());
  }

  // Split off the last uses of a predecessor's value on a single path. The
  // incoming and outgoing pieces can then use different physical registers.
  bool tryLeafSplit(Register reg, MachineBasicBlock &bb, MachineInstr &before,
                    function_ref<bool(Register, Register)> tryAssignment) {
    auto &previous = LIS->getInterval(reg);
    const bool liveIn = LIS->isLiveInToMBB(previous, &bb);
    const bool liveOut = LIS->isLiveOutOfMBB(previous, &bb);
    if (!liveIn || liveOut)
      return false;
    SmallVector<MachineOperand *, 12> operands;
    for (auto it = before.getIterator(); it != bb.end(); ++it) {
      if (it->isDebugInstr())
        return false;
      for (auto &op : it->operands())
        if (op.isReg() && op.getReg() == reg)
          operands.push_back(&op);
    }
    if (operands.empty() ||
        !operands.front()->getParent()->readsWritesVirtualRegister(reg).first)
      return false;
    auto definition = LIS->getInstructionIndex(before).getBaseIndex();
    if (!previous.liveAt(definition))
      return false;
    const MCRegister old = VRM->getPhys(reg);
    const Register piece = MRI->cloneVirtualRegister(reg);
    VRM->grow();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    Matrix->unassign(previous);
    auto *copy = BuildMI(bb, before, before.getDebugLoc(), tii.get(TargetOpcode::COPY), piece)
                     .addReg(reg).getInstr();
    LIS->InsertMachineInstrInMaps(*copy);
    for (auto *op : operands)
      op->setReg(piece);
    LIS->removeInterval(reg);
    LIS->createAndComputeVirtRegInterval(reg);
    LIS->createAndComputeVirtRegInterval(piece);
    Matrix->invalidateVirtRegs();
    if (tryAssignment(reg, piece)) {
      VRM->setIsSplitFromReg(piece, VRM->getOriginal(reg));
      return true;
    }
    for (auto *op : operands)
      op->setReg(reg);
    LIS->RemoveMachineInstrFromMaps(*copy);
    copy->eraseFromParent();
    LIS->removeInterval(piece);
    LIS->removeInterval(reg);
    auto &restored = LIS->createAndComputeVirtRegInterval(reg);
    Matrix->invalidateVirtRegs();
    Matrix->assign(restored, old);
    return false;
  }

  // Paying for a callee-save register is shared by all of its disjoint
  // intervals. Rehome the entire group transactionally, including a short
  // sequence of legal recolorings in the caller-saved bank when needed.
  void releaseCalleeSaves(bool priceRegions, bool returnAddressOnly = false) {
    auto savedTransfers = [&]() {
      double sum = loopEdges.savedJumps([&](Register v) { return assignedHome(v); });
      for (const auto &bb : *function)
        for (const auto &mi : bb) {
          if (!mi.isCopy())
            continue;
          auto resolve = [&](const MachineOperand &op) -> MCRegister {
            Register r = op.getReg();
            if (!r)
              return MCRegister();
            if (r.isVirtual()) {
              if (!VRM->hasPhys(r))
                return MCRegister();
              r = VRM->getPhys(r);
            }
            return op.getSubReg() ? TRI->getSubReg(r, op.getSubReg())
                                  : MCRegister(r);
          };
          MCRegister left = resolve(mi.getOperand(0)),
                     right = resolve(mi.getOperand(1));
          if (left && left == right)
            sum += frequencies->getBlockFreqRelativeToEntryBlock(&bb);
        }
      return sum;
    };
    SmallVector<MCRegister, 8> saved;
    for (const MCPhysReg *p = TRI->getCalleeSavedRegs(function); p && *p; ++p) {
      if (returnAddressOnly && StringRef(TRI->getName(*p)) != "LR")
        continue;
      if (MRI->isPhysRegModified(*p)) {
        // A fixed physical definition may anchor the entire prologue.
        if (priceRegions)
          return;
        continue;
      }
      if (Matrix->isPhysRegUsed(*p))
        saved.push_back(*p);
    }
    if (saved.empty())
      return;
    if (priceRegions) {
      localBlock.assign(MRI->getNumVirtRegs(), nullptr);
      for (unsigned i = 0; i < localBlock.size(); ++i) {
        Register v = Register::index2VirtReg(i);
        if (!VRM->hasPhys(v))
          continue;
        for (const auto &mi : MRI->reg_nodbg_instructions(v)) {
          auto *bb = mi.getParent();
          if (localBlock[i] && localBlock[i] != bb) {
            localBlock[i] = nullptr;
            break;
          }
          localBlock[i] = bb;
        }
      }
    }
    // LLVM's x86 prologue groups preserved registers at a common save point.
    // A single block containing all of their uses can be shrink-wrapped.
    auto preservationCost = [&]() {
      SmallSetVector<MCRegister, 8> used;
      const MachineBasicBlock *only = nullptr;
      bool entry = false;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        Register v = Register::index2VirtReg(i);
        if (!VRM->hasPhys(v))
          continue;
        auto csr = (*RegClassInfo).getLastCalleeSavedAlias(VRM->getPhys(v));
        if (!csr)
          continue;
        used.insert(csr);
        if (!localBlock[i] || (only && localBlock[i] != only))
          entry = true;
        only = localBlock[i];
      }
      double freq = entry || !only ? 1.0 : std::min(
          1.0, frequencies->getBlockFreqRelativeToEntryBlock(only));
      return 2.0 * used.size() * freq;
    };
    auto attempt = [&](MCRegister csr, const MachineBasicBlock *region) {
      SmallVector<LiveInterval *, 16> residents;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        Register r = Register::index2VirtReg(i);
        if (!VRM->hasPhys(r))
          continue;
        auto phys = VRM->getPhys(r);
        bool move = region ? (*RegClassInfo).getLastCalleeSavedAlias(phys) &&
                                 localBlock[i] != region
                           : TRI->regsOverlap(csr, phys);
        if (move)
          residents.push_back(&LIS->getInterval(r));
      }
      if (residents.empty())
        return;
      BitVector banned(TRI->getNumRegs());
      for (unsigned i = 1; i < TRI->getNumRegs(); ++i) {
        auto group = (*RegClassInfo).getLastCalleeSavedAlias(i);
        if ((csr && TRI->regsOverlap(csr, i)) ||
            (group && !Matrix->isPhysRegUsed(group) &&
             !MRI->isPhysRegModified(group)))
          banned.set(i);
      }
      double before = savedTransfers();
      double oldPreservation = priceRegions ? preservationCost() : 2.0;
      saveRegion = region;
      bannedLocations = &banned;
      unsigned budget = 512;
      SmallVector<Placement, 32> history;
      for (LiveInterval *li : residents) {
        history.emplace_back(li, VRM->getPhys(li->reg()));
        Matrix->unassign(*li);
      }
      llvm::sort(residents, [](const LiveInterval *a, const LiveInterval *b) {
        return a->getSize() > b->getSize();
      });
      bool success = true;
      SmallVector<CopyMove, 8> copyMoves;
      SmallVector<Register, 8> locked;
      for (auto *li : residents) {
        auto pool = (*RegClassInfo).getOrder(MRI->getRegClass(li->reg()));
        SmallVector<MCPhysReg, 32> order;
        if (!llvm::project_flow::collectAllocationHints(*TRI, li->reg(), pool, order, *function, VRM,
                                        Matrix))
          for (auto r : pool)
            if (!llvm::is_contained(order, r))
              order.push_back(r);
        bool found = false;
        for (unsigned depth : {0u, 2u, 4u}) {
          for (MCRegister r : order) {
            if (!banned.test(r) &&
                place(*li, r, depth, locked, history, budget)) {
              found = true;
              break;
            }
          }
          if (found || !budget)
            break;
        }
        if (!found) {
          success = false;
          break;
        }
      }
      if (!success && priceRegions && csr && saved.size() == 1) {
        rollback(history, 0);
        auto undoCopyMoves = [&](ArrayRef<Register> pieces) {
          for (Register v : pieces)
            if (VRM->hasPhys(v))
              Matrix->unassign(LIS->getInterval(v));
          if (!copyMoves.empty()) {
            for (const auto &[li, p] : history)
              if (VRM->hasPhys(li->reg()))
                Matrix->unassign(*li);
            for (auto [copy, next] : llvm::reverse(copyMoves))
              moveCopy(*copy, *next);
            copyMoves.clear();
          }
          rollback(history, 0);
        };
        auto acceptable = [&]() {
          const double after = preservationCost();
          return after < oldPreservation &&
                 savedTransfers() + oldPreservation - after > before;
        };
        auto recolor = [&](ArrayRef<Register> pieces, bool reorder) {
          if (recolorCallerSaved(csr, history, copyMoves, reorder, pieces) &&
              acceptable())
            return true;
          undoCopyMoves(pieces);
          return false;
        };
        // Try a register-to-register cut on a branch before changing the
        // assignments of unrelated live intervals at its join.
        if (function->size() >= 3 && function->size() <= 10 &&
            !function->getFunction().getSubprogram()) {
          unsigned trials = 48;
          SmallVector<Register, 8> originalResidents;
          for (const auto *li : residents)
            originalResidents.push_back(li->reg());
          for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
            Register v = Register::index2VirtReg(i);
            if (!VRM->hasPhys(v) || llvm::is_contained(originalResidents, v) ||
                !TRI->isGeneralPurposeRegisterClass(MRI->getRegClass(v)) ||
                LIS->intervalIsInOneMBB(LIS->getInterval(v)))
              continue;
            originalResidents.push_back(v);
          }
          for (Register v : originalResidents) {
            for (auto &bb : *function) {
              if (!trials || bb.pred_empty() || bb.succ_size() != 1 ||
                  frequencies->getBlockFreqRelativeToEntryBlock(&bb) >= 1.0)
                continue;
              auto first = llvm::find_if(bb, [&](const MachineInstr &mi) {
                return !mi.isDebugInstr() && mi.readsVirtualRegister(v);
              });
              if (first == bb.end() || first->isTerminator())
                continue;
              auto early = first == bb.begin() ? first : std::prev(first);
              if (early->isMetaInstruction())
                early = first;
              auto assignPieces = [&](Register input, Register piece) {
                localBlock.resize(MRI->getNumVirtRegs(), nullptr);
                localBlock[piece.virtRegIndex()] = &bb;
                const Register pieces[] = {input, piece};
                if (recolor(pieces, false) || recolor(pieces, true))
                  return true;
                // Keep the preserved register available only in this branch.
                BitVector regional = banned;
                for (unsigned p = 1; p < TRI->getNumRegs(); ++p)
                  if (TRI->regsOverlap(csr, p))
                    regional.reset(p);
                saveRegion = &bb;
                bannedLocations = &regional;
                auto &tail = LIS->getInterval(piece);
                auto &head = LIS->getInterval(input);
                bool found = false;
                const auto order = RegClassInfo->getOrder(MRI->getRegClass(input));
                for (MCRegister p : order)
                  if (TRI->regsOverlap(csr, p) &&
                      Matrix->checkInterference(tail, p) == LiveRegMatrix::IK_Free) {
                    Matrix->assign(tail, p);
                    for (MCRegister other : order) {
                      if (!permitsLocation(input, other) ||
                          Matrix->checkInterference(head, other) != LiveRegMatrix::IK_Free)
                        continue;
                      Matrix->assign(head, other);
                      if (acceptable()) {
                        found = true;
                        break;
                      }
                      Matrix->unassign(head);
                    }
                    if (!found)
                      Matrix->unassign(tail);
                    break;
                  }
                if (!found)
                  found = recolor(pieces, false);
                bannedLocations = &banned;
                saveRegion = region;
                return found;
              };
              --trials;
              success = tryLeafSplit(v, bb, *early, assignPieces);
              const auto blockEntry = bb.getFirstNonDebugInstr();
              if (!success && trials && blockEntry != early && blockEntry != bb.end() &&
                  !blockEntry->isMetaInstruction()) {
                --trials;
                success = tryLeafSplit(v, bb, *blockEntry, assignPieces);
              }
              if (success)
                break;
            }
            if (success)
              break;
          }
        }
        if (!success) {
          success = recolor({}, false) || recolor({}, true);
        }
      }
      if (success) {
        double afterPreservation = priceRegions ? preservationCost() : 0.0;
        success = afterPreservation < oldPreservation &&
                  savedTransfers() + oldPreservation - afterPreservation > before;
      }
      if (!success)
        rollback(history, 0);
      x86SaveRecolors += success && priceRegions;
      bannedLocations = nullptr;
      saveRegion = nullptr;
    };
    for (MCRegister r : saved)
      attempt(r, nullptr);
    if (priceRegions)
      for (const auto &bb : *function)
        if (frequencies->getBlockFreqRelativeToEntryBlock(&bb) < 1.0 &&
            llvm::is_contained(localBlock, &bb))
          attempt(MCRegister(), &bb);
    localBlock.clear();
  }

  void coalesceArm64BridgeCopies() {
    const unsigned mode = !function->getFunction().getSubprogram() &&
                                  !function->hasInlineAsm() && !function->hasEHFunclets()
                              ? Arm64LateCopyRecolor.getValue() : 0;
    SmallSetVector<const MachineInstr *, 32> candidates;
    const auto addBridgeCopies = [&](Register bridge) {
      for (const auto &mi : MRI->reg_nodbg_instructions(bridge))
        if (mi.isFullCopy() && !mi.isBundled())
          candidates.insert(&mi);
    };
    if (Arm64CoalesceReturnBridges)
      for (Register bridge : arm64ReturnBridges)
        addBridgeCopies(bridge);
    if (mode)
      for (Register bridge : arm64SpillBridges)
        addBridgeCopies(bridge);
    if (mode >= 2) {
      const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
      for (const auto &block : *function) {
        if (!loops.getLoopFor(&block) || block.isEHPad())
          continue;
        for (const auto &mi : block) {
          if (!mi.isFullCopy() || mi.isBundled())
            continue;
          const Register dst = mi.getOperand(0).getReg();
          const Register src = mi.getOperand(1).getReg();
          if (dst.isVirtual() && src.isVirtual() &&
              TRI->isGeneralPurposeRegisterClass(MRI->getRegClass(dst)) &&
              TRI->isGeneralPurposeRegisterClass(MRI->getRegClass(src)))
            candidates.insert(&mi);
        }
      }
    }
    if (candidates.empty())
      return;
    SmallVector<const MachineInstr *, 32> copies(candidates.begin(), candidates.end());
    if (mode >= 2) {
      llvm::stable_sort(copies, [&](const auto *a, const auto *b) {
        return frequencies->getBlockFreqRelativeToEntryBlock(a->getParent()) >
               frequencies->getBlockFreqRelativeToEntryBlock(b->getParent());
      });
      if (copies.size() > 24)
        copies.resize(24);
    }
    const auto usedSaved = [&] {
      SmallVector<MCPhysReg, 12> used;
      for (const auto *p = TRI->getCalleeSavedRegs(function); p && *p; ++p)
        if (Matrix->isPhysRegUsed(*p) || MRI->isPhysRegModified(*p))
          used.push_back(*p);
      return used;
    };
    const auto saved = usedSaved();
    double copiesElided = weightedElidedCopies();
    unsigned budget = mode >= 2 ? 836 : mode ? 416 : 192;
    const unsigned depth = mode >= 3 ? 2 : 1;
    for (const MachineInstr *mi : copies) {
      const Register regs[] = {mi->getOperand(0).getReg(), mi->getOperand(1).getReg()};
      if (!budget)
        break;
      if (llvm::any_of(regs, [&](Register r) {
            return !r.isVirtual() || !VRM->hasPhys(r) || !LIS->hasInterval(r);
          }))
        continue;
      auto &a = LIS->getInterval(regs[0]);
      auto &b = LIS->getInterval(regs[1]);
      const auto left = VRM->getPhys(regs[0]);
      const auto right = VRM->getPhys(regs[1]);
      if (a.hasSubRanges() || b.hasSubRanges() || left == right || a.overlaps(b))
        continue;
      const auto orderA = RegClassInfo->getOrder(MRI->getRegClass(regs[0]));
      const auto orderB = RegClassInfo->getOrder(MRI->getRegClass(regs[1]));
      SmallVector<MCPhysReg, 16> hintsA, hintsB;
      const bool fixedA = llvm::project_flow::collectAllocationHints(
          *TRI, regs[0], orderA, hintsA, *function, VRM, Matrix);
      const bool fixedB = llvm::project_flow::collectAllocationHints(
          *TRI, regs[1], orderB, hintsB, *function, VRM, Matrix);
      SmallSetVector<MCPhysReg, 32> homes;
      homes.insert(left);
      homes.insert(right);
      homes.insert(orderA.begin(), orderA.end());
      for (const MCRegister home : homes) {
        if (!budget)
          break;
        if (!llvm::is_contained(orderA, home) || !llvm::is_contained(orderB, home) ||
            (fixedA && !llvm::is_contained(hintsA, home)) ||
            (fixedB && !llvm::is_contained(hintsB, home)) ||
            (TRI->getRARegister() && TRI->regsOverlap(TRI->getRARegister(), home)) ||
            firstArm64SaveCost(home))
          continue;
        SmallVector<Placement, 8> changes;
        SmallVector<Register, 4> locked;
        if (left != home) {
          changes.emplace_back(&a, left);
          Matrix->unassign(a);
        } else {
          locked.push_back(regs[0]);
        }
        if (right != home) {
          changes.emplace_back(&b, right);
          Matrix->unassign(b);
        } else {
          locked.push_back(regs[1]);
        }
        const bool first = left == home || place(a, home, depth, locked, changes, budget);
        if (first && left != home)
          locked.push_back(regs[0]);
        if (first && (right == home || place(b, home, depth, locked, changes, budget))) {
          const double better = weightedElidedCopies();
          if (better > copiesElided && usedSaved() == saved) {
            copiesElided = better;
            ++coalescedArm64BridgeCopies;
            break;
          }
        }
        rollback(changes, 0);
      }
    }
  }

  // COPY operands whose partners were unassigned during the first pass now
  // have physical locations. Reevaluate these edges without changing a spill
  // or permitting interference. Each committed move strictly reduces the
  // weighted COPY count plus the cost of distinct used callee-save registers.
  void coalesceAssigned() {
    for (unsigned round = 0; round < 3; ++round) {
      bool improved = false;
      for (unsigned i = MRI->getNumVirtRegs(); i > 0; --i) {
        Register reg = Register::index2VirtReg(i - 1);
        if (!VRM->hasPhys(reg) || !LIS->hasInterval(reg))
          continue;
        LiveInterval &li = LIS->getInterval(reg);
        MCRegister old = VRM->getPhys(reg);
        Matrix->unassign(li);
        auto pool = (*RegClassInfo).getOrder(MRI->getRegClass(reg));
        SmallVector<MCPhysReg, 32> order;
        bool fixed = llvm::project_flow::collectAllocationHints(*TRI, reg, pool, order, *function,
                                                VRM, Matrix);
        if (!fixed)
          for (MCRegister p : pool)
            if (!llvm::is_contained(order, p))
              order.push_back(p);
        auto score = [&](MCRegister p) {
          auto csr = (*RegClassInfo).getLastCalleeSavedAlias(p);
          bool newSave = csr && !Matrix->isPhysRegUsed(csr) &&
                         !MRI->isPhysRegModified(csr);
          return copyBenefit(li, p) + loopGain(reg, p, true, false) -
                 (newSave ? 2.0 : 0.0);
        };
        MCRegister choice = old;
        double best = score(old);
        for (MCRegister p : order) {
          if (p == old ||
              Matrix->checkInterference(li, p) != LiveRegMatrix::IK_Free)
            continue;
          double value = score(p);
          if (value > best) {
            best = value;
            choice = p;
          }
        }
        Matrix->assign(li, choice);
        improved |= choice != old;
      }
      if (!improved)
        break;
    }
  }

  void recolorAVRCopyNeighbors() {
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    double transferCost = avrAssignedTransferCost();
    for (const auto &bb : *function) {
      if (!loops.getLoopFor(&bb))
        continue;
      for (const auto &mi : bb) {
        if (!mi.isFullCopy() || mi.isBundled())
          continue;
        const Register destination = mi.getOperand(0).getReg();
        const Register source = mi.getOperand(1).getReg();
        if (!destination || !source || !assignedHome(destination) ||
            !assignedHome(source) || assignedHome(destination) == assignedHome(source))
          continue;
        for (const auto &[moving, fixed] :
             {std::pair(destination, source), std::pair(source, destination)}) {
          if (!moving.isVirtual() || !LIS->hasInterval(moving))
            continue;
          const MCRegister old = assignedHome(moving), desired = assignedHome(fixed);
          if (!llvm::is_contained(RegClassInfo->getOrder(MRI->getRegClass(moving)), desired))
            continue;
          // The partner must keep the desired home while other interfering
          // ranges may move. Commit only when the whole transfer cost falls.
          auto &live = LIS->getInterval(moving);
          SmallVector<Placement, 8> changes{{&live, old}};
          SmallVector<Register, 4> locked;
          if (fixed.isVirtual())
            locked.push_back(fixed);
          Matrix->unassign(live);
          unsigned budget = 336;
          if (place(live, desired, AVRCopyRecolorDepth, locked, changes, budget)) {
            const double revised = avrAssignedTransferCost();
            if (revised < transferCost) {
              transferCost = revised;
              break;
            }
          }
          rollback(changes, 0);
        }
      }
    }
  }

  void searchAVRReturnCopies() {
    for (const auto &bb : *function) {
      if (!bb.succ_empty() || bb.isEHPad() ||
          !llvm::any_of(bb.terminators(), [](const auto &mi) { return mi.isReturn(); }))
        continue;
      SmallVector<Register, 32> local;
      SmallVector<Register, 64> external;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        const Register reg = Register::index2VirtReg(i);
        if (!VRM->hasPhys(reg))
          continue;
        if (LIS->intervalIsInOneMBB(LIS->getInterval(reg)) == &bb)
          local.push_back(reg);
        else
          external.push_back(reg);
      }
      SmallVector<std::pair<Register, Register>, 16> copies;
      for (const auto &mi : bb) {
        if (!mi.isFullCopy() || mi.isBundled())
          continue;
        const Register dst = mi.getOperand(0).getReg(), src = mi.getOperand(1).getReg();
        if (assignedHome(dst) && assignedHome(src) &&
            (llvm::is_contained(local, dst) || llvm::is_contained(local, src)))
          copies.emplace_back(dst, src);
      }
      if (copies.empty() || copies.size() > 20 || local.size() > 48)
        continue;
      double bestCost = avrAssignedTransferCost();
      SmallVector<MCRegister, 32> best;
      unsigned trials = 240;
      const auto search = [&](auto &&self, unsigned first, unsigned remaining) -> void {
        if (!remaining)
          return;
        for (unsigned i = first; trials && i < copies.size(); ++i) {
          const auto [dst, src] = copies[i];
          if (assignedHome(dst) == assignedHome(src))
            continue;
          for (const auto &[moving, partner] : {std::pair(dst, src), std::pair(src, dst)}) {
            if (!trials || !llvm::is_contained(local, moving))
              continue;
            const auto desired = assignedHome(partner);
            if (!llvm::is_contained(RegClassInfo->getOrder(MRI->getRegClass(moving)), desired))
              continue;
            --trials;
            auto &range = LIS->getInterval(moving);
            SmallVector<Placement, 16> undo{{&range, assignedHome(moving)}};
            SmallVector<Register, 64> locked(external.begin(), external.end());
            if (partner.isVirtual() && !llvm::is_contained(external, partner))
              locked.push_back(partner);
            Matrix->unassign(range);
            unsigned budget = 96;
            if (place(range, desired, 3, locked, undo, budget)) {
              const double cost = avrAssignedTransferCost();
              if (cost < bestCost) {
                bestCost = cost;
                best.clear();
                for (Register reg : local)
                  best.push_back(assignedHome(reg));
              }
              self(self, i + 1, remaining - 1);
            }
            rollback(undo, 0);
          }
        }
      };
      search(search, 0, std::min(AVRReturnCopySearch.getValue(), 3u));
      if (best.empty())
        continue;
      SmallVector<Placement, 16> changed;
      for (const auto [value, home] : llvm::zip_equal(local, best)) {
        if (assignedHome(value) == home)
          continue;
        auto &range = LIS->getInterval(value);
        Matrix->unassign(range);
        changed.emplace_back(&range, home);
      }
      for (const auto &[range, home] : changed)
        Matrix->assign(*range, home);
    }
  }

  bool canReassignLocal(const LiveInterval &li, MCRegister old) const {
    if (!function->getSubtarget().enableRALocalReassignment(
            function->getTarget().getOptLevel()))
      return false;
    auto pool = (*RegClassInfo).getOrder(MRI->getRegClass(li.reg()));
    SmallVector<MCPhysReg, 16> order;
    if (!llvm::project_flow::collectAllocationHints(*TRI, li.reg(), pool, order, *function, VRM, Matrix))
      for (MCRegister p : pool)
        if (!llvm::is_contained(order, p))
          order.push_back(p);
    for (MCRegister p : order) {
      if (p == old || !permitsArm64Register(p))
        continue;
      // A separate query leaves the eviction candidate's query iterators intact.
      if (llvm::none_of(TRI->regunits(p), [&](MCRegUnit unit) {
            LiveIntervalUnion::Query q(li, Matrix->getLiveUnions()[static_cast<unsigned>(unit)]);
            return q.checkInterference();
          }))
        return true;
    }
    return false;
  }

  // A displaced range may still fit another register after a later eviction.
  // Prefer keeping satisfied copy hints, then protect the highest spill weight
  // among the blockers. The cascade prevents a displaced range from evicting
  // its evictor, directly or through a chain of other live ranges.
  MCRegister evictForRetry(const LiveInterval &li, ArrayRef<MCPhysReg> order,
                           SmallVectorImpl<Register> &pieces,
                           unsigned maxRegisterCost = 255, MCRegister simpleHint = {}) {
    if (!EvictRetry && !useArm64Costs &&
        (li.isSpillable() || !archPolicyFor(function->getTarget().getTargetTriple()).avr))
      return MCRegister();
    const unsigned previous = evictionCascade.lookup(li.reg());
    const unsigned cascade = previous ? previous : nextCascade;
    const unsigned available =
        (*RegClassInfo).getNumAllocatableRegs(MRI->getRegClass(li.reg()));
    const unsigned unlimited = std::numeric_limits<unsigned>::max();
    const bool local = LIS->intervalIsInOneMBB(li);
    // Every term below has to be in the same unit. LLVM's weight is a use
    // density (executed uses per instruction), while an execution count such
    // as a loop carry is an absolute number of transfers. Adding the two
    // compares a rate against a total, so the carry term is expressed as a
    // multiple of the range's own density instead: the cost of losing this
    // range grows by the carry factor relative to its own reload price, and
    // the ratio between two ranges is unchanged in absolute terms.
    const auto loopCarryMultiple = [&](const LiveInterval &range) -> double {
      return loopCarryCosts.contains(range.reg()) ? CarryTransferUnits : 0.0;
    };
    // `victimRank` separates the two uses of this price. The incoming value's
    // weight only orders the queue, where an absolute execution count keeps a
    // long hot range ahead of a short one. A candidate victim has to be
    // compared against values of other lengths, so its weight is the traffic
    // density; otherwise one long interval's raw count dominates every shorter
    // range, the eviction chain never finds a cheaper victim, and a function
    // spills almost everything (nettle-sha256: +520 spill accesses).
    const auto pressureWeight = [&](const LiveInterval &range,
                                    bool victimRank) -> float {
      if (priceDynamicSpills && !useArm64Costs && range.isSpillable()) {
        // Estimated traffic is an executed-instruction count. When the policy
        // ranks by density it is normalized here, and the carry term must be a
        // multiple of that same normalized value, not a raw count added to it.
        const double traffic = spillCostNear(range, li);
        const bool density = normalizeDynamicEvictions || victimRank;
        const double weight = density
            ? normalizeSpillWeight(float(traffic), range.getSize(), 0) : traffic;
        if (loopCarryExecuted && loopCarryMultiple(range) > 0.0)
          return float(weight + executedReads(range) * CarryTransferUnits);
        return float(weight * (1.0 + loopCarryMultiple(range)));
      }
      if (!useArm64Costs || !arm64PressureOrder || !range.isSpillable())
        return float(double(range.weight()) * (1.0 + loopCarryMultiple(range)));
      const float traffic = spillCostNear(range, li);
      const float weight = arm64PressureOrder == 1 || arm64PressureOrder >= 3
                 ? normalizeSpillWeight(traffic, range.getSize(), 0) : traffic;
      return float(double(weight) * (1.0 + loopCarryMultiple(range)));
    };
    const float incoming = pressureWeight(li, /*victimRank=*/false);
    const auto registerCosts = TRI->getRegisterCosts(*function);
    std::pair<unsigned, float> best{unlimited, 0};
    if (simpleHint)
      best = {1, 0};
    else if (maxRegisterCost < 255)
      best = {0, incoming};
    MCRegister chosen;
    SmallVector<Register, 8> victims;
    for (MCRegister phys : order) {
      if ((simpleHint && phys != simpleHint) ||
          registerCosts[phys] >= maxRegisterCost ||
          (maxRegisterCost == 1 && (*RegClassInfo).getLastCalleeSavedAlias(phys) &&
           !Matrix->isPhysRegUsed(phys)) ||
          Matrix->checkInterference(li, phys) != LiveRegMatrix::IK_VirtReg)
        continue;
      SmallSetVector<Register, 8> blockers;
      std::pair<unsigned, float> cost{};
      bool eligible = true;
      for (MCRegUnit unit : TRI->regunits(phys)) {
        const auto &ranges = Matrix->query(li, unit).interferingVRegs(10);
        if (ranges.size() >= 10) {
          eligible = false;
          break;
        }
        for (const auto *other : ranges) {
          Register reg = other->reg();
          if (!blockers.insert(reg))
            continue;
          const unsigned older = evictionCascade.lookup(reg);
          const bool urgent = !li.isSpillable() &&
              (other->isSpillable() || available <
               (*RegClassInfo).getNumAllocatableRegs(MRI->getRegClass(reg)));
          bool breaksHint = VRM->hasPreferredPhys(reg);
          bool protectsHint = simpleHint && !breaksHint;
          const float displaced = pressureWeight(*other, /*victimRank=*/true);
          if (spillProducts.contains(reg) || older == cascade ||
              (older > cascade && !urgent) ||
              (!urgent && !protectsHint && !(incoming > displaced)) ||
              (!urgent && best.first != unlimited && local &&
               LIS->intervalIsInOneMBB(*other) && !canReassignLocal(*other, phys))) {
            eligible = false;
            break;
          }
          cost.first += breaksHint + 10 * (older > cascade);
          // Victim weights are densities in this mode, so the worst blocker
          // sets the eviction price and parallel blockers do not add up.
          cost.second = priceDynamicSpills && !useArm64Costs
                            ? std::max(cost.second, displaced)
                            : cost.second + displaced;
          if (cost >= best) {
            eligible = false;
            break;
          }
        }
        if (!eligible)
          break;
      }
      if (eligible && !blockers.empty()) {
        best = cost;
        chosen = phys;
        victims.assign(blockers.begin(), blockers.end());
      }
    }
    if (!chosen)
      return MCRegister();
    if (!previous)
      evictionCascade[li.reg()] = nextCascade++;
    for (Register reg : victims) {
      Matrix->unassign(LIS->getInterval(reg));
      evictionCascade[reg] = cascade;
      pieces.push_back(reg);
    }
    intervalsRequeued += victims.size();
    return chosen;
  }

  // Track later users of singleton homes without reserving any register.
  void collectAVRFutureFixedHomes() {
    avrFutureFixed.clear();
    if (!AvoidAVRFutureFixedHomes || !function->getTarget().getTargetTriple().isAVR())
      return;
    for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
      const Register value = Register::index2VirtReg(i);
      if (!LIS->hasInterval(value) || LIS->getInterval(value).empty())
        continue;
      const auto &range = LIS->getInterval(value);
      BitVector survives;
      const bool crosses = LIS->checkRegMaskInterference(range, survives);
      MCRegister only;
      for (MCRegister home : RegClassInfo->getOrder(MRI->getRegClass(value))) {
        if (crosses && !survives.test(home))
          continue;
        if (Matrix->checkRegUnitInterference(range, home))
          continue;
        if (only) {
          only = {};
          break;
        }
        only = home;
      }
      if (only)
        avrFutureFixed.emplace_back(value, only);
    }
  }

  unsigned avrFutureFixedConflicts(const LiveInterval &range, MCRegister home) const {
    unsigned conflicts = 0;
    for (const auto &[value, fixed] : avrFutureFixed)
      if (value != range.reg() && !VRM->hasPhys(value) && LIS->hasInterval(value) &&
          TRI->regsOverlap(home, fixed) && range.overlaps(LIS->getInterval(value)))
        ++conflicts;
    return conflicts;
  }

  // A free register leaves room to repair a missed coalescing hint or
  // trade an expensive physical register for cheaper interference.
  MCRegister tryTargetAssign(const LiveInterval &li, ArrayRef<MCPhysReg> order,
                             size_t hintCount, SmallVectorImpl<Register> &pieces) {
    if (priceCallSurvival && !useArm64Costs && avrFutureFixed.empty()) {
      // A value that crosses a call must not be rematerialized around it, nor
      // copied in and out of a caller-saved temporary on every call site.
      // Prefer the narrowest callee-saved home that is actually free.
      MCRegister survivor;
      double survivorCost = std::numeric_limits<double>::infinity();
      for (size_t i = 0; i < order.size(); ++i) {
        MCRegister p = order[i];
        if (Matrix->checkInterference(li, p) != LiveRegMatrix::IK_Free)
          continue;
        const MCRegister saved = RegClassInfo->getLastCalleeSavedAlias(p);
        const bool reusable = saved && !Matrix->isPhysRegUsed(saved) &&
                              !MRI->isPhysRegModified(saved);
        double survival = 0.0;
        callSurvivalCost(li.reg(), p, survival);
        // Opening a callee-saved register costs one push and one pop for the
        // whole function, charged at entry weight.
        if (!reusable)
          survival += 2.0 * 1024.0;
        if (survival < survivorCost) {
          survivor = p;
          survivorCost = survival;
        }
      }
      if (survivor)
        return survivor;
    }
    MCRegister fallback;
    double bestCost = std::numeric_limits<double>::infinity();
    if (DebugCalleeOpen)
      errs() << "  TTA fn=" << function->getName() << " reg=" << li.reg()
             << " hints=" << hintCount << " order=" << order.size()
             << " openCost=" << calleeOpenCost << "\n";
    for (size_t i = 0; i < order.size(); ++i) {
      MCRegister p = order[i];
      if (Matrix->checkInterference(li, p) != LiveRegMatrix::IK_Free)
        continue;
      if (calleeOpenCost > 0.0 && avrFutureFixed.empty() && !useArm64Costs) {
        const MCRegister saved = RegClassInfo->getLastCalleeSavedAlias(p);
        const bool opening = saved && !Matrix->isPhysRegUsed(saved) &&
                             !MRI->isPhysRegModified(saved);
        const double cost = (opening ? calleeOpenCost : 0.0) - (i < hintCount ? 1.0 : 0.0);
        if (DebugCalleeOpen)
          errs() << "    cand " << TRI->getName(p) << " hint=" << (i < hintCount)
                 << " open=" << opening << " cost=" << cost << "\n";
        if (cost < bestCost) {
          bestCost = cost;
          fallback = p;
        }
        continue;
      }
      if (!avrFutureFixed.empty()) {
        const double cost = 2.0 * avrFutureFixedConflicts(li, p) - double(i < hintCount);
        if (cost < bestCost) {
          bestCost = cost;
          fallback = p;
        }
        continue;
      }
      if (useArm64Costs) {
        const double cost = firstArm64SaveCost(p) - double(i < hintCount);
        if (cost < bestCost) {
          bestCost = cost;
          fallback = p;
        }
        continue;
      }
      if (i < hintCount && calleeOpenCost <= 0.0)
        return p;
      if (calleeOpenCost > 0.0) {
        const MCRegister saved = RegClassInfo->getLastCalleeSavedAlias(p);
        const bool opening = saved && !Matrix->isPhysRegUsed(saved) &&
                             !MRI->isPhysRegModified(saved);
        const double cost = (opening ? calleeOpenCost : 0.0) - (i < hintCount ? 1.0 : 0.0);
        if (cost < bestCost) {
          bestCost = cost;
          fallback = p;
        }
        continue;
      }
      fallback = p;
      break;
    }
    if (!fallback)
      return {};

    Register hint = MRI->getSimpleHint(li.reg());
    if (hint.isPhysical() && hint != fallback &&
        llvm::is_contained(order.take_front(hintCount), hint) &&
        (avrFutureFixed.empty() ||
         avrFutureFixedConflicts(li, hint.asMCReg()) <= avrFutureFixedConflicts(li, fallback)) &&
        (!useArm64Costs || firstArm64SaveCost(hint.asMCReg()) <=
                               firstArm64SaveCost(fallback))) {
      if (MCRegister p = evictForRetry(li, order, pieces, 255, hint.asMCReg()))
        return p;
      brokenHints.insert(li.reg());
    }
    unsigned limit = TRI->getRegisterCosts(*function)[fallback];
    if (limit)
      if (MCRegister p = evictForRetry(li, order, pieces, limit))
        return p;
    return fallback;
  }

  MCRegister repairAVRFixedReload(const LiveInterval &li, MCRegister required,
                                  SmallVectorImpl<Register> &pieces) {
    if (Matrix->checkInterference(li, required) != LiveRegMatrix::IK_VirtReg)
      return {};
    SmallSetVector<Register, 4> blockers;
    for (MCRegUnit unit : TRI->regunits(required))
      for (const auto *occupant : Matrix->query(li, unit).interferingVRegs())
        blockers.insert(occupant->reg());
    if (blockers.size() != 1)
      return {};
    auto &blocker = LIS->getInterval(blockers.front());
    if (blocker.isSpillable())
      return {};
    const Register original = VRM->getOriginal(blocker.reg());
    const auto pool = RegClassInfo->getOrder(MRI->getRegClass(blocker.reg()));
    SmallVector<MCPhysReg, 16> options;
    if (!project_flow::collectAllocationHints(*TRI, blocker.reg(), pool, options, *function, VRM, Matrix))
      for (MCRegister phys : pool)
        if (!llvm::is_contained(options, phys))
          options.push_back(phys);
    MCRegister destination;
    SmallVector<Register, 4> displaced;
    double best = std::numeric_limits<double>::infinity();
    for (MCRegister phys : options) {
      if (TRI->regsOverlap(phys, required) ||
          Matrix->checkInterference(blocker, phys) > LiveRegMatrix::IK_VirtReg)
        continue;
      SmallSetVector<Register, 4> conflicts;
      SmallSet<Register, 4> originals;
      double cost = 0;
      for (MCRegUnit unit : TRI->regunits(phys))
        for (const auto *occupant : Matrix->query(blocker, unit).interferingVRegs()) {
          const Register v = occupant->reg();
          if (!conflicts.insert(v))
            continue;
          const Register victimOriginal = VRM->getOriginal(v);
          if (!occupant->isSpillable() || spillProducts.contains(v) ||
              victimOriginal == original || !originals.insert(victimOriginal).second) {
            cost = std::numeric_limits<double>::infinity();
            break;
          }
          cost += spillCost(*occupant);
        }
      if (cost < best) {
        best = cost;
        destination = phys;
        displaced.assign(conflicts.begin(), conflicts.end());
      }
    }
    if (!destination)
      return {};
    Matrix->unassign(blocker);
    for (Register v : displaced)
      Matrix->unassign(LIS->getInterval(v));
    Matrix->assign(blocker, destination);
    for (Register v : displaced)
      spill(LIS->getInterval(v), pieces, required);
    assert(Matrix->checkInterference(li, required) == LiveRegMatrix::IK_Free);
    ++fixedReloadRepairs;
    return required;
  }

  MCRegister selectOrSplit(const LiveInterval &li,
                           SmallVectorImpl<Register> &pieces) override {
    // All values shared one capacity constraint. Committing its selected cuts
    // here prevents an early assignment from occupying capacity the solution
    // reserved for a different value later in this block.
    if (CommitGaps && !useArm64Costs && gapPlan.hasDrops(li.reg()) && li.isSpillable() &&
        VRM->getOriginal(li.reg()) == li.reg()) {
      LiveRangeEdit edit(&li, pieces, *function, *LIS, VRM, this, &DeadRemats);
      if (realizeGapPlan(li, edit))
        return 0;
    }
    auto pool = (*RegClassInfo).getOrder(MRI->getRegClass(li.reg()));
    SmallVector<MCPhysReg, 32> order;
    bool fixedOrder = llvm::project_flow::collectAllocationHints(*TRI, li.reg(), pool, order,
                                                 *function, VRM, Matrix);
    size_t hinted = order.size();
    if (!fixedOrder) {
      for (auto r : pool)
        if (!llvm::is_contained(order, r))
          order.push_back(r);
    }
    // The tier solve already decided which values reach the 16-bit forms.
    // Realize it as a linear preference: narrow residents take r0-r7 first and
    // fall back to the wide tier only when interference leaves no low lane.
    if (useThumbCosts && TieredFlow && !fixedOrder &&
        gapPlan.isNarrowResident(li.reg())) {
      std::stable_partition(order.begin(), order.end(), [&](MCPhysReg p) {
        StringRef name = TRI->getName(p);
        unsigned number = 0;
        return name.consume_front("R") && !name.getAsInteger(10, number) && number < 8;
      });
      hinted = 0;
      ++thumbNarrowPlacements;
    }
    const auto fixedHomes = fixedPeerReadHomes(li.reg());
    const auto blocked = [&](MCPhysReg p) {
      return !permitsArm64Register(p) || overlapsFixedPeer(p, fixedHomes);
    };
    if (!fixedHomes.empty())
      hinted -= llvm::count_if(ArrayRef(order).take_front(hinted), blocked);
    llvm::erase_if(order, blocked);
    const MCRegister returnHome = arm64ReturnHomes.lookup(li.reg());
    if (Arm64PriceReturnHomes >= 2 &&
        (returnHome || arm64ReturnBridges.contains(li.reg()))) {
      if (MCRegister home = priceArm64ReturnPiece(li, order, returnHome))
        return home;
    } else if (returnHome && llvm::is_contained(order, returnHome) &&
              Matrix->checkInterference(li, returnHome) == LiveRegMatrix::IK_Free) {
      return returnHome;
    }
    if ((useTargetQueue && localOrder && EvictRetry) || useArm64Costs)
      if (MCRegister best = tryTargetAssign(li, order, hinted, pieces)) {
        accepted += best == preferred.lookup(li.reg());
        return best;
      }
    if (!localOrder && (UseCopyCost || loopEdges.contains(li.reg()))) {
      if (MCRegister best = cheapestFree(li, order, hinted)) {
        accepted += best == preferred.lookup(li.reg());
        return best;
      }
    }
    // When processing local ranges in definition order, value reuse over
    // opening another saved register and adding a word to both PUSH and POP.
    if (prefersThumbLocalOrder(li.reg())) {
      MCRegister best;
      std::tuple<bool, unsigned, bool, unsigned> bestCost;
      for (unsigned i = 0; i < order.size(); ++i) {
        MCRegister p = order[i];
        if (Matrix->checkInterference(li, p) != LiveRegMatrix::IK_Free)
          continue;
        MCRegister saved = (*RegClassInfo).getLastCalleeSavedAlias(p);
        if (!saved && StringRef(TRI->getName(p)) == "LR")
          saved = p;
        bool opens = saved && !Matrix->isPhysRegUsed(saved) &&
                     !MRI->isPhysRegModified(saved);
        const unsigned saveRestoreCycles = opens ? 2 : 0;
        const bool losesPlannedHome = !hasSharedConsumers(li.reg()) &&
                                      p != preferred.lookup(li.reg());
        auto cost = std::make_tuple(i >= hinted, saveRestoreCycles, losesPlannedHome, i);
        if (!best || cost < bestCost) {
          best = p;
          bestCost = cost;
        }
      }
      if (best) {
        accepted += best == preferred.lookup(li.reg());
        return best;
      }
    }
    MCRegister any, chosen;
    const double currentSpillCost = spillCostNear(li, li);
    double cheapest = currentSpillCost;
    SmallVector<Register> victims;
    for (MCRegister r : order) {
      auto kind = Matrix->checkInterference(li, r);
      if (kind == LiveRegMatrix::IK_Free) {
        if (localOrder || r == preferred.lookup(li.reg())) {
          accepted += r == preferred.lookup(li.reg());
          return r;
        }
        if (!any)
          any = r;
        continue;
      }
      if (any || kind != LiveRegMatrix::IK_VirtReg)
        continue;
      SmallSetVector<Register, 8> conflicts;
      double cost = 0;
      for (auto unit : TRI->regunits(r))
        for (const auto *blocked : Matrix->query(li, unit).interferingVRegs())
          if (conflicts.insert(blocked->reg()))
            cost += spillCostNear(*blocked, li);
      if (useArm64Costs)
        cost += firstArm64SaveCost(r);
      if (!conflicts.empty() && cost < cheapest) {
        cheapest = cost;
        chosen = r;
        victims.assign(conflicts.begin(), conflicts.end());
      }
    }
    if (any)
      return any;
    // AVR word operations use overlapping byte pairs. A spill-generated
    // unspillable interval may need another pair moved out of its way.
    const bool needsAVRPlacement =
        !li.isSpillable() && !chosen &&
        archPolicyFor(function->getTarget().getTargetTriple()).avr;
    if (RepairPressure || arm64PressureRepair || needsAVRPlacement) {
      unsigned budget = 400;
      SmallVector<Placement, 32> history;
      SmallVector<Register, 8> locked;
      for (MCRegister r : order) {
        auto &current = LIS->getInterval(li.reg());
        if (place(current, r, 4, locked, history, budget)) {
          Matrix->unassign(current);
          return r;
        }
      }
    }
    if (EvictRetry || needsAVRPlacement ||
        (useArm64Costs && !arm64Deferred.contains(li.reg())))
      if (MCRegister phys = evictForRetry(li, order, pieces)) {
        Register hint = MRI->getSimpleHint(li.reg());
        if (hint && hint != phys)
          brokenHints.insert(li.reg());
        return phys;
      }
    const bool replanArm64 = useArm64Costs && Arm64ReplanSpills;
    if (useArm64Costs && li.isSpillable()) {
      if (arm64Deferred.insert(li.reg()).second) {
        pieces.push_back(li.reg());
        return {};
      }
      if (!chosen && !replanArm64) {
        spill(li, pieces);
        return {};
      }
    }
    if (ReplanSpillWindows && DeferSpillReplan && !useArm64Costs && li.isSpillable() &&
        (!DeferLeafSpillReplans || !function->getFrameInfo().hasCalls()) &&
        !spillProducts.contains(li.reg()) && !pending.empty() &&
        deferredSpillReplans.insert(li.reg()).second) {
      pieces.push_back(li.reg());
      return 0;
    }
    if (chosen) {
      if (CompareReplannedEviction && (ReplanSpillWindows || replanVersions) &&
          (!useArm64Costs || replanArm64) && li.isSpillable()) {
        double displaced = 0.0;
        for (Register victim : victims)
          displaced += estimateDynamicSpillCost(victim);
        if ((replanVersions && replanBlockVersions(li, order, pieces, displaced)) ||
            (ReplanSpillWindows && replanSpillWindows(li, order, pieces, displaced)))
          return 0;
      }
      if (useArm64Costs && li.isSpillable())
        arm64SpillTradeSavings += currentSpillCost - cheapest;
      for (Register v : victims) {
        if (!VRM->hasPhys(v))
          continue;
        auto &victim = LIS->getInterval(v);
        Matrix->unassign(victim);
        spill(victim, pieces, chosen);
      }
      if (Matrix->checkInterference(li, chosen) == LiveRegMatrix::IK_Free)
        return chosen;
    }
    if (!li.isSpillable()) {
      if (RepairAVRFixedReloads && needsAVRPlacement && order.size() == 1)
        if (MCRegister repaired = repairAVRFixedReload(li, order.front(), pieces))
          return repaired;
      return ~0u;
    }
    if ((replanVersions && replanBlockVersions(li, order, pieces)) ||
        (ReplanSpillWindows && replanSpillWindows(li, order, pieces)))
      return 0;
    spill(li, pieces);
    return 0;
  }

  void forwardArm64SubregCopies() {
    if (function->getFunction().getSubprogram())
      return;
    for (auto &block : *function)
      for (auto &copy : llvm::make_early_inc_range(block)) {
        if (!copy.isFullCopy() || copy.isBundled() || copy.getNumOperands() != 2 ||
            !copy.getOperand(1).readsReg() || !LIS->getSlotIndexes()->hasIndex(copy))
          continue;
        const auto temporary = copy.getOperand(0).getReg();
        const auto source = copy.getOperand(1).getReg();
        if (!temporary.isVirtual() || !source.isVirtual() || temporary == source ||
            !VRM->hasPhys(temporary) || !VRM->hasPhys(source) ||
            VRM->getPhys(temporary) == VRM->getPhys(source) ||
            MRI->getUniqueVRegDef(temporary) != &copy || !MRI->hasOneUse(temporary) ||
            MRI->getRegClass(temporary) != MRI->getRegClass(source))
          continue;
        auto next = std::next(copy.getIterator());
        if (next == block.end() || !next->isCopy() || next->isBundled() ||
            next->getNumOperands() != 2 || !LIS->getSlotIndexes()->hasIndex(*next))
          continue;
        auto &read = next->getOperand(1);
        const auto home = VRM->getPhys(source), originalHome = VRM->getPhys(temporary);
        if (!read.readsReg() || read.getReg() != temporary || !read.getSubReg() ||
            !TRI->getSubReg(home, read.getSubReg()))
          continue;

        // Recheck the original physical home with the new narrow use. Keep
        // the old COPY until the interference check has succeeded.
        Matrix->unassign(LIS->getInterval(temporary));
        Matrix->unassign(LIS->getInterval(source));
        const bool kill = read.isKill();
        read.setReg(source);
        read.setIsKill(false);
        const auto recompute = [&]() -> LiveInterval & {
          LIS->removeInterval(source);
          auto &rebuilt = LIS->createAndComputeVirtRegInterval(source);
          Matrix->invalidateVirtRegs();
          return rebuilt;
        };
        if (Matrix->checkInterference(recompute(), home) != LiveRegMatrix::IK_Free) {
          read.setReg(temporary);
          read.setIsKill(kill);
          Matrix->assign(recompute(), home);
          Matrix->assign(LIS->getInterval(temporary), originalHome);
          continue;
        }
        LIS->removeInterval(temporary);
        LIS->RemoveMachineInstrFromMaps(copy);
        copy.eraseFromParent();
        MRI->clearKillFlags(source);
        Matrix->assign(recompute(), home);
        ++forwardedSubregCopies;
      }
  }

  void writeReport() const {
    if (ReportPath.empty())
      return;
    const auto &frame = function->getFrameInfo();
    const auto &tii = *function->getSubtarget().getInstrInfo();
    const auto &triple = function->getTarget().getTargetTriple();
    const bool priceWidePseudos = triple.isThumb() || triple.isRISCV();
    unsigned slots = 0, stores = 0, reloads = 0;
    unsigned estimatedInstructions = 0;
    double weightedStores = 0, weightedReloads = 0, weightedInstructions = 0;
    double arm64SpillTrafficCost = 0;
    std::map<std::string, double> weightedCalls;
    struct LoopWork {
      unsigned instructions = 0, stores = 0, reloads = 0;
      std::map<std::string, unsigned> calls;
    };
    SmallVector<LoopWork, 4> loopWork(1);
    const bool x86 = archPolicyFor(triple).x86;
    const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    for (int fi = 0; fi < frame.getObjectIndexEnd(); ++fi)
      slots += !frame.isDeadObjectIndex(fi) && frame.isSpillSlotObjectIndex(fi);
    for (const auto &bb : *function) {
      const double frequency = frequencies->getBlockFreqRelativeToEntryBlock(&bb);
      const unsigned depth = x86 ? loops.getLoopDepth(&bb) : 0;
      if (depth >= loopWork.size())
        loopWork.resize(depth + 1);
      auto &work = loopWork[depth];
      for (const auto &mi : bb) {
        if (mi.isCall())
          for (const auto &operand : mi.explicit_operands()) {
            StringRef target;
            if (operand.isGlobal())
              target = operand.getGlobal()->getName();
            else if (operand.isSymbol())
              target = operand.getSymbolName();
            if (!target.empty()) {
              weightedCalls[target.str()] += frequency;
              if (x86 && frequency > 0)
                ++work.calls[target.str()];
              break;
            }
          }
        if (!mi.isMetaInstruction() && !mi.isDebugInstr()) {
          auto physical = [&](const MachineOperand &op) {
            if (!op.isReg() || !op.getReg())
              return MCRegister();
            const auto home = assignedHome(op.getReg());
            return home && op.getSubReg() ? TRI->getSubReg(home, op.getSubReg()) : home;
          };
          const bool coalesced = mi.isCopy() && physical(mi.getOperand(0)) &&
              physical(mi.getOperand(0)) == physical(mi.getOperand(1));
          if (!coalesced) {
            // Most MIR instructions represent one operation. Address pseudos
            // with a known larger encoding represent multiple operations.
            const auto bytes = priceWidePseudos ? tii.getInstSizeInBytes(mi) : 0;
            const auto operations = std::max(1u, llvm::divideCeil(bytes, 4u));
            estimatedInstructions += operations;
            weightedInstructions += frequency * operations;
            if (x86 && frequency > 0)
              work.instructions += operations;
          }
        }
        bool read = false, write = false;
        for (const auto *mem : mi.memoperands()) {
          auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(
              mem->getPseudoValue());
          if (fixed && fixed->getFrameIndex() >= 0 &&
              frame.isSpillSlotObjectIndex(fixed->getFrameIndex())) {
            read |= mem->isLoad();
            write |= mem->isStore();
          }
        }
        reloads += read;
        stores += write;
        weightedReloads += frequency * read;
        weightedStores += frequency * write;
        if (x86 && frequency > 0) {
          work.reloads += read;
          work.stores += write;
        }
        if (useArm64Costs && (read || write))
          arm64SpillTrafficCost += (2 * read + write) * frequency;
      }
    }
    const bool arm64LinkUsed = arm64LinkRegister && Matrix->isPhysRegUsed(arm64LinkRegister);
    std::error_code error;
    json::Array recurrenceHomes;
    for (const auto &[reg, cost] : loopCarryCosts)
      recurrenceHomes.push_back(json::Object{
          {"reg", reg.virtRegIndex()}, {"carry_cost", cost},
          {"assigned", VRM->hasPhys(reg)},
          {"home", assignedHome(reg) ? StringRef(TRI->getName(assignedHome(reg))).str() : ""},
          {"stack_slot", VRM->getStackSlot(reg)}});
    raw_fd_ostream out(ReportPath, error, sys::fs::OF_Append);
    if (error)
      report_fatal_error(Twine("flow-ra report: ") + error.message());
    json::Object calls;
    for (const auto &[target, weight] : weightedCalls)
      calls[target] = weight;
    json::Array workByLoopDepth;
    if (x86)
      for (const auto &work : loopWork) {
        json::Object callsAtDepth;
        for (const auto &[target, count] : work.calls)
          callsAtDepth[target] = count;
        workByLoopDepth.push_back(json::Object{{"instructions", work.instructions},
                                              {"stores", work.stores},
                                              {"reloads", work.reloads},
                                              {"calls", std::move(callsAtDepth)}});
      }
    out << json::Value(json::Object{{"name", function->getName()},
                                    {"planned", preferred.size()},
                                    {"honored", accepted},
                                    {"gap_splits", gapSplits},
                                    {"loop_residency_regions", residency.regions},
                                    {"loop_residency_candidates", residency.candidates},
                                    {"loop_residency_spills", residency.spilled},
                                    {"loop_residency_reloads", residency.reloadGroups},
                                    {"loop_residency_infeasible", residency.infeasible},
                                    {"loop_residency_source_values", residency.sourceReloads},
                                    {"loop_residency_boundary_values", residency.boundaryValues},
                                    {"loop_residency_boundary_cuts", residency.boundaryCuts},
                                    {"loop_residency_literal_materializations", residency.literalMaterializations},
                                    {"loop_residency_address_edges", residency.addressEdges},
                                    {"loop_residency_address_values", residency.addressValues},
                                    {"loop_residency_address_materializations", residency.addressMaterializations},
                                    {"loop_residency_cheaper_address_edges", residency.cheaperAddressEdges},
                                    {"loop_residency_deferred_addresses", residency.deferredAddresses},
                                    {"loop_residency_shared_restorations", residency.sharedRestorations},
                                    {"forwarded_spill_reloads", forwardedSpillReloads},
                                    {"removed_spill_stores", removedSpillStores},
                                    {"restored_spill_sources", restoredSpillSources},
                                    {"retained_spill_reloads", retainedSpillReloads},
                                    {"reused_x86_folded_reloads", reusedX86FoldedReloads},
                                    {"constrained_operand_splits", constrainedOperandSplits},
                                    {"forwarded_avr_argument_copies", forwardedAVRArgCopies},
                                    {"propagated_loop_copies", propagatedLoopCopies},
                                    {"rematerialized_loop_copies", rematerializedLoopCopies},
                                    {"forwarded_subreg_copies", forwardedSubregCopies},
                                    {"hot_compare_recolors", hotCompareRecolors},
                                    {"hot_loop_encoding_recolors", hotLoopRecolors},
                                    {"riscv_fetch_recolors", riscvFetchRecolors},
                                    {"call_constant_pieces", callConstantPieces},
                                    {"conditional_call_pieces", conditionalCallPieces},
                                    {"loop_call_live_out_pieces", loopCallLiveOutPieces},
                                    {"call_free_loop_pieces", callFreeLoopPieces},
                                    {"call_live_entry_pieces", callLiveEntryPieces},
                                    {"local_call_address_pieces", localCallAddressPieces},
                                    {"hot_live_out_pieces", hotLiveOutPieces},
                                    {"sunk_loop_spill_stores", sunkLoopSpillStores},
                                    {"cached_loop_reloads", cachedLoopReloads},
                                    {"deferred_loop_stores", deferredLoopStores},
                                    {"hoisted_loop_recoveries", hoistedLoopRecoveries},
                                    {"shared_frame_spill_recoveries", sharedFrameSpillRecoveries},
                                    {"shared_dominated_reloads", sharedDominatedReloads},
                                    {"promoted_private_spills", promotedPrivateSpills},
                                    {"replanned_spill_groups", replannedSpillGroups},
                                    {"replanned_address_groups", replannedAddressGroups},
                                    {"reused_address_remats", reusedAddressRematerializations},
                                    {"thumb_address_priced", thumbAddressPriced},
                                    {"hoisted_arm64_address_recoveries", hoistedArm64AddressRecoveries},
                                    {"advanced_arm64_remats", advancedArm64Rematerializations},
                                    {"coalesced_arm64_bridge_copies", coalescedArm64BridgeCopies},
                                    {"hoisted_arm64_literal_recoveries", hoistedArm64LiteralRecoveries},
                                    {"reused_versioned_spill_reloads", reusedVersionedSpillReloads},
                                    {"register_spill_joins", registerSpillJoins},
                                    {"loop_pointer_candidates", arm64LoopPointerCosts.size()},
                                    {"split_spill_join_calls", splitSpillJoinCalls},
                                    {"hoisted_hot_single_reloads", hoistedHotSingleReloads},
                                    {"resident_loop_call_restores", residentLoopCallRestores},
                                    {"replanned_version_groups", replannedVersionGroups},
                                    {"replanned_version_regions", replannedVersionRegions},
                                    {"fixed_reload_repairs", fixedReloadRepairs},
                                    {"replanned_spill_regions", replannedSpillRegions},
                                    {"replanned_spill_reads", replannedSpillReads},
                                    {"forwarded_spill_copies", forwardedSpillCopies},
                                    {"advanced_spill_reloads", advancedSpillReloads},
                                    {"source_gap_reloads", sourceReloads},
                                    {"gap_flow_plans", gapPlan.NumPlans},
                                    {"gap_flow_arcs", gapPlan.NumGaps},
                                    {"gap_flow_drops", gapPlan.NumDropped},
                                    {"gap_flow_narrow_keeps", gapPlan.NumNarrowKeeps},
                                    {"gap_flow_narrow_values", gapPlan.NarrowValues},
                                    {"gap_flow_narrow_gaps", gapPlan.NarrowGaps},
                                    {"gap_flow_narrow_lanes", gapPlan.NarrowLanes},
                                    {"arm64_link_reserved", bool(excludedArm64Register)},
                                    {"arm64_link_compared", comparedArm64Link},
                                    {"arm64_link_closed_cost", arm64ClosedCost},
                                    {"arm64_link_open_cost", arm64OpenCost},
                                    {"arm64_link_used", arm64LinkUsed},
                                    {"arm64_spill_traffic_cost", arm64SpillTrafficCost},
                                    {"arm64_recurrence_homes", std::move(recurrenceHomes)},
                                    {"arm64_max_recurrence_consumer_blocks",
                                     arm64MaxRecurrenceConsumerBlocks},
                                    {"arm64_merged_reloads", arm64MergedReloads},
                                    {"arm64_return_windows", arm64ReturnWindows},
                                    {"arm64_return_constant_windows", arm64ReturnRemats},
                                    {"arm64_grouped_reloads", arm64GroupedReloads},
                                    {"arm64_advanced_reloads", arm64AdvancedReloads},
                                    {"arm64_spill_trade_savings", arm64SpillTradeSavings},
                                    {"stable_loads", stableLoads},
                                    {"eviction_retries", intervalsRequeued},
                                    {"hints_recolored", hintsRecolored},
                                    {"missed_hints", brokenHints.size()},
                                    {"encoding_modeled", encoding.modeled},
                                    {"encoding_recolored", encoding.recolored},
                                    {"encoding_branch_changes", encoding.branchChanges},
                                    {"undef_inputs_changed", undefInputsChanged},
                                    {"thumb16_swaps", thumbEncoding.swaps},
                                    {"thumb_narrow_placements", thumbNarrowPlacements},
                                    {"thumb16_estimated_bytes_saved", thumbEncoding.saved},
                                    {"spill_slots", slots},
                                    {"spill_stores", stores},
                                    {"weighted_spill_stores", weightedStores},
                                    {"weighted_spill_reloads", weightedReloads},
                                    {"weighted_instructions", weightedInstructions},
                                    {"weighted_calls", std::move(calls)},
                                    {"work_by_loop_depth", std::move(workByLoopDepth)},
                                    {"estimated_instructions", estimatedInstructions},
                                    {"reloads", reloads}})
        << '\n';
  }

public:
  static char ID;
  FlowRA() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "Flow register allocation"; }
  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().set(
        MachineFunctionProperties::Property::NoPHIs);
  }
  MachineFunctionProperties getClearedProperties() const override {
    return MachineFunctionProperties().set(
        MachineFunctionProperties::Property::IsSSA);
  }
  void getAnalysisUsage(AnalysisUsage &au) const override {
    if (!SinkLoopSpillStores && !SinkAVRForwardedSpills && !WriteBackLoopSpills && !CacheAVRLoopSpills &&
        !CacheRISCVLoopSpills && !CacheThumbLoopSpills &&
        RegionalSpillFunctions.empty())
      au.setPreservesCFG();
    au.addRequired<AAResultsWrapperPass>();
    au.addPreserved<AAResultsWrapperPass>();
    au.addRequired<LiveIntervalsWrapperPass>();
    au.addPreserved<LiveIntervalsWrapperPass>();
    au.addPreserved<SlotIndexesWrapperPass>();
    au.addRequired<LiveDebugVariablesWrapperLegacy>();
    au.addPreserved<LiveDebugVariablesWrapperLegacy>();
    au.addRequired<MachineDominatorTreeWrapperPass>();
    au.addRequired<LiveStacksWrapperLegacy>();
    au.addPreserved<LiveStacksWrapperLegacy>();
    au.addRequired<MachineBlockFrequencyInfoWrapperPass>();
    au.addPreserved<MachineBlockFrequencyInfoWrapperPass>();
    au.addRequiredID(MachineDominatorsID);
    au.addPreservedID(MachineDominatorsID);
    au.addRequired<MachineLoopInfoWrapperPass>();
    au.addPreserved<MachineLoopInfoWrapperPass>();
    au.addRequired<VirtRegMapWrapperLegacy>();
    au.addPreserved<VirtRegMapWrapperLegacy>();
    au.addRequired<MachineRegisterClassInfoWrapperPass>();
    au.addRequired<LiveRegMatrixWrapperLegacy>();
    au.addPreserved<LiveRegMatrixWrapperLegacy>();
    MachineFunctionPass::getAnalysisUsage(au);
  }

  bool runOnMachineFunction(MachineFunction &mf) override {
    if (!reportFunction(mf))
      return false;
    function = &mf;
    useTargetQueue = TargetQueue;
    if (useTargetQueue && !TargetQueueDisabledFunctions.empty()) {
      static const auto disabled = readFunctionChoices(TargetQueueDisabledFunctions);
      useTargetQueue = !disabled.contains(mf.getName());
    }
    localOrder = LocalOrder;
    firstCalleeSaveCost = FirstCalleeSaveCost.getValue();
    calleeOpenCost = CalleeOpenCost.getValue();
    if (localOrder && !LocalOrderDisabledFunctions.empty()) {
      static const auto disabled = readFunctionChoices(LocalOrderDisabledFunctions);
      localOrder = !disabled.contains(mf.getName());
    }
    priceCallSurvival = PriceCallSurvival.getValue() != 0;
    if (priceCallSurvival && !CallSurvivalDisabledFunctions.empty()) {
      static const auto disabled = readFunctionChoices(CallSurvivalDisabledFunctions);
      priceCallSurvival = !disabled.contains(mf.getName());
    }
    const bool spillDensity = useSpillDensity();
    const bool spillTraffic = useSpillTraffic();
    const bool regionalSpills = useRegionalSpillPolicy();
    replanVersions = useVersionSpillPolicy();
    const auto &triple = mf.getTarget().getTargetTriple();
    const auto arch = archPolicyFor(triple);
    auto [riscvFetchMode, rematRISCVLoopCopies, splitRISCVCallFree] =
        triple.getArch() == Triple::riscv32 ? riscvPlacementOptions()
            : RISCVPlacement{0, false, arch.riscv && SplitRISCVCallFreePartialHomes};
    reserveAVROperandHomes = ReserveAVROperandHomes && arch.avr;
    priceAVRSpillBytes = PriceAVRSpillBytes && arch.avr;
    avrGroupedSpillCost = priceAVRSpillBytes ? AVRGroupedSpillCost.getValue() : 0;
    if (priceAVRSpillBytes && !AVRGroupedSpillCostFunctions.empty()) {
      static const auto choices = [] {
        const auto file = MemoryBuffer::getFile(AVRGroupedSpillCostFunctions.getValue());
        if (!file)
          report_fatal_error("could not read AVR access distances");
        auto parsed = json::parse((*file)->getBuffer());
        if (!parsed || !parsed->getAsObject())
          report_fatal_error("AVR access distances must be a JSON object");
        return std::move(*parsed);
      }();
      if (const auto value = choices.getAsObject()->getInteger(mf.getName())) {
        if (*value < 0 || *value > std::numeric_limits<unsigned>::max())
          report_fatal_error("AVR access distance outside the unsigned range");
        avrGroupedSpillCost = *value;
      }
    }
    groupAVRByteUpdates = priceAVRSpillBytes && GroupAVRSpillByteUpdates;
    avrSpillOrder = priceAVRSpillBytes ? AVRSpillTrafficOrder.getValue() : 0;
    if (priceAVRSpillBytes && !AVRSpillByteUpdateFunctions.empty()) {
      static const auto selected = readFunctionChoices(AVRSpillByteUpdateFunctions);
      groupAVRByteUpdates |= selected.contains(mf.getName());
    }
    if (priceAVRSpillBytes && !AVRSpillTrafficOrderFunctions.empty()) {
      static const auto selected = readFunctionChoices(AVRSpillTrafficOrderFunctions);
      if (selected.contains(mf.getName()))
        avrSpillOrder = 1;
    }
    priceDynamicSpills = PriceDynamicSpills || spillDensity || spillTraffic;
    orderGlobalBySpillTraffic = useGlobalTrafficOrder() || spillTraffic;
    normalizeDynamicEvictions = NormalizeDynamicEvictions || spillDensity;
    loopCarryExecuted = LoopCarryExecuted.getValue();
    forwardSpillAliases = ForwardSpillAliases || regionalSpills;
    dropOverwrittenSpillStores = DropOverwrittenSpills || regionalSpills;
    useArm64Costs = Arm64Costs && triple.isAArch64() && triple.isOSDarwin();
    groupArm64ReloadCost = useArm64Costs && Arm64GroupReloads;
    arm64PressureOrder = Arm64PressureOrder;
    arm64ReloadLead = Arm64ReloadLead;
    arm64ReloadRecolor = Arm64ReloadRecolor;
    arm64PressureRepair = false;
    arm64ReturnHomes.clear();
    arm64ReturnBridges.clear();
    arm64SpillBridges.clear();
    coalescedArm64BridgeCopies = 0;
    arm64ReturnWindows = 0;
    arm64ReturnRemats = 0;
    arm64LinkRegister = excludedArm64Register = {};
    comparedArm64Link = false;
    arm64ClosedCost = arm64OpenCost = 0;
    arm64MergedReloads = 0;
    arm64GroupedReloads = 0;
    arm64AdvancedReloads = 0;
    arm64SpillTradeSavings = 0.0;
    useThumbCosts = Thumb16 && archPolicyFor(mf.getTarget().getTargetTriple()).thumb &&
                    mf.getSubtarget().getCPU() == "cortex-m33";
    if (useThumbCosts && ThumbPressureOrder && localOrder) {
      using Pressure = project_flow::ThumbLoopPressure;
      switch (Pressure::allocationOrder(
          mf, getAnalysis<MachineLoopInfoWrapperPass>().getLI())) {
      case Pressure::Order::SpillWeight:
        localOrder = false;
        break;
      case Pressure::Order::GlobalLength:
        orderGlobalBySpillTraffic = false;
        break;
      case Pressure::Order::Default:
        break;
      }
    }
    frequencies =
        &getAnalysis<MachineBlockFrequencyInfoWrapperPass>().getMBFI();
    arm64CalleeBudget = -1;
    riscvCalleeBank = -1;
    // A cold call site still forces the whole preserved bank to be saved at
    // entry, so a function whose calls run once per invocation pays one push
    // and pop per extra preserved register for almost no benefit. Both the
    // Darwin arm64 and the RISC-V paths cap the bank for that case.
    if ((useArm64Costs || (arch.riscv && RISCVColdCalleeBudget >= 0)) &&
        (useArm64Costs ? Arm64ColdCalleeBudget >= 0 : true) &&
        mf.getFrameInfo().hasCalls() && !mf.hasInlineAsm() && !mf.hasEHFunclets()) {
      double callFrequency = 0.0;
      for (const auto &bb : mf)
        for (const auto &mi : bb)
          if (mi.isCall())
            callFrequency += frequencies->getBlockFreqRelativeToEntryBlock(&bb);
      if (callFrequency < 1.0) {
        if (getenv("FLOWRA_DEBUG_BUDGET"))
          errs() << "[flow] " << mf.getName() << " callfreq=" << callFrequency
                 << " riscv=" << arch.riscv << " arm64=" << useArm64Costs << "\n";
        if (useArm64Costs)
          arm64CalleeBudget = std::min(10, Arm64ColdCalleeBudget.getValue());
        else
          riscvCalleeBank = RISCVColdCalleeBudget.getValue();
      }
    }
    preferred.clear();
    brokenHints.clear();
    hintsRecolored = 0;
    evictionCascade.clear();
    spillProducts.clear();
    arm64Deferred.clear();
    deferredSpillReplans.clear();
    nextCascade = 1;
    intervalsRequeued = 0;
    dynamicSpillCosts.clear();
    accepted = gapSplits = stableLoads = sourceReloads = 0;
    forwardedSpillReloads = removedSpillStores = restoredSpillSources = retainedSpillReloads = 0;
    reusedX86FoldedReloads = 0;
    constrainedOperandSplits = 0;
    forwardedAVRArgCopies = 0;
    propagatedLoopCopies = 0;
    rematerializedLoopCopies = 0;
    forwardedSubregCopies = 0;
    hotCompareRecolors = 0;
    hotLoopRecolors = 0;
    riscvFetchRecolors = 0;
    callConstantPieces = 0;
    conditionalCallPieces = 0;
    loopCallLiveOutPieces = 0;
    callFreeLoopPieces = 0;
    callLiveEntryPieces = 0;
    localCallAddressPieces = 0;
    hotLiveOutPieces = 0;
    sunkLoopSpillStores = 0;
    cachedLoopReloads = 0;
    deferredLoopStores = 0;
    hoistedLoopRecoveries = 0;
    sharedFrameSpillRecoveries = 0;
    rememberFrameAddressDefs(mf);
    sharedDominatedReloads = 0;
    promotedPrivateSpills = 0;
    replannedSpillGroups = replannedSpillRegions = replannedSpillReads = 0;
    replannedAddressGroups = reusedAddressRematerializations = 0;
    hoistedArm64AddressRecoveries = 0;
    advancedArm64Rematerializations = 0;
    hoistedArm64LiteralRecoveries = 0;
    reusedVersionedSpillReloads = registerSpillJoins = splitSpillJoinCalls = 0;
    hoistedHotSingleReloads = residentLoopCallRestores = 0;
    replannedVersionGroups = replannedVersionRegions = 0;
    fixedReloadRepairs = 0;
    forwardedSpillCopies = 0;
    advancedSpillReloads = 0;
    encoding = {};
    thumbEncoding = {};
    thumbNarrowPlacements = 0;
    undefInputsChanged = 0;
    x86SaveRecolors = 0;
    init(getAnalysis<VirtRegMapWrapperLegacy>().getVRM(),
         getAnalysis<LiveIntervalsWrapperPass>().getLIS(),
         getAnalysis<LiveRegMatrixWrapperLegacy>().getLRM(),
         getAnalysis<MachineRegisterClassInfoWrapperPass>().getRCI());
    if (useTargetQueue || useArm64Costs)
      LIS->getSlotIndexes()->packIndexes();
    if ((SplitX86CheckedArguments || SplitX86DeferredArguments) &&
        arch.x86)
      splitX86CheckedArguments(mf);
    const bool splitHighByte = (SplitConstrainedOperands || SplitX86HighByteOperands) &&
        splitConstrainedOperands(mf);
    if (ForwardAVRArgumentCopies && arch.avr)
      forwardAVRArgumentCopies(mf);
    const bool forwardHighByteSpills = splitHighByte && X86ForwardHighByteSpills;
    if (SplitCallConstants && arch.x86)
      splitCallConstants(mf);
    if (SplitConditionalCallSaves)
      splitConditionalCallSaves(mf);
    splitDisjointCallSaves(mf);
    splitCallEntryArgumentHomes(mf);
    splitArm64CopyCallWindows(mf);
    cutArm64ConstantCallEdges(mf);
    if (arch.x86)
      cutImmutableCallEdges(mf);
    if (PropagateLoopEntryCopies)
      propagateLoopEntryCopies(mf);
    if (rematRISCVLoopCopies)
      rematerializeRISCVLoopCopies(mf);
    if (SplitCallFreeLoopRegions || (SplitAVRCallFreePartialHomes && arch.avr) || splitRISCVCallFree)
      splitCallFreeLoopRegions(mf, splitRISCVCallFree);
    bool splitCallLoopExits = SplitLoopCallLiveOuts;
    if (arch.avr && !AVRLoopCallLiveOutFunctions.empty()) {
      static const auto selected = readFunctionChoices(AVRLoopCallLiveOutFunctions);
      splitCallLoopExits |= selected.contains(mf.getName());
    }
    if (splitCallLoopExits)
      splitLoopCallLiveOuts(mf);
    if (SplitAVRCallWindows && triple.isAVR())
      splitAVRCallWindows(mf);
    if (SplitCallLiveEntryDefs || SplitCallLiveEntryVersions)
      splitCallLiveEntryDefs(mf);
    if (SplitLocalCallLiveAddresses)
      splitLocalCallLiveAddresses(mf);
    if (SplitHotLiveOutDefs || regionalSpills)
      splitHotLiveOutDefs(mf);
    splitArm64ReturnHomeWindows(mf);
    if (ThumbGapReads && useThumbCosts && triple.isThumb())
      project_flow::ThumbLoopPressure(mf, *LIS, *VRM,
          getAnalysis<MachineLoopInfoWrapperPass>().getLI()).run(ThumbGapReads);
    VirtRegAuxInfo info(
        mf, *LIS, *VRM, getAnalysis<MachineLoopInfoWrapperPass>().getLI(),
        getAnalysis<MachineBlockFrequencyInfoWrapperPass>().getMBFI());
    weights = &info;
    splitHotLoopDefinitions(mf);
    info.calculateSpillWeightsAndHints();
    writer.reset(createInlineSpiller(
        {*LIS, getAnalysis<LiveStacksWrapperLegacy>().getLS(),
         getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree(), *frequencies},
        mf, *VRM, info, Matrix));
    loopEdges.build(mf, getAnalysis<MachineLoopInfoWrapperPass>().getLI(),
                    *LIS, *frequencies);
    computeCallSurvivalCosts();
    if (useArm64Costs)
      for (unsigned p = 1; p < TRI->getNumRegs(); ++p)
        if (StringRef(TRI->getName(p)) == "LR") {
          arm64LinkRegister = p;
          break;
        }
    residency = {};
    if (useLoopResidency())
      residency = project_flow::LoopResidency(
          mf, *LIS, *VRM, getAnalysis<LiveStacksWrapperLegacy>().getLS(),
          getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree(),
          *frequencies, *RegClassInfo, info,
          getAnalysis<AAResultsWrapperPass>().getAAResults(), LoopSourceReload,
          LoopAddressRemat, LoopLiteralRemat, LoopRetainReloads, LoopDeferAllHotSpills,
          PriceAdditionalLoopResidency, CutAtLoopBoundary, loopGroupDistance(),
          loopCapacityReserve(), LoopReloadLead, LoopOwnedResidency)
                      .run(getAnalysis<MachineLoopInfoWrapperPass>().getLI());
    buildGapPlan(mf);
    collectLoopCarryCosts();
    collectArm64LoopPointerCosts();

    std::map<unsigned, std::vector<Candidate>> classes;
    for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
      Register reg = Register::index2VirtReg(i);
      if (MRI->reg_nodbg_empty(reg) || !LIS->hasInterval(reg))
        continue;
      auto &li = LIS->getInterval(reg);
      if (!li.empty() && li.isSpillable())
        classes[MRI->getRegClass(reg)->getID()].push_back({&li, spillCost(li), fixedPeerReadHomes(reg)});
    }
    for (auto &[id, group] : classes)
      planClass(group, TRI->getRegClass(id));
    findSharedConsumers();
    collectAVRFutureFixedHomes();
    allocatePhysRegs();
    if (useTargetQueue || useArm64Costs)
      hintsRecolored = project_flow::reconcileCopies(
          brokenHints.getArrayRef(), *VRM, *LIS, *Matrix, (*RegClassInfo), *frequencies);
    const bool changedResidence = gapSplits || stableLoads || intervalsRequeued;
    if (UseCopyCost && (!useTargetQueue || changedResidence)) {
      // Splitting and spilling can replace the copies seen by the planner.
      loopEdges.build(mf, getAnalysis<MachineLoopInfoWrapperPass>().getLI(),
                      *LIS, *frequencies);
      coalesceAssigned();
    }
    // Leaf functions with no existing frame can avoid the entire prologue, or
    // pay it only in the branch whose local pressure requires it.
    const auto *frame = mf.getSubtarget().getFrameLowering();
    bool priceRegions =
        arch.x86 && !triple.isOSWindows() &&
        mf.getFunction().getCallingConv() == CallingConv::C &&
        !mf.getFrameInfo().hasCalls() && !mf.getFrameInfo().hasStackObjects() &&
        !mf.hasInlineAsm() && !mf.hasEHFunclets() && !frame->hasFP(mf) &&
        frame->enableShrinkWrapping(mf) &&
        getAnalysis<MachineLoopInfoWrapperPass>().getLI().empty();
    if (priceRegions || (UseCopyCost && (!useTargetQueue || changedResidence)))
      releaseCalleeSaves(priceRegions);
    // A leaf can return directly through LR. Giving its alias to an
    // arithmetic temporary can force a stack save of both LR and FP.
    if (triple.isAArch64() && triple.isOSDarwin() && !mf.getFrameInfo().hasCalls() &&
        !mf.hasInlineAsm() && !mf.hasEHFunclets() && !frame->hasFP(mf))
      releaseCalleeSaves(false, true);
    if (EncodingCost && arch.x86 &&
        (!useTargetQueue || changedResidence || !brokenHints.empty() || x86SaveRecolors ||
         !getAnalysis<MachineLoopInfoWrapperPass>().getLI().empty()))
      encoding = project_flow::EncodingCosts::run(
          mf, *VRM, *LIS, *Matrix, (*RegClassInfo), *frequencies);
    if ((HotCompareEncoding || HotLoopEncoding) && !encoding.modeled &&
        arch.x86) {
      auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
      if (!loops.empty()) {
        using Mode = project_flow::EncodingCosts::HotMode;
        auto mode = HotLoopEncoding ? Mode::LoopInstructions : Mode::Compares;
        auto result = project_flow::EncodingCosts::run(
            mf, *VRM, *LIS, *Matrix, (*RegClassInfo), *frequencies, &loops, mode);
        if (HotLoopEncoding)
          hotLoopRecolors = result.recolored;
        else
          hotCompareRecolors = result.recolored;
      }
    }
    if (useThumbCosts) {
      bool priceImmediates = PriceThumbImmediateEncodings;
      unsigned minimumDepth = ThumbImmediateLoopDepth;
      if (!ThumbImmediateUnrestrictedFunctions.empty()) {
        static const auto unrestricted = readFunctionChoices(ThumbImmediateUnrestrictedFunctions);
        if (unrestricted.contains(mf.getName()))
          minimumDepth = 0;
      }
      if (!ThumbImmediateDisabledFunctions.empty()) {
        static const auto disabled = readFunctionChoices(ThumbImmediateDisabledFunctions);
        if (disabled.contains(mf.getName())) {
          minimumDepth = 0;
          priceImmediates = false;
        }
      }
      thumbEncoding = project_flow::ThumbEncodingCosts::run(
          mf, *VRM, *LIS, *Matrix, (*RegClassInfo), WeightThumbEncodings ? frequencies : nullptr,
          priceImmediates, getAnalysis<MachineLoopInfoWrapperPass>().getLI(), minimumDepth,
          ThumbLowLoopCarried);
    }
    SmallSetVector<Register, 16> deadRematInputs;
    for (auto *remat : DeadRemats)
      for (const auto &operand : remat->operands())
        if (operand.isReg() && operand.readsReg() && operand.getReg().isVirtual())
          deadRematInputs.insert(operand.getReg());
    postOptimization();
    // A dead rematerialized load may have been the last use of an address
    // operand. Its old instruction index cannot remain a live-range endpoint.
    for (Register reg : deadRematInputs) {
      if (!LIS->hasInterval(reg))
        continue;
      auto &range = LIS->getInterval(reg);
      const MCRegister home = VRM->hasPhys(reg) ? VRM->getPhys(reg) : MCRegister();
      if (home)
        Matrix->unassign(range);
      LIS->shrinkToUses(&range);
      Matrix->invalidateVirtRegs();
      if (home)
        Matrix->assign(range, home);
    }
    if (CacheMutableLoopSpills || CacheOuterLoopSpills || WriteBackLoopSpills)
      cacheMutableLoopSpills();
    if (HoistRepeatedLoopRecoveries || HoistFrameAddressRecoveries ||
        HoistX86FrameAddressRecoveries || Arm64HoistPrivateLoopReloads ||
        Arm64HoistLoopAddressRecoveries || Arm64HoistLoopLiteralRecoveries ||
        ShareFrameSpillRecoveries || ShareDominatedReloads || PromotePrivateSpills ||
        priceAddressWindows())
      hoistRepeatedLoopRecoveries();
    if (callFreeLoopPieces || forwardHighByteSpills)
      forwardSpillAliases = true;
    forwardLoopHeaderSpills();
    if (ForwardSpillStores || forwardSpillAliases ||
        (useArm64Costs && Arm64ForwardStoreRecolor) || (AVRForwardReturnReloads && triple.isAVR()))
      forwardSpillStores();
    if (RestoreStableSpillSources)
      restoreStableSpillSources();
    promoteSpillJoins();
    reuseVersionedSpillReloads();
    useCallSpillRegisters();
    reuseAddressRematerializations();
    sinkArm64ColdSpills();
    const bool combinePlainReloads = useArm64Costs || mergesPlainReloads() || forwardHighByteSpills;
    if (combinePlainReloads ||
        (ReuseX86FoldedReloads && arch.x86))
      combineSpillReloads(combinePlainReloads);
    mergeLoopHeaderStores();
    joinArm64RematerializedValues();
    advanceArm64Rematerializations();
    if (dropOverwrittenSpillStores)
      dropOverwrittenSpills();
    if ((DropDeadCFGSpills || forwardHighByteSpills) && !mf.getFunction().getSubprogram())
      eraseUnreadSpillStores();
    // Price retention after forwarding and dead stores have reduced the
    // actual number of writes to the private slot.
    if ((CacheAVRLoopSpills && triple.isAVR()) || (CacheRISCVLoopSpills && triple.isRISCV()) ||
        (CacheThumbLoopSpills && triple.isThumb()))
      cacheMutableLoopSpills(true);
    const unsigned reloadLead = useArm64Costs ? arm64ReloadLead : SpillReloadLead.getValue();
    if (reloadLead)
      advanceSpillReloads(reloadLead);
    // A moved reload may now precede the overwrite of its register source.
    if (forwardSpillAliases && advancedSpillReloads) {
      forwardSpillStores();
      if (dropOverwrittenSpillStores)
        dropOverwrittenSpills();
    }
    const unsigned priorArgumentForwards = forwardedSpillCopies;
    if (X86SinkGuardedArgumentSpills && arch.x86)
      sinkGuardedX86ArgumentSpills();
    if (arch.x86)
      shareX86ShiftedSpillLowWords();
    if (X86RegisterSpillShifts && arch.x86)
      registerX86SpillShifts();
    if (arch.x86) {
      recoverX86SpillsOnEqualityEdges();
      rematerializeX86OffsetCounter();
      unfoldX86LoopCompares();
    }
    if (X86DeferDeadExitSpillUpdates && arch.x86)
      deferX86DeadExitSpillUpdates();
    if (X86RecolorLoopReloads && arch.x86)
      hoistRepeatedLoopRecoveries(true);
    if (X86PriceLateLoopEncoding && forwardedSpillCopies > priorArgumentForwards) {
      auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
      if (!loops.empty()) {
        auto result = project_flow::EncodingCosts::run(
            mf, *VRM, *LIS, *Matrix, (*RegClassInfo), *frequencies,
            &loops, project_flow::EncodingCosts::HotMode::LoopInstructions);
        hotLoopRecolors += result.recolored;
      }
    }
    if (SinkLoopSpillStores || SinkAVRForwardedSpills || regionalSpills)
      sinkLoopSpillStores();
    if (RetainAVRSpillStoreVersions && triple.isAVR()) {
      const unsigned copies = forwardedSpillCopies;
      retainAVRSpillStoreVersions();
      if (DropDeadCFGSpills && copies != forwardedSpillCopies)
        eraseUnreadSpillStores();
    }
    if (RematerializeAVRSpillImmediates && triple.isAVR())
      rematerializeAVRSpillImmediates();
    if (ReconcileAVRLateCopies && triple.isAVR()) {
      loopEdges.build(mf, getAnalysis<MachineLoopInfoWrapperPass>().getLI(),
                      *LIS, *frequencies);
      coalesceAssigned();
      if (AVRCopyRecolorDepth)
        recolorAVRCopyNeighbors();
    }
    if (AVRForwardExitReloads && triple.isAVR())
      forwardAVRExitReloads();
    if (AVRReturnCopySearch && triple.isAVR())
      searchAVRReturnCopies();
    if (DropDeadPhysicalAVRSpillStores && triple.isAVR() && !mf.getFunction().getSubprogram())
      eraseUnreadAVRPhysicalSpillStores();
    if (riscvFetchMode &&
        mf.getSubtarget().checkFeatures("+c") && !mf.hasInlineAsm() && !mf.hasEHFunclets() &&
        !getAnalysis<MachineLoopInfoWrapperPass>().getLI().empty()) {
      const auto &loops = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
      if (RISCVAlignHotTargets)
        project_flow::RISCVFetchCosts::alignHotTargets(mf, loops, *frequencies);
      // A static fetch phase is a poor proxy for the executed path through
      // deep nests. Use the size-only placement objective in leaf kernels.
      if (RISCVCompactDepth && !mf.getFrameInfo().hasCalls() &&
          llvm::any_of(loops.getLoopsInPreorder(), [](const auto *loop) {
            return loop->getLoopDepth() >= RISCVCompactDepth;
          }))
        riscvFetchMode = 1;
      riscvFetchRecolors = project_flow::RISCVFetchCosts::run(
          mf, *VRM, *LIS, *Matrix, (*RegClassInfo), *frequencies, riscvFetchMode);
    }
    if (UndefReady && arch.x86)
      undefInputsChanged = project_flow::preferReadyUndefInputs(mf, *VRM, (*RegClassInfo));
    if (useArm64Costs && Arm64ForwardSubregCopies)
      forwardArm64SubregCopies();
    if (useArm64Costs && Arm64PairLoopSpillStores)
      pairArm64LoopSpillStores();
    if (useArm64Costs)
      coalesceArm64BridgeCopies();
    writeReport();
    weights = nullptr;
    writer.reset();
    return true;
  }
};

char FlowRA::ID = 0;
FunctionPass *createFlowRA() { return new FlowRA(); }
RegisterRegAlloc allocator("project-flow", "Interval flow register allocator",
                           createFlowRA);
RegisterPass<FlowRA> pass("project-flow-ra", "Flow register allocation", false,
                          false);
} // namespace

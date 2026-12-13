// LLVM 19 pressure scheduling of bounded, disjoint memory accesses around a
// diamond.
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Plugins/PassPlugin.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/TargetParser/Triple.h"
#include <optional>
using namespace llvm;

namespace {
cl::opt<std::string> ReportPath("flow-pressure-report", cl::Hidden,
                                cl::init(""));
struct Extent {
  const Value *Base;
  int64_t Begin, End;
};

// Use LLVM's inbounds GEP strides and known bits, with checked signed
// arithmetic. Extents are conservative, half-open byte ranges of an access.
std::optional<Extent> extent(MemoryLocation Loc, const DataLayout &DL) {
  if (!Loc.Size.hasValue() || !Loc.Size.isPrecise() || Loc.Size.isScalable())
    return std::nullopt;
  if (Loc.Size.getValue() > uint64_t(INT64_MAX))
    return std::nullopt;
  int64_t lo = 0, hi = Loc.Size.getValue();
  const Value *ptr = Loc.Ptr;
  if (ptr->getType()->getPointerAddressSpace() != 0 ||
      DL.getIndexTypeSizeInBits(ptr->getType()) != 64)
    return std::nullopt;
  while (const auto *G = dyn_cast<GEPOperator>(ptr)) {
    if (!G->isInBounds())
      return std::nullopt;
    if (G->getNumIndices() != 1 || !G->getSourceElementType()->isSized())
      return std::nullopt;
    TypeSize stride = DL.getTypeAllocSize(G->getSourceElementType());
    if (stride.isScalable() || stride.getFixedValue() > uint64_t(INT64_MAX))
      return std::nullopt;
    const Value *index = G->idx_begin()->get();
    auto *ty = dyn_cast<IntegerType>(index->getType());
    if (!ty || ty->getBitWidth() > 64)
      return std::nullopt;
    int64_t low, high;
    if (auto *c = dyn_cast<ConstantInt>(index)) {
      low = high = c->getSExtValue();
    } else {
      KnownBits bits = computeKnownBits(index, DL);
      if (!bits.isNonNegative())
        return std::nullopt;
      low = bits.getMinValue().getSExtValue();
      high = bits.getMaxValue().getSExtValue();
    }
    const int64_t scale = stride.getFixedValue();
    if (__builtin_mul_overflow(low, scale, &low) ||
        __builtin_mul_overflow(high, scale, &high) ||
        __builtin_add_overflow(lo, low, &lo) ||
        __builtin_add_overflow(hi, high, &hi))
      return std::nullopt;
    ptr = G->getPointerOperand();
  }
  return Extent{ptr, lo, hi};
}

bool disjoint(Instruction &a, Instruction &b, AAResults &aa,
              const DataLayout &dl) {
  auto x = MemoryLocation::get(&a), y = MemoryLocation::get(&b);
  if (aa.alias(x, y) == AliasResult::NoAlias)
    return true;
  auto u = extent(x, dl), v = extent(y, dl);
  return u && v && u->Base == v->Base &&
         (u->End <= v->Begin || v->End <= u->Begin);
}

bool schedule(Function &fn, AAResults &aa) {
  // Only paths executing one arm exactly once and returning through a common
  // exit are eligible. Every memory access between old and new placements is
  // checked; calls, volatile/atomic memory, and synchronization disqualify it.
  if (fn.size() != 4 ||
      Triple(fn.getParent()->getTargetTriple()).getArch() != Triple::x86_64)
    return false;
  auto &entry = fn.getEntryBlock();
  auto *br = dyn_cast<CondBrInst>(entry.getTerminator());
  if (!br)
    return false;
  auto *left = br->getSuccessor(0), *right = br->getSuccessor(1);
  if (left == right || left->getSinglePredecessor() != &entry ||
      right->getSinglePredecessor() != &entry)
    return false;
  auto *exit = left->getSingleSuccessor();
  if (!exit || exit != right->getSingleSuccessor() ||
      !isa<ReturnInst>(exit->getTerminator()) || !exit->hasNPredecessors(2))
    return false;
  const auto &dl = fn.getParent()->getDataLayout();
  SmallVector<StoreInst *> writes;
  for (auto &bb : fn)
    for (auto &i : bb) {
      if (auto *ld = dyn_cast<LoadInst>(&i)) {
        if (!ld->isSimple())
          return false;
      } else if (auto *st = dyn_cast<StoreInst>(&i)) {
        if (!st->isSimple())
          return false;
        writes.push_back(st);
      } else if (i.isEHPad() || isa<CallBase, FenceInst>(i) ||
                 i.mayReadOrWriteMemory() ||
                 (!i.isTerminator() && i.mayHaveSideEffects()))
        return false;
    }
  // Pick an equivalent store on both incoming paths. The pointer must already
  // be available in the join; keep the path-specific scalar value in a phi.
  StoreInst *sl = nullptr, *sr = nullptr;
  for (auto *a : writes)
    if (a->getParent() == left) {
      for (auto *b : writes)
        if (b->getParent() == right &&
            b->getPointerOperand() == a->getPointerOperand() &&
            b->getValueOperand()->getType() ==
                a->getValueOperand()->getType()) {
          auto *p = dyn_cast<Instruction>(a->getPointerOperand());
          if (p && p->getParent() != &entry)
            continue;
          auto safeAfter = [&](StoreInst *s) {
            for (auto *bb : {s->getParent(), exit})
              for (auto &i : *bb)
                if (i.mayReadOrWriteMemory() &&
                    (bb == exit || s->comesBefore(&i)) &&
                    !disjoint(*s, i, aa, dl))
                  return false;
            return true;
          };
          if (safeAfter(a) && safeAfter(b)) {
            sl = a;
            sr = b;
            break;
          }
        }
      if (sl)
        break;
    }
  if (!sl)
    return false;
  SmallVector<LoadInst *> candidates;
  for (auto &i : entry)
    if (auto *l = dyn_cast<LoadInst>(&i)) {
      if (!l->getType()->isIntegerTy() || l->use_empty() ||
          disjoint(*l, *sl, aa, dl))
        continue;
      bool ok = true;
      for (auto *u : l->users()) {
        auto *inst = dyn_cast<Instruction>(u);
        if (!inst || inst == sl || inst == sr || inst->getParent() == &entry ||
            isa<PHINode, ReturnInst>(inst)) {
          ok = false;
          break;
        }
      }
      if (!ok)
        continue;
      for (auto *s : writes) {
        if (s == sl || s == sr ||
            (s->getParent() == &entry && s->comesBefore(l)))
          continue;
        if (!disjoint(*l, *s, aa, dl)) {
          ok = false;
          break;
        }
      }
      if (ok)
        candidates.push_back(l);
    }
  // Compensate for retaining address and pending store value across the join.
  // This transformation addresses whole-register pressure, not isolated loads.
  if (candidates.size() <= 15)
    return false;
  auto *value = PHINode::Create(sl->getValueOperand()->getType(), 2,
                                "held.store", exit->getFirstInsertionPt());
  value->addIncoming(sl->getValueOperand(), left);
  value->addIncoming(sr->getValueOperand(), right);
  IRBuilder<> builder(exit->getTerminator());
  builder.CreateAlignedStore(value, sl->getPointerOperand(),
                             std::min(sl->getAlign(), sr->getAlign()));
  sl->eraseFromParent();
  sr->eraseFromParent();
  unsigned materializations = 0;
  for (auto *l : candidates) {
    // One read per use site. The backend can fold into a memory operand or
    // schedule neighbors together. All intervening writes were disproved.
    SmallVector<Instruction *> users;
    for (auto *u : l->users()) {
      auto *i = cast<Instruction>(u);
      if (!llvm::is_contained(users, i))
        users.push_back(i);
    }
    for (auto *u : users) {
      ++materializations;
      auto *copy = l->clone();
      copy->insertBefore(u->getIterator());
      u->replaceUsesOfWith(l, copy);
    }
    l->eraseFromParent();
  }
  if (!ReportPath.empty()) {
    std::error_code error;
    raw_fd_ostream out(ReportPath, error, sys::fs::OF_Append);
    if (error)
      report_fatal_error(Twine("flow pressure report: ") + error.message());
    out << json::Value(json::Object{{"name", fn.getName()},
                                    {"sunk_stores", 2},
                                    {"join_stores", 1},
                                    {"moved_loads", candidates.size()},
                                    {"load_sites", materializations}})
        << '\n';
  }
  return true;
}
struct Schedule : OptionalPassInfoMixin<Schedule> {
  PreservedAnalyses run(Function &f, FunctionAnalysisManager &am) {
    return schedule(f, am.getResult<AAManager>(f)) ? PreservedAnalyses::none()
                                                   : PreservedAnalyses::all();
  }
};
} // namespace
extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "flow-pressure-schedule",
          LLVM_VERSION_STRING, [](PassBuilder &pb) {
            pb.registerPipelineParsingCallback(
                [](StringRef name, FunctionPassManager &pm,
                   ArrayRef<PassBuilder::PipelineElement>) {
                  if (name != "flow-pressure-schedule")
                    return false;
                  pm.addPass(Schedule());
                  return true;
                });
          }};
}

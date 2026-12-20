//===- CheriInferInit.cpp - IR-level C/C++ init inference -----------------===//
// [LLM-generated] RC-85 (unified ABI u0.2 6.3): IR-level initialization
// inference for C/C++ modules.
//===----------------------------------------------------------------------===//
#include "llvm/Transforms/Utils/CheriInferInit.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

using namespace llvm;
using namespace llvm::memannot;

static cl::opt<bool> InferInitStats(
    "cheri-infer-init-stats",
    cl::desc("Print summary counts for cheri-infer-init"),
    cl::init(false));

namespace {

/// Canonical sorted, non-overlapping, non-adjacent half-open byte intervals
/// [Lo, Hi) with Lo < Hi.
struct RangeSet {
  SmallVector<std::pair<uint64_t, uint64_t>, 4> Rs;

  bool empty() const { return Rs.empty(); }
  bool operator==(const RangeSet &O) const { return Rs == O.Rs; }
  bool operator!=(const RangeSet &O) const { return Rs != O.Rs; }

  void clear() { Rs.clear(); }

  void add(uint64_t Lo, uint64_t Hi) {
    if (Lo >= Hi)
      return;
    Rs.push_back({Lo, Hi});
    std::sort(Rs.begin(), Rs.end());
    SmallVector<std::pair<uint64_t, uint64_t>, 4> Merged;
    for (auto [L, H] : Rs) {
      if (!Merged.empty() && L <= Merged.back().second) {
        if (H > Merged.back().second)
          Merged.back().second = H;
      } else {
        Merged.push_back({L, H});
      }
    }
    Rs = std::move(Merged);
  }

  void unionWith(const RangeSet &O) {
    for (auto [L, H] : O.Rs)
      add(L, H);
  }

  static RangeSet intersect(const RangeSet &A, const RangeSet &B) {
    RangeSet Out;
    size_t I = 0, J = 0;
    while (I < A.Rs.size() && J < B.Rs.size()) {
      uint64_t Lo = std::max(A.Rs[I].first, B.Rs[J].first);
      uint64_t Hi = std::min(A.Rs[I].second, B.Rs[J].second);
      if (Lo < Hi)
        Out.Rs.push_back({Lo, Hi});
      if (A.Rs[I].second < B.Rs[J].second)
        ++I;
      else
        ++J;
    }
    return Out;
  }

  /// Add all sub-ranges of [Lo, Hi) that are NOT covered by Covered.
  void addUncovered(uint64_t Lo, uint64_t Hi, const RangeSet &Covered) {
    if (Lo >= Hi)
      return;
    uint64_t Cur = Lo;
    for (auto [CL, CH] : Covered.Rs) {
      if (CH <= Cur)
        continue;
      if (CL >= Hi)
        break;
      if (CL > Cur)
        add(Cur, CL);
      Cur = std::max(Cur, CH);
      if (Cur >= Hi)
        return;
    }
    if (Cur < Hi)
      add(Cur, Hi);
  }

  uint64_t maxHi() const { return Rs.empty() ? 0 : Rs.back().second; }

  bool isContiguousFromZero() const {
    return Rs.size() == 1 && Rs[0].first == 0 && Rs[0].second > 0;
  }

  std::vector<InitRange> toInitRanges() const {
    std::vector<InitRange> Out;
    Out.reserve(Rs.size());
    for (auto [L, H] : Rs)
      Out.push_back({{false, L, 0}, {false, H, 0}});
    return Out;
  }
};

/// Resolve V to Base + constant non-negative byte offset, walking only
/// pointer casts and constant-offset GEPs.
static std::optional<uint64_t> constOffsetFrom(const Value *V,
                                               const Value *Base,
                                               const DataLayout &DL) {
  if (!V || !Base || !V->getType()->isPointerTy() ||
      !Base->getType()->isPointerTy())
    return std::nullopt;
  unsigned IdxBits = DL.getIndexSizeInBits(Base->getType()->getPointerAddressSpace());
  if (IdxBits == 0)
    IdxBits = 64;
  APInt Total(IdxBits, 0);
  SmallPtrSet<const Value *, 16> Seen;
  while (V && Seen.insert(V).second) {
    if (V == Base) {
      if (Total.isNegative() || Total.getActiveBits() > 64)
        return std::nullopt;
      return Total.getZExtValue();
    }
    if (const auto *BC = dyn_cast<BitCastOperator>(V)) {
      V = BC->getOperand(0);
      continue;
    }
    if (const auto *ASC = dyn_cast<AddrSpaceCastOperator>(V)) {
      V = ASC->getOperand(0);
      continue;
    }
    if (const auto *GEP = dyn_cast<GEPOperator>(V)) {
      unsigned GBits = DL.getIndexSizeInBits(GEP->getPointerAddressSpace());
      if (GBits == 0)
        GBits = 64;
      APInt GOff(GBits, 0);
      if (!GEP->accumulateConstantOffset(DL, GOff))
        return std::nullopt;
      bool Ov = false;
      Total = Total.sadd_ov(GOff.sextOrTrunc(IdxBits), Ov);
      if (Ov)
        return std::nullopt;
      V = GEP->getPointerOperand();
      continue;
    }
    return std::nullopt;
  }
  return std::nullopt;
}

/// Strip pointer casts and zero-offset GEPs.
static const Value *stripCastsAndZeroGEPs(const Value *V) {
  SmallPtrSet<const Value *, 16> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *BC = dyn_cast<BitCastOperator>(V)) {
      V = BC->getOperand(0);
      continue;
    }
    if (const auto *ASC = dyn_cast<AddrSpaceCastOperator>(V)) {
      V = ASC->getOperand(0);
      continue;
    }
    if (const auto *G = dyn_cast<GEPOperator>(V)) {
      if (G->hasAllZeroIndices()) {
        V = G->getPointerOperand();
        continue;
      }
    }
    break;
  }
  return V;
}

static bool isConstantInitializedGlobal(const Value *V) {
  V = stripCastsAndZeroGEPs(V);
  const auto *GV = dyn_cast<GlobalVariable>(V);
  if (!GV || !GV->isConstant() || !GV->hasDefinitiveInitializer())
    return false;
  return !isa<UndefValue>(GV->getInitializer());
}

static std::optional<uint64_t> callocConstBytes(const CallBase *CB) {
  const Function *Callee = CB->getCalledFunction();
  if (!Callee || !Callee->isDeclaration() || Callee->getName() != "calloc" ||
      CB->arg_size() != 2)
    return std::nullopt;
  const auto *C1 = dyn_cast<ConstantInt>(CB->getArgOperand(0));
  const auto *C2 = dyn_cast<ConstantInt>(CB->getArgOperand(1));
  if (!C1 || !C2 || C1->isNegative() || C2->isNegative())
    return std::nullopt;
  uint64_t A = C1->getZExtValue(), B = C2->getZExtValue();
  if (A == 0 || B == 0 || A > UINT64_MAX / B)
    return std::nullopt;
  return A * B;
}

static bool isFreshAllocationCall(const CallBase *CB) {
  const Function *Callee = CB->getCalledFunction();
  if (!Callee)
    return false;
  if (Callee->isDeclaration()) {
    StringRef N = Callee->getName();
    if (N == "malloc" || N == "calloc" || N == "aligned_alloc")
      return true;
  }
  if (auto IF = getInits(Callee->getAttributes().getRetAttrs());
      IF && IF->Status == FS_Proved && !IF->AtOut && !IF->When)
    return true;
  if (auto OF = getOwn(Callee->getAttributes().getRetAttrs());
      OF && OF->K == OwnFact::K_Own && OF->Status == FS_Proved && !OF->At &&
      !OF->When)
    return true;
  return false;
}

static void addChecked(RangeSet &RS, uint64_t Off, uint64_t Sz) {
  if (Sz > 0 && Off <= UINT64_MAX - Sz)
    RS.add(Off, Off + Sz);
}

static void addUncoveredChecked(RangeSet &RS, uint64_t Off, uint64_t Sz,
                                const RangeSet &Covered) {
  if (Sz > 0 && Off <= UINT64_MAX - Sz)
    RS.addUncovered(Off, Off + Sz, Covered);
}

/// Apply instruction I's must-write effect on Base to Cur.
static void applyWriteEffect(const Instruction &I, const Value *Base,
                             const DataLayout &DL, RangeSet &Cur) {
  if (const auto *SI = dyn_cast<StoreInst>(&I)) {
    const Value *Val = SI->getValueOperand();
    if (isa<UndefValue>(Val) || Val->getType()->isScalableTy())
      return;
    if (auto Off = constOffsetFrom(SI->getPointerOperand(), Base, DL)) {
      uint64_t Sz = DL.getTypeStoreSize(Val->getType()).getFixedValue();
      addChecked(Cur, *Off, Sz);
    }
    return;
  }
  if (const auto *MSI = dyn_cast<MemSetInst>(&I)) {
    if (isa<UndefValue>(MSI->getValue()))
      return;
    const auto *LenCI = dyn_cast<ConstantInt>(MSI->getLength());
    if (!LenCI || LenCI->isNegative())
      return;
    if (auto Off = constOffsetFrom(MSI->getDest(), Base, DL))
      addChecked(Cur, *Off, LenCI->getZExtValue());
    return;
  }
  if (const auto *MTI = dyn_cast<MemTransferInst>(&I)) {
    if (!isConstantInitializedGlobal(MTI->getSource()))
      return;
    const auto *LenCI = dyn_cast<ConstantInt>(MTI->getLength());
    if (!LenCI || LenCI->isNegative())
      return;
    if (auto Off = constOffsetFrom(MTI->getDest(), Base, DL))
      addChecked(Cur, *Off, LenCI->getZExtValue());
    return;
  }
  if (const auto *CB = dyn_cast<CallBase>(&I)) {
    // Lifetime end or free invalidates prior writes.
    if (CB->getIntrinsicID() == Intrinsic::lifetime_end && CB->arg_size() >= 1) {
      if (constOffsetFrom(CB->getArgOperand(0), Base, DL))
        Cur.clear();
      return;
    }
    const Function *Callee = CB->getCalledFunction();
    if (!Callee)
      return;
    if (Callee->isDeclaration() && Callee->getName() == "free" &&
        CB->arg_size() >= 1) {
      if (constOffsetFrom(CB->getArgOperand(0), Base, DL))
        Cur.clear();
      return;
    }
    // If Base itself is this allocation call, seed initial ranges.
    if (CB == Base) {
      if (auto N = callocConstBytes(CB))
        Cur.add(0, *N);
      else if (auto IF = getInits(Callee->getAttributes().getRetAttrs());
               IF && IF->Status == FS_Proved && !IF->AtOut && !IF->When) {
        for (const InitRange &R : IF->Ranges)
          if (!R.Lo.Symbolic && !R.Hi.Symbolic && R.Lo.Value < R.Hi.Value)
            Cur.add(R.Lo.Value, R.Hi.Value);
      }
    }
    // Propagate callee's proved "mem.inits" post-conditions (including org=sum).
    unsigned NumArgs = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
    for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
      auto Off = constOffsetFrom(CB->getArgOperand(Idx), Base, DL);
      if (!Off)
        continue;
      auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
      if (!IF || IF->Status != FS_Proved || IF->AtOut || IF->When)
        continue;
      for (const InitRange &R : IF->Ranges) {
        if (!R.Lo.Symbolic && !R.Hi.Symbolic && R.Lo.Value < R.Hi.Value &&
            *Off <= UINT64_MAX - R.Hi.Value)
          Cur.add(*Off + R.Lo.Value, *Off + R.Hi.Value);
      }
    }
  }
}

/// Forward must-write dataflow over reachable blocks of F for Base.
struct MustWriteResult {
  DenseMap<const BasicBlock *, RangeSet> In;
  DenseMap<const BasicBlock *, RangeSet> Out;
  SmallPtrSet<const BasicBlock *, 32> Reachable;
  RangeSet ExitMustWrite;
  bool HasReturn = false;
};

static MustWriteResult runMustWrite(const Function &F, const Value *Base,
                                    const DataLayout &DL) {
  MustWriteResult Res;
  const BasicBlock *Entry = &F.getEntryBlock();

  // Compute reachable blocks and RPO order.
  ReversePostOrderTraversal<const Function *> RPOT(&F);
  SmallVector<const BasicBlock *, 32> Order;
  for (const BasicBlock *BB : RPOT) {
    Res.Reachable.insert(BB);
    Order.push_back(BB);
  }

  SmallPtrSet<const BasicBlock *, 32> Visited;
  constexpr unsigned MaxIters = 64;
  for (unsigned Iter = 0; Iter < MaxIters; ++Iter) {
    bool Changed = false;
    for (const BasicBlock *BB : Order) {
      RangeSet NewIn;
      if (BB != Entry) {
        bool AnyPred = false;
        for (const BasicBlock *Pred : predecessors(BB)) {
          if (!Res.Reachable.count(Pred) || !Visited.count(Pred))
            continue;
          if (!AnyPred) {
            NewIn = Res.Out[Pred];
            AnyPred = true;
          } else {
            NewIn = RangeSet::intersect(NewIn, Res.Out[Pred]);
          }
        }
        if (!AnyPred)
          continue;
      }

      bool First = !Visited.count(BB);
      if (!First && NewIn == Res.In[BB])
        continue;
      Res.In[BB] = NewIn;

      RangeSet Cur = NewIn;
      for (const Instruction &I : *BB)
        applyWriteEffect(I, Base, DL, Cur);

      Visited.insert(BB);
      if (First || Cur != Res.Out[BB]) {
        Res.Out[BB] = std::move(Cur);
        Changed = true;
      }
    }
    if (!Changed)
      break;
  }

  // Intersect across all reachable normal returns.
  bool FirstRet = true;
  for (const BasicBlock *BB : Order) {
    if (!isa<ReturnInst>(BB->getTerminator()) || !Visited.count(BB))
      continue;
    Res.HasReturn = true;
    if (FirstRet) {
      Res.ExitMustWrite = Res.Out[BB];
      FirstRet = false;
    } else {
      Res.ExitMustWrite =
          RangeSet::intersect(Res.ExitMustWrite, Res.Out[BB]);
    }
  }
  return Res;
}

/// Does F write through pointer argument A (directly or via a callee whose
/// parameter has acc=w/rw or proved mem.inits)?
static bool functionWritesThrough(const Argument *A) {
  SmallVector<const Value *, 8> WL{A};
  SmallPtrSet<const Value *, 16> Seen;
  while (!WL.empty()) {
    const Value *V = WL.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    for (const Use &U : V->uses()) {
      const User *Us = U.getUser();
      if (const auto *SI = dyn_cast<StoreInst>(Us)) {
        if (SI->getPointerOperand() == V)
          return true;
        continue;
      }
      if (isa<AtomicRMWInst, AtomicCmpXchgInst>(Us))
        return true;
      if (const auto *MI = dyn_cast<MemIntrinsic>(Us)) {
        if (MI->getDest() == V)
          return true;
        continue;
      }
      if (const auto *CB = dyn_cast<CallBase>(Us)) {
        if (const Function *Callee = CB->getCalledFunction()) {
          unsigned NumArgs = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
          for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
            if (CB->getArgOperand(Idx) != V)
              continue;
            AttributeSet AS = Callee->getAttributes().getParamAttrs(Idx);
            if (auto S = getSpan(AS); S && (S->Access & 2))
              return true;
            if (auto IF = getInits(AS); IF && IF->Status == FS_Proved)
              return true;
          }
        }
        continue;
      }
      if (isa<BitCastOperator, AddrSpaceCastOperator, GEPOperator>(Us) ||
          isa<PHINode, SelectInst>(Us)) {
        WL.push_back(cast<Value>(Us));
        continue;
      }
    }
  }
  return false;
}

/// Record constant byte ranges read from A by instruction I that are not
/// already in CurWritten. Returns true if I directly dereferences A.
static bool collectReadEffect(const Instruction &I, const Argument *A,
                              const DataLayout &DL, const RangeSet &CurWritten,
                              RangeSet &ReadBeforeWrite) {
  if (const auto *LI = dyn_cast<LoadInst>(&I)) {
    if (LI->getType()->isScalableTy())
      return false;
    if (auto Off = constOffsetFrom(LI->getPointerOperand(), A, DL)) {
      uint64_t Sz = DL.getTypeStoreSize(LI->getType()).getFixedValue();
      addUncoveredChecked(ReadBeforeWrite, *Off, Sz, CurWritten);
      return true;
    }
    return false;
  }
  if (const auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
    if (RMW->getValOperand()->getType()->isScalableTy())
      return false;
    if (auto Off = constOffsetFrom(RMW->getPointerOperand(), A, DL)) {
      uint64_t Sz =
          DL.getTypeStoreSize(RMW->getValOperand()->getType()).getFixedValue();
      addUncoveredChecked(ReadBeforeWrite, *Off, Sz, CurWritten);
      return true;
    }
    return false;
  }
  if (const auto *CX = dyn_cast<AtomicCmpXchgInst>(&I)) {
    if (CX->getCompareOperand()->getType()->isScalableTy())
      return false;
    if (auto Off = constOffsetFrom(CX->getPointerOperand(), A, DL)) {
      uint64_t Sz = DL.getTypeStoreSize(CX->getCompareOperand()->getType())
                        .getFixedValue();
      addUncoveredChecked(ReadBeforeWrite, *Off, Sz, CurWritten);
      return true;
    }
    return false;
  }
  if (const auto *MTI = dyn_cast<MemTransferInst>(&I)) {
    const auto *LenCI = dyn_cast<ConstantInt>(MTI->getLength());
    if (!LenCI || LenCI->isNegative())
      return false;
    if (auto Off = constOffsetFrom(MTI->getSource(), A, DL)) {
      addUncoveredChecked(ReadBeforeWrite, *Off, LenCI->getZExtValue(),
                          CurWritten);
      return LenCI->getZExtValue() > 0;
    }
    return false;
  }
  if (const auto *CB = dyn_cast<CallBase>(&I)) {
    const Function *Callee = CB->getCalledFunction();
    if (!Callee)
      return false;
    bool Deref = false;
    unsigned NumArgs = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
    for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
      auto Off = constOffsetFrom(CB->getArgOperand(Idx), A, DL);
      if (!Off)
        continue;
      auto S = getSpan(Callee->getAttributes().getParamAttrs(Idx));
      if (!S || S->Init == SpanFact::IK_None)
        continue;
      if (S->NonNull)
        Deref = true;
      if (S->Init == SpanFact::IK_All) {
        if (S->Extent == SpanFact::EK_Const && S->N > 0 && S->ElemSize > 0 &&
            S->N <= UINT64_MAX / S->ElemSize) {
          addUncoveredChecked(ReadBeforeWrite, *Off, S->N * S->ElemSize,
                              CurWritten);
        }
      } else if (S->Init == SpanFact::IK_Ranges) {
        for (const InitRange &R : S->InitRanges) {
          if (!R.Lo.Symbolic && !R.Hi.Symbolic && R.Lo.Value < R.Hi.Value &&
              *Off <= UINT64_MAX - R.Hi.Value) {
            ReadBeforeWrite.addUncovered(*Off + R.Lo.Value, *Off + R.Hi.Value,
                                         CurWritten);
          }
        }
      }
    }
    return Deref;
  }
  return false;
}

/// If all reachable normal returns of F return the same fresh allocation call,
/// return that CallBase; otherwise nullptr.
static const CallBase *findReturnedFreshAlloc(const Function &F) {
  if (!F.getReturnType()->isPointerTy())
    return nullptr;
  ReversePostOrderTraversal<const Function *> RPOT(&F);
  const CallBase *Alloc = nullptr;
  for (const BasicBlock *BB : RPOT) {
    const auto *RI = dyn_cast<ReturnInst>(BB->getTerminator());
    if (!RI)
      continue;
    const Value *RV = stripCastsAndZeroGEPs(RI->getReturnValue());
    const auto *CB = dyn_cast_or_null<CallBase>(RV);
    if (!CB || !isFreshAllocationCall(CB))
      return nullptr;
    if (!Alloc)
      Alloc = CB;
    else if (Alloc != CB)
      return nullptr;
  }
  return Alloc;
}

struct Stats {
  unsigned ParamInits = 0;
  unsigned RetInits = 0;
  unsigned ParamSpanInit = 0;
};

static bool inferFunction(Function &F, const DataLayout &DL, Stats &St) {
  if (F.isDeclaration())
    return false;
  bool Changed = false;
  LLVMContext &Ctx = F.getContext();

  // 1 & 2: Pointer parameters (must-write mem.inits + read-before-write init=).
  for (Argument &A : F.args()) {
    if (!A.getType()->isPointerTy())
      continue;
    unsigned Idx = A.getArgNo();
    AttributeSet AS = F.getAttributes().getParamAttrs(Idx);
    bool HasInits = AS.hasAttribute(InitsAttr);
    bool HasSpan = AS.hasAttribute(SpanAttr) || getSpan(AS).has_value();
    if (HasInits && HasSpan)
      continue;

    MustWriteResult MW = runMustWrite(F, &A, DL);

    // Must-write post-condition: "mem.inits" (st=proved,org=infer).
    if (!HasInits && MW.HasReturn && !MW.ExitMustWrite.empty()) {
      InitsFact IF;
      IF.Ranges = MW.ExitMustWrite.toInitRanges();
      IF.Status = FS_Proved;
      IF.Origin = FO_Infer;
      std::string Val = printInits(IF);
      if (parseInits(Val)) {
        F.addParamAttr(Idx, Attribute::get(Ctx, InitsAttr, Val));
        ++St.ParamInits;
        Changed = true;
      }
    }

    // Read-before-write entry requirement: "mem.span" with init=
    // (st=assumed,org=infer). Never overwrite an existing span.
    if (!HasSpan) {
      RangeSet RBW;
      bool UncondDeref = false;
      const BasicBlock *Entry = &F.getEntryBlock();
      for (const BasicBlock *BB : MW.Reachable) {
        auto It = MW.In.find(BB);
        RangeSet Cur = (It != MW.In.end()) ? It->second : RangeSet{};
        for (const Instruction &I : *BB) {
          bool Deref = collectReadEffect(I, &A, DL, Cur, RBW);
          if (BB == Entry && Deref)
            UncondDeref = true;
          applyWriteEffect(I, &A, DL, Cur);
        }
      }
      if (!RBW.empty()) {
        SpanFact SF;
        SF.Extent = SpanFact::EK_Const;
        SF.N = 1;
        SF.ElemSize = RBW.maxHi();
        SF.Access = functionWritesThrough(&A) ? 3u : 1u;
        SF.NonNull = UncondDeref;
        if (RBW.isContiguousFromZero()) {
          SF.Init = SpanFact::IK_All;
        } else {
          SF.Init = SpanFact::IK_Ranges;
          SF.InitRanges = RBW.toInitRanges();
        }
        SF.Status = FS_Assumed;
        SF.Origin = FO_Infer;
        std::string Val = printSpan(SF);
        if (parseSpan(Val)) {
          F.addParamAttr(Idx, Attribute::get(Ctx, SpanAttr, Val));
          ++St.ParamSpanInit;
          Changed = true;
        }
      }
    }
  }

  // 3: Returned newly-allocated pointer ("mem.inits", st=proved,org=infer).
  if (!F.getAttributes().getRetAttrs().hasAttribute(InitsAttr)) {
    if (const CallBase *Alloc = findReturnedFreshAlloc(F)) {
      MustWriteResult MW = runMustWrite(F, Alloc, DL);
      if (MW.HasReturn && !MW.ExitMustWrite.empty()) {
        InitsFact IF;
        IF.Ranges = MW.ExitMustWrite.toInitRanges();
        IF.Status = FS_Proved;
        IF.Origin = FO_Infer;
        std::string Val = printInits(IF);
        if (parseInits(Val)) {
          F.addRetAttr(Attribute::get(Ctx, InitsAttr, Val));
          ++St.RetInits;
          Changed = true;
        }
      }
    }
  }

  return Changed;
}

} // namespace

PreservedAnalyses CheriInferInitPass::run(Module &M, ModuleAnalysisManager &) {
  const DataLayout &DL = M.getDataLayout();
  Stats St;
  bool AnyChanged = false;

  // Bounded fixed-point over functions so intra-module callees propagate
  // inferred mem.inits and init= requirements to callers in the same module.
  constexpr unsigned MaxRounds = 4;
  for (unsigned Round = 0; Round < MaxRounds; ++Round) {
    bool RoundChanged = false;
    for (Function &F : M) {
      if (inferFunction(F, DL, St)) {
        RoundChanged = true;
        AnyChanged = true;
      }
    }
    if (!RoundChanged)
      break;
  }

  if (InferInitStats) {
    errs() << "cheri-infer-init: param-inits=" << St.ParamInits
           << " ret-inits=" << St.RetInits
           << " param-span-init=" << St.ParamSpanInit << "\n";
  }

  if (!AnyChanged)
    return PreservedAnalyses::all();
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

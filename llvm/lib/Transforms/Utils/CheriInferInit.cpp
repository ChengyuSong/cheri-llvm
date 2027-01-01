//===- CheriInferInit.cpp - IR-level C/C++ init inference -----------------===//
// [LLM-generated] RC-85 / RC-88 (unified ABI u0.2 6.3): IR-level initialization
// inference for C/C++ modules.
//===----------------------------------------------------------------------===//
#include "llvm/Transforms/Utils/CheriInferInit.h"
#include "llvm/Transforms/Utils/CheriInferBoundsChecks.h"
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

static cl::opt<bool> InferInitDelegatedReport(
    "cheri-infer-init-delegated-report",
    cl::desc("Print per-object delegated-init analysis for cheri-infer-init"),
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

  bool covers(uint64_t Lo, uint64_t Hi) const {
    if (Lo >= Hi)
      return true;
    for (auto [CL, CH] : Rs) {
      if (CL <= Lo && CH >= Hi)
        return true;
    }
    return false;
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

/// Symbolic prefix range [0, a<ArgIdx> * Scale) with Scale > 0.
struct SymPrefix {
  unsigned ArgIdx = 0;
  uint64_t Scale = 0;

  bool operator==(const SymPrefix &O) const {
    return ArgIdx == O.ArgIdx && Scale == O.Scale;
  }
  bool operator!=(const SymPrefix &O) const { return !(*this == O); }
};

/// Combined must-write abstract state: constant byte intervals plus an
/// optional symbolic prefix [0, a<ArgIdx> * Scale).
struct WriteState {
  RangeSet Const;
  std::optional<SymPrefix> Sym;
  /// Some credited bytes came from an assumed external library contract
  /// (st=assumed,org=spec) rather than from proved IR facts.
  bool UsesSpec = false;

  bool empty() const { return Const.empty() && !Sym.has_value(); }
  bool operator==(const WriteState &O) const {
    return Const == O.Const && Sym == O.Sym && UsesSpec == O.UsesSpec;
  }
  bool operator!=(const WriteState &O) const { return !(*this == O); }

  void clear() {
    Const.clear();
    Sym.reset();
    UsesSpec = false;
  }

  void addSym(unsigned ArgIdx, uint64_t Scale) {
    if (Scale == 0)
      return;
    if (!Sym) {
      Sym = SymPrefix{ArgIdx, Scale};
    } else if (Sym->ArgIdx == ArgIdx && Scale > Sym->Scale) {
      Sym->Scale = Scale;
    }
  }

  static WriteState intersect(const WriteState &A, const WriteState &B) {
    WriteState Out;
    Out.Const = RangeSet::intersect(A.Const, B.Const);
    if (A.Sym && B.Sym && A.Sym->ArgIdx == B.Sym->ArgIdx)
      Out.Sym = SymPrefix{A.Sym->ArgIdx, std::min(A.Sym->Scale, B.Sym->Scale)};
    Out.UsesSpec = A.UsesSpec || B.UsesSpec;
    return Out;
  }

  std::vector<InitRange> toInitRanges() const {
    std::vector<InitRange> Out;
    if (Sym && Sym->Scale > 0) {
      Out.push_back({{false, 0, 0}, {true, Sym->ArgIdx, Sym->Scale}});
      return Out;
    }
    return Const.toInitRanges();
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
  unsigned IdxBits =
      DL.getIndexSizeInBits(Base->getType()->getPointerAddressSpace());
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

/// Resolve V to (AllocaInst, constant non-negative byte offset), if possible.
static std::optional<std::pair<const AllocaInst *, uint64_t>>
constOffsetFromAlloca(const Value *V, const DataLayout &DL) {
  if (!V || !V->getType()->isPointerTy())
    return std::nullopt;
  unsigned IdxBits =
      DL.getIndexSizeInBits(V->getType()->getPointerAddressSpace());
  if (IdxBits == 0)
    IdxBits = 64;
  APInt Total(IdxBits, 0);
  SmallPtrSet<const Value *, 16> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *AI = dyn_cast<AllocaInst>(V)) {
      if (Total.isNegative() || Total.getActiveBits() > 64)
        return std::nullopt;
      return std::make_pair(AI, Total.getZExtValue());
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

/// Match V as ArgK * Scale (Scale >= 1) where ArgK is an integer Argument
/// of F, walking only zext, shl by constant, and mul by positive constant.
static std::optional<SymPrefix> matchSymLen(const Value *V, const Function &F,
                                            unsigned Depth = 0) {
  if (!V || Depth > 6)
    return std::nullopt;
  if (const auto *A = dyn_cast<Argument>(V)) {
    if (A->getParent() == &F && A->getType()->isIntegerTy())
      return SymPrefix{A->getArgNo(), 1};
    return std::nullopt;
  }
  if (const auto *ZE = dyn_cast<ZExtInst>(V))
    return matchSymLen(ZE->getOperand(0), F, Depth + 1);
  if (const auto *BO = dyn_cast<BinaryOperator>(V)) {
    if (BO->getOpcode() == Instruction::Shl) {
      if (const auto *CI = dyn_cast<ConstantInt>(BO->getOperand(1))) {
        if (!CI->isNegative() && CI->getZExtValue() < 63) {
          uint64_t Factor = uint64_t(1) << CI->getZExtValue();
          if (auto Inner = matchSymLen(BO->getOperand(0), F, Depth + 1)) {
            if (Inner->Scale <= UINT64_MAX / Factor)
              return SymPrefix{Inner->ArgIdx, Inner->Scale * Factor};
          }
        }
      }
    } else if (BO->getOpcode() == Instruction::Mul) {
      for (unsigned Side = 0; Side < 2; ++Side) {
        if (const auto *CI = dyn_cast<ConstantInt>(BO->getOperand(Side))) {
          if (!CI->isNegative() && !CI->isZero()) {
            uint64_t Factor = CI->getZExtValue();
            if (auto Inner =
                    matchSymLen(BO->getOperand(1 - Side), F, Depth + 1)) {
              if (Inner->Scale <= UINT64_MAX / Factor)
                return SymPrefix{Inner->ArgIdx, Inner->Scale * Factor};
            }
          }
        }
      }
    }
  }
  return std::nullopt;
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

static std::optional<SymPrefix> callocSymBytes(const CallBase *CB,
                                               const Function &F) {
  const Function *Callee = CB->getCalledFunction();
  if (!Callee || !Callee->isDeclaration() || Callee->getName() != "calloc" ||
      CB->arg_size() != 2)
    return std::nullopt;
  for (unsigned Side = 0; Side < 2; ++Side) {
    const auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(Side));
    if (!CI || CI->isNegative() || CI->isZero())
      continue;
    uint64_t Factor = CI->getZExtValue();
    if (auto Sym = matchSymLen(CB->getArgOperand(1 - Side), F)) {
      if (Sym->Scale <= UINT64_MAX / Factor)
        return SymPrefix{Sym->ArgIdx, Sym->Scale * Factor};
    }
  }
  return std::nullopt;
}

static bool isNonNullCppNewName(StringRef N) {
  return N == "_Znwm" || N == "_Znam" || N == "_ZnwmSt11align_val_t" ||
         N == "_ZnamSt11align_val_t";
}

static bool isCreditableInits(const InitsFact &IF, const Function *Callee);

static bool isFreshAllocationCall(const CallBase *CB) {
  const Function *Callee = CB->getCalledFunction();
  if (!Callee)
    return false;
  if (Callee->isDeclaration()) {
    StringRef N = Callee->getName();
    if (N == "malloc" || N == "calloc" || N == "aligned_alloc" ||
        isNonNullCppNewName(N))
      return true;
  }
  if (auto IF = getInits(Callee->getAttributes().getRetAttrs());
      IF && isCreditableInits(*IF, Callee) && !IF->AtOut &&
      (!IF->When || (IF->When->W == OwnFact::Cond::W_Ret && !IF->When->Eq &&
                     IF->When->Val == 0)))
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

/// Forward must-write dataflow over reachable blocks of F for Base.
struct MustWriteResult {
  DenseMap<const BasicBlock *, WriteState> In;
  DenseMap<const BasicBlock *, WriteState> Out;
  SmallPtrSet<const BasicBlock *, 32> Reachable;
  WriteState ExitMustWrite;
  bool HasReturn = false;
};

using AllocaMWCache = DenseMap<const AllocaInst *, MustWriteResult>;

static MustWriteResult runMustWrite(const Function &F, const Value *Base,
                                    const DataLayout &DL,
                                    AllocaMWCache *AllocCache = nullptr,
                                    const Value *AssumeNonNull = nullptr);

/// Strictly IR-only non-null check (never reads clang nonnull/dereferenceable
/// attributes): allocas, non-extern-weak globals, C++ non-null operator new,
/// and the currently assumed non-null parameter AssumeNonNull.
static bool isKnownNonNull(const Value *V, const Value *AssumeNonNull,
                           const DataLayout &DL) {
  if (!V)
    return false;
  if (AssumeNonNull && stripCastsAndZeroGEPs(V) == AssumeNonNull)
    return true;
  if (auto AOff = constOffsetFromAlloca(V, DL)) {
    const AllocaInst *AI = AOff->first;
    if (AOff->second == 0)
      return true;
    if (!AI->isArrayAllocation() && !AI->getAllocatedType()->isScalableTy()) {
      uint64_t Sz = DL.getTypeAllocSize(AI->getAllocatedType()).getFixedValue();
      if (AOff->second < Sz)
        return true;
    }
    return false;
  }
  const Value *Base = stripCastsAndZeroGEPs(V);
  if (const auto *GV = dyn_cast<GlobalValue>(Base))
    return !GV->hasExternalWeakLinkage();
  if (const auto *CB = dyn_cast<CallBase>(Base)) {
    if (const Function *Callee = CB->getCalledFunction()) {
      if (Callee->isDeclaration() && isNonNullCppNewName(Callee->getName()))
        return true;
    }
  }
  return false;
}

static bool calleeWhenNonNullHolds(const InitsFact &IF, const CallBase *CB,
                                   const Value *AssumeNonNull,
                                   const DataLayout &DL) {
  if (!IF.WhenNonNullArg)
    return true;
  unsigned K = *IF.WhenNonNullArg;
  return K < CB->arg_size() &&
         isKnownNonNull(CB->getArgOperand(K), AssumeNonNull, DL);
}

/// True if edge Pred -> Succ is proved dead under AssumeNonNull != null.
static bool isPrunedNullEdge(const BasicBlock *Pred, const BasicBlock *Succ,
                             const Value *AssumeNonNull) {
  if (!AssumeNonNull)
    return false;
  const auto *BI = dyn_cast<CondBrInst>(Pred->getTerminator());
  if (!BI)
    return false;
  bool IsTrue = (BI->getSuccessor(0) == Succ);
  bool IsFalse = (BI->getSuccessor(1) == Succ);
  if (IsTrue == IsFalse)
    return false;
  const auto *IC = dyn_cast<ICmpInst>(BI->getCondition());
  if (!IC || !IC->isEquality())
    return false;
  ICmpInst::Predicate P =
      IsTrue ? IC->getPredicate() : IC->getInversePredicate();
  if (P != ICmpInst::ICMP_EQ)
    return false;
  const Value *Op0 = IC->getOperand(0);
  const Value *Op1 = IC->getOperand(1);
  if (isa<ConstantPointerNull>(Op1) &&
      stripCastsAndZeroGEPs(Op0) == AssumeNonNull)
    return true;
  if (isa<ConstantPointerNull>(Op0) &&
      stripCastsAndZeroGEPs(Op1) == AssumeNonNull)
    return true;
  return false;
}


/// A callee "mem.inits" may be credited when it is proved from IR, or when it
/// is an assumed external library contract (st=assumed,org=spec) attached to a
/// declaration by applyExternalInitSpecs. Other assumed facts are not credited.
static bool isCreditableInits(const InitsFact &IF, const Function *Callee) {
  if (IF.Status == FS_Proved)
    return true;
  return IF.Status == FS_Assumed && IF.Origin == FO_Spec && Callee &&
         Callee->isDeclaration();
}

/// Apply a proved callee InitsFact (at offset Off from Base) to Cur.
static void applyCalleeInits(const InitsFact &IF, const CallBase *CB,
                             const Function &CallerF, uint64_t Off,
                             WriteState &Cur) {
  for (const InitRange &R : IF.Ranges) {
    if (!R.Lo.Symbolic && !R.Hi.Symbolic && R.Lo.Value < R.Hi.Value &&
        Off <= UINT64_MAX - R.Hi.Value) {
      Cur.Const.add(Off + R.Lo.Value, Off + R.Hi.Value);
    } else if (Off == 0 && !R.Lo.Symbolic && R.Lo.Value == 0 &&
               R.Hi.Symbolic && R.Hi.ElemSize > 0 &&
               R.Hi.Value < CB->arg_size()) {
      const Value *LenArg = CB->getArgOperand(R.Hi.Value);
      if (const auto *CI = dyn_cast<ConstantInt>(LenArg)) {
        if (!CI->isNegative() && CI->getZExtValue() > 0 &&
            CI->getZExtValue() <= UINT64_MAX / R.Hi.ElemSize)
          Cur.Const.add(0, CI->getZExtValue() * R.Hi.ElemSize);
      } else if (auto Sym = matchSymLen(LenArg, CallerF)) {
        if (Sym->Scale <= UINT64_MAX / R.Hi.ElemSize)
          Cur.addSym(Sym->ArgIdx, Sym->Scale * R.Hi.ElemSize);
      }
    }
  }
}

/// Apply instruction I's must-write effect on Base to Cur.
static void applyWriteEffect(const Instruction &I, const Value *Base,
                             const Function &F, const DataLayout &DL,
                             WriteState &Cur,
                             AllocaMWCache *AllocCache = nullptr,
                             const Value *AssumeNonNull = nullptr) {
  if (const auto *SI = dyn_cast<StoreInst>(&I)) {
    const Value *Val = SI->getValueOperand();
    if (isa<UndefValue>(Val) || Val->getType()->isScalableTy())
      return;
    if (auto Off = constOffsetFrom(SI->getPointerOperand(), Base, DL)) {
      uint64_t Sz = DL.getTypeStoreSize(Val->getType()).getFixedValue();
      addChecked(Cur.Const, *Off, Sz);
    }
    return;
  }
  if (const auto *MSI = dyn_cast<MemSetInst>(&I)) {
    if (isa<UndefValue>(MSI->getValue()))
      return;
    if (auto Off = constOffsetFrom(MSI->getDest(), Base, DL)) {
      if (const auto *LenCI = dyn_cast<ConstantInt>(MSI->getLength())) {
        if (!LenCI->isNegative())
          addChecked(Cur.Const, *Off, LenCI->getZExtValue());
      } else if (*Off == 0) {
        if (auto Sym = matchSymLen(MSI->getLength(), F))
          Cur.addSym(Sym->ArgIdx, Sym->Scale);
      }
    }
    return;
  }
  if (const auto *MTI = dyn_cast<MemTransferInst>(&I)) {
    auto DstOff = constOffsetFrom(MTI->getDest(), Base, DL);
    if (!DstOff)
      return;
    bool SrcConstGlobal = isConstantInitializedGlobal(MTI->getSource());
    if (const auto *LenCI = dyn_cast<ConstantInt>(MTI->getLength())) {
      if (LenCI->isNegative())
        return;
      uint64_t Len = LenCI->getZExtValue();
      if (SrcConstGlobal) {
        addChecked(Cur.Const, *DstOff, Len);
        return;
      }
      // Also allow memcpy/memmove from an initialized local alloca.
      if (AllocCache && Len > 0) {
        if (auto SrcA = constOffsetFromAlloca(MTI->getSource(), DL)) {
          const AllocaInst *AI = SrcA->first;
          uint64_t SrcOff = SrcA->second;
          if (AI != Base && SrcOff <= UINT64_MAX - Len) {
            auto It = AllocCache->find(AI);
            if (It == AllocCache->end()) {
              It = AllocCache
                       ->try_emplace(AI, runMustWrite(F, AI, DL, nullptr))
                       .first;
            }
            const MustWriteResult &AMW = It->second;
            auto BBIt = AMW.In.find(I.getParent());
            if (BBIt != AMW.In.end()) {
              WriteState ACur = BBIt->second;
              for (const Instruction &J : *I.getParent()) {
                if (&J == &I)
                  break;
                applyWriteEffect(J, AI, F, DL, ACur, nullptr);
              }
              if (ACur.Const.covers(SrcOff, SrcOff + Len))
                addChecked(Cur.Const, *DstOff, Len);
            }
          }
        }
      }
    } else if (*DstOff == 0 && SrcConstGlobal) {
      if (auto Sym = matchSymLen(MTI->getLength(), F))
        Cur.addSym(Sym->ArgIdx, Sym->Scale);
    }
    return;
  }
  if (const auto *CB = dyn_cast<CallBase>(&I)) {
    // Lifetime end or free invalidates prior writes.
    if (CB->getIntrinsicID() == Intrinsic::lifetime_end &&
        CB->arg_size() >= 1) {
      if (constOffsetFrom(CB->getArgOperand(0), Base, DL))
        Cur.clear();
      return;
    }
    // llvm.va_start writes the whole va_list object (one pointer on this
    // target). This is the intrinsic's IR semantics, not a library contract.
    if (CB->getIntrinsicID() == Intrinsic::vastart && CB->arg_size() >= 1) {
      if (auto Off = constOffsetFrom(CB->getArgOperand(0), Base, DL)) {
        Type *PT = CB->getArgOperand(0)->getType();
        addChecked(Cur.Const, *Off, DL.getPointerSize(PT->getPointerAddressSpace()));
      }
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
      if (auto N = callocConstBytes(CB)) {
        Cur.Const.add(0, *N);
      } else if (auto Sym = callocSymBytes(CB, F)) {
        Cur.addSym(Sym->ArgIdx, Sym->Scale);
      } else if (auto IF = getInits(Callee->getAttributes().getRetAttrs());
                 IF && isCreditableInits(*IF, Callee) && !IF->AtOut &&
                 (!IF->When || (IF->When->W == OwnFact::Cond::W_Ret &&
                                !IF->When->Eq && IF->When->Val == 0))) {
        applyCalleeInits(*IF, CB, F, 0, Cur);
        if (IF->Origin == FO_Spec)
          Cur.UsesSpec = true;
      }
    }
    // For InvokeInst, defer callee mem.inits to the normal destination edge
    // so unwinding paths do not inherit normal-return post-conditions.
    if (isa<InvokeInst>(CB))
      return;
    // Propagate callee's unconditional (or satisfied non-null-arg) proved
    // "mem.inits" post-conditions.
    unsigned NumArgs = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
    for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
      auto Off = constOffsetFrom(CB->getArgOperand(Idx), Base, DL);
      if (!Off)
        continue;
      auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
      if (!IF || !isCreditableInits(*IF, Callee) || IF->AtOut || IF->When)
        continue;
      if (!calleeWhenNonNullHolds(*IF, CB, AssumeNonNull, DL))
        continue;
      applyCalleeInits(*IF, CB, F, *Off, Cur);
      if (IF->Origin == FO_Spec)
        Cur.UsesSpec = true;
    }
  }
}

/// Check whether Ret <P> CVal mathematically implies Cond (ret == V or != V).
static bool predImpliesCond(ICmpInst::Predicate P, int64_t CVal,
                            const OwnFact::Cond &Cond) {
  if (Cond.Eq) {
    if (P == ICmpInst::ICMP_EQ && CVal == Cond.Val)
      return true;
    if (P == ICmpInst::ICMP_ULE && CVal == 0 && Cond.Val == 0)
      return true;
    if (Cond.Bits == 1 && P == ICmpInst::ICMP_NE &&
        (CVal == 0 || CVal == 1) && (Cond.Val == 0 || Cond.Val == 1) &&
        CVal != Cond.Val)
      return true;
    return false;
  }
  // Need Ret != Cond.Val.
  switch (P) {
  case ICmpInst::ICMP_NE:
    return CVal == Cond.Val;
  case ICmpInst::ICMP_EQ:
    return CVal != Cond.Val;
  case ICmpInst::ICMP_SGT:
    return CVal >= Cond.Val;
  case ICmpInst::ICMP_SGE:
    return CVal > Cond.Val;
  case ICmpInst::ICMP_SLT:
    return CVal <= Cond.Val;
  case ICmpInst::ICMP_SLE:
    return CVal < Cond.Val;
  case ICmpInst::ICMP_UGT:
    return Cond.Val == 0;
  case ICmpInst::ICMP_UGE:
    return Cond.Val == 0 && CVal > 0;
  default:
    return false;
  }
}

/// Strip sign/zero extensions around a CallBase for return-value comparison.
static const CallBase *unwrapRetCall(const Value *V) {
  if (const auto *CB = dyn_cast<CallBase>(V))
    return CB;
  if (const auto *SE = dyn_cast<SExtInst>(V))
    return dyn_cast<CallBase>(SE->getOperand(0));
  if (const auto *ZE = dyn_cast<ZExtInst>(V))
    return dyn_cast<CallBase>(ZE->getOperand(0));
  return nullptr;
}

/// Peel boolean AND/OR (including select-form logical AND/OR) into implied
/// atomic (CondVal, WantTrue) facts.
static void collectImpliedBoolFacts(
    const Value *V, bool WantTrue,
    SmallVectorImpl<std::pair<const Value *, bool>> &Out, unsigned Depth = 0) {
  if (!V || Depth > 4)
    return;
  if (const auto *SI = dyn_cast<SelectInst>(V)) {
    const auto *TC = dyn_cast<ConstantInt>(SI->getTrueValue());
    const auto *FC = dyn_cast<ConstantInt>(SI->getFalseValue());
    // select %a, true, %b  ===  %a || %b; when false, both %a and %b are false.
    if (!WantTrue && TC && TC->isOne()) {
      collectImpliedBoolFacts(SI->getCondition(), false, Out, Depth + 1);
      collectImpliedBoolFacts(SI->getFalseValue(), false, Out, Depth + 1);
      return;
    }
    // select %a, %b, false ===  %a && %b; when true, both %a and %b are true.
    if (WantTrue && FC && FC->isZero()) {
      collectImpliedBoolFacts(SI->getCondition(), true, Out, Depth + 1);
      collectImpliedBoolFacts(SI->getTrueValue(), true, Out, Depth + 1);
      return;
    }
    // select %a, false, %b === !%a && %b; when true, %a is false and %b is true.
    if (WantTrue && TC && TC->isZero()) {
      collectImpliedBoolFacts(SI->getCondition(), false, Out, Depth + 1);
      collectImpliedBoolFacts(SI->getFalseValue(), true, Out, Depth + 1);
      return;
    }
    // select %a, %b, true  === !%a || %b; when false, %a is true and %b is false.
    if (!WantTrue && FC && FC->isOne()) {
      collectImpliedBoolFacts(SI->getCondition(), true, Out, Depth + 1);
      collectImpliedBoolFacts(SI->getTrueValue(), false, Out, Depth + 1);
      return;
    }
  }
  if (const auto *BO = dyn_cast<BinaryOperator>(V)) {
    if (WantTrue && BO->getOpcode() == Instruction::And) {
      collectImpliedBoolFacts(BO->getOperand(0), true, Out, Depth + 1);
      collectImpliedBoolFacts(BO->getOperand(1), true, Out, Depth + 1);
      return;
    }
    if (!WantTrue && BO->getOpcode() == Instruction::Or) {
      collectImpliedBoolFacts(BO->getOperand(0), false, Out, Depth + 1);
      collectImpliedBoolFacts(BO->getOperand(1), false, Out, Depth + 1);
      return;
    }
    if (BO->getOpcode() == Instruction::Xor) {
      if (const auto *CI = dyn_cast<ConstantInt>(BO->getOperand(1));
          CI && CI->isOne()) {
        collectImpliedBoolFacts(BO->getOperand(0), !WantTrue, Out, Depth + 1);
        return;
      }
      if (const auto *CI = dyn_cast<ConstantInt>(BO->getOperand(0));
          CI && CI->isOne()) {
        collectImpliedBoolFacts(BO->getOperand(1), !WantTrue, Out, Depth + 1);
        return;
      }
    }
  }
  Out.push_back({V, WantTrue});
}

/// Apply edge-specific callee mem.inits effects on Pred -> Succ:
///   1. InvokeInst normal destination edge (unguarded or non-null-arg guarded).
///   2. SwitchInst unique case on a CallBase return value.
///   3. CondBrInst on an icmp / i1 call / boolean combination guarding when=ret.
static void applyEdgeCalleeWhen(const BasicBlock *Pred, const BasicBlock *Succ,
                                const Value *Base, const Function &F,
                                const DataLayout &DL, WriteState &EdgeState,
                                const Value *AssumeNonNull = nullptr) {
  const Instruction *Term = Pred->getTerminator();

  // 1. InvokeInst normal edge.
  if (const auto *II = dyn_cast<InvokeInst>(Term)) {
    if (II->getNormalDest() == Succ) {
      if (const Function *Callee = II->getCalledFunction()) {
        unsigned NumArgs =
            std::min<unsigned>(II->arg_size(), Callee->arg_size());
        for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
          auto Off = constOffsetFrom(II->getArgOperand(Idx), Base, DL);
          if (!Off)
            continue;
          auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
          if (!IF || !isCreditableInits(*IF, Callee) || IF->AtOut || IF->When)
            continue;
          if (!calleeWhenNonNullHolds(*IF, II, AssumeNonNull, DL))
            continue;
          applyCalleeInits(*IF, II, F, *Off, EdgeState);
          if (IF->Origin == FO_Spec)
            EdgeState.UsesSpec = true;
        }
      }
    }
    return;
  }

  auto tryApplyCallPred = [&](const CallBase *CB, ICmpInst::Predicate P,
                              int64_t CVal) {
    const Function *Callee = CB->getCalledFunction();
    if (!Callee)
      return;
    unsigned NumArgs = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
    for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
      auto Off = constOffsetFrom(CB->getArgOperand(Idx), Base, DL);
      if (!Off)
        continue;
      auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
      if (!IF || !isCreditableInits(*IF, Callee) || IF->AtOut || !IF->When)
        continue;
      if (IF->When->W != OwnFact::Cond::W_Ret)
        continue;
      if (!calleeWhenNonNullHolds(*IF, CB, AssumeNonNull, DL))
        continue;
      if (predImpliesCond(P, CVal, *IF->When)) {
        applyCalleeInits(*IF, CB, F, *Off, EdgeState);
        if (IF->Origin == FO_Spec)
          EdgeState.UsesSpec = true;
      }
    }
  };

  // 2. SwitchInst on a CallBase return value.
  if (const auto *SW = dyn_cast<SwitchInst>(Term)) {
    if (const CallBase *CB = unwrapRetCall(SW->getCondition())) {
      if (SW->getDefaultDest() != Succ) {
        std::optional<int64_t> UniqueVal;
        bool Multiple = false;
        for (const auto &Case : SW->cases()) {
          if (Case.getCaseSuccessor() != Succ)
            continue;
          const ConstantInt *CI = Case.getCaseValue();
          if (CI->getBitWidth() > 64) {
            Multiple = true;
            break;
          }
          int64_t V = CI->getSExtValue();
          if (UniqueVal && *UniqueVal != V) {
            Multiple = true;
            break;
          }
          UniqueVal = V;
        }
        if (UniqueVal && !Multiple)
          tryApplyCallPred(CB, ICmpInst::ICMP_EQ, *UniqueVal);
      }
    }
    return;
  }

  // 3. CondBrInst.
  const auto *BI = dyn_cast<CondBrInst>(Term);
  if (!BI)
    return;
  bool IsTrue = (BI->getSuccessor(0) == Succ);
  bool IsFalse = (BI->getSuccessor(1) == Succ);
  if (IsTrue == IsFalse)
    return;

  SmallVector<std::pair<const Value *, bool>, 4> Facts;
  collectImpliedBoolFacts(BI->getCondition(), IsTrue, Facts);
  for (auto [FV, WantTrue] : Facts) {
    // Direct i1 CallBase return: br i1 %call, ...
    if (const auto *CB = dyn_cast<CallBase>(FV)) {
      if (CB->getType()->isIntegerTy(1))
        tryApplyCallPred(CB, ICmpInst::ICMP_EQ, WantTrue ? 1 : 0);
      continue;
    }
    const auto *IC = dyn_cast<ICmpInst>(FV);
    if (!IC)
      continue;
    ICmpInst::Predicate P =
        WantTrue ? IC->getPredicate() : IC->getInversePredicate();
    for (unsigned Side = 0; Side < 2; ++Side) {
      const CallBase *CB = unwrapRetCall(IC->getOperand(Side));
      if (!CB)
        continue;
      const Value *Other = IC->getOperand(1 - Side);
      ICmpInst::Predicate NormP =
          (Side == 0) ? P : ICmpInst::getSwappedPredicate(P);
      if (const auto *CI = dyn_cast<ConstantInt>(Other)) {
        if (CI->getBitWidth() <= 64) {
          tryApplyCallPred(CB, NormP, CI->getSExtValue());
          break;
        }
      } else if (isa<ConstantPointerNull>(Other)) {
        tryApplyCallPred(CB, NormP, 0);
        break;
      }
    }
  }
}

/// Detect simple single-block canonical counted initialization loops:
///   for (i = 0; i < N; i++) Base[i] = non_undef;
/// Returns map from LoopExitBB -> SymPrefix [0, aK * ESZ) guaranteed on exit.
static DenseMap<const BasicBlock *, SymPrefix>
detectSimpleInitLoops(const Function &F, const Value *Base,
                      const DataLayout &DL) {
  DenseMap<const BasicBlock *, SymPrefix> ExitSyms;
  for (const BasicBlock &BB : F) {
    const auto *BI = dyn_cast<CondBrInst>(BB.getTerminator());
    if (!BI)
      continue;
    const BasicBlock *ExitBB = nullptr;
    bool ExitOnTrue = false;
    if (BI->getSuccessor(0) == &BB && BI->getSuccessor(1) != &BB) {
      ExitBB = BI->getSuccessor(1);
      ExitOnTrue = false;
    } else if (BI->getSuccessor(1) == &BB && BI->getSuccessor(0) != &BB) {
      ExitBB = BI->getSuccessor(0);
      ExitOnTrue = true;
    } else {
      continue;
    }
    const BasicBlock *Pre = nullptr;
    unsigned NumNonSelf = 0;
    for (const BasicBlock *P : predecessors(&BB)) {
      if (P == &BB)
        continue;
      Pre = P;
      ++NumNonSelf;
    }
    if (NumNonSelf != 1 || !Pre)
      continue;

    const auto *IC = dyn_cast<ICmpInst>(BI->getCondition());
    if (!IC)
      continue;
    ICmpInst::Predicate ExitPred =
        ExitOnTrue ? IC->getPredicate() : IC->getInversePredicate();
    if (ExitPred != ICmpInst::ICMP_EQ && ExitPred != ICmpInst::ICMP_UGE &&
        ExitPred != ICmpInst::ICMP_SGE)
      continue;

    const PHINode *IV = nullptr;
    const Value *TripCount = nullptr;
    for (const PHINode &PN : BB.phis()) {
      if (!PN.getType()->isIntegerTy() || PN.getNumIncomingValues() != 2)
        continue;
      const auto *StartCI =
          dyn_cast<ConstantInt>(PN.getIncomingValueForBlock(Pre));
      if (!StartCI || !StartCI->isZero())
        continue;
      const Value *StepV = PN.getIncomingValueForBlock(&BB);
      const auto *Add = dyn_cast<BinaryOperator>(StepV);
      if (!Add || Add->getOpcode() != Instruction::Add)
        continue;
      bool IsInc1 = (Add->getOperand(0) == &PN &&
                     isa<ConstantInt>(Add->getOperand(1)) &&
                     cast<ConstantInt>(Add->getOperand(1))->isOne()) ||
                    (Add->getOperand(1) == &PN &&
                     isa<ConstantInt>(Add->getOperand(0)) &&
                     cast<ConstantInt>(Add->getOperand(0))->isOne());
      if (!IsInc1)
        continue;
      if (IC->getOperand(0) == Add) {
        IV = &PN;
        TripCount = IC->getOperand(1);
        break;
      }
      if (IC->getOperand(1) == Add) {
        IV = &PN;
        TripCount = IC->getOperand(0);
        break;
      }
    }
    if (!IV || !TripCount)
      continue;
    auto SymN = matchSymLen(TripCount, F);
    if (!SymN)
      continue;

    uint64_t ElemSz = 0;
    for (const Instruction &I : BB) {
      const auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || isa<UndefValue>(SI->getValueOperand()) ||
          SI->getValueOperand()->getType()->isScalableTy())
        continue;
      uint64_t Sz =
          DL.getTypeStoreSize(SI->getValueOperand()->getType()).getFixedValue();
      if (Sz == 0)
        continue;
      const auto *GEP = dyn_cast<GEPOperator>(SI->getPointerOperand());
      if (!GEP || stripCastsAndZeroGEPs(GEP->getPointerOperand()) != Base)
        continue;
      if (GEP->getNumIndices() == 1) {
        const Value *IdxV = GEP->getOperand(1);
        uint64_t GEPESz =
            DL.getTypeAllocSize(GEP->getSourceElementType()).getFixedValue();
        if (IdxV == IV && GEPESz == Sz) {
          ElemSz = Sz;
          break;
        }
        if (GEPESz == 1) {
          if (const auto *BO = dyn_cast<BinaryOperator>(IdxV)) {
            if (BO->getOpcode() == Instruction::Mul &&
                ((BO->getOperand(0) == IV &&
                  isa<ConstantInt>(BO->getOperand(1)) &&
                  cast<ConstantInt>(BO->getOperand(1))->getZExtValue() == Sz) ||
                 (BO->getOperand(1) == IV &&
                  isa<ConstantInt>(BO->getOperand(0)) &&
                  cast<ConstantInt>(BO->getOperand(0))->getZExtValue() == Sz))) {
              ElemSz = Sz;
              break;
            }
            if (BO->getOpcode() == Instruction::Shl &&
                BO->getOperand(0) == IV &&
                isa<ConstantInt>(BO->getOperand(1))) {
              uint64_t Sh = cast<ConstantInt>(BO->getOperand(1))->getZExtValue();
              if (Sh < 63 && (uint64_t(1) << Sh) == Sz) {
                ElemSz = Sz;
                break;
              }
            }
          }
        }
      }
    }
    if (ElemSz == 0 || SymN->Scale > UINT64_MAX / ElemSz)
      continue;
    SymPrefix LoopSym{SymN->ArgIdx, SymN->Scale * ElemSz};

    bool AllExitPredsOk = true;
    for (const BasicBlock *EP : predecessors(ExitBB)) {
      if (EP == &BB)
        continue;
      const auto *EBI = dyn_cast<CondBrInst>(EP->getTerminator());
      if (!EBI) {
        AllExitPredsOk = false;
        break;
      }
      const auto *EIC = dyn_cast<ICmpInst>(EBI->getCondition());
      if (!EIC) {
        AllExitPredsOk = false;
        break;
      }
      bool OnTrue = (EBI->getSuccessor(0) == ExitBB);
      ICmpInst::Predicate EP_P =
          OnTrue ? EIC->getPredicate() : EIC->getInversePredicate();
      bool ChecksZero = false;
      for (unsigned Side = 0; Side < 2; ++Side) {
        const Value *Op = EIC->getOperand(Side);
        const auto *CI = dyn_cast<ConstantInt>(EIC->getOperand(1 - Side));
        if (!CI || !CI->isZero())
          continue;
        auto OpSym = matchSymLen(Op, F);
        if (!OpSym || OpSym->ArgIdx != SymN->ArgIdx)
          continue;
        if (EP_P == ICmpInst::ICMP_EQ ||
            (Side == 0 && EP_P == ICmpInst::ICMP_ULE) ||
            (Side == 1 && EP_P == ICmpInst::ICMP_UGE))
          ChecksZero = true;
      }
      if (!ChecksZero) {
        AllExitPredsOk = false;
        break;
      }
    }
    if (AllExitPredsOk)
      ExitSyms[ExitBB] = LoopSym;
  }
  return ExitSyms;
}

static MustWriteResult runMustWrite(const Function &F, const Value *Base,
                                    const DataLayout &DL,
                                    AllocaMWCache *AllocCache,
                                    const Value *AssumeNonNull) {
  MustWriteResult Res;
  const BasicBlock *Entry = &F.getEntryBlock();

  // Compute reachable blocks (respecting AssumeNonNull edge pruning) and RPO.
  if (!AssumeNonNull) {
    ReversePostOrderTraversal<const Function *> RPOT(&F);
    for (const BasicBlock *BB : RPOT)
      Res.Reachable.insert(BB);
  } else {
    SmallVector<const BasicBlock *, 32> WL;
    Res.Reachable.insert(Entry);
    WL.push_back(Entry);
    while (!WL.empty()) {
      const BasicBlock *BB = WL.pop_back_val();
      for (const BasicBlock *Succ : successors(BB)) {
        if (isPrunedNullEdge(BB, Succ, AssumeNonNull))
          continue;
        if (Res.Reachable.insert(Succ).second)
          WL.push_back(Succ);
      }
    }
  }
  ReversePostOrderTraversal<const Function *> RPOT(&F);
  SmallVector<const BasicBlock *, 32> Order;
  for (const BasicBlock *BB : RPOT) {
    if (Res.Reachable.count(BB))
      Order.push_back(BB);
  }

  DenseMap<const BasicBlock *, SymPrefix> LoopExitSyms =
      detectSimpleInitLoops(F, Base, DL);

  SmallPtrSet<const BasicBlock *, 32> Visited;
  constexpr unsigned MaxIters = 64;
  for (unsigned Iter = 0; Iter < MaxIters; ++Iter) {
    bool Changed = false;
    for (const BasicBlock *BB : Order) {
      WriteState NewIn;
      if (BB != Entry) {
        bool AnyPred = false;
        for (const BasicBlock *Pred : predecessors(BB)) {
          if (!Res.Reachable.count(Pred) || !Visited.count(Pred) ||
              isPrunedNullEdge(Pred, BB, AssumeNonNull))
            continue;
          WriteState EdgeSt = Res.Out[Pred];
          applyEdgeCalleeWhen(Pred, BB, Base, F, DL, EdgeSt, AssumeNonNull);
          if (!AnyPred) {
            NewIn = std::move(EdgeSt);
            AnyPred = true;
          } else {
            NewIn = WriteState::intersect(NewIn, EdgeSt);
          }
        }
        if (!AnyPred)
          continue;
      }

      if (auto LIt = LoopExitSyms.find(BB); LIt != LoopExitSyms.end())
        NewIn.addSym(LIt->second.ArgIdx, LIt->second.Scale);

      bool First = !Visited.count(BB);
      if (!First && NewIn == Res.In[BB])
        continue;
      Res.In[BB] = NewIn;

      WriteState Cur = NewIn;
      for (const Instruction &I : *BB)
        applyWriteEffect(I, Base, F, DL, Cur, AllocCache, AssumeNonNull);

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
          WriteState::intersect(Res.ExitMustWrite, Res.Out[BB]);
    }
  }
  return Res;
}

/// A single return path into a ReturnInst, with the value returned and the
/// must-write state along that path.
struct RetEdge {
  const BasicBlock *SrcBB = nullptr;
  const BasicBlock *RetBB = nullptr;
  const Value *RetVal = nullptr;
  WriteState State;
};

static void collectReturnEdges(const Function &F, const Value *Base,
                               const DataLayout &DL,
                               const MustWriteResult &MW,
                               AllocaMWCache *AllocCache,
                               SmallVectorImpl<RetEdge> &Edges,
                               const Value *AssumeNonNull = nullptr) {
  for (const BasicBlock *BB : MW.Reachable) {
    const auto *RI = dyn_cast<ReturnInst>(BB->getTerminator());
    if (!RI)
      continue;
    const Value *RV = RI->getReturnValue();
    if (!RV) {
      auto It = MW.Out.find(BB);
      Edges.push_back(
          {BB, BB, nullptr, It != MW.Out.end() ? It->second : WriteState{}});
      continue;
    }
    if (const auto *PN = dyn_cast<PHINode>(RV); PN && PN->getParent() == BB) {
      for (unsigned I = 0, E = PN->getNumIncomingValues(); I < E; ++I) {
        const BasicBlock *Pred = PN->getIncomingBlock(I);
        if (!MW.Reachable.count(Pred) ||
            isPrunedNullEdge(Pred, BB, AssumeNonNull))
          continue;
        auto PIt = MW.Out.find(Pred);
        WriteState St = (PIt != MW.Out.end()) ? PIt->second : WriteState{};
        applyEdgeCalleeWhen(Pred, BB, Base, F, DL, St, AssumeNonNull);
        for (const Instruction &Inst : *BB)
          applyWriteEffect(Inst, Base, F, DL, St, AllocCache, AssumeNonNull);
        Edges.push_back({Pred, BB, PN->getIncomingValue(I), std::move(St)});
      }
      continue;
    }
    auto It = MW.Out.find(BB);
    Edges.push_back(
        {BB, BB, RV, It != MW.Out.end() ? It->second : WriteState{}});
  }
}

/// Soundly classify whether RetVal on edge SrcBB -> RetBB can be zero and/or
/// non-zero. Whenever uncertain, both flags stay true.
static void classifyRetEdge(const RetEdge &E, bool &CanBeZero,
                            bool &CanBeNonZero) {
  CanBeZero = true;
  CanBeNonZero = true;
  const Value *V = E.RetVal;
  if (!V)
    return;
  if (const auto *CI = dyn_cast<ConstantInt>(V)) {
    CanBeZero = CI->isZero();
    CanBeNonZero = !CI->isZero();
    return;
  }
  if (isa<ConstantPointerNull>(V)) {
    CanBeZero = true;
    CanBeNonZero = false;
    return;
  }
  const Value *BaseV = stripCastsAndZeroGEPs(V);
  if (isa<GlobalValue>(BaseV) || isa<AllocaInst>(BaseV)) {
    CanBeZero = false;
    CanBeNonZero = true;
    return;
  }
  if (const auto *CB = dyn_cast<CallBase>(BaseV)) {
    if (const Function *Callee = CB->getCalledFunction()) {
      if (Callee->isDeclaration() && isNonNullCppNewName(Callee->getName())) {
        CanBeZero = false;
        CanBeNonZero = true;
        return;
      }
    }
  }
  auto refineFromBranch = [&](const BasicBlock *From, const BasicBlock *To) {
    const auto *BI = dyn_cast<CondBrInst>(From->getTerminator());
    if (!BI)
      return;
    bool OnTrue = (BI->getSuccessor(0) == To);
    bool OnFalse = (BI->getSuccessor(1) == To);
    if (OnTrue == OnFalse)
      return;
    const auto *IC = dyn_cast<ICmpInst>(BI->getCondition());
    if (!IC)
      return;
    ICmpInst::Predicate P =
        OnTrue ? IC->getPredicate() : IC->getInversePredicate();
    for (unsigned Side = 0; Side < 2; ++Side) {
      if (IC->getOperand(Side) != V)
        continue;
      const Value *Other = IC->getOperand(1 - Side);
      bool IsZero =
          isa<ConstantPointerNull>(Other) ||
          (isa<ConstantInt>(Other) && cast<ConstantInt>(Other)->isZero());
      if (!IsZero)
        continue;
      if (P == ICmpInst::ICMP_EQ)
        CanBeNonZero = false;
      else if (P == ICmpInst::ICMP_NE ||
               (Side == 0 && (P == ICmpInst::ICMP_SGT ||
                              P == ICmpInst::ICMP_SLT ||
                              P == ICmpInst::ICMP_UGT)) ||
               (Side == 1 && (P == ICmpInst::ICMP_SLT ||
                              P == ICmpInst::ICMP_SGT ||
                              P == ICmpInst::ICMP_ULT)))
        CanBeZero = false;
    }
  };
  if (E.SrcBB != E.RetBB)
    refineFromBranch(E.SrcBB, E.RetBB);
  if (const BasicBlock *Pred = E.SrcBB->getSinglePredecessor())
    refineFromBranch(Pred, E.SrcBB);
}

/// Allowed return-value bitwidth for when=ret:iN==V / when=ret:iN!=V
/// (matching MemAnnot's parseOwnCond: 8, 16, 32, 64, 128).
static std::optional<unsigned> condReturnBits(const Function &F,
                                              const DataLayout &DL) {
  Type *RT = F.getReturnType();
  unsigned Bits = 0;
  if (auto *IT = dyn_cast<IntegerType>(RT))
    Bits = IT->getBitWidth();
  else if (RT->isPointerTy())
    Bits = DL.getPointerSizeInBits(RT->getPointerAddressSpace());
  if (Bits == 1 || Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64 ||
      Bits == 128)
    return Bits;
  return std::nullopt;
}

/// Try to infer a conditional-on-success mem.inits with when=ret:iN==0 or
/// when=ret:iN!=0 (or direct callee when= forwarding) when unconditional
/// must-write is empty.
/// Soundly classify whether RetVal on edge SrcBB -> RetBB can be -1 and/or
/// non-(-1). Whenever uncertain, both flags stay true.
static void classifyRetEdgeNeg1(const RetEdge &E, bool &CanBeNeg1,
                                bool &CanBeNotNeg1) {
  CanBeNeg1 = true;
  CanBeNotNeg1 = true;
  const Value *V = E.RetVal;
  if (!V)
    return;
  if (const auto *CI = dyn_cast<ConstantInt>(V)) {
    if (CI->getBitWidth() <= 64) {
      bool IsN1 = (CI->getSExtValue() == -1);
      CanBeNeg1 = IsN1;
      CanBeNotNeg1 = !IsN1;
    }
    return;
  }
  auto refineFromBranch = [&](const BasicBlock *From, const BasicBlock *To) {
    const auto *BI = dyn_cast<CondBrInst>(From->getTerminator());
    if (!BI)
      return;
    bool OnTrue = (BI->getSuccessor(0) == To);
    bool OnFalse = (BI->getSuccessor(1) == To);
    if (OnTrue == OnFalse)
      return;
    const auto *IC = dyn_cast<ICmpInst>(BI->getCondition());
    if (!IC)
      return;
    ICmpInst::Predicate P =
        OnTrue ? IC->getPredicate() : IC->getInversePredicate();
    for (unsigned Side = 0; Side < 2; ++Side) {
      if (IC->getOperand(Side) != V)
        continue;
      const auto *CI = dyn_cast<ConstantInt>(IC->getOperand(1 - Side));
      if (!CI || CI->getBitWidth() > 64)
        continue;
      int64_t CV = CI->getSExtValue();
      ICmpInst::Predicate NP =
          (Side == 0) ? P : ICmpInst::getSwappedPredicate(P);
      if (NP == ICmpInst::ICMP_EQ && CV == -1)
        CanBeNotNeg1 = false;
      else if (predImpliesCond(
                   NP, CV,
                   OwnFact::Cond{OwnFact::Cond::W_Ret, 0, 32, false, -1}))
        CanBeNeg1 = false;
    }
  };
  if (E.SrcBB != E.RetBB)
    refineFromBranch(E.SrcBB, E.RetBB);
  if (const BasicBlock *Pred = E.SrcBB->getSinglePredecessor())
    refineFromBranch(Pred, E.SrcBB);
}

static std::optional<InitsFact>
inferGuardedParamInits(const Function &F, const Argument *A,
                       const DataLayout &DL, const MustWriteResult &MW,
                       AllocaMWCache *AllocCache,
                       const Value *AssumeNonNull = nullptr) {
  auto Bits = condReturnBits(F, DL);
  if (!Bits)
    return std::nullopt;

  SmallVector<RetEdge, 8> Edges;
  collectReturnEdges(F, A, DL, MW, AllocCache, Edges, AssumeNonNull);
  if (Edges.empty())
    return std::nullopt;

  // Direct tail/return wrapper forwarding of a callee's when=ret:iN==V/!=V.
  if (Edges.size() == 1) {
    if (const auto *CB = dyn_cast_or_null<CallBase>(Edges[0].RetVal)) {
      if (const Function *Callee = CB->getCalledFunction()) {
        if (Callee->getReturnType() == F.getReturnType()) {
          unsigned NumArgs =
              std::min<unsigned>(CB->arg_size(), Callee->arg_size());
          for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
            auto Off = constOffsetFrom(CB->getArgOperand(Idx), A, DL);
            if (!Off)
              continue;
            auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
            if (!IF || !isCreditableInits(*IF, Callee) || IF->AtOut || !IF->When ||
                IF->When->W != OwnFact::Cond::W_Ret ||
                IF->When->Bits != *Bits)
              continue;
            if (!calleeWhenNonNullHolds(*IF, CB, AssumeNonNull, DL))
              continue;
            WriteState St = Edges[0].State;
            applyCalleeInits(*IF, CB, F, *Off, St);
            if (IF->Origin == FO_Spec)
              St.UsesSpec = true;
            if (!St.empty()) {
              InitsFact Out;
              Out.Ranges = St.toInitRanges();
              Out.When = IF->When;
              Out.Status = St.UsesSpec ? FS_Assumed : FS_Proved;
              Out.Origin = St.UsesSpec ? FO_Spec : FO_Infer;
              return Out;
            }
          }
        }
      }
    }
  }

  // Partition return edges by ret == 0 vs ret != 0.
  auto tryGuard = [&](bool GuardEqZero) -> std::optional<InitsFact> {
    bool AnyMatch = false, AnyExcluded = false;
    WriteState Inter;
    for (const RetEdge &E : Edges) {
      bool CanZero = true, CanNonZero = true;
      classifyRetEdge(E, CanZero, CanNonZero);
      bool Matches = GuardEqZero ? CanZero : CanNonZero;
      if (!Matches) {
        AnyExcluded = true;
        continue;
      }
      WriteState St = E.State;
      if (const auto *CB = dyn_cast_or_null<CallBase>(E.RetVal)) {
        if (const Function *Callee = CB->getCalledFunction()) {
          unsigned NumArgs =
              std::min<unsigned>(CB->arg_size(), Callee->arg_size());
          for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
            auto Off = constOffsetFrom(CB->getArgOperand(Idx), A, DL);
            if (!Off)
              continue;
            auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
            if (IF && isCreditableInits(*IF, Callee) && !IF->AtOut && IF->When &&
                IF->When->W == OwnFact::Cond::W_Ret &&
                IF->When->Bits == *Bits &&
                calleeWhenNonNullHolds(*IF, CB, AssumeNonNull, DL) &&
                ((IF->When->Val == 0 && IF->When->Eq == GuardEqZero) ||
                 (GuardEqZero && !IF->When->Eq && IF->When->Val == -1)))
              {
                applyCalleeInits(*IF, CB, F, *Off, St);
                if (IF->Origin == FO_Spec)
                  St.UsesSpec = true;
              }
          }
        }
      }
      if (!AnyMatch) {
        Inter = std::move(St);
        AnyMatch = true;
      } else {
        Inter = WriteState::intersect(Inter, St);
      }
    }
    if (!AnyMatch || !AnyExcluded || Inter.empty())
      return std::nullopt;
    InitsFact Out;
    Out.Ranges = Inter.toInitRanges();
    Out.When = OwnFact::Cond{OwnFact::Cond::W_Ret, 0, *Bits, GuardEqZero, 0};
    Out.Status = Inter.UsesSpec ? FS_Assumed : FS_Proved;
    Out.Origin = Inter.UsesSpec ? FO_Spec : FO_Infer;
    return Out;
  };

  if (F.getReturnType()->isPointerTy())
    return tryGuard(/*GuardEqZero=*/false);

  // Also try POSIX error-return guard when=ret:iN!=-1 for integer returns
  // (Bits >= 8). Prefer !=-1 over ==0 when it proves at least the same ranges,
  // because !=-1 discharges callers checking !=-1, <0, >=0, and ==0.
  auto tryGuardNotNeg1 = [&]() -> std::optional<InitsFact> {
    if (*Bits < 8)
      return std::nullopt;
    bool AnyMatch = false, AnyExcluded = false;
    WriteState Inter;
    for (const RetEdge &E : Edges) {
      bool CanN1 = true, CanNotN1 = true;
      classifyRetEdgeNeg1(E, CanN1, CanNotN1);
      if (!CanNotN1) {
        AnyExcluded = true;
        continue;
      }
      WriteState St = E.State;
      if (const auto *CB = dyn_cast_or_null<CallBase>(E.RetVal)) {
        if (const Function *Callee = CB->getCalledFunction()) {
          unsigned NumArgs =
              std::min<unsigned>(CB->arg_size(), Callee->arg_size());
          for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
            auto Off = constOffsetFrom(CB->getArgOperand(Idx), A, DL);
            if (!Off)
              continue;
            auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
            if (IF && isCreditableInits(*IF, Callee) && !IF->AtOut && IF->When &&
                IF->When->W == OwnFact::Cond::W_Ret &&
                IF->When->Bits == *Bits && !IF->When->Eq &&
                IF->When->Val == -1 &&
                calleeWhenNonNullHolds(*IF, CB, AssumeNonNull, DL))
              {
                applyCalleeInits(*IF, CB, F, *Off, St);
                if (IF->Origin == FO_Spec)
                  St.UsesSpec = true;
              }
          }
        }
      }
      if (!AnyMatch) {
        Inter = std::move(St);
        AnyMatch = true;
      } else {
        Inter = WriteState::intersect(Inter, St);
      }
    }
    if (!AnyMatch || !AnyExcluded || Inter.empty())
      return std::nullopt;
    InitsFact Out;
    Out.Ranges = Inter.toInitRanges();
    Out.When = OwnFact::Cond{OwnFact::Cond::W_Ret, 0, *Bits, /*Eq=*/false, -1};
    Out.Status = Inter.UsesSpec ? FS_Assumed : FS_Proved;
    Out.Origin = Inter.UsesSpec ? FO_Spec : FO_Infer;
    return Out;
  };

  auto G0 = tryGuard(/*GuardEqZero=*/true);
  auto GN1 = tryGuardNotNeg1();
  if (GN1 && (!G0 || GN1->Ranges.size() >= G0->Ranges.size()))
    return GN1;
  if (G0)
    return G0;
  return tryGuard(/*GuardEqZero=*/false);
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
          unsigned NumArgs =
              std::min<unsigned>(CB->arg_size(), Callee->arg_size());
          for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
            if (CB->getArgOperand(Idx) != V)
              continue;
            AttributeSet AS = Callee->getAttributes().getParamAttrs(Idx);
            if (auto S = getSpan(AS); S && (S->Access & 2))
              return true;
            if (auto IF = getInits(AS); IF && isCreditableInits(*IF, Callee))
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

/// Collect all pointer SSA values derived from A via casts, GEPs, PHIs, and
/// selects (without stepping through loads).
static void collectDerivedPointers(const Argument *A,
                                   SmallPtrSetImpl<const Value *> &Derived) {
  SmallVector<const Value *, 16> WL{A};
  while (!WL.empty()) {
    const Value *V = WL.pop_back_val();
    if (!Derived.insert(V).second)
      continue;
    for (const User *Us : V->users()) {
      if (isa<BitCastOperator, AddrSpaceCastOperator, GEPOperator, PHINode,
              SelectInst>(Us))
        WL.push_back(cast<Value>(Us));
    }
  }
}

/// True if F has any reachable read-before-write through a pointer derived from
/// A (used to attach init=all onto an existing inferred len=/rng= span).
static bool hasAnyReadBeforeWrite(const Function &F, const Argument *A,
                                  const DataLayout &DL,
                                  const MustWriteResult &MW,
                                  AllocaMWCache *AllocCache) {
  SmallPtrSet<const Value *, 32> Derived;
  collectDerivedPointers(A, Derived);

  for (const BasicBlock *BB : MW.Reachable) {
    auto It = MW.In.find(BB);
    WriteState Cur = (It != MW.In.end()) ? It->second : WriteState{};
    SmallPtrSet<const Value *, 8> LocalStoredPtrs;
    for (const Instruction &I : *BB) {
      if (const auto *LI = dyn_cast<LoadInst>(&I)) {
        const Value *P = LI->getPointerOperand();
        if (Derived.count(P) && !LI->getType()->isScalableTy()) {
          uint64_t Sz = DL.getTypeStoreSize(LI->getType()).getFixedValue();
          if (auto Off = constOffsetFrom(P, A, DL)) {
            if (!Cur.Const.covers(*Off, *Off + Sz) && !Cur.Sym)
              return true;
          } else if (!Cur.Sym && !LocalStoredPtrs.count(P)) {
            bool PreStored = false;
            if (const BasicBlock *Pred = BB->getSinglePredecessor()) {
              for (const Instruction &PI : *Pred) {
                if (const auto *PSI = dyn_cast<StoreInst>(&PI))
                  if (PSI->getPointerOperand() == P)
                    PreStored = true;
              }
            }
            if (!PreStored)
              return true;
          }
        }
      } else if (const auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
        if (Derived.count(RMW->getPointerOperand()) && !Cur.Sym)
          return true;
      } else if (const auto *CX = dyn_cast<AtomicCmpXchgInst>(&I)) {
        if (Derived.count(CX->getPointerOperand()) && !Cur.Sym)
          return true;
      } else if (const auto *MTI = dyn_cast<MemTransferInst>(&I)) {
        if (Derived.count(MTI->getSource())) {
          if (const auto *LenCI = dyn_cast<ConstantInt>(MTI->getLength())) {
            if (auto Off = constOffsetFrom(MTI->getSource(), A, DL)) {
              if (!Cur.Const.covers(*Off, *Off + LenCI->getZExtValue()) &&
                  !Cur.Sym)
                return true;
            } else if (!Cur.Sym) {
              return true;
            }
          } else if (!Cur.Sym) {
            return true;
          }
        }
      } else if (const auto *CB = dyn_cast<CallBase>(&I)) {
        if (const Function *Callee = CB->getCalledFunction()) {
          unsigned NumArgs =
              std::min<unsigned>(CB->arg_size(), Callee->arg_size());
          for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
            const Value *ArgV = CB->getArgOperand(Idx);
            if (!Derived.count(ArgV))
              continue;
            AttributeSet CAS = Callee->getAttributes().getParamAttrs(Idx);
            auto S = getSpan(CAS);
            bool CalleeReqInit = (S && S->Init != SpanFact::IK_None);
            if (!CalleeReqInit && CAS.hasAttribute(SpanAttr)) {
              Attribute At = CAS.getAttribute(SpanAttr);
              if (At.isStringAttribute()) {
                if (auto Rels = parseSpanRels(At.getValueAsString())) {
                  for (const SpanRel &R : *Rels)
                    if (R.Init != SpanFact::IK_None)
                      CalleeReqInit = true;
                }
              }
            }
            if (!CalleeReqInit)
              continue;
            if (S && S->Init == SpanFact::IK_All &&
                S->Extent == SpanFact::EK_Const && S->N > 0 && S->ElemSize > 0 &&
                S->N <= UINT64_MAX / S->ElemSize) {
              if (auto Off = constOffsetFrom(ArgV, A, DL)) {
                if (Cur.Const.covers(*Off, *Off + S->N * S->ElemSize))
                  continue;
              }
            }
            if (!Cur.Sym)
              return true;
          }
        }
      } else if (const auto *SI = dyn_cast<StoreInst>(&I)) {
        if (!isa<UndefValue>(SI->getValueOperand()) &&
            Derived.count(SI->getPointerOperand()))
          LocalStoredPtrs.insert(SI->getPointerOperand());
      }
      applyWriteEffect(I, A, F, DL, Cur, AllocCache);
    }
  }
  return false;
}

/// If V resolves to (PHI + const non-negative offset) where PHI has an
/// incoming value equal to A + BaseOff from PredBB, return (BaseOff + Off, PredBB).
static std::optional<std::pair<uint64_t, const BasicBlock *>>
constOffsetThroughLoopPhi(const Value *V, const Argument *A,
                          const DataLayout &DL) {
  if (!V || !V->getType()->isPointerTy())
    return std::nullopt;
  unsigned IdxBits =
      DL.getIndexSizeInBits(A->getType()->getPointerAddressSpace());
  if (IdxBits == 0)
    IdxBits = 64;
  APInt Total(IdxBits, 0);
  SmallPtrSet<const Value *, 16> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *PN = dyn_cast<PHINode>(V)) {
      if (Total.isNegative() || Total.getActiveBits() > 64)
        return std::nullopt;
      for (const User *Us : PN->users()) {
        if (const auto *SI = dyn_cast<StoreInst>(Us);
            SI && SI->getPointerOperand() == PN)
          return std::nullopt;
        if (isa<MemIntrinsic>(Us))
          return std::nullopt;
      }
      uint64_t Off = Total.getZExtValue();
      for (unsigned I = 0, E = PN->getNumIncomingValues(); I < E; ++I) {
        if (auto BaseOff = constOffsetFrom(PN->getIncomingValue(I), A, DL)) {
          if (*BaseOff <= UINT64_MAX - Off)
            return std::make_pair(*BaseOff + Off, PN->getIncomingBlock(I));
        }
      }
      return std::nullopt;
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

/// Record constant byte ranges read from A by instruction I that are not
/// already in CurWritten. Returns true if I directly dereferences A.
static bool collectReadEffect(const Instruction &I, const Argument *A,
                              const DataLayout &DL, const RangeSet &CurWritten,
                              const MustWriteResult &MW,
                              RangeSet &ReadBeforeWrite) {
  auto recordPtrRead = [&](const Value *Ptr, uint64_t Sz) -> bool {
    if (auto Off = constOffsetFrom(Ptr, A, DL)) {
      addUncoveredChecked(ReadBeforeWrite, *Off, Sz, CurWritten);
      return true;
    }
    if (auto PhiOff = constOffsetThroughLoopPhi(Ptr, A, DL)) {
      auto PIt = MW.Out.find(PhiOff->second);
      const RangeSet &PredCov =
          (PIt != MW.Out.end()) ? PIt->second.Const : CurWritten;
      addUncoveredChecked(ReadBeforeWrite, PhiOff->first, Sz, PredCov);
      return false;
    }
    return false;
  };

  if (const auto *LI = dyn_cast<LoadInst>(&I)) {
    if (LI->getType()->isScalableTy())
      return false;
    uint64_t Sz = DL.getTypeStoreSize(LI->getType()).getFixedValue();
    return recordPtrRead(LI->getPointerOperand(), Sz);
  }
  if (const auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
    if (RMW->getValOperand()->getType()->isScalableTy())
      return false;
    uint64_t Sz =
        DL.getTypeStoreSize(RMW->getValOperand()->getType()).getFixedValue();
    return recordPtrRead(RMW->getPointerOperand(), Sz);
  }
  if (const auto *CX = dyn_cast<AtomicCmpXchgInst>(&I)) {
    if (CX->getCompareOperand()->getType()->isScalableTy())
      return false;
    uint64_t Sz = DL.getTypeStoreSize(CX->getCompareOperand()->getType())
                      .getFixedValue();
    return recordPtrRead(CX->getPointerOperand(), Sz);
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

/// Information about a returned fresh allocation (allowing NULL error returns).
struct ReturnedAlloc {
  const CallBase *Alloc = nullptr;
  bool HasNullReturn = false;
};

/// If all non-null reachable return paths of F return the same fresh
/// allocation call, return it (along with whether any path returns NULL).
static std::optional<ReturnedAlloc> findReturnedFreshAlloc(const Function &F) {
  if (!F.getReturnType()->isPointerTy())
    return std::nullopt;
  ReversePostOrderTraversal<const Function *> RPOT(&F);
  SmallPtrSet<const BasicBlock *, 32> Reachable;
  for (const BasicBlock *BB : RPOT)
    Reachable.insert(BB);

  const CallBase *Alloc = nullptr;
  bool HasNull = false;

  auto handleVal = [&](const Value *V) -> bool {
    const Value *RV = stripCastsAndZeroGEPs(V);
    if (isa<ConstantPointerNull>(RV)) {
      HasNull = true;
      return true;
    }
    const auto *CB = dyn_cast_or_null<CallBase>(RV);
    if (!CB || !isFreshAllocationCall(CB))
      return false;
    if (const Function *Callee = CB->getCalledFunction()) {
      if (auto IF = getInits(Callee->getAttributes().getRetAttrs());
          IF && IF->When)
        HasNull = true;
    }
    if (!Alloc)
      Alloc = CB;
    else if (Alloc != CB)
      return false;
    return true;
  };

  for (const BasicBlock *BB : RPOT) {
    const auto *RI = dyn_cast<ReturnInst>(BB->getTerminator());
    if (!RI)
      continue;
    const Value *RV = RI->getReturnValue();
    if (const auto *PN = dyn_cast<PHINode>(RV); PN && PN->getParent() == BB) {
      for (unsigned I = 0, E = PN->getNumIncomingValues(); I < E; ++I) {
        if (!Reachable.count(PN->getIncomingBlock(I)))
          continue;
        if (!handleVal(PN->getIncomingValue(I)))
          return std::nullopt;
      }
    } else if (const auto *SI = dyn_cast<SelectInst>(RV)) {
      if (!handleVal(SI->getTrueValue()) || !handleVal(SI->getFalseValue()))
        return std::nullopt;
    } else {
      if (!handleVal(RV))
        return std::nullopt;
    }
  }
  if (!Alloc)
    return std::nullopt;
  return ReturnedAlloc{Alloc, HasNull};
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
  AllocaMWCache AllocCache;

  // 1 & 2: Pointer parameters (must-write mem.inits + read-before-write init=).
  for (Argument &A : F.args()) {
    if (!A.getType()->isPointerTy())
      continue;
    unsigned Idx = A.getArgNo();
    AttributeSet AS = F.getAttributes().getParamAttrs(Idx);
    bool HasInits = AS.hasAttribute(InitsAttr);
    std::optional<SpanFact> ExistingSpan = getSpan(AS);
    std::optional<std::vector<SpanRel>> ExistingRels;
    if (!ExistingSpan && AS.hasAttribute(SpanAttr)) {
      Attribute At = AS.getAttribute(SpanAttr);
      if (At.isStringAttribute())
        ExistingRels = parseSpanRels(At.getValueAsString());
    }
    bool HasSpan = AS.hasAttribute(SpanAttr) || ExistingSpan.has_value();
    bool CanAugmentSpan =
        (ExistingSpan && ExistingSpan->Origin == FO_Infer &&
         ExistingSpan->Init == SpanFact::IK_None &&
         ExistingSpan->Access != 2) ||
        (ExistingRels && !ExistingRels->empty() &&
         ExistingRels->front().Origin == FO_Infer &&
         ExistingRels->front().Init == SpanFact::IK_None &&
         ExistingRels->front().Access != 2);
    if (HasInits && HasSpan && !CanAugmentSpan)
      continue;

    MustWriteResult MW = runMustWrite(F, &A, DL, &AllocCache);

    // Must-write post-condition: "mem.inits" (st=proved,org=infer).
    if (!HasInits && MW.HasReturn) {
      std::optional<InitsFact> Emitted;
      if (!MW.ExitMustWrite.empty()) {
        InitsFact IF;
        IF.Ranges = MW.ExitMustWrite.toInitRanges();
        IF.Status = MW.ExitMustWrite.UsesSpec ? FS_Assumed : FS_Proved;
        IF.Origin = MW.ExitMustWrite.UsesSpec ? FO_Spec : FO_Infer;
        Emitted = std::move(IF);
      } else {
        Emitted = inferGuardedParamInits(F, &A, DL, MW, &AllocCache);
      }
      if (!Emitted) {
        // Try assuming A != null for optional nullable out-params
        // (e.g. if (out != NULL) *out = ... or forwarding to a callee with
        // when=argK!=0).
        bool WorthTryingNN = false;
        for (const User *U : A.users()) {
          if (const auto *IC = dyn_cast<ICmpInst>(U)) {
            if (IC->isEquality() &&
                (isa<ConstantPointerNull>(IC->getOperand(0)) ||
                 isa<ConstantPointerNull>(IC->getOperand(1)))) {
              WorthTryingNN = true;
              break;
            }
          } else if (const auto *CB = dyn_cast<CallBase>(U)) {
            if (const Function *Callee = CB->getCalledFunction()) {
              unsigned NumA =
                  std::min<unsigned>(CB->arg_size(), Callee->arg_size());
              for (unsigned CI = 0; CI < NumA; ++CI) {
                if (CB->getArgOperand(CI) == &A) {
                  if (auto CIF =
                          getInits(Callee->getAttributes().getParamAttrs(CI));
                      CIF && isCreditableInits(*CIF, Callee) && CIF->WhenNonNullArg) {
                    WorthTryingNN = true;
                    break;
                  }
                }
              }
            }
          }
          if (WorthTryingNN)
            break;
        }
        if (WorthTryingNN) {
          MustWriteResult MWNN =
              runMustWrite(F, &A, DL, &AllocCache, /*AssumeNonNull=*/&A);
          if (MWNN.HasReturn) {
            if (!MWNN.ExitMustWrite.empty()) {
              InitsFact IF;
              IF.Ranges = MWNN.ExitMustWrite.toInitRanges();
              IF.WhenNonNullArg = Idx;
              IF.Status = MWNN.ExitMustWrite.UsesSpec ? FS_Assumed : FS_Proved;
              IF.Origin = MWNN.ExitMustWrite.UsesSpec ? FO_Spec : FO_Infer;
              Emitted = std::move(IF);
            } else if (auto GNN = inferGuardedParamInits(
                           F, &A, DL, MWNN, &AllocCache,
                           /*AssumeNonNull=*/&A)) {
              GNN->WhenNonNullArg = Idx;
              Emitted = std::move(GNN);
            }
          }
        }
      }
      if (Emitted && !Emitted->Ranges.empty()) {
        std::string Val = printInits(*Emitted);
        if (parseInits(Val)) {
          F.addParamAttr(Idx, Attribute::get(Ctx, InitsAttr, Val));
          ++St.ParamInits;
          Changed = true;
        }
      }
    }

    // Read-before-write entry requirement: "mem.span" with init=
    // (st=assumed,org=infer).
    if (!HasSpan) {
      RangeSet RBW;
      bool UncondDeref = false;
      const BasicBlock *Entry = &F.getEntryBlock();
      for (const BasicBlock *BB : MW.Reachable) {
        auto It = MW.In.find(BB);
        WriteState Cur = (It != MW.In.end()) ? It->second : WriteState{};
        for (const Instruction &I : *BB) {
          bool Deref = collectReadEffect(I, &A, DL, Cur.Const, MW, RBW);
          if (BB == Entry && Deref)
            UncondDeref = true;
          applyWriteEffect(I, &A, F, DL, Cur, &AllocCache);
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
    } else if (CanAugmentSpan) {
      // Augment an existing inferred spatial mem.span (e.g. len=aK or rng=aK
      // from cheri-infer-bounds-checks) with init=all when the function reads
      // through A before writing.
      if (ExistingSpan) {
        SpanFact SF = *ExistingSpan;
        bool Updated = false;
        if (SF.Extent == SpanFact::EK_Arg || SF.Extent == SpanFact::EK_Bytes ||
            SF.Extent == SpanFact::EK_End || SF.Extent == SpanFact::EK_CStr) {
          if (hasAnyReadBeforeWrite(F, &A, DL, MW, &AllocCache)) {
            SF.Init = SpanFact::IK_All;
            Updated = true;
          }
        } else if (SF.Extent == SpanFact::EK_Const) {
          RangeSet RBW;
          for (const BasicBlock *BB : MW.Reachable) {
            auto It = MW.In.find(BB);
            WriteState Cur = (It != MW.In.end()) ? It->second : WriteState{};
            for (const Instruction &I : *BB) {
              collectReadEffect(I, &A, DL, Cur.Const, MW, RBW);
              applyWriteEffect(I, &A, F, DL, Cur, &AllocCache);
            }
          }
          if (!RBW.empty()) {
            if (RBW.isContiguousFromZero() && SF.N > 0 && SF.ElemSize > 0 &&
                SF.N <= UINT64_MAX / SF.ElemSize &&
                RBW.maxHi() >= SF.N * SF.ElemSize) {
              SF.Init = SpanFact::IK_All;
            } else {
              SF.Init = SpanFact::IK_Ranges;
              SF.InitRanges = RBW.toInitRanges();
            }
            Updated = true;
          }
        }
        if (Updated) {
          std::string Val = printSpan(SF);
          if (parseSpan(Val)) {
            F.addParamAttr(Idx, Attribute::get(Ctx, SpanAttr, Val));
            ++St.ParamSpanInit;
            Changed = true;
          }
        }
      } else if (ExistingRels) {
        auto Rels = *ExistingRels;
        if (hasAnyReadBeforeWrite(F, &A, DL, MW, &AllocCache)) {
          for (SpanRel &R : Rels)
            R.Init = SpanFact::IK_All;
          std::string Val = printSpanRels(Rels);
          if (parseSpanRels(Val)) {
            F.addParamAttr(Idx, Attribute::get(Ctx, SpanAttr, Val));
            ++St.ParamSpanInit;
            Changed = true;
          }
        }
      }
    }
  }

  // 3: Returned newly-allocated pointer ("mem.inits", st=proved,org=infer).
  if (!F.getAttributes().getRetAttrs().hasAttribute(InitsAttr)) {
    if (auto RA = findReturnedFreshAlloc(F)) {
      MustWriteResult MW = runMustWrite(F, RA->Alloc, DL, &AllocCache);
      if (MW.HasReturn) {
        std::optional<InitsFact> Emitted;
        if (!RA->HasNullReturn && !MW.ExitMustWrite.empty()) {
          InitsFact IF;
          IF.Ranges = MW.ExitMustWrite.toInitRanges();
          IF.Status = MW.ExitMustWrite.UsesSpec ? FS_Assumed : FS_Proved;
          IF.Origin = MW.ExitMustWrite.UsesSpec ? FO_Spec : FO_Infer;
          Emitted = std::move(IF);
        } else if (RA->HasNullReturn) {
          if (auto PtrBits = condReturnBits(F, DL)) {
            SmallVector<RetEdge, 8> Edges;
            collectReturnEdges(F, RA->Alloc, DL, MW, &AllocCache, Edges);
            bool AnyNonNull = false;
            WriteState Inter;
            for (const RetEdge &E : Edges) {
              if (isa<ConstantPointerNull>(stripCastsAndZeroGEPs(E.RetVal)))
                continue;
              if (!AnyNonNull) {
                Inter = E.State;
                AnyNonNull = true;
              } else {
                Inter = WriteState::intersect(Inter, E.State);
              }
            }
            if (AnyNonNull && !Inter.empty()) {
              InitsFact IF;
              IF.Ranges = Inter.toInitRanges();
              IF.When = OwnFact::Cond{OwnFact::Cond::W_Ret, 0, *PtrBits,
                                      /*Eq=*/false, 0};
              IF.Status = Inter.UsesSpec ? FS_Assumed : FS_Proved;
              IF.Origin = Inter.UsesSpec ? FO_Spec : FO_Infer;
              Emitted = std::move(IF);
            }
          }
        }
        if (Emitted && !Emitted->Ranges.empty()) {
          std::string Val = printInits(*Emitted);
          if (parseInits(Val)) {
            F.addRetAttr(Attribute::get(Ctx, InitsAttr, Val));
            ++St.RetInits;
            Changed = true;
          }
        }
      }
    }
  }

  return Changed;
}


/// Collect all pointers transitively derived from Base (via casts/GEPs/PHIs/selects).
static void collectDerivedFromValue(const Value *Base,
                                    SmallPtrSetImpl<const Value *> &Out) {
  SmallVector<const Value *, 16> WL;
  Out.insert(Base);
  WL.push_back(Base);
  while (!WL.empty()) {
    const Value *V = WL.pop_back_val();
    for (const User *U : V->users()) {
      if (isa<GetElementPtrInst>(U) || isa<BitCastInst>(U) ||
          isa<AddrSpaceCastInst>(U) || isa<PHINode>(U) ||
          isa<SelectInst>(U)) {
        if (Out.insert(U).second)
          WL.push_back(U);
      }
    }
  }
}

static bool isIgnoredIntrinsicCall(const CallBase *CB) {
  Intrinsic::ID ID = CB->getIntrinsicID();
  if (ID == Intrinsic::lifetime_start || ID == Intrinsic::lifetime_end ||
      ID == Intrinsic::assume || ID == Intrinsic::invariant_start ||
      ID == Intrinsic::invariant_end || ID == Intrinsic::dbg_declare ||
      ID == Intrinsic::dbg_value || ID == Intrinsic::dbg_assign ||
      ID == Intrinsic::dbg_label)
    return true;
  if (const Function *Callee = CB->getCalledFunction()) {
    StringRef N = Callee->getName();
    if (N.starts_with("llvm.cheri.cap.") || N == "free" ||
        N == "_ZdlPv" || N == "_ZdlPvm" || N == "_ZdaPv" || N == "_ZdaPvm")
      return true;
  }
  return false;
}

/// Check if CallBase CB's return value is tested anywhere in F by an icmp/switch.
static bool callerChecksReturnValue(const CallBase *CB) {
  if (CB->getType()->isVoidTy())
    return false;
  SmallVector<const Value *, 8> WL;
  SmallPtrSet<const Value *, 16> Vis;
  WL.push_back(CB);
  Vis.insert(CB);
  while (!WL.empty()) {
    const Value *V = WL.pop_back_val();
    for (const User *U : V->users()) {
      if (isa<ICmpInst>(U) || isa<SwitchInst>(U) || isa<CondBrInst>(U))
        return true;
      if (isa<SExtInst>(U) || isa<ZExtInst>(U) || isa<TruncInst>(U) ||
          isa<PHINode>(U) || isa<SelectInst>(U)) {
        if (Vis.insert(U).second)
          WL.push_back(U);
      }
    }
  }
  return false;
}

/// Check if a callee has a known analyzed summary (defined in M or has org=sum/type/src).
static bool isAnalyzedCallee(const Function *Callee, unsigned ArgIdx) {
  if (!Callee->isDeclaration())
    return true;
  AttributeSet AS = Callee->getAttributes().getParamAttrs(ArgIdx);
  if (auto IF = getInits(AS)) {
    if (IF->Origin == FO_Sum || IF->Origin == FO_Type || IF->Origin == FO_Src ||
        IF->Origin == FO_Infer)
      return true;
    // An assumed external library contract attached by this pass.
    if (IF->Origin == FO_Spec && IF->Status == FS_Assumed)
      return true;
  }
  if (auto SF = getSpan(AS)) {
    if (SF->Origin == FO_Sum || SF->Origin == FO_Type || SF->Origin == FO_Src ||
        SF->Origin == FO_Infer)
      return true;
  }
  if (AS.hasAttribute(SpanAttr)) {
    Attribute At = AS.getAttribute(SpanAttr);
    if (At.isStringAttribute()) {
      if (auto Rels = parseSpanRels(At.getValueAsString());
          Rels && !Rels->empty()) {
        FactOrigin O = Rels->front().Origin;
        if (O == FO_Sum || O == FO_Type || O == FO_Src || O == FO_Infer)
          return true;
      }
    }
  }
  // Check if any other arg or ret has org=sum (meaning this decl was summarized cross-TU).
  for (unsigned I = 0, E = Callee->arg_size(); I < E; ++I) {
    AttributeSet A2 = Callee->getAttributes().getParamAttrs(I);
    if (auto IF = getInits(A2); IF && IF->Origin == FO_Sum)
      return true;
    if (auto SF = getSpan(A2); SF && SF->Origin == FO_Sum)
      return true;
  }
  if (auto RF = getInits(Callee->getAttributes().getRetAttrs());
      RF && RF->Origin == FO_Sum)
    return true;
  return false;
}

/// Check whether a defined callee has an optional-nullable guard on ArgIdx (if (arg != null)).
static bool calleeHasNullCheckOnArg(const Function *Callee, unsigned ArgIdx) {
  if (Callee->isDeclaration() || ArgIdx >= Callee->arg_size())
    return false;
  const Argument *A = Callee->getArg(ArgIdx);
  for (const User *U : A->users()) {
    if (const auto *IC = dyn_cast<ICmpInst>(U)) {
      if (IC->isEquality() && (isa<ConstantPointerNull>(IC->getOperand(0)) ||
                               isa<ConstantPointerNull>(IC->getOperand(1))))
        return true;
    }
  }
  return false;
}

/// Analyze one fresh object (alloca or heap alloc) for delegated-init status.
static void reportDelegatedObject(const Function &F, const Value *Obj,
                                  StringRef Kind, uint64_t ObjSize,
                                  const DataLayout &DL,
                                  AllocaMWCache &AllocCache) {
  SmallPtrSet<const Value *, 16> Derived;
  collectDerivedFromValue(Obj, Derived);

  // Quick check: is Obj passed to at least one non-ignored call?
  bool PassedToAnyCall = false;
  for (const Value *V : Derived) {
    for (const User *U : V->users()) {
      const auto *CB = dyn_cast<CallBase>(U);
      if (!CB || CB == Obj || isIgnoredIntrinsicCall(CB))
        continue;
      if (const auto *MSI = dyn_cast<MemSetInst>(CB)) {
        if (MSI->getDest() == V)
          continue;
      }
      if (const auto *MTI = dyn_cast<MemTransferInst>(CB)) {
        if (MTI->getDest() == V)
          continue;
      }
      for (unsigned I = 0, E = CB->arg_size(); I < E; ++I) {
        if (CB->getArgOperand(I) == V) {
          PassedToAnyCall = true;
          break;
        }
      }
      if (PassedToAnyCall)
        break;
    }
    if (PassedToAnyCall)
      break;
  }
  if (!PassedToAnyCall)
    return;

  MustWriteResult MW = runMustWrite(F, Obj, DL, &AllocCache);

  // Track delegating calls (calls receiving Obj while not fully covered) and
  // whether any read/call/escape is uncovered.
  bool PassedUninitToCall = false;
  bool AnyCalleeCredited = false;
  bool AnyUncovered = false;
  bool HasEscapeBeforeInit = false;
  std::string FirstReason;
  std::string FirstCallee = "-";
  std::string FirstHasInits = "none";
  std::string FirstWhen = "none";
  unsigned FirstArgIdx = 0;
  uint64_t MaxCovered = 0;

  // Record primary delegating call (first call receiving uninit Obj).
  const CallBase *PrimaryCB = nullptr;
  unsigned PrimaryArgIdx = 0;
  bool PrimaryOffConst = false;

  auto isFullyCovered = [&](const RangeSet &RS) -> bool {
    return ObjSize > 0 && RS.covers(0, ObjSize);
  };

  // Missing-bytes accounting. For every demand that reads (or may read) bytes
  // of Obj, record the demanded bytes that are not initialized at that point.
  // Forced initialization then only has to cover the union of these missing
  // bytes, not the whole object. A demand at an unknown offset, an escape, or
  // an unmodeled call demands the whole object [0, ObjSize).
  RangeSet Missing;
  auto noteMissing = [&](const RangeSet &Cur, uint64_t Lo, uint64_t Hi) {
    if (ObjSize == 0)
      return;
    Lo = std::min(Lo, ObjSize);
    Hi = std::min(Hi, ObjSize);
    uint64_t Pos = Lo;
    for (auto [L, H] : Cur.Rs) {
      if (H <= Pos)
        continue;
      if (L >= Hi)
        break;
      if (L > Pos)
        Missing.add(Pos, std::min(L, Hi));
      Pos = std::max(Pos, H);
      if (Pos >= Hi)
        break;
    }
    if (Pos < Hi)
      Missing.add(Pos, Hi);
  };
  auto noteMissingAll = [&](const RangeSet &Cur) { noteMissing(Cur, 0, ObjSize); };

  for (const BasicBlock *BB : MW.Reachable) {
    auto It = MW.In.find(BB);
    WriteState Cur = (It != MW.In.end()) ? It->second : WriteState{};
    for (const Instruction &I : *BB) {
      if (Cur.Const.maxHi() > MaxCovered)
        MaxCovered = Cur.Const.maxHi();

      if (const auto *LI = dyn_cast<LoadInst>(&I)) {
        if (Derived.count(LI->getPointerOperand())) {
          uint64_t Sz = LI->getType()->isScalableTy()
                            ? 0
                            : DL.getTypeStoreSize(LI->getType()).getFixedValue();
          auto Off = constOffsetFrom(LI->getPointerOperand(), Obj, DL);
          bool Cov = (Off && Sz > 0) ? Cur.Const.covers(*Off, *Off + Sz)
                                     : isFullyCovered(Cur.Const);
          if (!Cov) {
            AnyUncovered = true;
            if (Off && Sz > 0)
              noteMissing(Cur.Const, *Off, *Off + Sz);
            else
              noteMissingAll(Cur.Const);
          }
        }
      } else if (const auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
        if (Derived.count(RMW->getPointerOperand())) {
          uint64_t Sz =
              DL.getTypeStoreSize(RMW->getValOperand()->getType()).getFixedValue();
          auto Off = constOffsetFrom(RMW->getPointerOperand(), Obj, DL);
          bool Cov = Off ? Cur.Const.covers(*Off, *Off + Sz)
                         : isFullyCovered(Cur.Const);
          if (!Cov) {
            AnyUncovered = true;
            if (Off)
              noteMissing(Cur.Const, *Off, *Off + Sz);
            else
              noteMissingAll(Cur.Const);
          }
        }
      } else if (const auto *CX = dyn_cast<AtomicCmpXchgInst>(&I)) {
        if (Derived.count(CX->getPointerOperand())) {
          uint64_t Sz =
              DL.getTypeStoreSize(CX->getNewValOperand()->getType()).getFixedValue();
          auto Off = constOffsetFrom(CX->getPointerOperand(), Obj, DL);
          bool Cov = Off ? Cur.Const.covers(*Off, *Off + Sz)
                         : isFullyCovered(Cur.Const);
          if (!Cov) {
            AnyUncovered = true;
            if (Off)
              noteMissing(Cur.Const, *Off, *Off + Sz);
            else
              noteMissingAll(Cur.Const);
          }
        }
      } else if (const auto *SI = dyn_cast<StoreInst>(&I)) {
        // Storing pointer to Obj into memory = escape.
        if (Derived.count(SI->getValueOperand()) && !isFullyCovered(Cur.Const)) {
          HasEscapeBeforeInit = true;
          AnyUncovered = true;
          noteMissingAll(Cur.Const);
        }
      } else if (const auto *MTI = dyn_cast<MemTransferInst>(&I)) {
        if (Derived.count(MTI->getSource())) {
          auto Off = constOffsetFrom(MTI->getSource(), Obj, DL);
          const auto *LenCI = dyn_cast<ConstantInt>(MTI->getLength());
          bool Cov = (Off && LenCI && !LenCI->isNegative())
                         ? Cur.Const.covers(*Off, *Off + LenCI->getZExtValue())
                         : isFullyCovered(Cur.Const);
          if (!Cov) {
            AnyUncovered = true;
            if (Off && LenCI && !LenCI->isNegative())
              noteMissing(Cur.Const, *Off, *Off + LenCI->getZExtValue());
            else
              noteMissingAll(Cur.Const);
          }
        }
      } else if (const auto *RI = dyn_cast<ReturnInst>(&I)) {
        if (RI->getReturnValue() && Derived.count(RI->getReturnValue())) {
          if (!isFullyCovered(Cur.Const)) {
            AnyUncovered = true;
            noteMissingAll(Cur.Const);
          }
        }
      } else if (const auto *CB = dyn_cast<CallBase>(&I)) {
        // llvm.va_start initializes its va_list argument; it is a write, not a
        // read demand.
        if (CB != Obj && !isIgnoredIntrinsicCall(CB) && !isa<MemSetInst>(CB) &&
            !isa<MemTransferInst>(CB)) {
          const Function *Callee = CB->getCalledFunction();
          for (unsigned Idx = 0, E = CB->arg_size(); Idx < E; ++Idx) {
            const Value *ArgV = CB->getArgOperand(Idx);
            if (!Derived.count(ArgV))
              continue;
            if (CB->getIntrinsicID() == Intrinsic::vastart) {
              if (!isFullyCovered(Cur.Const))
                PassedUninitToCall = true;
              continue;
            }
            auto Off = constOffsetFrom(ArgV, Obj, DL);
            if (!isFullyCovered(Cur.Const)) {
              PassedUninitToCall = true;
              if (!PrimaryCB) {
                PrimaryCB = CB;
                PrimaryArgIdx = Idx;
                PrimaryOffConst = Off.has_value();
              }
            }
            if (!Callee) {
              if (!isFullyCovered(Cur.Const)) {
                AnyUncovered = true;
                noteMissingAll(Cur.Const);
              }
              continue;
            }
            if (Callee->isVarArg() && Idx >= Callee->arg_size()) {
              if (!isFullyCovered(Cur.Const)) {
                AnyUncovered = true;
                noteMissingAll(Cur.Const);
              }
              continue;
            }
            if (Idx < Callee->arg_size() && isAnalyzedCallee(Callee, Idx)) {
              AttributeSet AS = Callee->getAttributes().getParamAttrs(Idx);
              if (auto IF = getInits(AS); IF && isCreditableInits(*IF, Callee)) {
                if (!IF->AtOut && !IF->When && Off &&
                    calleeWhenNonNullHolds(*IF, CB, nullptr, DL))
                  AnyCalleeCredited = true;
                else if (!IF->AtOut && IF->When && Off) {
                  for (const BasicBlock *RBB : MW.Reachable) {
                    auto OIt = MW.Out.find(RBB);
                    if (OIt == MW.Out.end())
                      continue;
                    for (const BasicBlock *Succ : successors(RBB)) {
                      WriteState Tmp = OIt->second;
                      applyEdgeCalleeWhen(RBB, Succ, Obj, F, DL, Tmp);
                      if (Tmp != OIt->second) {
                        AnyCalleeCredited = true;
                        break;
                      }
                    }
                    if (AnyCalleeCredited)
                      break;
                  }
                }
              }
              // Check callee's init= entry requirement.
              auto S = getSpan(AS);
              if (S && S->Init != SpanFact::IK_None) {
                bool Cov = false;
                if (S->Init == SpanFact::IK_All && S->Extent == SpanFact::EK_Const &&
                    S->N > 0 && S->ElemSize > 0 && Off) {
                  Cov = Cur.Const.covers(*Off, *Off + S->N * S->ElemSize);
                } else if (S->Init == SpanFact::IK_Ranges && Off) {
                  Cov = true;
                  for (const InitRange &R : S->InitRanges) {
                    if (R.Lo.Symbolic || R.Hi.Symbolic ||
                        !Cur.Const.covers(*Off + R.Lo.Value, *Off + R.Hi.Value)) {
                      Cov = false;
                      break;
                    }
                  }
                } else {
                  Cov = isFullyCovered(Cur.Const);
                }
                if (!Cov) {
                  AnyUncovered = true;
                  if (S->Init == SpanFact::IK_All && S->Extent == SpanFact::EK_Const &&
                      S->N > 0 && S->ElemSize > 0 && Off)
                    noteMissing(Cur.Const, *Off, *Off + S->N * S->ElemSize);
                  else if (S->Init == SpanFact::IK_Ranges && Off) {
                    for (const InitRange &R : S->InitRanges)
                      if (!R.Lo.Symbolic && !R.Hi.Symbolic)
                        noteMissing(Cur.Const, *Off + R.Lo.Value, *Off + R.Hi.Value);
                  } else
                    noteMissingAll(Cur.Const);
                }
              } else if (!S && AS.hasAttribute(SpanAttr)) {
                Attribute At = AS.getAttribute(SpanAttr);
                if (At.isStringAttribute()) {
                  if (auto Rels = parseSpanRels(At.getValueAsString())) {
                    for (const SpanRel &R : *Rels) {
                      if (R.Init != SpanFact::IK_None && !isFullyCovered(Cur.Const)) {
                        AnyUncovered = true;
                        noteMissingAll(Cur.Const);
                      }
                    }
                  }
                }
              }
            } else if (Idx < Callee->arg_size() &&
                       [&] {
                         auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
                         return IF && isCreditableInits(*IF, Callee);
                       }()) {
              // External library contract output parameter: the callee writes
              // it (the post-condition is applied on the appropriate edge) and
              // is not treated as a read of the uninitialized object.
            } else {
              // Unmodeled external or varargs callee.
              if (!isFullyCovered(Cur.Const)) {
                AnyUncovered = true;
                noteMissingAll(Cur.Const);
              }
            }
          }
        }
      } else if (!isa<GetElementPtrInst>(&I) && !isa<BitCastInst>(&I) &&
                 !isa<AddrSpaceCastInst>(&I) && !isa<PHINode>(&I) &&
                 !isa<SelectInst>(&I) && !isa<ICmpInst>(&I)) {
        for (const Value *Op : I.operands()) {
          if (Derived.count(Op) && !isFullyCovered(Cur.Const)) {
            HasEscapeBeforeInit = true;
            AnyUncovered = true;
            noteMissingAll(Cur.Const);
            break;
          }
        }
      }

      applyWriteEffect(I, Obj, F, DL, Cur, &AllocCache);
      if (Cur.Const.maxHi() > MaxCovered)
        MaxCovered = Cur.Const.maxHi();
    }
  }

  if (!PassedUninitToCall)
    return;

  // Classify PrimaryCB.
  if (PrimaryCB) {
    FirstArgIdx = PrimaryArgIdx;
    const Function *Callee = PrimaryCB->getCalledFunction();
    if (!Callee) {
      FirstCallee = "<indirect>";
      FirstReason = "indirect_call";
    } else {
      FirstCallee = Callee->getName().str();
      if (Callee->isVarArg() && PrimaryArgIdx >= Callee->arg_size()) {
        FirstReason = "varargs_call";
      } else if (PrimaryArgIdx < Callee->arg_size()) {
        AttributeSet AS = Callee->getAttributes().getParamAttrs(PrimaryArgIdx);
        auto IF = getInits(AS);
        if (IF && isCreditableInits(*IF, Callee)) {
          FirstHasInits = "proved";
          if (IF->When) {
            FirstWhen = IF->When->Eq ? "ret_eq" : "ret_ne";
            if (!AnyCalleeCredited) {
              FirstReason = callerChecksReturnValue(PrimaryCB)
                                ? "cond_ret_caller_check_unmatched"
                                : "cond_ret_caller_unchecked";
            } else {
              FirstReason = "callee_inits_partial_or_errpath";
            }
          } else if (IF->AtOut) {
            FirstReason = "callee_at_out_unconsumed";
          } else if (!PrimaryOffConst) {
            FirstReason = "caller_nonconst_gep";
          } else {
            FirstReason = AnyCalleeCredited ? "callee_inits_partial"
                                            : "callee_inits_not_consumed";
          }
        } else if (!isAnalyzedCallee(Callee, PrimaryArgIdx)) {
          FirstReason = Callee->isVarArg() ? "varargs_ext" : "external_callee";
        } else {
          // Analyzed callee (defined or cross-TU summarized) with NO mem.inits.
          if (calleeHasNullCheckOnArg(Callee, PrimaryArgIdx))
            FirstReason = "callee_missing_opt_nullable";
          else if (!Callee->isDeclaration())
            FirstReason = "callee_missing_defined";
          else
            FirstReason = "callee_missing_xtu_sum";
        }
      }
    }
  }
  if (HasEscapeBeforeInit && FirstReason.empty())
    FirstReason = "escape_before_init";

  uint64_t MissingBytes = 0;
  std::string MissingText;
  for (auto [L, H] : Missing.Rs) {
    MissingBytes += H - L;
    if (!MissingText.empty())
      MissingText += ",";
    MissingText += std::to_string(L) + ":" + std::to_string(H);
  }
  if (MissingText.empty())
    MissingText = "-";

  StringRef Status;
  if (!AnyUncovered)
    Status = AnyCalleeCredited ? "DISCHARGED_CALLEE" : "DISCHARGED_LOCAL";
  else if (ObjSize > 0 && MissingBytes > 0 && MissingBytes < ObjSize)
    Status = "PARTIAL_FORCED";
  else
    Status = "NEEDS_FORCED";
  if (Status != "NEEDS_FORCED")
    FirstReason = "ok";
  else if (HasEscapeBeforeInit)
    FirstReason += "+escape";

  errs() << "DELEG\t" << Kind << "\t" << F.getName() << "\t" << ObjSize << "\t"
         << Status << "\t" << FirstReason << "\t" << FirstCallee << "\t"
         << FirstHasInits << "\t" << FirstWhen << "\t" << FirstArgIdx << "\t"
         << MaxCovered << "\t" << MissingBytes << "\t" << MissingText
         << "\t" << (MW.ExitMustWrite.UsesSpec ? "spec" : "proved") << "\n";
}

static void reportDelegatedModule(const Module &M, const DataLayout &DL) {
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    AllocaMWCache AllocCache;
    // 1. Static-size allocas.
    for (const BasicBlock &BB : F) {
      for (const Instruction &I : BB) {
        if (const auto *AI = dyn_cast<AllocaInst>(&I)) {
          if (AI->isArrayAllocation() || AI->getAllocatedType()->isScalableTy())
            continue;
          uint64_t Sz = DL.getTypeAllocSize(AI->getAllocatedType()).getFixedValue();
          if (Sz == 0)
            continue;
          reportDelegatedObject(F, AI, "alloca", Sz, DL, AllocCache);
        } else if (const auto *CB = dyn_cast<CallBase>(&I)) {
          // 2. Fresh heap allocations (excluding calloc which is already zeroed).
          const Function *Callee = CB->getCalledFunction();
          if (!Callee)
            continue;
          StringRef N = Callee->getName();
          uint64_t Sz = 0;
          bool IsAlloc = false;
          if (N == "malloc" || isNonNullCppNewName(N)) {
            IsAlloc = true;
            if (CB->arg_size() >= 1)
              if (const auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(0)))
                if (!CI->isNegative())
                  Sz = CI->getZExtValue();
          } else if (N == "aligned_alloc") {
            IsAlloc = true;
            if (CB->arg_size() >= 2)
              if (const auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(1)))
                if (!CI->isNegative())
                  Sz = CI->getZExtValue();
          }
          if (IsAlloc)
            reportDelegatedObject(F, CB, "heap", Sz, DL, AllocCache);
        }
      }
    }
    // 3. Forwarded pointer arguments (delegation chains / wrappers).
    for (const Argument &A : F.args()) {
      if (!A.getType()->isPointerTy())
        continue;
      SmallPtrSet<const Value *, 16> Derived;
      collectDerivedFromValue(&A, Derived);
      const CallBase *FirstCB = nullptr;
      unsigned FirstIdx = 0;
      for (const BasicBlock &BB : F) {
        for (const Instruction &I : BB) {
          const auto *CB = dyn_cast<CallBase>(&I);
          if (!CB || isIgnoredIntrinsicCall(CB) || isa<MemSetInst>(CB) ||
              isa<MemTransferInst>(CB))
            continue;
          for (unsigned Idx = 0, E = CB->arg_size(); Idx < E; ++Idx) {
            if (Derived.count(CB->getArgOperand(Idx))) {
              FirstCB = CB;
              FirstIdx = Idx;
              break;
            }
          }
          if (FirstCB)
            break;
        }
        if (FirstCB)
          break;
      }
      if (!FirstCB)
        continue;
      AttributeSet CallerAS = F.getAttributes().getParamAttrs(A.getArgNo());
      bool CallerHasInits = CallerAS.hasAttribute(InitsAttr);
      auto CallerSpan = getSpan(CallerAS);
      bool CallerNeedsInit = CallerSpan && CallerSpan->Init != SpanFact::IK_None;
      const Function *Callee = FirstCB->getCalledFunction();
      std::string CalleeName = Callee ? Callee->getName().str() : "<indirect>";
      std::string CalleeInits = "none";
      std::string CalleeWhen = "none";
      if (Callee && FirstIdx < Callee->arg_size()) {
        if (auto IF = getInits(Callee->getAttributes().getParamAttrs(FirstIdx));
            IF && isCreditableInits(*IF, Callee)) {
          CalleeInits = "proved";
          if (IF->When)
            CalleeWhen = IF->When->Eq ? "ret_eq" : "ret_ne";
        }
      }
      StringRef Status = CallerHasInits ? "FWD_PROVED_INITS"
                                        : (CallerNeedsInit ? "FWD_NEEDS_INIT"
                                                           : "FWD_UNPROVED");
      errs() << "DELEG\toutparam\t" << F.getName() << "\t0\t" << Status << "\t"
             << (Callee ? (Callee->isDeclaration() ? (isAnalyzedCallee(Callee, FirstIdx) ? "xtu_callee" : "ext_callee") : "def_callee") : "indirect")
             << "\t" << CalleeName << "\t" << CalleeInits << "\t" << CalleeWhen
             << "\t" << FirstIdx << "\t0\n";
    }
  }
}

} // namespace


/// Assumed external library contracts for initialization post-conditions.
/// These are ABI/platform contracts, not facts proved from IR: they are
/// attached only to declarations that carry no "mem.inits" of their own, as
/// "st=assumed,org=spec". A wrapper whose guarantee depends on one re-emits
/// its own "mem.inits" with the same assumed/spec provenance.
///
/// Each entry is justified by the FreeBSD/CheriBSD kernel or libc source:
/// on success (return 0, or != -1 for the POSIX wrappers) the kernel copies
/// out the whole object, and the kernel zeroes the object first where it has
/// spare/padding fields (kern_sigaction: memset(oact, 0, sizeof(*oact));
/// default VOP_STAT: bzero(sb, sizeof *sb)). Sizes are the CHERI ABI sizes
/// checked against the corpus datalayout.
///
/// Deliberately NOT included: _ioctl / ioctl (the written range depends on
/// the command); _read, _writev, _getsockopt, _getpeername, _getsockname
/// (partial or length-dependent writes); snprintf/sprintf and *_l (write a
/// NUL-terminated prefix of data-dependent length, not the whole buffer);
/// sscanf/scanf family (depends on the format and the conversion count);
/// ___pthread_cleanup_push_imp (libthr source not available to verify);
/// utrace (the caller fills the record; utrace reads it); _nsdispatch
/// (handler-dependent).
struct ExtInitSpec {
  StringLiteral Name;
  unsigned ArgIdx;
  uint64_t Bytes;
  enum Guard { G_None, G_RetEq0, G_RetNeM1 } G;
};
static constexpr ExtInitSpec ExtInitSpecs[] = {
    {"stat", 1, 224, ExtInitSpec::G_RetEq0},
    {"lstat", 1, 224, ExtInitSpec::G_RetEq0},
    {"_stat", 1, 224, ExtInitSpec::G_RetEq0},
    {"_lstat", 1, 224, ExtInitSpec::G_RetEq0},
    {"fstatat", 2, 224, ExtInitSpec::G_RetEq0},
    {"_fstatat", 2, 224, ExtInitSpec::G_RetEq0},
    {"_fstat", 1, 224, ExtInitSpec::G_RetEq0},
    {"fstat", 1, 224, ExtInitSpec::G_RetEq0},
    {"__sys_fstat", 1, 224, ExtInitSpec::G_RetEq0},
    {"__sys_fstatat", 2, 224, ExtInitSpec::G_RetEq0},
    {"_clock_gettime", 1, 16, ExtInitSpec::G_RetEq0},
    {"clock_gettime", 1, 16, ExtInitSpec::G_RetEq0},
    {"__sys_clock_gettime", 1, 16, ExtInitSpec::G_RetEq0},
    {"_gettimeofday", 0, 16, ExtInitSpec::G_RetEq0},
    {"gettimeofday", 0, 16, ExtInitSpec::G_RetEq0},
    {"__sys_gettimeofday", 0, 16, ExtInitSpec::G_RetEq0},
    {"_pipe2", 0, 8, ExtInitSpec::G_RetEq0},
    {"pipe2", 0, 8, ExtInitSpec::G_RetEq0},
    {"__sys_pipe2", 0, 8, ExtInitSpec::G_RetEq0},
    {"__libc_sigprocmask", 2, 16, ExtInitSpec::G_RetEq0},
    {"__sys_sigprocmask", 2, 16, ExtInitSpec::G_RetEq0},
    {"_pthread_sigmask", 2, 16, ExtInitSpec::G_RetEq0},
    {"__libc_sigaction", 2, 48, ExtInitSpec::G_RetEq0},
    {"__sys_sigaction", 2, 48, ExtInitSpec::G_RetEq0},
    {"_getrusage", 1, 144, ExtInitSpec::G_RetEq0},
    {"getrusage", 1, 144, ExtInitSpec::G_RetEq0},
    {"__sys_getrusage", 1, 144, ExtInitSpec::G_RetEq0},
};

static void applyExternalInitSpecs(Module &M) {
  const DataLayout &DL = M.getDataLayout();
  for (Function &F : M) {
    if (!F.isDeclaration() || F.isIntrinsic())
      continue;
    StringRef Name = F.getName();
    for (const ExtInitSpec &S : ExtInitSpecs) {
      if (Name != S.Name)
        continue;
      if (S.ArgIdx >= F.arg_size() || !F.getArg(S.ArgIdx)->getType()->isPointerTy())
        continue;
      if (F.getAttributes().getParamAttrs(S.ArgIdx).hasAttribute(InitsAttr))
        continue;
      if (!F.getReturnType()->isIntegerTy())
        continue;
      InitsFact IF;
      IF.Ranges.push_back({{false, 0, 0}, {false, S.Bytes, 0}});
      unsigned Bits = F.getReturnType()->getIntegerBitWidth();
      if (S.G != ExtInitSpec::G_None && Bits <= 64 && Bits > 1)
        IF.When = OwnFact::Cond{OwnFact::Cond::W_Ret, 0, Bits,
                                S.G == ExtInitSpec::G_RetEq0, 
                                S.G == ExtInitSpec::G_RetEq0 ? 0 : -1};
      // The output pointer must be non-null for the write to happen; a null
      // output means "do not report", so the guarantee is conditional on it.
      IF.WhenNonNullArg = S.ArgIdx;
      IF.Status = FS_Assumed;
      IF.Origin = FO_Spec;
      F.addParamAttr(S.ArgIdx, Attribute::get(F.getContext(), InitsAttr,
                                              printInits(IF)));
      (void)DL;
    }
  }
}

PreservedAnalyses CheriInferInitPass::run(Module &M, ModuleAnalysisManager &AM) {
  // [LLM-generated] Pass order: bounds-span inference must run before init
  // inference. For a pointer parameter that has no span yet, init inference
  // records only the constant bytes read before any write as a placeholder
  // span ("n=c1,esz=<hi>"). When bounds-span inference runs first, the
  // parameter already carries its real span (e.g. "len=a1"), and init
  // inference adds "init=all" to that span, which becomes the callee's read
  // requirement (initreq) used as the ABI summary by callers. With the
  // reverse order a C reader such as a sum over a pointer+length gets no
  // init= and no initreq. Running bounds-span inference here makes
  // cheri-infer-init independent of where it is placed in the pipeline.
  CheriInferBoundsChecksPass(/*Always=*/true).run(M, AM);

  applyExternalInitSpecs(M);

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

  if (InferInitDelegatedReport)
    reportDelegatedModule(M, DL);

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

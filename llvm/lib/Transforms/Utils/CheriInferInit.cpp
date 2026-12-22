//===- CheriInferInit.cpp - IR-level C/C++ init inference -----------------===//
// [LLM-generated] RC-85 / RC-88 (unified ABI u0.2 6.3): IR-level initialization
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

  bool empty() const { return Const.empty() && !Sym.has_value(); }
  bool operator==(const WriteState &O) const {
    return Const == O.Const && Sym == O.Sym;
  }
  bool operator!=(const WriteState &O) const { return !(*this == O); }

  void clear() {
    Const.clear();
    Sym.reset();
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
      IF && IF->Status == FS_Proved && !IF->AtOut &&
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
                                    AllocaMWCache *AllocCache = nullptr);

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
                             AllocaMWCache *AllocCache = nullptr) {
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
                 IF && IF->Status == FS_Proved && !IF->AtOut &&
                 (!IF->When || (IF->When->W == OwnFact::Cond::W_Ret &&
                                !IF->When->Eq && IF->When->Val == 0))) {
        applyCalleeInits(*IF, CB, F, 0, Cur);
      }
    }
    // Propagate callee's unconditional proved "mem.inits" post-conditions.
    unsigned NumArgs = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
    for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
      auto Off = constOffsetFrom(CB->getArgOperand(Idx), Base, DL);
      if (!Off)
        continue;
      auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
      if (!IF || IF->Status != FS_Proved || IF->AtOut || IF->When)
        continue;
      applyCalleeInits(*IF, CB, F, *Off, Cur);
    }
  }
}

/// If Pred ends with a conditional branch on an icmp against a CallBase CB
/// whose return value guards a proved when=ret:iN==V / when=ret:iN!=V
/// mem.inits on Base, apply those ranges on the edge Pred -> Succ.
static void applyEdgeCalleeWhen(const BasicBlock *Pred, const BasicBlock *Succ,
                                const Value *Base, const Function &F,
                                const DataLayout &DL, WriteState &EdgeState) {
  const auto *BI = dyn_cast<CondBrInst>(Pred->getTerminator());
  if (!BI)
    return;
  bool IsTrue = (BI->getSuccessor(0) == Succ);
  bool IsFalse = (BI->getSuccessor(1) == Succ);
  if (IsTrue == IsFalse)
    return;
  const auto *IC = dyn_cast<ICmpInst>(BI->getCondition());
  if (!IC)
    return;
  ICmpInst::Predicate P =
      IsTrue ? IC->getPredicate() : IC->getInversePredicate();
  if (P != ICmpInst::ICMP_EQ && P != ICmpInst::ICMP_NE)
    return;
  const CallBase *CB = nullptr;
  int64_t CVal = 0;
  for (unsigned Side = 0; Side < 2; ++Side) {
    if (const auto *C = dyn_cast<CallBase>(IC->getOperand(Side))) {
      const Value *Other = IC->getOperand(1 - Side);
      if (const auto *CI = dyn_cast<ConstantInt>(Other)) {
        if (CI->getBitWidth() <= 64) {
          CB = C;
          CVal = CI->getSExtValue();
          break;
        }
      } else if (isa<ConstantPointerNull>(Other)) {
        CB = C;
        CVal = 0;
        break;
      }
    }
  }
  if (!CB)
    return;
  const Function *Callee = CB->getCalledFunction();
  if (!Callee)
    return;
  bool EdgeEq = (P == ICmpInst::ICMP_EQ);
  unsigned NumArgs = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
  for (unsigned Idx = 0; Idx < NumArgs; ++Idx) {
    auto Off = constOffsetFrom(CB->getArgOperand(Idx), Base, DL);
    if (!Off)
      continue;
    auto IF = getInits(Callee->getAttributes().getParamAttrs(Idx));
    if (!IF || IF->Status != FS_Proved || IF->AtOut || !IF->When)
      continue;
    if (IF->When->W != OwnFact::Cond::W_Ret)
      continue;
    bool GuardHolds = false;
    if (EdgeEq && IF->When->Eq && CVal == IF->When->Val)
      GuardHolds = true;
    else if (!EdgeEq && !IF->When->Eq && CVal == IF->When->Val)
      GuardHolds = true;
    else if (EdgeEq && !IF->When->Eq && CVal != IF->When->Val)
      GuardHolds = true;
    if (GuardHolds)
      applyCalleeInits(*IF, CB, F, *Off, EdgeState);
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
                                    AllocaMWCache *AllocCache) {
  MustWriteResult Res;
  const BasicBlock *Entry = &F.getEntryBlock();

  // Compute reachable blocks and RPO order.
  ReversePostOrderTraversal<const Function *> RPOT(&F);
  SmallVector<const BasicBlock *, 32> Order;
  for (const BasicBlock *BB : RPOT) {
    Res.Reachable.insert(BB);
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
          if (!Res.Reachable.count(Pred) || !Visited.count(Pred))
            continue;
          WriteState EdgeSt = Res.Out[Pred];
          applyEdgeCalleeWhen(Pred, BB, Base, F, DL, EdgeSt);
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
        applyWriteEffect(I, Base, F, DL, Cur, AllocCache);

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
                               SmallVectorImpl<RetEdge> &Edges) {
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
        if (!MW.Reachable.count(Pred))
          continue;
        auto PIt = MW.Out.find(Pred);
        WriteState St = (PIt != MW.Out.end()) ? PIt->second : WriteState{};
        applyEdgeCalleeWhen(Pred, BB, Base, F, DL, St);
        for (const Instruction &Inst : *BB)
          applyWriteEffect(Inst, Base, F, DL, St, AllocCache);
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
  if (Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64 || Bits == 128)
    return Bits;
  return std::nullopt;
}

/// Try to infer a conditional-on-success mem.inits with when=ret:iN==0 or
/// when=ret:iN!=0 (or direct callee when= forwarding) when unconditional
/// must-write is empty.
static std::optional<InitsFact>
inferGuardedParamInits(const Function &F, const Argument *A,
                       const DataLayout &DL, const MustWriteResult &MW,
                       AllocaMWCache *AllocCache) {
  auto Bits = condReturnBits(F, DL);
  if (!Bits)
    return std::nullopt;

  SmallVector<RetEdge, 8> Edges;
  collectReturnEdges(F, A, DL, MW, AllocCache, Edges);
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
            if (!IF || IF->Status != FS_Proved || IF->AtOut || !IF->When ||
                IF->When->W != OwnFact::Cond::W_Ret ||
                IF->When->Bits != *Bits)
              continue;
            WriteState St = Edges[0].State;
            applyCalleeInits(*IF, CB, F, *Off, St);
            if (!St.empty()) {
              InitsFact Out;
              Out.Ranges = St.toInitRanges();
              Out.When = IF->When;
              Out.Status = FS_Proved;
              Out.Origin = FO_Infer;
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
            if (IF && IF->Status == FS_Proved && !IF->AtOut && IF->When &&
                IF->When->W == OwnFact::Cond::W_Ret &&
                IF->When->Bits == *Bits && IF->When->Val == 0 &&
                IF->When->Eq == GuardEqZero)
              applyCalleeInits(*IF, CB, F, *Off, St);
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
    Out.Status = FS_Proved;
    Out.Origin = FO_Infer;
    return Out;
  };

  if (F.getReturnType()->isPointerTy())
    return tryGuard(/*GuardEqZero=*/false);
  if (auto G0 = tryGuard(/*GuardEqZero=*/true))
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
        IF.Status = FS_Proved;
        IF.Origin = FO_Infer;
        Emitted = std::move(IF);
      } else {
        Emitted = inferGuardedParamInits(F, &A, DL, MW, &AllocCache);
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
          IF.Status = FS_Proved;
          IF.Origin = FO_Infer;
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
              IF.Status = FS_Proved;
              IF.Origin = FO_Infer;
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

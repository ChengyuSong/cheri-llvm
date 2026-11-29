//===- CheriInferBoundsChecks.cpp - C spatial bounds-check recognizer -----===//
// [LLM-generated] CHERI C bounds recognizer, v1 (labels and census only).
// See CheriInferBoundsChecks.h for the contract.
//
// Pair facts (p, n, unit):
//   - allocation byte size: the size operand of malloc / realloc / operator
//     new / aligned_alloc, allocsize(...) callees, alloca, and defined
//     non-interposable globals (the requested size, not the CHERI length);
//   - element count: n of a visible `n * esz` / `n << k` size operand (only
//     when the multiply cannot wrap: nuw or SCEV-proved), calloc(n, esz),
//     [N x T] allocas and globals, and VLA `alloca T, n`;
//   - propagated through constant-offset GEPs, single-index GEPs whose offset
//     cannot wrap (nuw, or inbounds with a known non-negative index), PHIs and
//     selects whose incoming facts agree, and a field store visible through
//     MemorySSA (s->data = malloc(...), later loaded with no clobber);
//   - (ptr p, int n) parameters: a used pair, never allocation-bounded;
//   - a limit known <= the allocation size at the check: a used length.
// Nothing crosses a call that is not an allocation, and no memory analysis
// beyond the MemorySSA clobber of the two field loads is done.
//
// A conditional branch on an icmp is labeled only when all four hold:
//   1. shape: idx < lim / idx+C < lim / idx+C <= lim (unsigned or signed with
//      idx known >= 0, i+C with nuw) or gep(b, idx) < gep(b, lim);
//   2. a load / store / atomic / mem intrinsic uses gep(base, idx') with idx'
//      in range by SCEV;
//   3. the limit belongs to that base (one of the strengths above);
//   4. the access runs only on the in-range edge (edge dominance).
// The fail path is not a criterion: abort/assert, return EINVAL, goto error,
// skip-the-access and a loop header/latch exit are all labeled when the four
// tests hold; the census records which one so later work can see which
// labeled checks a capability could subsume (a loop exit never: it is the
// loop's control). Only accesses the in-range edge dominates are guarded.
//===----------------------------------------------------------------------===//
#include "llvm/Transforms/Utils/CheriInferBoundsChecks.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/BasicAliasAnalysis.h"
#include "llvm/Analysis/CFG.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/MemoryLocation.h"
#include "llvm/Analysis/MemorySSA.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"

using namespace llvm;
using namespace llvm::PatternMatch;

#define DEBUG_TYPE "cheri-infer-bounds-checks"

static cl::opt<bool> InferEnable(
    "cheri-infer-bounds-checks", cl::init(false), cl::Hidden,
    cl::desc("Run the C bounds-check recognizer (v1: labels inferred "
             "mem.check markers that CheriBoundsLowering always keeps) just "
             "before the late CHERI pass"));
static cl::opt<bool> InferLabel(
    "cheri-infer-bounds-label", cl::init(true), cl::Hidden,
    cl::desc("Plant inferred mem.check markers; false: census only"));
static cl::opt<bool> InferStats(
    "cheri-infer-bounds-stats", cl::init(false), cl::Hidden,
    cl::desc("Print the C bounds recognizer census to stderr"));
static cl::opt<std::string> InferStatsOut(
    "cheri-infer-bounds-stats-out", cl::init(""), cl::Hidden,
    cl::desc("Append one line of C bounds recognizer census to this file"));

bool memannot::cheriInferBoundsChecksEnabled() { return InferEnable; }

namespace {
enum Reason {
  R_NoAccess,     // no access through a GEP indexed by the checked value
  R_NotGuarded,   // such an access exists, but not only on the in-range edge
  R_NotOnBase,    // limit is some other pointer's size, not the access base's
  R_LimitUnbound, // limit not bound to the access base
  R_Signed,       // signed compare without idx >= 0
  R_Overflow,     // i+C without nuw, n*esz that may wrap, wrapping GEP offset
  R_Num
};
const char *ReasonName[R_Num] = {"no_access",      "not_guarded",
                                 "not_on_base",    "limit_unbound",
                                 "signed_no_nonneg", "overflow"};
// The other (out-of-range) edge of a labeled check.
enum FailKind { FK_Abort, FK_Return, FK_Skip, FK_LoopExit, FK_Num };
const char *FailName[FK_Num] = {"abort", "return", "skip", "loop_exit"};
const char *StrengthName[] = {"none",       "alloc_bytes", "elem_count",
                              "const_n",    "field_pair",  "used_param",
                              "len_le_cap"};
constexpr unsigned NumStrength = memannot::IS_LenLeCap + 1;

enum RootKind { RK_Heap, RK_Alloca, RK_Global, RK_Param };

struct Stats {
  unsigned Candidates = 0, Rustc = 0, Matched = 0;
  unsigned Rej[R_Num] = {};
  unsigned Match[NumStrength] = {};
  unsigned Fail[FK_Num] = {};
  unsigned LabeledCall = 0, LabeledFact = 0, SplitEdges = 0, NoCarrier = 0;
  unsigned CensusOnly = 0;
  unsigned AllocExact = 0, AllocInexact = 0, AllocDynamic = 0;
  unsigned MulVisible = 0, MulMayWrap = 0;
};

// Informational copy of CheriBoundsLowering's constant exactness rule (RV64
// ISAv9 MW=14 mask, CHERIoT 511 bytes). Census only.
uint64_t rv64LLVMMask(uint64_t Len) {
  if (Len == 0)
    return ~0ULL;
  uint64_t Slice = Len >> 13;
  unsigned E = Slice ? 64 - llvm::countl_zero(Slice) : 0;
  bool IE = E != 0 || ((Len >> 12) & 1);
  unsigned EP = IE ? E + 3 : 0;
  return EP >= 64 ? 0 : ~0ULL << EP;
}
bool constExact(unsigned AddrBits, uint64_t Bytes, uint64_t Align) {
  if (AddrBits == 64) {
    if (Bytes <= 4095)
      return true;
    uint64_t M = rv64LLVMMask(Bytes);
    M = rv64LLVMMask((Bytes + ~M) & M);
    return !(Bytes & ~M) && Align >= (~M) + 1;
  }
  return Bytes <= 511;
}

/// Size of a pointer value, relative to the pointer (remaining size).
struct Fact {
  const SCEV *Bytes = nullptr; // requested bytes left from this pointer
  const SCEV *Count = nullptr; // elements of CountEsz left from this pointer
  uint64_t CountEsz = 0;
  bool CountMayWrap = false;   // Count from n * esz with no no-wrap proof
  RootKind Root = RK_Heap;
  bool ViaField = false;       // the pointer was reloaded from a field
  Value *SizeV = nullptr;      // root size operand (the count n when Count)
  bool Offset0 = true;         // the pointer is the allocation start
  bool same(const Fact &O) const {
    return Bytes == O.Bytes && Count == O.Count && CountEsz == O.CountEsz &&
           CountMayWrap == O.CountMayWrap && Root == O.Root &&
           Offset0 == O.Offset0;
  }
};
enum NoFact { NF_Unknown, NF_Wrap, NF_Disagree };

struct MatchR {
  uint64_t Str = memannot::IS_None;
  bool Wrap = false;
};

struct Orient {
  Value *V = nullptr, *Lim = nullptr; // in range: V < Lim (Strict) / V <= Lim
  bool Strict = true, Signed = false, NeedNonNeg = false;
  Value *PtrBase = nullptr;           // gep(b, i) < gep(b, n): the base b
  BasicBlock *Ok = nullptr, *Fail = nullptr;
  // The other leaf of `and`/`or` and its value on the Ok edge
  // (`i >= 0 && i < n`, `len <= cap && i < len`).
  Value *Sibling = nullptr;
  bool SiblingTrue = true;
};

struct Plan {
  BasicBlock *Pred, *Fail;
  CallBase *Carrier; // existing noreturn call in Fail, or null: llvm.mem.fact
  Value *Base, *Len;
  uint64_t Esz, Kind;
  SmallVector<GetElementPtrInst *, 2> Guards;
};

Value *stripIntCasts(Value *V) {
  while (isa<ZExtInst>(V) || isa<SExtInst>(V))
    V = cast<CastInst>(V)->getOperand(0);
  return V;
}

struct FnInfer {
  Function &F;
  const DataLayout &DL;
  TargetLibraryInfo &TLI;
  DominatorTree &DT;
  LoopInfo &LI;
  ScalarEvolution &SE;
  AAResults &AA;
  Stats &S;
  uint64_t &NextSite;
  std::unique_ptr<MemorySSA> MSSA;
  DenseMap<const Value *, std::optional<Fact>> Memo;
  DenseMap<const Value *, NoFact> Why;
  SmallVector<Plan, 8> Plans;
  SmallPtrSet<GetElementPtrInst *, 8> Guarded;

  FnInfer(Function &F, TargetLibraryInfo &TLI, DominatorTree &DT, LoopInfo &LI,
          ScalarEvolution &SE, AAResults &AA, Stats &S, uint64_t &NextSite)
      : F(F), DL(F.getDataLayout()), TLI(TLI), DT(DT), LI(LI), SE(SE), AA(AA),
        S(S), NextSite(NextSite) {}

  MemorySSA &mssa() {
    if (!MSSA)
      MSSA = std::make_unique<MemorySSA>(F, &AA, &DT);
    return *MSSA;
  }

  // ---- allocation sites ---------------------------------------------------
  // Size operand (Size), or count and element size (N, ESz). Calloc is the
  // only two-operand form whose count is proved (it fails on overflow).
  bool allocArgs(CallBase *CB, Value *&Size, Value *&N, Value *&ESz,
                 bool &CountProved) {
    Size = N = ESz = nullptr;
    CountProved = false;
    Function *Callee = CB->getCalledFunction();
    LibFunc LF;
    bool Lib = Callee && TLI.getLibFunc(*Callee, LF) && TLI.has(LF);
    Attribute A = CB->getFnAttr(Attribute::AllocSize);
    if (A.isValid()) {
      auto [E, NOpt] = A.getAllocSizeArgs();
      if (NOpt) {
        ESz = CB->getArgOperand(E);
        N = CB->getArgOperand(*NOpt);
        CountProved = Lib && LF == LibFunc_calloc;
      } else
        Size = CB->getArgOperand(E);
      return true;
    }
    if (!Lib)
      return false;
    switch (LF) {
    case LibFunc_malloc:
    case LibFunc_valloc:
    case LibFunc_Znwm:
    case LibFunc_Znam:
    case LibFunc_ZnwmRKSt9nothrow_t:
    case LibFunc_ZnamRKSt9nothrow_t:
    case LibFunc_ZnwmSt11align_val_t:
    case LibFunc_ZnamSt11align_val_t:
    case LibFunc_ZnwmSt11align_val_tRKSt9nothrow_t:
    case LibFunc_ZnamSt11align_val_tRKSt9nothrow_t:
      Size = CB->getArgOperand(0);
      return true;
    case LibFunc_calloc:
      N = CB->getArgOperand(0);
      ESz = CB->getArgOperand(1);
      CountProved = true;
      return true;
    case LibFunc_realloc:
    case LibFunc_reallocf:
    case LibFunc_aligned_alloc:
    case LibFunc_memalign:
      Size = CB->getArgOperand(1);
      return true;
    default:
      return false;
    }
  }

  const SCEV *ext(Value *X, Type *IT) {
    const SCEV *S0 = SE.getSCEV(X);
    if (S0->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
      return nullptr;
    return SE.getNoopOrZeroExtend(S0, IT);
  }

  // Fixed-size object: [N x T] gives a count too.
  void objectFact(Fact &Fc, Type *T, uint64_t N, Type *IT) {
    uint64_t TS = DL.getTypeAllocSize(T).getFixedValue();
    Fc.Bytes = SE.getConstant(IT, TS * N);
    if (N != 1) {
      Fc.Count = SE.getConstant(IT, N);
      Fc.CountEsz = TS;
    } else if (auto *AT = dyn_cast<ArrayType>(T)) {
      Fc.Count = SE.getConstant(IT, AT->getNumElements());
      Fc.CountEsz = DL.getTypeAllocSize(AT->getElementType()).getFixedValue();
    }
  }

  std::optional<Fact> factOf(Value *V, unsigned D = 0) {
    V = V->stripPointerCasts();
    auto It = Memo.find(V);
    if (It != Memo.end())
      return It->second;
    Memo[V] = std::nullopt; // cycle guard (a loop PHI gets no fact)
    std::optional<Fact> R = compute(V, D);
    Memo[V] = R;
    return R;
  }
  NoFact whyNot(Value *V) {
    auto It = Why.find(V->stripPointerCasts());
    return It == Why.end() ? NF_Unknown : It->second;
  }

  std::optional<Fact> compute(Value *V, unsigned D) {
    if (D > 8 || !V->getType()->isPointerTy())
      return std::nullopt;
    Type *IT = DL.getIndexType(V->getType());
    Fact Fc;
    if (auto *AI = dyn_cast<AllocaInst>(V)) {
      Type *T = AI->getAllocatedType();
      if (!T->isSized() || DL.getTypeAllocSize(T).isScalable())
        return std::nullopt;
      Fc.Root = RK_Alloca;
      if (auto *N = dyn_cast<ConstantInt>(AI->getArraySize())) {
        objectFact(Fc, T, N->getZExtValue(), IT);
        return Fc;
      }
      // VLA: alloca T, n.
      Fc.Count = ext(AI->getArraySize(), IT);
      Fc.CountEsz = DL.getTypeAllocSize(T).getFixedValue();
      Fc.SizeV = AI->getArraySize();
      if (!Fc.Count)
        return std::nullopt;
      if (Fc.CountEsz == 1)
        Fc.Bytes = Fc.Count;
      return Fc;
    }
    if (auto *GV = dyn_cast<GlobalVariable>(V)) {
      Type *T = GV->getValueType();
      if (GV->isDeclaration() || GV->isInterposable() || !T->isSized() ||
          DL.getTypeAllocSize(T).isScalable())
        return std::nullopt;
      Fc.Root = RK_Global;
      objectFact(Fc, T, 1, IT);
      return Fc;
    }
    if (auto *A = dyn_cast<Argument>(V)) {
      (void)A;
      Fc.Root = RK_Param; // used pair only; no size
      return Fc;
    }
    if (auto *CB = dyn_cast<CallBase>(V)) {
      Value *Size, *N, *ESz;
      bool CountProved;
      if (!allocArgs(CB, Size, N, ESz, CountProved))
        return std::nullopt; // an unseen callee: no pair (D4)
      Fc.Root = RK_Heap;
      if (Size) {
        Fc.Bytes = ext(Size, IT);
        Fc.SizeV = Size;
        Value *X;
        const APInt *C;
        uint64_t Mul = 0;
        if (match(Size, m_c_Mul(m_Value(X), m_APInt(C))) && C->getActiveBits() <= 32)
          Mul = C->getZExtValue();
        else if (match(Size, m_Shl(m_Value(X), m_APInt(C))) && C->ult(32))
          Mul = uint64_t(1) << C->getZExtValue();
        if (Mul > 1) {
          ++S.MulVisible;
          Fc.Count = ext(X, IT);
          Fc.CountEsz = Mul;
          Fc.SizeV = X;
          auto *OBO = cast<OverflowingBinaryOperator>(Size);
          bool NoWrap =
              OBO->hasNoUnsignedWrap() ||
              SE.willNotOverflow(Instruction::Mul, /*Signed=*/false,
                                 SE.getSCEV(X),
                                 SE.getConstant(X->getType(), Mul));
          if (!NoWrap) {
            Fc.CountMayWrap = true;
            ++S.MulMayWrap;
          }
        }
        if (!Fc.Bytes)
          return std::nullopt;
        return Fc;
      }
      // allocsize(a, b) is a product: calloc is allocsize(0, 1), so the
      // constant element size may be either operand.
      if (!isa<ConstantInt>(ESz) && isa<ConstantInt>(N))
        std::swap(N, ESz);
      auto *EC = dyn_cast<ConstantInt>(ESz);
      if (!EC || EC->isZero())
        return std::nullopt;
      Fc.Count = ext(N, IT);
      if (!Fc.Count)
        return std::nullopt;
      Fc.CountEsz = EC->getZExtValue();
      Fc.CountMayWrap = !CountProved;
      Fc.SizeV = N;
      if (Fc.CountEsz == 1)
        Fc.Bytes = Fc.Count;
      else if (auto *NC = dyn_cast<ConstantInt>(N))
        Fc.Bytes = SE.getConstant(IT, NC->getZExtValue() * Fc.CountEsz);
      return Fc;
    }
    if (auto *G = dyn_cast<GEPOperator>(V)) {
      Value *P = G->getPointerOperand();
      std::optional<Fact> BF = factOf(P, D + 1);
      if (!BF) {
        Why[V] = whyNot(P);
        return std::nullopt;
      }
      Fc = *BF;
      APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
      if (G->accumulateConstantOffset(DL, Off)) {
        if (Off.isNegative()) {
          Why[V] = NF_Wrap;
          return std::nullopt;
        }
        if (Off.isZero())
          return Fc;
        uint64_t O = Off.getZExtValue();
        Fc.Offset0 = false;
        if (Fc.Bytes)
          Fc.Bytes = SE.getMinusSCEV(Fc.Bytes, SE.getConstant(IT, O));
        if (Fc.Count) {
          if (O % Fc.CountEsz == 0)
            Fc.Count = SE.getMinusSCEV(Fc.Count,
                                       SE.getConstant(IT, O / Fc.CountEsz));
          else
            Fc.Count = nullptr;
        }
        return Fc;
      }
      if (G->getNumIndices() != 1)
        return std::nullopt;
      const SCEV *K =
          SE.getTruncateOrSignExtend(SE.getSCEV(G->getOperand(1)), IT);
      // q = p + k leaves n - k only if k did not wrap.
      bool NoWrap = G->hasNoUnsignedWrap() ||
                    (G->isInBounds() && SE.isKnownNonNegative(K));
      if (!NoWrap) {
        Why[V] = NF_Wrap;
        return std::nullopt;
      }
      uint64_t Str =
          DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
      Fc.Offset0 = false;
      if (Fc.Bytes)
        Fc.Bytes = SE.getMinusSCEV(
            Fc.Bytes, SE.getMulExpr(K, SE.getConstant(IT, Str)));
      if (Fc.Count) {
        if (Str == Fc.CountEsz)
          Fc.Count = SE.getMinusSCEV(Fc.Count, K);
        else
          Fc.Count = nullptr;
      }
      return Fc;
    }
    if (isa<PHINode>(V) || isa<SelectInst>(V)) {
      SmallVector<Value *, 4> Ins;
      if (auto *PN = dyn_cast<PHINode>(V))
        Ins.append(PN->value_op_begin(), PN->value_op_end());
      else {
        Ins.push_back(cast<SelectInst>(V)->getTrueValue());
        Ins.push_back(cast<SelectInst>(V)->getFalseValue());
      }
      std::optional<Fact> First;
      for (Value *In : Ins) {
        std::optional<Fact> Fi = factOf(In, D + 1);
        if (!Fi || (First && !First->same(*Fi))) {
          Why[V] = NF_Disagree;
          return std::nullopt;
        }
        if (!First)
          First = Fi;
      }
      return First;
    }
    if (auto *L = dyn_cast<LoadInst>(V)) {
      // Field pair: the pointer is the value of a visible store to the same
      // field with no possibly-aliasing store or call in between.
      StoreInst *St = forwardingStore(L);
      if (!St)
        return std::nullopt;
      std::optional<Fact> Fi = factOf(St->getValueOperand(), D + 1);
      if (!Fi)
        return std::nullopt;
      Fi->ViaField = true;
      return Fi;
    }
    return std::nullopt;
  }

  StoreInst *forwardingStore(LoadInst *L) {
    if (!L->isSimple())
      return nullptr;
    MemoryAccess *C = mssa().getWalker()->getClobberingMemoryAccess(L);
    auto *MD = dyn_cast_or_null<MemoryDef>(C);
    if (!MD || !MD->getMemoryInst())
      return nullptr;
    auto *St = dyn_cast<StoreInst>(MD->getMemoryInst());
    if (!St || !St->isSimple() ||
        St->getValueOperand()->getType() != L->getType())
      return nullptr;
    if (AA.alias(MemoryLocation::get(L), MemoryLocation::get(St)) !=
        AliasResult::MustAlias)
      return nullptr;
    return St;
  }

  // Two loads of the same field that read the same memory state.
  bool sameFieldValue(LoadInst *A, LoadInst *B) {
    if (!A->isSimple() || !B->isSimple() || A->getType() != B->getType())
      return false;
    if (AA.alias(MemoryLocation::get(A), MemoryLocation::get(B)) !=
        AliasResult::MustAlias)
      return false;
    MemorySSAWalker *W = mssa().getWalker();
    return W->getClobberingMemoryAccess(A) == W->getClobberingMemoryAccess(B);
  }

  // ---- limit vs base ------------------------------------------------------
  MatchR matchFact(const Fact &Fc, Value *Lim, uint64_t Esz, bool Signed,
               Instruction *Ctx) {
    MatchR R;
    if (Fc.Root == RK_Param) {
      // (ptr p, int n) parameters: a used pair (not allocation-bounded).
      if (Fc.Offset0 && isa<Argument>(stripIntCasts(Lim)))
        R.Str = memannot::IS_UsedParam;
      return R;
    }
    const SCEV *Ref = Fc.Bytes ? Fc.Bytes : Fc.Count;
    if (!Ref)
      return R;
    Type *IT = Ref->getType();
    SmallVector<std::pair<const SCEV *, bool>, 6> Ls; // (limit, via a load)
    auto Add = [&](Value *X, bool ViaLoad) {
      const SCEV *S0 = SE.getSCEV(X);
      if (!S0->getType()->isIntegerTy() ||
          S0->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
        return;
      Ls.push_back({SE.getNoopOrZeroExtend(S0, IT), ViaLoad});
      if (Signed)
        Ls.push_back({SE.getNoopOrSignExtend(S0, IT), ViaLoad});
    };
    Add(Lim, false);
    // Field pair: the limit is a reload of the field the size was stored to,
    // or reads the same memory state as the load the size came from.
    if (auto *L1 = dyn_cast<LoadInst>(stripIntCasts(Lim))) {
      if (StoreInst *St = forwardingStore(L1))
        Add(St->getValueOperand(), true);
      if (Fc.SizeV)
        if (auto *L0 = dyn_cast<LoadInst>(stripIntCasts(Fc.SizeV)))
          if (L0 != L1 && sameFieldValue(L0, L1))
            Add(L0, true);
    }
    for (auto [LS, ViaLoad] : Ls) {
      bool Field = Fc.ViaField || ViaLoad;
      auto Str = [&](uint64_t Base) {
        return Field ? uint64_t(memannot::IS_FieldPair) : Base;
      };
      uint64_t ObjStr = Fc.Root == RK_Heap ? memannot::IS_AllocBytes
                                           : memannot::IS_ConstN;
      if (Fc.Count && Fc.CountEsz == Esz && LS == Fc.Count) {
        if (Fc.CountMayWrap) {
          R.Wrap = true;
          continue;
        }
        bool Const = isa<SCEVConstant>(Fc.Count) && Fc.Root != RK_Heap;
        R.Str = Str(Const ? memannot::IS_ConstN : memannot::IS_ElemCount);
        return R;
      }
      if (Fc.Bytes) {
        if (Esz == 1 && LS == Fc.Bytes) {
          R.Str = Str(ObjStr);
          return R;
        }
        auto *BC = dyn_cast<SCEVConstant>(Fc.Bytes);
        auto *LC = dyn_cast<SCEVConstant>(LS);
        if (BC && LC && Esz && BC->getAPInt().getZExtValue() % Esz == 0 &&
            LC->getAPInt().getZExtValue() ==
                BC->getAPInt().getZExtValue() / Esz) {
          R.Str = Str(ObjStr);
          return R;
        }
        // n * esz with no no-wrap proof: bytes match, the count is unproven.
        if (Esz > 1 &&
            SE.getMulExpr(LS, SE.getConstant(IT, Esz)) == Fc.Bytes) {
          R.Wrap = true;
          continue;
        }
      }
    }
    // len <= cap: a used length bounded by the allocation. The bound may be
    // the other leaf of the branch condition (`len <= cap && i < len`).
    if (CurO && Fc.SizeV && Fc.Offset0 && !Fc.CountMayWrap &&
        ((Fc.Count && Fc.CountEsz == Esz) || (Esz == 1 && Fc.Bytes)) &&
        siblingImplies(*CurO, ICmpInst::ICMP_ULE, Lim, Fc.SizeV)) {
      R.Str = memannot::IS_LenLeCap;
      return R;
    }
    for (auto [LS, ViaLoad] : Ls) {
      (void)ViaLoad;
      if (Fc.Count && Fc.CountEsz == Esz && !Fc.CountMayWrap &&
          SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, LS, Fc.Count, Ctx)) {
        R.Str = memannot::IS_LenLeCap;
        return R;
      }
      if (Fc.Bytes && Esz == 1 &&
          SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, LS, Fc.Bytes, Ctx)) {
        R.Str = memannot::IS_LenLeCap;
        return R;
      }
      if (auto *BC = dyn_cast_or_null<SCEVConstant>(Fc.Bytes))
        if (Esz > 1 && BC->getAPInt().getZExtValue() % Esz == 0 &&
            SE.isKnownPredicateAt(
                ICmpInst::ICMP_ULE, LS,
                SE.getConstant(IT, BC->getAPInt().getZExtValue() / Esz),
                Ctx)) {
          R.Str = memannot::IS_LenLeCap;
          return R;
        }
    }
    return R;
  }

  MatchR matchBase(Value *B, Value *Lim, uint64_t Esz, bool Signed,
                   Instruction *Ctx, unsigned D = 0) {
    if (std::optional<Fact> Fc = factOf(B))
      return matchFact(*Fc, Lim, Esz, Signed, Ctx);
    MatchR R;
    // PHI the sizes: p = phi [a, A], [b, B] with n = phi [na, A], [nb, B].
    auto *PB = dyn_cast<PHINode>(B->stripPointerCasts());
    auto *PL = dyn_cast<PHINode>(Lim);
    if (PB && PL && PB->getParent() == PL->getParent() && D < 2) {
      for (BasicBlock *In : PB->blocks()) {
        MatchR Ri =
            matchBase(PB->getIncomingValueForBlock(In),
                      PL->getIncomingValueForBlock(In), Esz, Signed,
                      In->getTerminator(), D + 1);
        if (!Ri.Str)
          return MatchR{memannot::IS_None, Ri.Wrap};
        if (!R.Str)
          R.Str = Ri.Str;
      }
      return R;
    }
    R.Wrap = whyNot(B) == NF_Wrap;
    return R;
  }

  // ---- the compare --------------------------------------------------------
  bool nonNeg(Value *V, Instruction *Ctx) {
    const SCEV *SV = SE.getSCEV(V);
    return SE.isKnownNonNegative(SV) ||
           SE.isKnownPredicateAt(ICmpInst::ICMP_SGE, SV,
                                 SE.getZero(SV->getType()), Ctx) ||
           isKnownNonNegative(V, SimplifyQuery(DL, &DT, nullptr, Ctx));
  }

  // \p Edges: bit 0 the true edge may be the in-range edge, bit 1 the false.
  void orients(ICmpInst *IC, CondBrInst *Br, SmallVectorImpl<Orient> &Os,
               unsigned Edges = 3, Value *Sibling = nullptr) {
    Value *A = IC->getOperand(0), *B = IC->getOperand(1);
    Value *PtrBase = nullptr;
    if (A->getType()->isPointerTy()) {
      // gep(b, i) pred gep(b, n), same element type, single index.
      auto *GA = dyn_cast<GEPOperator>(A), *GB = dyn_cast<GEPOperator>(B);
      if (!GA || !GB || GA->getNumIndices() != 1 || GB->getNumIndices() != 1 ||
          GA->getPointerOperand() != GB->getPointerOperand() ||
          GA->getSourceElementType() != GB->getSourceElementType())
        return;
      PtrBase = GA->getPointerOperand();
      A = GA->getOperand(1);
      B = GB->getOperand(1);
    } else if (!A->getType()->isIntegerTy())
      return;
    if (isa<Constant>(A) && isa<Constant>(B))
      return;
    CmpInst::Predicate P = IC->getPredicate();
    // The in-range edge is either successor; try both readings.
    for (bool TrueEdge : {true, false}) {
      if (!(Edges & (TrueEdge ? 1 : 2)))
        continue;
      CmpInst::Predicate Q = TrueEdge ? P : CmpInst::getInversePredicate(P);
      Orient O;
      O.Sibling = Sibling;
      O.SiblingTrue = TrueEdge;
      O.Ok = Br->getSuccessor(TrueEdge ? 0 : 1);
      O.Fail = Br->getSuccessor(TrueEdge ? 1 : 0);
      O.Signed = ICmpInst::isSigned(Q);
      O.PtrBase = PtrBase;
      O.NeedNonNeg = O.Signed || PtrBase;
      switch (ICmpInst::getUnsignedPredicate(Q)) {
      case ICmpInst::ICMP_ULT: O.V = A, O.Lim = B, O.Strict = true; break;
      case ICmpInst::ICMP_ULE: O.V = A, O.Lim = B, O.Strict = false; break;
      case ICmpInst::ICMP_UGT: O.V = B, O.Lim = A, O.Strict = true; break;
      case ICmpInst::ICMP_UGE: O.V = B, O.Lim = A, O.Strict = false; break;
      default: continue;
      }
      if (isa<Constant>(O.V))
        continue; // the index side must vary
      // i <= K (from i > K / i >= K + 1) is i < K + 1 for a constant K.
      if (auto *K = dyn_cast<ConstantInt>(O.Lim))
        if (!O.Strict && !(O.Signed ? K->isMaxValue(true) : K->isMaxValue(false))) {
          O.Lim = ConstantInt::get(K->getType(), K->getValue() + 1);
          O.Strict = true;
        }
      Os.push_back(O);
    }
  }

  // Access index A is in range when V is: A == V, or V = X + C (no wrap) and
  // A = X + c' with 0 <= c' <= C (strict) / c' < C (V <= lim).
  bool indexInRange(const Orient &O, Value *A, bool &Ovf) {
    const SCEV *SA = SE.getSCEV(A);
    const SCEV *SV = SE.getSCEV(O.V);
    if (!SA->getType()->isIntegerTy() ||
        SV->getType()->getIntegerBitWidth() > SA->getType()->getIntegerBitWidth())
      return false;
    Type *T = SA->getType();
    SmallVector<const SCEV *, 2> Vs = {SE.getNoopOrZeroExtend(SV, T)};
    if (O.NeedNonNeg || O.Signed || nonNeg(O.V, &*O.Ok->getFirstNonPHIOrDbg()))
      Vs.push_back(SE.getNoopOrSignExtend(SV, T));
    for (const SCEV *SVe : Vs) {
      if (O.Strict && SVe == SA)
        return true;
      if (auto *Add = dyn_cast<SCEVAddExpr>(SVe))
        if (auto *C = dyn_cast<SCEVConstant>(Add->getOperand(0)))
          if (C->getAPInt().isStrictlyPositive()) {
            const SCEV *Rest = SE.getMinusSCEV(SVe, C);
            if (auto *Off = dyn_cast<SCEVConstant>(SE.getMinusSCEV(SA, Rest))) {
              const APInt &CO = Off->getAPInt(), &CC = C->getAPInt();
              bool InWin = !CO.isNegative() &&
                           (O.Strict ? CO.ule(CC) : CO.ult(CC));
              if (InWin) {
                if (Add->hasNoUnsignedWrap())
                  return true;
                Ovf = true;
              }
            }
          }
    }
    // V = add X, C in IR. SCEV keeps nuw only when it can prove it, so read
    // the IR flag too (a wrapped nuw add is poison and branching on it is UB).
    // Without nuw the access may sit below a wrapped V: overflow.
    Value *X;
    const APInt *C;
    if (match(O.V, m_Add(m_Value(X), m_APInt(C))) && C->isStrictlyPositive()) {
      const SCEV *SX = SE.getSCEV(X);
      if (SX->getType()->getIntegerBitWidth() <= T->getIntegerBitWidth())
        if (auto *Off = dyn_cast<SCEVConstant>(
                SE.getMinusSCEV(SA, SE.getNoopOrZeroExtend(SX, T)))) {
          const APInt &CO = Off->getAPInt();
          bool InWin = !CO.isNegative() &&
                       (O.Strict ? CO.ule(C->getZExtValue())
                                 : CO.ult(C->getZExtValue()));
          if (InWin) {
            if (cast<OverflowingBinaryOperator>(O.V)->hasNoUnsignedWrap())
              return true;
            Ovf = true;
          }
        }
    }
    return false;
  }

  FailKind failKind(BasicBlock *Pred, BasicBlock *Ok, BasicBlock *Fail,
                    CallBase *&NoRet) {
    NoRet = nullptr;
    SmallPtrSet<BasicBlock *, 8> Seen;
    BasicBlock *B = Fail;
    bool EndsInRet = false;
    for (unsigned K = 0; B && K < 6 && Seen.insert(B).second; ++K) {
      for (Instruction &I : *B)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (CB->doesNotReturn()) {
            if (B == Fail)
              NoRet = CB;
            return FK_Abort;
          }
      if (isa<UnreachableInst>(B->getTerminator()))
        return FK_Abort;
      if (isa<ReturnInst>(B->getTerminator()))
        EndsInRet = true;
      B = B->getUniqueSuccessor();
    }
    // The out-of-range edge leaves the loop: a header / latch / exit test.
    if (Loop *L = LI.getLoopFor(Pred))
      if (!L->contains(Fail))
        return FK_LoopExit;
    // A merged return block with a PHI is an error return; a merge point
    // the in-range path also reaches is the "skip the access" form.
    if (EndsInRet && !Fail->phis().empty())
      return FK_Return;
    if (isPotentiallyReachable(Ok, Fail, nullptr, &DT, &LI))
      return FK_Skip;
    return FK_Return;
  }

  bool rustcCheck(CondBrInst *Br) {
    for (BasicBlock *Succ : Br->successors())
      for (Instruction &I : *Succ)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (memannot::hasMemCheck(*CB))
            return true;
    return false;
  }

  const Orient *CurO = nullptr; // the reading being matched (sibling facts)

  struct Found {
    GetElementPtrInst *G;
    Value *Base;
    uint64_t Esz, Str;
  };

  // One reading of the compare. Returns the matched accesses (same base) or
  // the furthest reject reason.
  bool siblingImplies(const Orient &O, CmpInst::Predicate P, Value *A,
                      Value *B) {
    if (!O.Sibling || A->getType() != B->getType())
      return false;
    std::optional<bool> R =
        isImpliedCondition(O.Sibling, P, A, B, DL, O.SiblingTrue);
    return R && *R;
  }

  Reason tryOrient(const Orient &O, CondBrInst *Br,
                   SmallVectorImpl<Found> &Out) {
    BasicBlock *BB = Br->getParent();
    if (O.NeedNonNeg && !nonNeg(O.V, Br) &&
        !siblingImplies(O, ICmpInst::ICMP_SGE, O.V,
                        Constant::getNullValue(O.V->getType())))
      return R_Signed;
    CurO = &O;
    bool AnyIdx = false, AnyGuarded = false, Wrap = false, Ovf = false;
    BasicBlockEdge E(BB, O.Ok);
    for (Instruction &I : instructions(F)) {
      SmallVector<Value *, 2> Ptrs;
      if (auto *Ld = dyn_cast<LoadInst>(&I))
        Ptrs.push_back(Ld->getPointerOperand());
      else if (auto *St = dyn_cast<StoreInst>(&I))
        Ptrs.push_back(St->getPointerOperand());
      else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I))
        Ptrs.push_back(RMW->getPointerOperand());
      else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I))
        Ptrs.push_back(CX->getPointerOperand());
      else if (auto *MI = dyn_cast<AnyMemTransferInst>(&I)) {
        Ptrs.push_back(MI->getRawDest());
        Ptrs.push_back(MI->getRawSource());
      } else if (auto *MS = dyn_cast<AnyMemSetInst>(&I))
        Ptrs.push_back(MS->getRawDest());
      for (Value *Ptr : Ptrs) {
        auto *G = dyn_cast<GetElementPtrInst>(Ptr->stripPointerCasts());
        if (!G || G->getNumIndices() < 1)
          continue;
        // p[i] / p[i].f: gep T, p, i, <consts>. a[i] of an array object:
        // gep [N x T], a, 0, i, <consts> (element size of T).
        unsigned VarOp = 1;
        Type *ElemTy = G->getSourceElementType();
        if (auto *Z = dyn_cast<ConstantInt>(G->getOperand(1));
            Z && Z->isZero() && G->getNumIndices() >= 2 &&
            isa<ArrayType>(ElemTy)) {
          VarOp = 2;
          ElemTy = cast<ArrayType>(ElemTy)->getElementType();
        }
        Value *A = G->getOperand(VarOp);
        if (isa<Constant>(A))
          continue;
        bool Rest = true; // the remaining indices are constants
        for (unsigned K = VarOp + 1, N = G->getNumOperands(); K < N; ++K)
          Rest &= isa<ConstantInt>(G->getOperand(K));
        if (!Rest)
          continue;
        if (!indexInRange(O, A, Ovf))
          continue;
        AnyIdx = true;
        if (!DT.dominates(E, I.getParent()))
          continue;
        AnyGuarded = true;
        Value *B = G->getPointerOperand();
        if (O.PtrBase &&
            B->stripPointerCasts() != O.PtrBase->stripPointerCasts())
          continue;
        uint64_t Esz = DL.getTypeAllocSize(ElemTy).getFixedValue();
        if (!Esz)
          continue;
        MatchR R = matchBase(B, O.Lim, Esz, O.Signed, Br);
        Wrap |= R.Wrap;
        if (!R.Str)
          continue;
        if (!Out.empty() && (Out[0].Base != B || Out[0].Esz != Esz))
          continue; // one marker per check: the first matched base
        bool Dup = false;
        for (Found &Fd : Out)
          Dup |= Fd.G == G;
        if (!Dup)
          Out.push_back({G, B, Esz, R.Str});
      }
    }
    if (!Out.empty())
      return R_Num;
    if (Ovf && !AnyIdx)
      return R_Overflow;
    if (!AnyIdx)
      return R_NoAccess;
    if (!AnyGuarded)
      return R_NotGuarded;
    if (Wrap)
      return R_Overflow;
    if (limitIsOtherSize(O.Lim))
      return R_NotOnBase;
    return R_LimitUnbound;
  }

  // The limit is the size operand of some allocation in this function.
  bool limitIsOtherSize(Value *Lim) {
    Value *L = stripIntCasts(Lim);
    for (Instruction &I : instructions(F)) {
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        Value *Size, *N, *ESz;
        bool CP;
        if (allocArgs(CB, Size, N, ESz, CP))
          for (Value *X : {Size, N})
            if (X && (X == L || stripIntCasts(X) == L))
              return true;
        if (Size) {
          Value *Y;
          if (match(Size, m_c_Mul(m_Value(Y), m_Value())) ||
              match(Size, m_Shl(m_Value(Y), m_Value())))
            if (stripIntCasts(Y) == L)
              return true;
        }
      }
    }
    return false;
  }

  unsigned rank(Reason R) {
    // Furthest along the four tests wins when no reading matched.
    switch (R) {
    case R_NoAccess: return 0;
    case R_Signed: return 1;
    case R_NotGuarded: return 2;
    case R_LimitUnbound: return 3;
    case R_NotOnBase: return 4;
    case R_Overflow: return 5;
    default: return 6;
    }
  }

  bool avail(Value *X, Instruction *At) {
    auto *I = dyn_cast<Instruction>(X);
    return !I || DT.dominates(I, At);
  }

  void census(BasicBlock &BB) {
    auto *Br = dyn_cast<CondBrInst>(BB.getTerminator());
    if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
      return;
    Value *Cond = Br->getCondition();
    Value *L, *R;
    // a && b: both hold on the true edge. a || b: both fail on the false edge.
    if (match(Cond, m_LogicalAnd(m_Value(L), m_Value(R)))) {
      checkLeaf(BB, Br, L, 1, R);
      checkLeaf(BB, Br, R, 1, L);
      return;
    }
    if (match(Cond, m_LogicalOr(m_Value(L), m_Value(R)))) {
      checkLeaf(BB, Br, L, 2, R);
      checkLeaf(BB, Br, R, 2, L);
      return;
    }
    checkLeaf(BB, Br, Cond, 3, nullptr);
  }

  void checkLeaf(BasicBlock &BB, CondBrInst *Br, Value *Cond, unsigned Edges,
                 Value *Sibling) {
    auto *IC = dyn_cast<ICmpInst>(Cond);
    if (!IC || !IC->isRelational())
      return;
    SmallVector<Orient, 2> Os;
    orients(IC, Br, Os, Edges, Sibling);
    if (Os.empty())
      return;
    if (rustcCheck(Br)) {
      ++S.Rustc; // already a front-end mem.check: never relabeled
      return;
    }
    ++S.Candidates;
    Reason Best = R_NoAccess;
    for (const Orient &O : Os) {
      SmallVector<Found, 2> Out;
      Reason R = tryOrient(O, Br, Out);
      CurO = nullptr;
      if (R == R_Num) {
        matched(BB, Br, IC, O, Out);
        return;
      }
      if (rank(R) > rank(Best))
        Best = R;
    }
    ++S.Rej[Best];
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                      << " -> " << ReasonName[Best] << "\n");
  }

  void matched(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC, const Orient &O,
               ArrayRef<Found> Out) {
    ++S.Matched;
    uint64_t Str = Out[0].Str;
    ++S.Match[Str];
    CallBase *NoRet;
    FailKind FK = failKind(&BB, O.Ok, O.Fail, NoRet);
    ++S.Fail[FK];
    // Exactness under CSetBounds of allocation-strength pairs (informational).
    if (Str == memannot::IS_AllocBytes || Str == memannot::IS_ElemCount ||
        Str == memannot::IS_ConstN || Str == memannot::IS_FieldPair) {
      auto *LC = dyn_cast<ConstantInt>(O.Lim);
      if (LC) {
        Value *B = Out[0].Base;
        unsigned AddrBits =
            DL.getIndexSizeInBits(B->getType()->getPointerAddressSpace());
        if (constExact(AddrBits, LC->getZExtValue() * Out[0].Esz,
                       B->getPointerAlignment(DL).value()))
          ++S.AllocExact;
        else
          ++S.AllocInexact;
      } else
        ++S.AllocDynamic;
    }
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                      << " -> match " << StrengthName[Str] << " fail="
                      << FailName[FK] << "\n");
    if (!InferLabel) {
      ++S.CensusOnly;
      return;
    }
    Value *Base = Out[0].Base;
    if (!avail(Base, Br) || !avail(O.Lim, Br) || O.Fail->isEHPad() ||
        !O.Lim->getType()->isIntegerTy()) {
      ++S.NoCarrier;
      return;
    }
    Plan P{&BB, O.Fail, nullptr, Base, O.Lim, Out[0].Esz,
           memannot::CHK_Index | memannot::CHKF_Inferred |
               (Str << memannot::CHKF_StrengthShift),
           {}};
    if (NoRet && O.Fail->getSinglePredecessor() == &BB &&
        !isa<IntrinsicInst>(NoRet) && !memannot::hasMemCheck(*NoRet) &&
        !isa<CallBrInst>(NoRet))
      P.Carrier = NoRet;
    // !mem.guard only on a GEP whose every user runs on the in-range edge: a
    // hoisted GEP shared with an unguarded sibling access is not covered.
    BasicBlockEdge E(&BB, O.Ok);
    for (const Found &Fd : Out) {
      bool AllDom = all_of(Fd.G->users(), [&](User *U) {
        auto *UI = dyn_cast<Instruction>(U);
        return UI && DT.dominates(E, UI->getParent());
      });
      if (AllDom && !Fd.G->getMetadata(memannot::GuardMD) &&
          Guarded.insert(Fd.G).second)
        P.Guards.push_back(Fd.G);
    }
    Plans.push_back(std::move(P));
  }

  bool apply() {
    if (Plans.empty())
      return false;
    Module &M = *F.getParent();
    LLVMContext &Ctx = M.getContext();
    Type *I64 = Type::getInt64Ty(Ctx);
    // Two leaves of one `and` share the failure edge: one carrier call (the
    // first label), one edge block.
    DenseMap<std::pair<BasicBlock *, BasicBlock *>, BasicBlock *> EdgeBlock;
    SmallPtrSet<CallBase *, 4> UsedCarrier;
    for (Plan &P : Plans)
      if (P.Carrier && !UsedCarrier.insert(P.Carrier).second)
        P.Carrier = nullptr;
    for (Plan &P : Plans) {
      uint64_t Site = NextSite++;
      Value *In[] = {P.Base, P.Len, ConstantInt::get(I64, P.Esz),
                     ConstantInt::get(I64, Site), ConstantInt::get(I64, P.Kind)};
      OperandBundleDef OB(memannot::TagCheck.str(), In);
      if (P.Carrier) {
        SmallVector<OperandBundleDef, 2> Bs;
        P.Carrier->getOperandBundlesAsDefs(Bs);
        Bs.push_back(OB);
        CallBase *N = CallBase::Create(P.Carrier, Bs, P.Carrier->getIterator());
        N->copyMetadata(*P.Carrier);
        N->takeName(P.Carrier);
        P.Carrier->replaceAllUsesWith(N);
        P.Carrier->eraseFromParent();
        ++S.LabeledCall;
      } else {
        // C error handling (return, goto, skip): the marker rides on an
        // llvm.mem.fact in the failure block. No user code runs, the error
        // path itself is untouched. A shared failure block gets its own
        // edge block so the marker's single predecessor is the check.
        BasicBlock *&Into = EdgeBlock[{P.Pred, P.Fail}];
        if (!Into) {
          Into = P.Fail;
          if (P.Fail->getSinglePredecessor() != P.Pred) {
            Into = SplitEdge(P.Pred, P.Fail);
            ++S.SplitEdges;
          }
        }
        Function *FactF =
            Intrinsic::getOrInsertDeclaration(&M, Intrinsic::mem_fact);
        CallInst::Create(FactF, {}, {OB}, "", Into->getFirstInsertionPt());
        ++S.LabeledFact;
      }
      MDNode *G = MDNode::get(
          Ctx, {ConstantAsMetadata::get(ConstantInt::get(I64, Site))});
      for (GetElementPtrInst *GEP : P.Guards)
        GEP->setMetadata(memannot::GuardMD, G);
    }
    return true;
  }

  bool run() {
    for (BasicBlock &BB : F)
      census(BB);
    return apply();
  }
};

void report(Module &M, const Stats &S) {
  if (!InferStats && InferStatsOut.empty())
    return;
  std::string Line;
  raw_string_ostream OS(Line);
  OS << "cheri-infer-bounds-checks: " << M.getModuleIdentifier()
     << " candidates=" << S.Candidates << " rustc_checks=" << S.Rustc;
  for (unsigned R = 0; R < R_Num; ++R)
    OS << " rej_" << ReasonName[R] << "=" << S.Rej[R];
  OS << " matched=" << S.Matched;
  for (unsigned K = 1; K < NumStrength; ++K)
    OS << " match_" << StrengthName[K] << "=" << S.Match[K];
  for (unsigned K = 0; K < FK_Num; ++K)
    OS << " fail_" << FailName[K] << "=" << S.Fail[K];
  OS << " labeled_call=" << S.LabeledCall << " labeled_fact=" << S.LabeledFact
     << " split_edges=" << S.SplitEdges << " no_carrier=" << S.NoCarrier
     << " census_only=" << S.CensusOnly << " alloc_exact=" << S.AllocExact
     << " alloc_inexact=" << S.AllocInexact
     << " alloc_dynamic=" << S.AllocDynamic << " mul_visible=" << S.MulVisible
     << " mul_may_wrap=" << S.MulMayWrap << "\n";
  if (InferStats)
    errs() << Line;
  if (!InferStatsOut.empty()) {
    std::error_code EC;
    raw_fd_ostream F(InferStatsOut, EC, sys::fs::OF_Append | sys::fs::OF_Text);
    if (!EC)
      F << Line;
  }
}
} // namespace

bool memannot::runCheriInferBoundsChecks(Module &M) {
  Stats S;
  TargetLibraryInfoImpl TLII(M.getTargetTriple());
  uint64_t NextSite = InferredSiteBase;
  bool Changed = false;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    TargetLibraryInfo TLI(TLII, &F);
    AssumptionCache AC(F);
    DominatorTree DT(F);
    LoopInfo LI(DT);
    ScalarEvolution SE(F, TLI, AC, DT, LI);
    AAResults AA(TLI);
    BasicAAResult BAR(M.getDataLayout(), F, TLI, AC, &DT);
    AA.addAAResult(BAR);
    FnInfer FI(F, TLI, DT, LI, SE, AA, S, NextSite);
    Changed |= FI.run();
  }
  report(M, S);
  return Changed;
}

PreservedAnalyses CheriInferBoundsChecksPass::run(Module &M,
                                                  ModuleAnalysisManager &) {
  if (!Always && !memannot::cheriInferBoundsChecksEnabled())
    return PreservedAnalyses::all();
  return memannot::runCheriInferBoundsChecks(M) ? PreservedAnalyses::none()
                                                : PreservedAnalyses::all();
}

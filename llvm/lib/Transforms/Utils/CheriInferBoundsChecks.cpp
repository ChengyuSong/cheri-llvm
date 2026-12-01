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
//
// [LLM-generated] Round 3 shapes (-cheri-infer-bounds-range, default on). The
// same four tests, with the "in range" proof done on byte offsets by SCEV:
//   (a) a signed index with no non-negative proof at the compare is accepted
//       for an access whose own index proves it: `zext nneg` of the index, or
//       a `nuw` GEP of the index or its sext (a negative index is poison
//       there, so the access is UB);
//   (b) pointer-range compares `p < end` / `p + k <= end` with end = gep(b,
//       n): the access [p', p'+size) ends at or below the compared pointer,
//       and p' is a forward cursor of b (b plus non-negative no-wrap steps);
//   (c) a counter checked while a different pointer advances: the exit count
//       of the check's exiting block bounds the iteration, and the access
//       pointer is an affine recurrence of the same loop;
//   (d) the length test of memcpy / memmove / memset / strlcpy / snprintf /
//       memchr ... : the access is [p, p + len), len taken from the call;
//   (e) eq / ne latches after rotation and countdown `n--` / `--nleft` loops,
//       through the same exit count.
// The pair (b, n, unit) still comes from the v1 strengths (allocation, const
// array, field pair, (ptr, int) parameters, len <= cap). New strength
// check_range: a constant limit on a field-like base (constant non-zero
// offset from a pointer, e.g. tptr->weekday[i]); the accesses are proved in
// [base, base + limit * esz), the field length itself is the C type.
// Accesses guarded by a round-3 match carry !mem.guard themselves (load,
// store, atomic, mem intrinsic or library call). Nothing is removed.
// v1 fix: a mem intrinsic through gep(b, i) is only guarded when its constant
// length fits the element (v1 ignored the length).
// Round 4 [LLM-generated]:
// ptr_diff: `i < (End - Begin) / esz` (cheri.cap.diff or ptrtoint sub, then
// ashr/lshr/sdiv/udiv by esz, or the byte difference when esz == 1) with the
// access Begin[i] of that same esz, Begin the very value the difference
// subtracts. The fact (Begin, D, esz) only claims i < D, which the compare
// proves (strict compares only; access size + constant offset <= esz; the
// GEP offset may not wrap). Nothing about End is needed for the fact: if End
// were below Begin, D is huge and the claim still holds. The pairing of End
// with Begin (that D * esz is the live range [Begin, End)) is either proved
// (End is Begin plus non-negative no-wrap steps) or the container convention
// that begin/end are two fields of one object (option
// -cheri-infer-bounds-ptr-diff-fields; that one is a naming assumption, not
// used by the fact or by the clamped narrowing). End loaded from another
// object, a different divisor, a non-strict compare, or a limit that is not
// the plain quotient are refused.
// deref_param: a constant limit L on a parameter at offset 0 with
// dereferenceable(N), L * esz <= N (std::array<T, L> by reference).
// Round 5 [LLM-generated]:
// loaded_pair: `i < n` guarding d[i] where n (through zext / trunc / lshr /
// and by constants) and d are both rooted in one object S: loaded from S at
// a constant offset, or (d only) a constant inbounds offset of S itself (an
// in-object buffer); a select is followed when both arms have the same root,
// and a select base needs a select limit on the same condition (the SSO
// long/short arms of std::string). The fact i < n is proved by the compare;
// that n counts d's elements is the class invariant of span / string_view /
// string (assumed; -cheri-infer-bounds-loaded-pair, default on). Strict
// compares only: string::operator[] allows i == size (the terminator) and
// stays unlabeled, since size + 1 is not proved not to wrap. A function that
// stores to either field itself is left to field_pair (refused here).
// SCEV: two recurrences of loops with no dominance between them are never
// subtracted (the v1 crash in getMinusSCEV).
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
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/LoopUtils.h"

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

static cl::opt<bool> InferRange(
    "cheri-infer-bounds-range", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 3 shapes: signed index with an access-side "
             "non-negative proof, pointer ranges, loop exit counts (co-induction, "
             "eq/ne latches, countdowns) and length-taking calls"));
static cl::opt<bool> InferCheckRange(
    "cheri-infer-bounds-check-range", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 3: label a constant limit on a field-like "
             "base (strength check_range). Round 8: off by default; the label "
             "claims the field has that length (the C type), an assumption. "
             "Proven-only, the same check is labeled unpaired."));

static cl::opt<bool> InferPtrDiff(
    "cheri-infer-bounds-ptr-diff", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 4: label i < (End - Begin) / esz on "
             "Begin[i] (strength ptr_diff)"));
static cl::opt<bool> InferPtrDiffFields(
    "cheri-infer-bounds-ptr-diff-fields", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 4: also pair End with Begin when both are "
             "loaded from the same object (container begin/end fields); the "
             "fact does not depend on it. Round 8: off by default (the pairing "
             "is the container invariant, an assumption)"));
static cl::opt<bool> InferDerefParam(
    "cheri-infer-bounds-deref-param", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 4: label a constant limit on a "
             "dereferenceable(N) parameter at offset 0 (strength deref_param). "
             "Round 8: off by default; dereferenceable(N) is the language rule "
             "that a reference names a whole object, an assumption"));
static cl::opt<bool> InferUsedParam(
    "cheri-infer-bounds-used-param", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 8: label i < n on p[i] for (ptr p, int n) "
             "parameters as a used pair (strength used_param). Off by default: "
             "that n counts p's elements is the caller's contract, an "
             "assumption. Proven-only, the check is labeled unpaired when the "
             "unpaired proof holds."));

static cl::opt<bool> InferLoadedPair(
    "cheri-infer-bounds-loaded-pair", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 5: label i < n on d[i] when d and n are "
             "both loaded from one object (strength loaded_pair; assumes the "
             "class invariant that n counts d's elements; the fact itself "
             "is proved by the compare). Round 8: off by default"));

static cl::opt<bool> InferOkCarrier(
    "cheri-infer-bounds-ok-carrier", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 5: when the base or limit is computed "
             "only after the check, put the marker (llvm.mem.fact) at the "
             "first guard in the in-range region"));

static cl::opt<bool> InferUnpaired(
    "cheri-infer-bounds-unpaired", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 6: label a proved check whose limit is "
             "not paired with the object (strength unpaired; detection only, "
             "nothing assumed)"));

static cl::opt<bool> InferRangeOrder(
    "cheri-infer-bounds-range-order", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 7: in a p != end loop with another exit "
             "(or a call that may not return), assume the iterator range is "
             "valid: the start reaches end by whole steps (first <= last). "
             "Round 8: off by default, and it also gates the single-exit "
             "argument (start past end only ends in UB: forward progress and "
             "inbounds poison are language rules). Proved without it only "
             "when entry guards put the start at or before end and the step "
             "divides the gap."));
static cl::opt<bool> InferNonEmpty(
    "cheri-infer-bounds-non-empty", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 7: label n != 0 before an access at d "
             "(d[0], proved; labeled unpaired unless a pairing is proved) and "
             "b != e before *b or e[-1] (front/back; needs "
             "-cheri-infer-bounds-range-order, off by default)"));
static cl::opt<bool> InferInclusive(
    "cheri-infer-bounds-inclusive", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 6: i <= n guarding p[i] is labeled with "
             "limit n + 1. Proved when n + 1 cannot wrap; for a loaded (data, "
             "size) pair (string's terminator) this ASSUMES element n exists "
             "(size < capacity), so n + 1 does not wrap. Round 8: that case "
             "needs -cheri-infer-bounds-loaded-pair (off by default); the "
             "default is the proved form only"));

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
                              "len_le_cap", "check_range", "ptr_diff",
                              "deref_param", "loaded_pair", "unpaired"};
constexpr unsigned NumStrength = memannot::IS_Unpaired + 1;

enum RootKind { RK_Heap, RK_Alloca, RK_Global, RK_Param };

struct Stats {
  unsigned Candidates = 0, Rustc = 0, Matched = 0;
  unsigned Rej[R_Num] = {};
  unsigned Match[NumStrength] = {};
  unsigned Fail[FK_Num] = {};
  unsigned LabeledCall = 0, LabeledFact = 0, SplitEdges = 0, NoCarrier = 0;
  unsigned LabeledOk = 0; // [LLM-generated] round 5: fact in the in-range region
  unsigned CensusOnly = 0;
  unsigned AllocExact = 0, AllocInexact = 0, AllocDynamic = 0;
  unsigned MulVisible = 0, MulMayWrap = 0;
  // [LLM-generated] Round 3.
  unsigned CandEq = 0;        // eq/ne compares tried as loop exits
  unsigned CandPtr = 0;       // pointer compares v1 had no reading for
  unsigned ShapeSignedNN = 0; // v1 shape, non-negative from the access
  unsigned ShapePtrRange = 0, ShapeCall = 0, ShapeLoopEC = 0, ShapeCoind = 0,
           ShapeCountdown = 0, ShapeEqLatch = 0, ShapeCheckRange = 0;
  // [LLM-generated] Round 4.
  unsigned PtrDiffDerived = 0, PtrDiffFields = 0; // how End pairs with Begin
  unsigned PtrDiffRej = 0;  // a (End - Begin) / k limit refused
  unsigned DerefSmall = 0;  // dereferenceable(N) below limit * esz
  unsigned LoadedSelect = 0; // round 5: loaded_pair through an SSO select
  unsigned LoadedWritten = 0; // round 5: loaded_pair refused, fields stored here
  unsigned Rebased = 0; // round 6: loop accesses proved from Root + const start
  unsigned InclProved = 0, InclAssumed = 0; // round 6: i <= n, limit n + 1
  unsigned EndLoop = 0; // round 6: p != end loops, limit end - base
  unsigned LoopPtrLt = 0, LowerPtr = 0, Clamp = 0, PhiFwd = 0; // round 9
  unsigned WidthRej = 0; // round 7: access wider than its element
  unsigned AlignedOff = 0;
  unsigned OrderProved = 0, OrderAssumed = 0, OrderRej = 0; // round 7
  unsigned NonEmptyInt = 0, NonEmptyPtr = 0; // round 7
  unsigned DiffLen = 0, CountCopy = 0, RestCopy = 0, PtrPlusK = 0; // round 7 // round 7: byte offset multiple of 2^tz below K
  unsigned NoMaterialize = 0; // round 6: no place for infer.base/infer.len
  unsigned KDiff = 0, PtrLt = 0; // round 6: K <= end - p; p < end (param end)
  unsigned ScevGuard = 0;     // SCEV subtractions refused (no loop dominance)
  unsigned MemLenRej = 0;     // v1 fix: mem intrinsic longer than the element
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
  SmallVector<Instruction *, 2> Guards; // GEPs (v1) or accesses (round 3)
  Instruction *OkAt = nullptr; // [LLM-generated] round 5: fact in the in-range region
  int64_t BaseOff = 0;         // [LLM-generated] round 6: base = Base + BaseOff
  bool LenPlus1 = false;       // [LLM-generated] round 6: limit is Len + 1
  bool LenEnd = false;         // [LLM-generated] round 6: limit is Len - Base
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
  SmallPtrSet<Instruction *, 8> Guarded;
  // [LLM-generated] Round 9: accesses proved only on the path from one check
  // (through a phi); labeled, never tagged as guarded.
  SmallPtrSet<Instruction *, 8> PathOnly;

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

  // [LLM-generated] Round 3: getMinusSCEV/getAddExpr assert when two
  // recurrences of loops with no dominance between them meet in one
  // expression (the v1 crash in checkLeaf). Refuse such pairs.
  struct LoopCollector {
    SmallPtrSet<const Loop *, 4> Ls;
    bool follow(const SCEV *X) {
      if (auto *AR = dyn_cast<SCEVAddRecExpr>(X))
        Ls.insert(AR->getLoop());
      return true;
    }
    bool isDone() const { return false; }
  };
  bool compatible(const SCEV *A, const SCEV *B) {
    LoopCollector CA, CB;
    visitAll(A, CA);
    visitAll(B, CB);
    for (const Loop *X : CA.Ls)
      for (const Loop *Y : CB.Ls)
        if (X != Y && !DT.dominates(X->getHeader(), Y->getHeader()) &&
            !DT.dominates(Y->getHeader(), X->getHeader())) {
          ++S.ScevGuard;
          return false;
        }
    return true;
  }
  const SCEV *minus(const SCEV *A, const SCEV *B) {
    if (!A || !B || isa<SCEVCouldNotCompute>(A) || isa<SCEVCouldNotCompute>(B))
      return nullptr;
    if (A->getType()->isPointerTy() != B->getType()->isPointerTy())
      return nullptr;
    if (!A->getType()->isPointerTy() && A->getType() != B->getType())
      return nullptr;
    if (!compatible(A, B))
      return nullptr;
    const SCEV *R = SE.getMinusSCEV(A, B);
    return isa<SCEVCouldNotCompute>(R) ? nullptr : R;
  }
  const SCEV *plus(const SCEV *A, const SCEV *B) {
    if (!A || !B || !compatible(A, B))
      return nullptr;
    return SE.getAddExpr(A, B);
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
        Fc.Bytes =
            minus(Fc.Bytes, SE.getMulExpr(K, SE.getConstant(IT, Str)));
      if (Fc.Count) {
        if (Str == Fc.CountEsz)
          Fc.Count = minus(Fc.Count, K);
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
      if (InferUsedParam && Fc.Offset0 && isa<Argument>(stripIntCasts(Lim)))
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
        if (Esz > 1 && compatible(LS, Fc.Bytes) &&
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
          compatible(LS, Fc.Count) &&
          SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, LS, Fc.Count, Ctx)) {
        R.Str = memannot::IS_LenLeCap;
        return R;
      }
      if (Fc.Bytes && Esz == 1 && compatible(LS, Fc.Bytes) &&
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
  // [LLM-generated] Round 6: X >= 0 (signed) by structure: non-negative
  // constants, sext/zext of a non-negative value, add/mul/addrec with a
  // no-wrap flag over non-negative operands, phis whose incoming values are
  // all non-negative (bounded depth), else value tracking.
  bool provedNN(const SCEV *X, SmallPtrSetImpl<const Value *> &Seen,
                unsigned Depth) {
    if (SE.isKnownNonNegative(X))
      return true;
    if (Depth > 6)
      return false;
    if (isa<SCEVSignExtendExpr>(X) || isa<SCEVZeroExtendExpr>(X))
      return provedNN(cast<SCEVCastExpr>(X)->getOperand(0), Seen, Depth + 1);
    if (auto *N = dyn_cast<SCEVNAryExpr>(X)) {
      if (!isa<SCEVAddExpr>(N) && !isa<SCEVMulExpr>(N) &&
          !isa<SCEVAddRecExpr>(N) && !isa<SCEVSMaxExpr>(N) &&
          !isa<SCEVUMinExpr>(N) && !isa<SCEVSMinExpr>(N))
        return false;
      if ((isa<SCEVAddExpr>(N) || isa<SCEVMulExpr>(N) ||
           isa<SCEVAddRecExpr>(N)) &&
          !N->hasNoSignedWrap() && !N->hasNoUnsignedWrap())
        return false;
      // Unsigned no-wrap of a sum of non-negatives may still exceed signed
      // max; only nsw keeps the result non-negative.
      if ((isa<SCEVAddExpr>(N) || isa<SCEVMulExpr>(N) ||
           isa<SCEVAddRecExpr>(N)) &&
          !N->hasNoSignedWrap())
        return false;
      for (const SCEV *Op : N->operands())
        if (!provedNN(Op, Seen, Depth + 1))
          return false;
      return true;
    }
    auto *U = dyn_cast<SCEVUnknown>(X);
    if (!U)
      return false;
    Value *V = U->getValue();
    if (!Seen.insert(V).second)
      return true; // cycle: induction on the other incoming values
    if (auto *PN = dyn_cast<PHINode>(V)) {
      for (Value *In : PN->incoming_values())
        if (!In->getType()->isIntegerTy() ||
            !provedNN(SE.getSCEV(In), Seen, Depth + 1))
          return false;
      return true;
    }
    if (auto *T = dyn_cast<TruncInst>(V)) {
      // trunc of a value known to fit below the narrow signed max.
      const SCEV *W = SE.getSCEV(T->getOperand(0));
      unsigned NB = T->getType()->getIntegerBitWidth();
      if (SE.getUnsignedRangeMax(W).ult(APInt::getOneBitSet(
              W->getType()->getIntegerBitWidth(), NB - 1)))
        return true;
      return false;
    }
    return isKnownNonNegative(V, SimplifyQuery(DL, &DT, nullptr, nullptr));
  }

  // [LLM-generated] Round 9: X >= 0 from a dominating branch at Ctx (any
  // condition that implies X >= 0 on the edge taken, e.g. x >= 0, x < n
  // unsigned with n >= 0, or a sibling and-ed condition).
  // [LLM-generated] Round 9: X > 0 at Ctx: no-wrap scaling of a value that a
  // dominating branch proves positive.
  bool posByGuard(Value *X, Instruction *Ctx, unsigned Depth = 0) {
    if (auto *C = dyn_cast<ConstantInt>(X))
      return C->getValue().isStrictlyPositive();
    if (Depth < 4) {
      Value *Y;
      const APInt *K;
      if (match(X, m_SExt(m_Value(Y))) || match(X, m_ZExt(m_Value(Y))) ||
          match(X, m_NSWShl(m_Value(Y), m_APInt(K))) ||
          (match(X, m_NSWMul(m_Value(Y), m_APInt(K))) &&
           K->isStrictlyPositive()))
        if (posByGuard(Y, Ctx, Depth + 1))
          return true;
    }
    return guardImplies(X, ICmpInst::ICMP_SGT,
                        Constant::getNullValue(X->getType()), Ctx);
  }

  bool guardImplies(Value *X, CmpInst::Predicate Pred, Constant *Z,
                    Instruction *Ctx) {
    if (!Ctx || !Ctx->getParent())
      return false;
    DomTreeNode *N = DT.getNode(Ctx->getParent());
    for (unsigned K = 0; N && N->getIDom() && K < 32; ++K, N = N->getIDom()) {
      BasicBlock *Dom = N->getIDom()->getBlock();
      auto *Br = dyn_cast<CondBrInst>(Dom->getTerminator());
      if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
        continue;
      for (bool T : {true, false}) {
        BasicBlockEdge E(Dom, Br->getSuccessor(T ? 0 : 1));
        if (!DT.dominates(E, Ctx->getParent()))
          continue;
        std::optional<bool> R =
            isImpliedCondition(Br->getCondition(), Pred, X, Z, DL, T);
        if (R && *R)
          return true;
      }
    }
    return false;
  }

  bool nnByGuard(Value *X, Instruction *Ctx) {
    if (!Ctx || !Ctx->getParent())
      return false;
    Constant *Z = Constant::getNullValue(X->getType());
    DomTreeNode *N = DT.getNode(Ctx->getParent());
    for (unsigned K = 0; N && N->getIDom() && K < 32; ++K, N = N->getIDom()) {
      BasicBlock *Dom = N->getIDom()->getBlock();
      auto *Br = dyn_cast<CondBrInst>(Dom->getTerminator());
      if (!Br)
        continue;
      for (bool T : {true, false}) {
        BasicBlockEdge E(Dom, Br->getSuccessor(T ? 0 : 1));
        if (Br->getSuccessor(0) == Br->getSuccessor(1) ||
            !DT.dominates(E, Ctx->getParent()))
          continue;
        std::optional<bool> R = isImpliedCondition(
            Br->getCondition(), ICmpInst::ICMP_SGE, X, Z, DL, T);
        if (R && *R)
          return true;
        // x <u n with n proved >= 0 (one level).
        Value *A, *B;
        CmpPredicate P;
        if (match(Br->getCondition(), m_ICmp(P, m_Value(A), m_Value(B)))) {
          if (!T)
            P = CmpInst::getInversePredicate(P);
          if (A != X && B == X) {
            std::swap(A, B);
            P = CmpInst::getSwappedPredicate(P);
          }
          if (A == X && (P == ICmpInst::ICMP_ULT || P == ICmpInst::ICMP_ULE) &&
              B->getType() == X->getType() &&
              isKnownNonNegative(B, SimplifyQuery(DL, &DT, nullptr, Br)))
            return true;
        }
      }
    }
    return false;
  }

  // [LLM-generated] Round 9: X >= 0 by IR structure. No-wrap flags are facts
  // (a wrapping operation yields poison). Phi cycles are proved by induction
  // over the non-cyclic incoming values; each incoming value is also tried
  // with the guards dominating its incoming edge.
  bool nnIR(Value *V, Instruction *Ctx, SmallPtrSetImpl<const Value *> &Seen,
            unsigned Depth) {
    if (!V->getType()->isIntegerTy())
      return false;
    if (auto *C = dyn_cast<ConstantInt>(V))
      return !C->isNegative();
    if (isKnownNonNegative(V, SimplifyQuery(DL, &DT, nullptr, Ctx)))
      return true;
    if (Ctx && nnByGuard(V, Ctx))
      return true;
    if (Depth > 12 || ++NNBudget > 400)
      return false;
    auto *I = dyn_cast<Instruction>(V);
    if (!I)
      return false;
    // Seen holds the values on the current proof path only: a phi met again
    // on the path closes a cycle (induction hypothesis); any other repeat is
    // re-proved.
    if (Seen.count(V))
      return isa<PHINode>(V);
    Seen.insert(V);
    bool Res = nnOp(I, Seen, Depth);
    Seen.erase(V);
    return Res;
  }
  unsigned NNBudget = 0;

  bool nnOp(Instruction *I, SmallPtrSetImpl<const Value *> &Seen,
            unsigned Depth) {
    auto R = [&](Value *W, Instruction *C2 = nullptr) {
      return nnIR(W, C2 ? C2 : I, Seen, Depth + 1);
    };
    switch (I->getOpcode()) {
    case Instruction::ZExt:
      return true;
    case Instruction::SExt:
      return R(I->getOperand(0));
    case Instruction::Add:
    case Instruction::Mul:
    case Instruction::Shl:
      return I->hasNoSignedWrap() && R(I->getOperand(0)) &&
             (I->getOpcode() == Instruction::Shl || R(I->getOperand(1)));
    case Instruction::LShr: {
      auto *C = dyn_cast<ConstantInt>(I->getOperand(1));
      return (C && !C->isZero()) || R(I->getOperand(0));
    }
    case Instruction::AShr:
    case Instruction::UDiv:
    case Instruction::SRem:
      return R(I->getOperand(0));
    case Instruction::SDiv:
      return R(I->getOperand(0)) && R(I->getOperand(1));
    case Instruction::URem:
    case Instruction::And:
      return R(I->getOperand(0)) || R(I->getOperand(1));
    case Instruction::Or:
    case Instruction::Xor:
      return R(I->getOperand(0)) && R(I->getOperand(1));
    case Instruction::Select:
      return R(I->getOperand(1)) && R(I->getOperand(2));
    case Instruction::PHI: {
      auto *PN = cast<PHINode>(I);
      for (unsigned K = 0, E = PN->getNumIncomingValues(); K < E; ++K)
        if (!R(PN->getIncomingValue(K),
               PN->getIncomingBlock(K)->getTerminator()))
          return false;
      return true;
    }
    case Instruction::Call:
      if (auto *II = dyn_cast<IntrinsicInst>(I))
        switch (II->getIntrinsicID()) {
        case Intrinsic::umin:
          return R(II->getArgOperand(0)) || R(II->getArgOperand(1));
        case Intrinsic::smax:
          return R(II->getArgOperand(0)) || R(II->getArgOperand(1));
        case Intrinsic::smin:
        case Intrinsic::umax:
          return R(II->getArgOperand(0)) && R(II->getArgOperand(1));
        default:
          break;
        }
      return false;
    default:
      return false;
    }
  }

  bool nonNeg(Value *V, Instruction *Ctx) {
    const SCEV *SV = SE.getSCEV(V);
    return SE.isKnownNonNegative(SV) ||
           [&] {
             SmallPtrSet<const Value *, 16> Seen;
             NNBudget = 0;
             return nnIR(V, Ctx, Seen, 0);
           }() ||
           SE.isKnownPredicateAt(ICmpInst::ICMP_SGE, SV,
                                 SE.getZero(SV->getType()), Ctx) ||
           isKnownNonNegative(V, SimplifyQuery(DL, &DT, nullptr, Ctx)) ||
           [&] { // [LLM-generated] round 6: phis, sext/zext, nsw by structure
             SmallPtrSet<const Value *, 16> Seen;
             return provedNN(SV, Seen, 0);
           }();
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
            const SCEV *Rest = minus(SVe, C);
            if (auto *Off = dyn_cast_or_null<SCEVConstant>(minus(SA, Rest))) {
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
        if (auto *Off = dyn_cast_or_null<SCEVConstant>(
                minus(SA, SE.getNoopOrZeroExtend(SX, T)))) {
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
  bool SignedNNUsed = false;    // round 3 (a) made the match

  // A constant non-zero offset from some pointer: a struct member.
  bool fieldBase(Value *B) {
    auto *FG = dyn_cast<GEPOperator>(B->stripPointerCasts());
    if (!FG || !FG->isInBounds())
      return false;
    APInt Off(DL.getIndexTypeSizeInBits(FG->getType()), 0);
    return FG->accumulateConstantOffset(DL, Off) && Off.isStrictlyPositive();
  }

  // [LLM-generated] Round 4: the access of I through G stays inside element
  // idx: constant trailing offset + access size <= Esz.
  bool accessInElem(Instruction &I, GetElementPtrInst *G, unsigned VarOp,
                    Type *ElemTy, uint64_t Esz) {
    SmallVector<Value *, 4> Idx = {
        ConstantInt::get(Type::getInt64Ty(F.getContext()), 0)};
    for (unsigned K = VarOp + 1, N = G->getNumOperands(); K < N; ++K)
      Idx.push_back(G->getOperand(K));
    int64_t In = DL.getIndexedOffsetInType(ElemTy, Idx);
    if (In < 0)
      return false;
    Type *T = nullptr;
    if (auto *Ld = dyn_cast<LoadInst>(&I))
      T = Ld->getType();
    else if (auto *St = dyn_cast<StoreInst>(&I))
      T = St->getValueOperand()->getType();
    else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I))
      T = RMW->getValOperand()->getType();
    else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I))
      T = CX->getNewValOperand()->getType();
    else if (auto *MI = dyn_cast<AnyMemIntrinsic>(&I)) {
      auto *LC = dyn_cast<ConstantInt>(MI->getLength());
      return LC && LC->getZExtValue() + uint64_t(In) <= Esz;
    }
    if (!T)
      return false;
    TypeSize TS = DL.getTypeStoreSize(T);
    return !TS.isScalable() && TS.getFixedValue() + uint64_t(In) <= Esz;
  }

  // [LLM-generated] Round 6: Lim = (E - P) [/ Div] as a capability difference
  // or ptrtoint subtraction, Div an exact power-of-two shift or division.
  bool ptrDiffParts(Value *Lim, Value *&E, Value *&P, uint64_t &Div) {
    Value *L = stripIntCasts(Lim), *Diff = nullptr;
    const APInt *C;
    Div = 1;
    if (match(L, m_Exact(m_AShr(m_Value(Diff), m_APInt(C)))) ||
        match(L, m_Exact(m_LShr(m_Value(Diff), m_APInt(C))))) {
      if (C->uge(32))
        return false;
      Div = uint64_t(1) << C->getZExtValue();
    } else if (match(L, m_Exact(m_SDiv(m_Value(Diff), m_APInt(C)))) ||
               match(L, m_Exact(m_UDiv(m_Value(Diff), m_APInt(C))))) {
      if (!C->isStrictlyPositive() || C->getActiveBits() > 32)
        return false;
      Div = C->getZExtValue();
    } else
      Diff = L;
    if (auto *II = dyn_cast<IntrinsicInst>(Diff);
        II && II->getIntrinsicID() == Intrinsic::cheri_cap_diff) {
      E = II->getArgOperand(0);
      P = II->getArgOperand(1);
      return true;
    }
    return match(Diff, m_Sub(m_PtrToInt(m_Value(E)), m_PtrToInt(m_Value(P))));
  }

  // [LLM-generated] Round 4: Lim is (End - B) / Esz (or End - B, Esz == 1).
  // Returns 1 when End derives from B, 2 for two fields of one object, 0 no.
  unsigned ptrDiffPair(Value *B, Value *Lim, uint64_t Esz) {
    Value *L = stripIntCasts(Lim), *Diff = nullptr;
    const APInt *C;
    uint64_t Div = 1;
    if (match(L, m_AShr(m_Value(Diff), m_APInt(C))) ||
        match(L, m_LShr(m_Value(Diff), m_APInt(C)))) {
      if (C->uge(63))
        return 0;
      Div = uint64_t(1) << C->getZExtValue();
    } else if (match(L, m_SDiv(m_Value(Diff), m_APInt(C))) ||
               match(L, m_UDiv(m_Value(Diff), m_APInt(C)))) {
      if (!C->isStrictlyPositive() || C->getActiveBits() > 63)
        return 0;
      Div = C->getZExtValue();
    } else
      Diff = L;
    Value *E = nullptr, *Bg = nullptr;
    if (auto *II = dyn_cast<IntrinsicInst>(Diff);
        II && II->getIntrinsicID() == Intrinsic::cheri_cap_diff) {
      E = II->getArgOperand(0);
      Bg = II->getArgOperand(1);
    } else if (!match(Diff, m_Sub(m_PtrToInt(m_Value(E)),
                                  m_PtrToInt(m_Value(Bg)))))
      return 0;
    // From here on the limit is a pointer difference: count refusals.
    if (Div != Esz || Bg->stripPointerCasts() != B->stripPointerCasts()) {
      LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName()
                        << ": ptr_diff refused: "
                        << (Div != Esz ? "divisor " : "other base ") << Div
                        << " esz " << Esz << "\n");
      ++S.PtrDiffRej;
      return 0;
    }
    if (forwardFrom(E, Bg))
      return 1;
    if (InferPtrDiffFields) {
      auto *LE = dyn_cast<LoadInst>(E->stripPointerCasts());
      auto *LB = dyn_cast<LoadInst>(Bg->stripPointerCasts());
      if (LE && LB && LE->isSimple() && LB->isSimple()) {
        unsigned W = DL.getIndexTypeSizeInBits(LE->getPointerOperandType());
        APInt OE(W, 0), OB(W, 0);
        Value *SE = LE->getPointerOperand()->stripAndAccumulateConstantOffsets(
            DL, OE, /*AllowNonInbounds=*/false);
        Value *SB = LB->getPointerOperand()->stripAndAccumulateConstantOffsets(
            DL, OB, /*AllowNonInbounds=*/false);
        if (SE == SB && OE != OB)
          return 2;
      }
    }
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName()
                      << ": ptr_diff refused: end not paired with begin\n");
    ++S.PtrDiffRej;
    return 0;
  }

  // [LLM-generated] Round 4: B is a dereferenceable(N) parameter at offset 0
  // and the constant Lim * Esz <= N.
  bool derefParam(Value *B, Value *Lim, uint64_t Esz) {
    auto *A = dyn_cast<Argument>(B->stripPointerCasts());
    auto *LC = dyn_cast<ConstantInt>(Lim);
    if (!A || !LC || LC->getValue().getActiveBits() > 63)
      return false;
    uint64_t N = A->getDereferenceableBytes();
    if (!N)
      return false;
    bool Ov = false;
    APInt Need =
        LC->getValue().zextOrTrunc(64).umul_ov(APInt(64, Esz), Ov);
    if (Ov || Need.ugt(N)) {
      ++S.DerefSmall;
      return false;
    }
    return true;
  }
  unsigned LastPtrDiff = 0; // 1 derived, 2 fields (stats)

  // [LLM-generated] Round 5: the object a loaded value comes from. Ptr: a
  // simple load from S + c, or (InObj) a constant inbounds offset of S.
  // Cond receives the select condition when a select is followed.
  Value *loadRoot(Value *V, bool IsPtr, Value *&Cond, unsigned D = 0) {
    if (D > 8)
      return nullptr;
    V = IsPtr ? V->stripPointerCasts() : V;
    if (!IsPtr) {
      const APInt *C;
      Value *X;
      if (match(V, m_ZExtOrSExt(m_Value(X))) || match(V, m_Trunc(m_Value(X))) ||
          match(V, m_LShr(m_Value(X), m_APInt(C))) ||
          match(V, m_And(m_Value(X), m_APInt(C))))
        return loadRoot(X, false, Cond, D + 1);
    }
    if (auto *SI = dyn_cast<SelectInst>(V)) {
      if (Cond && Cond != SI->getCondition())
        return nullptr;
      Cond = SI->getCondition();
      Value *C1 = Cond, *C2 = Cond;
      Value *A = loadRoot(SI->getTrueValue(), IsPtr, C1, D + 1);
      Value *B = loadRoot(SI->getFalseValue(), IsPtr, C2, D + 1);
      return A && A == B && C1 == Cond && C2 == Cond ? A : nullptr;
    }
    if (auto *LI = dyn_cast<LoadInst>(V)) {
      if (!LI->isSimple())
        return nullptr;
      unsigned W = DL.getIndexTypeSizeInBits(LI->getPointerOperandType());
      APInt Off(W, 0);
      Value *R = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, /*AllowNonInbounds=*/false);
      PairFields.push_back(Off.getSExtValue());
      return R;
    }
    if (IsPtr) {
      if (auto *G = dyn_cast<GEPOperator>(V); G && G->isInBounds()) {
        unsigned W = DL.getIndexTypeSizeInBits(G->getType());
        APInt Off(W, 0);
        if (G->accumulateConstantOffset(DL, Off) && !Off.isNegative())
          return G->getPointerOperand()->stripPointerCasts();
      }
    }
    return nullptr;
  }

  // [LLM-generated] Round 5: B and Lim both rooted in one object. A select
  // base needs a select limit on the same condition.
  SmallVector<int64_t, 4> PairFields; // offsets of the loads followed
  bool loadedPair(Value *B, Value *Lim) {
    PairFields.clear();
    Value *CB = nullptr, *CL = nullptr;
    Value *RB = loadRoot(B, true, CB);
    if (!RB)
      return false;
    Value *RL = loadRoot(Lim, false, CL);
    if (!RL || RL != RB || CB != CL)
      return false;
    // A function that writes one of these fields itself is left to the
    // visible field_pair analysis (the invariant is being set up here).
    for (Instruction &I : instructions(F)) {
      auto *St = dyn_cast<StoreInst>(&I);
      if (!St)
        continue;
      unsigned W = DL.getIndexTypeSizeInBits(St->getPointerOperandType());
      APInt Off(W, 0);
      Value *R = St->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, /*AllowNonInbounds=*/false);
      if (R == RB && is_contained(PairFields, Off.getSExtValue())) {
        ++S.LoadedWritten;
        return false;
      }
    }
    if (CB)
      ++S.LoadedSelect;
    return true;
  }

  struct Found {
    GetElementPtrInst *G;
    Value *Base;
    uint64_t Esz, Str;
    bool Incl = false; // [LLM-generated] round 6: limit Lim + 1 (i <= Lim)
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
    // [LLM-generated] Round 3 (a): without a proof at the compare, an access
    // may still prove idx >= 0 itself (zext nneg / nuw GEP); only such
    // accesses are guarded then.
    bool NN = true;
    if (O.NeedNonNeg && !nonNeg(O.V, Br) &&
        !siblingImplies(O, ICmpInst::ICMP_SGE, O.V,
                        Constant::getNullValue(O.V->getType()))) {
      if (O.PtrBase || !InferRange)
        return R_Signed;
      NN = false;
    }
    SignedNNUsed = false;
    CurO = &O;
    // [LLM-generated] Round 6: i <= n with a variable n reads as i < n + 1.
    bool Incl = InferInclusive && !O.Strict && !O.PtrBase &&
                O.Lim->getType()->isIntegerTy() && !isa<Constant>(O.Lim);
    Orient OS = O;
    if (Incl)
      OS.Strict = true;
    // n + 1 cannot wrap: from n's range, or i >= 0 and i <=s n (n <= smax).
    bool InclNoWrap =
        Incl && (O.Signed ||
                 !SE.getUnsignedRange(SE.getSCEV(O.Lim)).getUnsignedMax()
                      .isMaxValue());
    bool AnyIdx = false, AnyGuarded = false, Wrap = false, Ovf = false;
    bool SignedSkip = false;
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
        // [LLM-generated] Round 9: a rotated loop whose test guards the next
        // iteration through a header phi: the access sits in block J, its
        // index is a phi of J whose value on the path from this test (the
        // in-range successor itself, or its single trampoline into J) is the
        // tested value. On that path the index is the tested value.
        bool ViaPhi = false;
        if (auto *PN = dyn_cast<PHINode>(A);
            PN && I.getParent() == PN->getParent()) {
          BasicBlock *J = PN->getParent(), *From = nullptr;
          if (J == O.Ok)
            From = BB;
          else if (O.Ok->getSinglePredecessor() == BB &&
                   O.Ok->getSingleSuccessor() == J)
            From = O.Ok;
          if (From && PN->getBasicBlockIndex(From) >= 0 &&
              PN->getIncomingValueForBlock(From) == O.V &&
              (J != O.Ok || Br->getSuccessor(0) != Br->getSuccessor(1))) {
            ViaPhi = true;
            A = O.V;
            // The fact holds on this path only: never a guard (narrowing).
            PathOnly.insert(G);
          }
        }
        if (!indexInRange(Incl ? OS : O, A, Ovf))
          continue;
        if (!NN) {
          auto *ZI = dyn_cast<ZExtInst>(A);
          bool Own = (ZI && ZI->hasNonNeg()) ||
                     (G->hasNoUnsignedWrap() && !isa<ZExtInst>(A));
          if (!Own) {
            SignedSkip = true;
            continue;
          }
        }
        AnyIdx = true;
        if (!ViaPhi && !DT.dominates(E, I.getParent()))
          continue;
        S.PhiFwd += ViaPhi;
        AnyGuarded = true;
        Value *B = G->getPointerOperand();
        if (O.PtrBase &&
            B->stripPointerCasts() != O.PtrBase->stripPointerCasts())
          continue;
        uint64_t Esz = DL.getTypeAllocSize(ElemTy).getFixedValue();
        if (!Esz)
          continue;
        // [LLM-generated] Round 3 fix: a mem intrinsic covers [g, g + len);
        // only a constant length inside the element is guarded by idx.
        if (auto *MI = dyn_cast<AnyMemIntrinsic>(&I)) {
          SmallVector<Value *, 4> Idx = {
              ConstantInt::get(Type::getInt64Ty(F.getContext()), 0)};
          for (unsigned K = VarOp + 1, N = G->getNumOperands(); K < N; ++K)
            Idx.push_back(G->getOperand(K));
          int64_t In = DL.getIndexedOffsetInType(ElemTy, Idx);
          auto *LC = dyn_cast<ConstantInt>(MI->getLength());
          if (!LC || In < 0 || LC->getZExtValue() + uint64_t(In) > Esz) {
            ++S.MemLenRej;
            continue;
          }
        }
        // [LLM-generated] Round 7: every strength needs the access inside
        // element idx (constant trailing offset + access size <= Esz); a
        // wider access is not covered by base + n * Esz.
        if (!isa<AnyMemIntrinsic>(&I) &&
            !accessInElem(I, G, VarOp, ElemTy, Esz)) {
          ++S.WidthRej;
          continue;
        }
        if (Incl) {
          // Only strengths that hold for n + 1: the loaded pair (string's
          // terminator, assumed) or a proved n + 1 with no pairing.
          if (!(G->isInBounds() || G->hasNoUnsignedWrap()) ||
              !accessInElem(I, G, VarOp, ElemTy, Esz))
            continue;
          uint64_t IS = 0;
          if (InferLoadedPair && loadedPair(B, O.Lim))
            IS = memannot::IS_LoadedPair;
          else if (InclNoWrap && InferUnpaired)
            IS = memannot::IS_Unpaired;
          if (!IS)
            continue;
          if (!NN)
            SignedNNUsed = true;
          if (!Out.empty() && (Out[0].Base != B || Out[0].Esz != Esz))
            continue;
          bool Dup = false;
          for (Found &Fd : Out)
            Dup |= Fd.G == G;
          if (!Dup)
            Out.push_back({G, B, Esz, IS, true});
          continue;
        }
        MatchR R = matchBase(B, O.Lim, Esz, O.Signed, Br);
        Wrap |= R.Wrap;
        // [LLM-generated] Round 3: a constant limit on a field-like base.
        if (!R.Str && InferCheckRange && !O.PtrBase &&
            isa<ConstantInt>(O.Lim) && fieldBase(B))
          R.Str = memannot::IS_CheckRange;
        // [LLM-generated] Round 4: pointer difference and dereferenceable
        // parameter pairs. The access must stay inside element i and the GEP
        // offset may not wrap.
        // [LLM-generated] Round 8: a small constant limit K bounds i * esz
        // below K * esz without any no-wrap flag (check_range / deref_param
        // checks in their proven form).
        bool SmallK = false;
        if (auto *KC = dyn_cast<ConstantInt>(O.Lim))
          SmallK = KC->getValue().getActiveBits() <= 32 && Esz < (1u << 20);
        // [LLM-generated] Round 9: an index extended from 32 bits or fewer
        // cannot wrap i * esz either (esz < 2^20).
        if (auto *CI = dyn_cast<CastInst>(A);
            CI && (isa<SExtInst>(CI) || isa<ZExtInst>(CI)) &&
            CI->getSrcTy()->getIntegerBitWidth() <= 32 && Esz < (1u << 20) &&
            G->getNumIndices() == VarOp)
          SmallK = true;
        bool R4Ok = !R.Str && !O.PtrBase && O.Strict &&
                    (G->isInBounds() || G->hasNoUnsignedWrap() || SmallK) &&
                    accessInElem(I, G, VarOp, ElemTy, Esz);
        if (R4Ok && InferPtrDiff)
          if (unsigned K = ptrDiffPair(B, O.Lim, Esz)) {
            R.Str = memannot::IS_PtrDiff;
            LastPtrDiff = K;
          }
        if (!R.Str && R4Ok && InferDerefParam && derefParam(B, O.Lim, Esz))
          R.Str = memannot::IS_DerefParam;
        if (!R.Str && R4Ok && InferLoadedPair && !isa<Constant>(O.Lim) &&
            loadedPair(B, O.Lim))
          R.Str = memannot::IS_LoadedPair;
        // [LLM-generated] Round 6: proved, but no pairing.
        if (!R.Str && R4Ok && InferUnpaired)
          R.Str = memannot::IS_Unpaired;
        if (!R.Str)
          continue;
        if (!NN)
          SignedNNUsed = true;
        if (!Out.empty() && (Out[0].Base != B || Out[0].Esz != Esz))
          continue; // one marker per check: the first matched base
        bool Dup = false;
        for (Found &Fd : Out)
          Dup |= Fd.G == G;
        if (!Dup)
          Out.push_back({G, B, Esz, R.Str});
      }
    }
    if (!Out.empty()) {
      if (Out[0].Incl)
        ++(InclNoWrap ? S.InclProved : S.InclAssumed);
      return R_Num;
    }
    if (!NN)
      return R_Signed; // as v1: no proof at the compare, none from an access
    if (Ovf && !AnyIdx)
      return R_Overflow;
    (void)SignedSkip;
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

  // [LLM-generated] Round 3: " at file:line" of the compare (or branch).
  static std::string where(const Instruction *I, const Instruction *Alt) {
    std::string Str;
    raw_string_ostream OS(Str);
    const DebugLoc &DLc = I->getDebugLoc() ? I->getDebugLoc() : Alt->getDebugLoc();
    if (DLc)
      OS << " at " << DLc->getFilename() << ":" << DLc.getLine();
    return Str;
  }

  void checkLeaf(BasicBlock &BB, CondBrInst *Br, Value *Cond, unsigned Edges,
                 Value *Sibling) {
    auto *IC = dyn_cast<ICmpInst>(Cond);
    if (!IC)
      return;
    if (!IC->isRelational()) {
      // [LLM-generated] Round 3 (e): an eq / ne loop exit (rotated latch,
      // countdown). Only through the exit count; v1 never saw these.
      if (!InferRange || Edges != 3 || !IC->getOperand(0)->getType()->isIntOrPtrTy())
        return;
      Loop *L = LI.getLoopFor(&BB);
      // [LLM-generated] Round 7: !empty() before front()/back() (not a loop
      // exit).
      if (!(L && L->contains(Br->getSuccessor(0)) !=
                     L->contains(Br->getSuccessor(1))) &&
          !rustcCheck(Br)) {
        if (tryNonEmpty(BB, Br, IC)) {
          ++S.CandEq;
          return;
        }
      }
      if (!L || L->contains(Br->getSuccessor(0)) == L->contains(Br->getSuccessor(1)))
        return;
      if (rustcCheck(Br)) {
        ++S.Rustc;
        return;
      }
      ++S.CandEq;
      if (!tryRange(BB, Br, IC, Edges, nullptr))
        LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                          << " -> eq_no_match" << where(IC, Br) << "\n");
      return;
    }
    SmallVector<Orient, 2> Os;
    orients(IC, Br, Os, Edges, Sibling);
    bool PtrCmp = IC->getOperand(0)->getType()->isPointerTy();
    if (Os.empty() && !(InferRange && PtrCmp))
      return;
    if (rustcCheck(Br)) {
      ++S.Rustc; // already a front-end mem.check: never relabeled
      return;
    }
    if (Os.empty()) {
      // [LLM-generated] Round 3 (b): a pointer compare v1 had no reading for
      // (not two GEPs of one base). Counted apart from v1's candidates.
      ++S.CandPtr;
      if (!tryRange(BB, Br, IC, Edges, Sibling))
        LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                          << " -> ptr_no_match" << where(IC, Br) << "\n");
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
    if (InferRange && tryRange(BB, Br, IC, Edges, Sibling))
      return;
    ++S.Rej[Best];
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                      << " -> " << ReasonName[Best] << where(IC, Br) << "\n");
  }

  // ---- round 3: byte ranges by SCEV ---------------------------------------
  struct Acc {
    Instruction *I;
    Value *Ptr;
    const SCEV *Size; // bytes, in the pointer's index type
    bool ViaCall;     // a mem intrinsic or a library call with a length
    bool IsStore;
    // [LLM-generated] Round 7: Size = esz * idx read from a gep nuw (no
    // unsigned wrap in this access's context; not set on the SCEV node,
    // which is shared).
    bool MulNUW = false;
  };

  void accessesOf(Instruction &I, SmallVectorImpl<Acc> &Out) {
    auto Fixed = [&](Value *P, Type *T, bool St) {
      if (!P->getType()->isPointerTy() || !T->isSized())
        return;
      Type *IT = DL.getIndexType(P->getType());
      Out.push_back({&I, P,
                     SE.getConstant(IT, DL.getTypeStoreSize(T).getFixedValue()),
                     false, St});
    };
    auto Len = [&](Value *P, Value *L, bool St) {
      if (!P->getType()->isPointerTy() || !L->getType()->isIntegerTy())
        return;
      Type *IT = DL.getIndexType(P->getType());
      // [LLM-generated] Round 7: a length computed as a capability
      // difference cap.diff(X, Y) is the address difference X - Y; read it
      // through SCEV when both have one base (copy_n's (p + n) - p = n * esz).
      if (auto *II = dyn_cast<IntrinsicInst>(L))
        if (II->getIntrinsicID() == Intrinsic::cheri_cap_diff) {
          // gep nuw Y, idx (one index of esz bytes): idx * esz without
          // unsigned wrap (the nuw flag covers the scaled offset).
          if (auto *G = dyn_cast<GEPOperator>(II->getArgOperand(0)))
            if (G->hasNoUnsignedWrap() && G->getNumIndices() == 1 &&
                G->getPointerOperand() == II->getArgOperand(1) &&
                G->getSourceElementType()->isSized()) {
              uint64_t Esz =
                  DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
              Value *Idx = *G->idx_begin();
              if (Esz && Idx->getType()->getIntegerBitWidth() <=
                             IT->getIntegerBitWidth()) {
                ++S.DiffLen;
                const SCEV *IS = SE.getNoopOrZeroExtend(SE.getSCEV(Idx), IT);
                Out.push_back({&I, P,
                               Esz == 1 ? IS
                                        : SE.getMulExpr(SE.getConstant(IT, Esz),
                                                        IS),
                               true, St, true});
                return;
              }
            }
          const SCEV *X = SE.getSCEV(II->getArgOperand(0));
          const SCEV *Y = SE.getSCEV(II->getArgOperand(1));
          if (X->getType()->isPointerTy() && Y->getType() == X->getType() &&
              SE.getPointerBase(X) == SE.getPointerBase(Y)) {
            const SCEV *D = SE.getMinusSCEV(X, Y);
            if (!isa<SCEVCouldNotCompute>(D) &&
                D->getType()->getIntegerBitWidth() <= IT->getIntegerBitWidth()) {
              ++S.DiffLen;
              Out.push_back({&I, P, SE.getNoopOrZeroExtend(D, IT), true, St});
              return;
            }
          }
        }
      if (const SCEV *Sz = ext(L, IT))
        Out.push_back({&I, P, Sz, true, St});
    };
    if (auto *Ld = dyn_cast<LoadInst>(&I))
      return Fixed(Ld->getPointerOperand(), Ld->getType(), false);
    if (auto *St = dyn_cast<StoreInst>(&I))
      return Fixed(St->getPointerOperand(), St->getValueOperand()->getType(),
                   true);
    if (auto *R = dyn_cast<AtomicRMWInst>(&I))
      return Fixed(R->getPointerOperand(), R->getValOperand()->getType(), true);
    if (auto *X = dyn_cast<AtomicCmpXchgInst>(&I))
      return Fixed(X->getPointerOperand(), X->getNewValOperand()->getType(),
                   true);
    if (auto *MT = dyn_cast<AnyMemTransferInst>(&I)) {
      Len(MT->getRawDest(), MT->getLength(), true);
      Len(MT->getRawSource(), MT->getLength(), false);
      return;
    }
    if (auto *MS = dyn_cast<AnyMemSetInst>(&I))
      return Len(MS->getRawDest(), MS->getLength(), true);
    auto *CB = dyn_cast<CallBase>(&I);
    if (!CB || isa<IntrinsicInst>(CB))
      return;
    Function *Callee = CB->getCalledFunction();
    LibFunc LF;
    if (!Callee || !TLI.getLibFunc(*Callee, LF) || !TLI.has(LF))
      return;
    auto A = [&](unsigned K) { return CB->getArgOperand(K); };
    switch (LF) {
    case LibFunc_memcpy:
    case LibFunc_memmove:
      Len(A(0), A(2), true);
      Len(A(1), A(2), false);
      break;
    case LibFunc_memset:
      Len(A(0), A(2), true);
      break;
    case LibFunc_bcopy:
      Len(A(1), A(2), true);
      Len(A(0), A(2), false);
      break;
    case LibFunc_bzero:
      Len(A(0), A(1), true);
      break;
    case LibFunc_strlcpy:
    case LibFunc_strlcat:
    case LibFunc_strncpy:
      Len(A(0), A(2), true);
      break;
    case LibFunc_memchr:
      Len(A(0), A(2), false);
      break;
    case LibFunc_memcmp:
    case LibFunc_bcmp:
      Len(A(0), A(2), false);
      Len(A(1), A(2), false);
      break;
    case LibFunc_snprintf:
    case LibFunc_vsnprintf:
    case LibFunc_fgets:
    case LibFunc_fgets_unlocked:
      Len(A(0), A(1), true);
      break;
    default:
      break;
    }
  }

  // P is R plus non-negative, non-wrapping steps (through PHIs and selects).
  DenseMap<std::pair<Value *, Value *>, int> FwdMemo; // 1 yes, 0 no, 2 busy
  bool forwardFrom(Value *P, Value *R, unsigned D = 0) {
    P = P->stripPointerCasts();
    R = R->stripPointerCasts();
    if (P == R)
      return true;
    auto Key = std::make_pair(P, R);
    auto It = FwdMemo.find(Key);
    if (It != FwdMemo.end())
      return It->second != 0; // busy: a PHI cycle, decided by its entries
    if (D > 16)
      return false;
    FwdMemo[Key] = 2;
    bool Ok = false;
    if (auto *G = dyn_cast<GEPOperator>(P)) {
      bool NonNeg = G->hasNoUnsignedWrap();
      if (!NonNeg && G->isInBounds())
        NonNeg = all_of(G->indices(), [&](Value *Ix) {
          return isKnownNonNegative(Ix, SimplifyQuery(DL));
        });
      Ok = NonNeg && forwardFrom(G->getPointerOperand(), R, D + 1);
    } else if (auto *PN = dyn_cast<PHINode>(P)) {
      Ok = all_of(PN->incoming_values(),
                  [&](Value *In) { return forwardFrom(In, R, D + 1); });
    } else if (auto *SI = dyn_cast<SelectInst>(P)) {
      Ok = forwardFrom(SI->getTrueValue(), R, D + 1) &&
           forwardFrom(SI->getFalseValue(), R, D + 1);
    }
    FwdMemo[Key] = Ok;
    return Ok;
  }

  // A non-negative constant D with Hi - Lo == D (so Lo <= Hi for every
  // object smaller than 2^62 bytes).
  bool constLE(const SCEV *Lo, const SCEV *Hi) {
    auto *D = dyn_cast_or_null<SCEVConstant>(minus(Hi, Lo));
    return D && !D->getAPInt().isNegative() &&
           D->getAPInt().ule(APInt::getOneBitSet(64, 62).zextOrTrunc(
               D->getAPInt().getBitWidth()));
  }

  bool CurEqExit = false; // [LLM-generated] round 6: access in a p != end loop
  struct Hit {
    Value *Base, *Len;
    uint64_t Esz, Str;
    SmallVector<Instruction *, 4> Accs;
    bool Store = false;
    unsigned Shape = 0;
    int64_t BaseOff = 0; // [LLM-generated] round 6: base is Base + BaseOff bytes
    bool LenEnd = false; // [LLM-generated] round 6: Len is an end pointer
  };
  enum : unsigned {
    SH_PtrRange = 1,
    SH_Call = 2,
    SH_LoopEC = 4,
    SH_Coind = 8,
    SH_Countdown = 16,
    SH_EqLatch = 32
  };

  /// [LLM-generated] Round 7: the eq exit test \p Br is the only way out of
  /// \p L (see the p != end rules); otherwise the valid-range assumption.
  DenseMap<Loop *, bool> OnlyExitCache;
  bool orderOK(Loop *L, CondBrInst *Br) {
    auto It = OnlyExitCache.find(L);
    bool Only;
    if (It != OnlyExitCache.end()) {
      Only = It->second;
    } else {
      Only = true;
      for (BasicBlock *B : L->blocks())
        for (Instruction &I : *B)
          if (!isGuaranteedToTransferExecutionToSuccessor(&I)) {
            Only = false;
            break;
          }
      OnlyExitCache[L] = Only;
    }
    // [LLM-generated] Round 8: the single-exit argument relies on forward
    // progress and inbounds poison (language rules), so it counts as the
    // range-order assumption.
    if (Only && L->getExitingBlock() == Br->getParent() && InferRangeOrder) {
      ++S.OrderAssumed;
      return true;
    }
    // Or the entry guards order the start before E (after it, counting
    // down) and E - start is a multiple of the step: step 1, or both known
    // aligned to it.
    if (auto *IC = dyn_cast<ICmpInst>(Br->getCondition()))
      for (unsigned XI : {0u, 1u}) {
        auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(IC->getOperand(XI)));
        const SCEV *ES = SE.getSCEV(IC->getOperand(1 - XI));
        if (!XR || XR->getLoop() != L || !XR->isAffine() ||
            !SE.isLoopInvariant(ES, L))
          continue;
        auto *St = dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE));
        if (!St || St->getAPInt().isZero() ||
            St->getAPInt().getSignificantBits() > 16)
          continue;
        int64_t StV = St->getAPInt().getSExtValue();
        uint64_t A = StV < 0 ? -StV : StV;
        bool Whole = A == 1;
        if (!Whole && isPowerOf2_64(A)) {
          unsigned TZ = Log2_64(A);
          Whole = SE.getMinTrailingZeros(XR->getStart()) >= TZ &&
                  SE.getMinTrailingZeros(ES) >= TZ;
        }
        // (A rotated test X = phi + step: phi0 < E gives X0 <= E, the
        // recurrence not wrapping.)
        const SCEV *Prev = SE.getMinusSCEV(XR->getStart(), St);
        bool NW = XR->hasNoSelfWrap() || XR->hasNoUnsignedWrap();
        if (Whole &&
            (SE.isLoopEntryGuardedByCond(
                 L, StV > 0 ? ICmpInst::ICMP_ULE : ICmpInst::ICMP_UGE,
                 XR->getStart(), ES) ||
             (NW && SE.isLoopEntryGuardedByCond(
                        L, StV > 0 ? ICmpInst::ICMP_ULT : ICmpInst::ICMP_UGT,
                        Prev, ES)))) {
          ++S.OrderProved;
          return true;
        }
      }
    if (InferRangeOrder) {
      ++S.OrderAssumed;
      return true;
    }
    return false;
  }

  /// [LLM-generated] Round 7: front()/back() after !empty().
  /// - n != 0 with an access at d (size sz): n >= 1, so [d, d + sz) lies in
  ///   [d, d + n * sz). Proved; the strength says how d and n are paired
  ///   (loaded pair, used param), unpaired otherwise.
  /// - b != e (pointers) with an access at b (front) or at e - sz (back):
  ///   [b, e) is a valid range of sz-byte elements only under the
  ///   valid-range assumption (-cheri-infer-bounds-range-order: b <= e and
  ///   e - b a multiple of sz); then b + sz <= e. Limit e - b.
  bool lenEvidence(Value *D, Value *X) {
    const SCEV *XS = SE.getSCEV(X);
    for (Instruction &I : instructions(F)) {
      SmallVector<Acc, 2> As;
      accessesOf(I, As);
      for (const Acc &A : As) {
        const SCEV *PS = SE.getSCEV(A.Ptr);
        auto *B = dyn_cast<SCEVUnknown>(SE.getPointerBase(PS));
        if (!B || B->getValue() != D)
          continue;
        auto Has = [&](const SCEV *E) {
          return SCEVExprContains(E, [&](const SCEV *Y) {
            if (Y == XS)
              return true;
            if (auto *C = dyn_cast<SCEVCastExpr>(Y))
              return C->getOperand(0) == XS;
            return false;
          });
        };
        if (Has(PS) || Has(A.Size))
          return true;
      }
    }
    return false;
  }

  bool endsPaired(Value *P, Value *Q) {
    if (isa<Argument>(P) && isa<Argument>(Q))
      return true;
    auto *LP = dyn_cast<LoadInst>(P), *LQ = dyn_cast<LoadInst>(Q);
    if (!LP || !LQ || LP->isVolatile() || LQ->isVolatile())
      return false;
    const SCEV *AP = SE.getSCEV(LP->getPointerOperand());
    const SCEV *AQ = SE.getSCEV(LQ->getPointerOperand());
    return SE.getPointerBase(AP) == SE.getPointerBase(AQ) &&
           isa<SCEVConstant>(SE.getMinusSCEV(AQ, AP)) && AP != AQ;
  }

  // [LLM-generated] Round 9: a library hardening trap (llvm.trap,
  // __builtin_verbose_trap, libc++'s verbose abort), not assert() or abort().
  static bool hardeningTrap(CallBase *CB) {
    if (auto *II = dyn_cast<IntrinsicInst>(CB))
      return II->getIntrinsicID() == Intrinsic::trap ||
             II->getIntrinsicID() == Intrinsic::ubsantrap;
    Function *Fn = CB->getCalledFunction();
    return Fn && Fn->getName().contains("libcpp_verbose_abort");
  }

  bool tryNonEmpty(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC) {
    if (!InferNonEmpty)
      return false;
    Value *X = IC->getOperand(0), *Y = IC->getOperand(1);
    BasicBlock *Ok = Br->getSuccessor(IC->getPredicate() == ICmpInst::ICMP_EQ);
    BasicBlock *Fail = Br->getSuccessor(IC->getPredicate() != ICmpInst::ICMP_EQ);
    if (Ok == Fail)
      return false;
    bool Ptr = X->getType()->isPointerTy();
    if (Ptr && (isa<Constant>(X) || isa<Constant>(Y) || !InferRangeOrder))
      return false;
    if (!Ptr) {
      if (isa<ConstantInt>(X))
        std::swap(X, Y);
      auto *Z = dyn_cast<ConstantInt>(Y);
      if (!Z || !Z->isZero() || isa<Constant>(X))
        return false;
    }
    BasicBlockEdge E(&BB, Ok);
    SmallVector<Hit, 4> Hits;
    CallBase *NoRet = nullptr;
    bool AbortFail = !Ptr && failKind(&BB, Ok, Fail, NoRet) == FK_Abort &&
                     NoRet && hardeningTrap(NoRet);
    for (Instruction &I : instructions(F)) {
      SmallVector<Acc, 2> As;
      accessesOf(I, As);
      for (const Acc &A : As) {
        if (!DT.dominates(E, I.getParent()))
          continue;
        auto *SzC = dyn_cast<SCEVConstant>(A.Size);
        if (!SzC || SzC->getAPInt().isZero() ||
            SzC->getAPInt().getActiveBits() > 16)
          continue;
        uint64_t Sz = SzC->getAPInt().getZExtValue();
        const SCEV *PS = SE.getSCEV(A.Ptr);
        if (Ptr) {
          for (unsigned K : {0u, 1u}) {
            Value *P = K ? Y : X, *Q = K ? X : Y;
            if (P->getType() != A.Ptr->getType())
              continue;
            // Only a begin/end pair: two fields of one object (loads at
            // constant offsets from the same base) or two parameters.
            if (!endsPaired(P, Q))
              continue;
            bool Front = PS == SE.getSCEV(P);
            bool Back = !Front && PS == SE.getMinusSCEV(SE.getSCEV(Q), SzC);
            if (!Front && !Back)
              continue;
            ++S.OrderAssumed;
            ++S.NonEmptyPtr;
            addHit(Hits, P, Q, 1, memannot::IS_Unpaired, A, SH_PtrRange, 0,
                   /*LenEnd=*/true);
            break;
          }
          continue;
        }
        // n != 0: the access exactly at a pointer d (no offset).
        auto *B0 = dyn_cast<SCEVUnknown>(PS);
        if (!B0 || X->getType()->getIntegerBitWidth() >
                       DL.getIndexTypeSizeInBits(A.Ptr->getType()))
          continue;
        Value *D = B0->getValue();
        // n must act as d's length somewhere in the function (an offset or a
        // length of an access based on d mentions n: d[n - 1], d[n >> 1],
        // memcpy(d, .., n)); a flag or a divisor tested against 0 is not a
        // bounds check.
        // [LLM-generated] Round 9: or the test guards a trap (a hardening
        // assert): the compare exists only as a check.
        if (!lenEvidence(D, X) && !AbortFail)
          continue;
        MatchR M = matchBase(D, X, Sz, false, Br);
        // Round 8: proven-only, an unpaired label (n >= 1 is all the fact
        // needs; the pairing is not claimed).
        if (!M.Str && InferUnpaired && !M.Wrap)
          M.Str = memannot::IS_Unpaired;
        if (!M.Str)
          continue;
        ++S.NonEmptyInt;
        addHit(Hits, D, X, Sz, M.Str, A, 0);
      }
    }
    if (Hits.empty())
      return false;
    Hit *Best = &Hits[0];
    for (Hit &H : Hits)
      if ((H.Str != memannot::IS_Unpaired && Best->Str == memannot::IS_Unpaired) ||
          H.Accs.size() > Best->Accs.size())
        Best = &H;
    Best->Shape |= SH_EqLatch;
    matchedRange(BB, Br, IC, Ok, Fail, *Best);
    return true;
  }

  bool tryRange(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC, unsigned Edges,
                Value *Sibling) {
    (void)Sibling;
    bool Rel = IC->isRelational();
    CmpInst::Predicate P = IC->getPredicate();
    Loop *L = LI.getLoopFor(&BB);
    for (bool TrueEdge : {true, false}) {
      if (!(Edges & (TrueEdge ? 1 : 2)))
        continue;
      BasicBlock *Ok = Br->getSuccessor(TrueEdge ? 0 : 1);
      BasicBlock *Fail = Br->getSuccessor(TrueEdge ? 1 : 0);
      // Relational reading on this edge: V < Lim (Strict) / V <= Lim.
      std::optional<Orient> O;
      if (Rel) {
        CmpInst::Predicate Q = TrueEdge ? P : CmpInst::getInversePredicate(P);
        Orient X;
        X.Ok = Ok;
        X.Fail = Fail;
        X.Signed = ICmpInst::isSigned(Q);
        Value *A = IC->getOperand(0), *B = IC->getOperand(1);
        bool Good = true;
        switch (ICmpInst::getUnsignedPredicate(Q)) {
        case ICmpInst::ICMP_ULT: X.V = A, X.Lim = B, X.Strict = true; break;
        case ICmpInst::ICMP_ULE: X.V = A, X.Lim = B, X.Strict = false; break;
        case ICmpInst::ICMP_UGT: X.V = B, X.Lim = A, X.Strict = true; break;
        case ICmpInst::ICMP_UGE: X.V = B, X.Lim = A, X.Strict = false; break;
        default: Good = false;
        }
        Value *PE, *PP;
        uint64_t PD;
        // [LLM-generated] Round 6: K <= end - p (a constant needed length).
        bool KDiff = Good && InferUnpaired && isa<ConstantInt>(X.V) &&
                     !cast<ConstantInt>(X.V)->isNegative() &&
                     X.Lim->getType()->isIntegerTy() &&
                     ptrDiffParts(X.Lim, PE, PP, PD);
        if (Good && (!isa<Constant>(X.V) || KDiff) &&
            (!X.Signed || X.V->getType()->isPointerTy() || KDiff ||
             nonNeg(X.V, Br)))
          O = X;
      }
      // Loop exit reading: the iteration count of this exiting block.
      const SCEV *EC = nullptr;
      bool EqExit = false; // [LLM-generated] round 6: p != end exit test
      if (Edges == 3 && L && L->contains(Ok) && !L->contains(Fail) &&
          L->getLoopLatch() && DT.dominates(&BB, L->getLoopLatch())) {
        EqExit = IC->isEquality() && InferUnpaired &&
                 IC->getOperand(0)->getType()->isPointerTy();
        // The compare must test an induction of this loop (a counter or a
        // cursor). A sentinel test of loaded data (`while (t->key != 0)`)
        // can have an exit count too (SCEV simulates a constant table), but
        // it is not a bounds check.
        bool IV = any_of(IC->operands(), [&](Value *X) {
          auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X));
          return XR && XR->getLoop() == L;
        });
        const SCEV *X =
            IV ? SE.getExitCount(L, &BB, ScalarEvolution::SymbolicMaximum)
               : SE.getCouldNotCompute();
        if (!isa<SCEVCouldNotCompute>(X) && X->getType()->isIntegerTy())
          EC = X;
      }
      if (!O && !EC && !EqExit)
        continue;
      BasicBlockEdge E(&BB, Ok);
      SmallVector<Hit, 4> Hits;
      for (Instruction &I : instructions(F)) {
        SmallVector<Acc, 2> As;
        accessesOf(I, As);
        if (As.empty())
          continue;
        bool Dom = DT.dominates(E, I.getParent());
        bool InL = EC && LI.getLoopFor(I.getParent()) == L;
        bool InLE = EqExit && L->contains(&I);
        bool InOk = O && I.getParent() == Ok; // round 9: lowerPtr via a phi
        if (!Dom && !InL && !InLE && !InOk)
          continue;
        for (const Acc &A : As)
          {
            CurEqExit = InLE;
            rangeAccess(A, O ? &*O : nullptr, Dom, InL ? EC : nullptr, L, IC,
                        Br, Hits);
            CurEqExit = false;
          }
      }
      if (Hits.empty() && O && Rel && InferUnpaired)
        loopPtrLt(*O, L, &BB, IC, Br, Hits);
      if (Hits.empty())
        continue;
      // One marker per check: prefer a paired limit (round 6), then a
      // written base, then the most accesses.
      Hit *Best = &Hits[0];
      auto Paired = [](const Hit &H) {
        return H.Str != memannot::IS_Unpaired;
      };
      for (Hit &H : Hits)
        if ((Paired(H) && !Paired(*Best)) ||
            (Paired(H) == Paired(*Best) &&
             ((H.Store && !Best->Store) ||
              (H.Store == Best->Store && H.Accs.size() > Best->Accs.size()))))
          Best = &H;
      if (!Rel)
        Best->Shape |= SH_EqLatch;
      matchedRange(BB, Br, IC, Ok, Fail, *Best);
      return true;
    }
    return false;
  }

  // [LLM-generated] Round 9: a pointer loop X <u E (E loop-invariant) in the
  // exiting block BB that dominates the only latch, with the in-loop edge Ok.
  // Header phi Ph = {S0, +, st} (st a power of two, no wrap), X = Ph + x0,
  // an access at Ph + d (d >= 0, constant size sz) in L itself. E - S0 is a
  // multiple of st (SCEV multiple, or both aligned to st), so a passed test
  // gives Ph + x0 + st <= E.
  //  - access dominated by Ok: needs d + sz <= x0 + st;
  //  - otherwise iteration i >= 1 follows a passed test: d + sz <= x0, and
  //    iteration 0 needs the loop entry guarded by S0 + d + sz <= E
  //    (S0 <u E proved at entry and d + sz <= st).
  // The accesses lie in [S0, E): limit E - S0 (unpaired). Nothing here
  // assumes the range is valid: every bound is a test or a flag in the IR.
  void loopPtrLt(const Orient &O, Loop *L, BasicBlock *BB, ICmpInst *IC,
                 CondBrInst *Br, SmallVectorImpl<Hit> &Hits) {
    if (!L || !O.Strict || O.Signed || !O.V->getType()->isPointerTy() ||
        !L->contains(O.Ok) || L->contains(O.Fail) || !L->getLoopLatch() ||
        !DT.dominates(BB, L->getLoopLatch()) || !L->getLoopPredecessor())
      return;
    (void)IC;
    Value *E = O.Lim;
    const SCEV *ES = SE.getSCEV(E);
    if (!SE.isLoopInvariant(ES, L) || E->getType() != O.V->getType())
      return;
    auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(O.V));
    if (!XR || XR->getLoop() != L || !XR->isAffine())
      return;
    auto *StC = dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE));
    if (!StC || !StC->getAPInt().isStrictlyPositive() ||
        !StC->getAPInt().isPowerOf2() || StC->getAPInt().ugt(4096))
      return;
    uint64_t St = StC->getAPInt().getZExtValue();
    BasicBlock *Pred = L->getLoopPredecessor();
    for (PHINode &Ph : L->getHeader()->phis()) {
      if (Ph.getType() != E->getType())
        continue;
      auto *PhR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(&Ph));
      if (!PhR || PhR->getLoop() != L || PhR->getStepRecurrence(SE) != StC ||
          !(PhR->hasNoUnsignedWrap() || PhR->hasNoSelfWrap()))
        continue;
      auto *X0C = dyn_cast<SCEVConstant>(SE.getMinusSCEV(XR, PhR));
      if (!X0C || X0C->getAPInt().isNegative() ||
          X0C->getAPInt().getActiveBits() > 32)
        continue;
      int64_t X0 = X0C->getAPInt().getSExtValue();
      if (X0 % int64_t(St))
        continue; // X itself must stay a multiple of st away from E
      Value *S0 = Ph.getIncomingValueForBlock(Pred);
      const SCEV *S0S = SE.getSCEV(S0);
      // E - S0 is a multiple of st.
      bool Mult = false;
      const SCEV *Diff = SE.getMinusSCEV(ES, S0S);
      if (!isa<SCEVCouldNotCompute>(Diff) &&
          SE.getConstantMultiple(Diff).urem(St) == 0)
        Mult = true;
      if (!Mult)
        Mult = getKnownAlignment(S0, DL, Pred->getTerminator(), nullptr, &DT)
                       .value() >= St &&
               getKnownAlignment(E, DL, Br, nullptr, &DT).value() >= St;
      if (!Mult)
        continue;
      bool EntryLt = SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_ULT, S0S, ES);
      if (!EntryLt && !isa<SCEVCouldNotCompute>(Diff)) {
        // E = gep inbounds/nuw S0, off with off > 0 at entry: E >u S0.
        auto *EG = dyn_cast<GEPOperator>(E);
        EntryLt = EG && (EG->isInBounds() || EG->hasNoUnsignedWrap()) &&
                  EG->getPointerOperand() == S0 && EG->getNumIndices() == 1 &&
                  (SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_SGT, Diff,
                                               SE.getZero(Diff->getType())) ||
                   posByGuard(EG->getOperand(1),
                              &*L->getHeader()->getFirstNonPHIIt()));
      }
      unsigned Before = Hits.size();
      for (BasicBlock *LB : L->blocks()) {
        if (LI.getLoopFor(LB) != L)
          continue;
        for (Instruction &I : *LB) {
          SmallVector<Acc, 2> As;
          accessesOf(I, As);
          for (const Acc &A : As) {
            auto *SzC = dyn_cast<SCEVConstant>(A.Size);
            if (!SzC || A.Ptr->getType() != E->getType() ||
                SzC->getAPInt().getActiveBits() > 32)
              continue;
            auto *DC = dyn_cast<SCEVConstant>(
                SE.getMinusSCEV(SE.getSCEV(A.Ptr), PhR));
            if (!DC || DC->getAPInt().isNegative() ||
                DC->getAPInt().getActiveBits() > 32)
              continue;
            int64_t D = DC->getAPInt().getSExtValue();
            int64_t Sz = SzC->getAPInt().getSExtValue();
            bool Dom = DT.dominates(BasicBlockEdge(BB, O.Ok), LB);
            bool Ok = Dom ? D + Sz <= X0 + int64_t(St)
                          : (D + Sz <= X0 && EntryLt && D + Sz <= int64_t(St));
            if (!Ok)
              continue;
            addHit(Hits, S0, E, 1, memannot::IS_Unpaired, A,
                   SH_LoopEC | SH_PtrRange, 0, /*LenEnd=*/true);
          }
        }
      }
      if (Hits.size() > Before) {
        ++S.LoopPtrLt;
        return;
      }
    }
  }

  void addHit(SmallVectorImpl<Hit> &Hits, Value *Base, Value *Len,
              uint64_t Esz, uint64_t Str, const Acc &A, unsigned Shape,
              int64_t BaseOff = 0, bool LenEnd = false) {
    for (Hit &H : Hits)
      if (H.Base == Base && H.Len == Len && H.Esz == Esz &&
          H.BaseOff == BaseOff && H.LenEnd == LenEnd) {
        if (!is_contained(H.Accs, A.I))
          H.Accs.push_back(A.I);
        H.Store |= A.IsStore;
        H.Shape |= Shape;
        return;
      }
    Hit H{Base, Len, Esz, Str, {A.I}, A.IsStore, Shape, BaseOff, LenEnd};
    Hits.push_back(H);
  }

  // [LLM-generated] Round 9: lower bound, Q < P then an access at P + d
  // (d < 0, d + size <= 0): `*--p` after p > first. P - Q is a positive
  // multiple of m (SCEV multiple or the alignment of both), so P - Q >= m >=
  // -d and the access lies in [Q, P). Limit P - Q (unpaired). The access is
  // dominated by the in-range edge, or sits in the in-range successor itself
  // at Ph + d where Ph is a phi whose value on this edge is P (a rotated
  // loop: each incoming value has its own test).
  bool lowerPtr(const Acc &A, const Orient *O, bool Dom, BasicBlock *BB,
                CondBrInst *Br, SmallVectorImpl<Hit> &Hits, unsigned Shape) {
    if (!O || !InferUnpaired || !O->Strict || O->Signed ||
        !O->V->getType()->isPointerTy() ||
        O->Lim->getType() != A.Ptr->getType() ||
        O->V->getType() != A.Ptr->getType())
      return false;
    bool InOk = A.I->getParent() == O->Ok;
    if (!Dom && !InOk)
      return false;
    const SCEV *PS = SE.getSCEV(A.Ptr);
    auto *SzC = dyn_cast<SCEVConstant>(A.Size);
    const SCEV *LS = SE.getSCEV(O->Lim);
    auto *DC = Dom ? dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, LS)) : nullptr;
    if (!DC && InOk)
      for (PHINode &Ph : O->Ok->phis()) {
        if (Ph.getBasicBlockIndex(BB) < 0 ||
            Ph.getIncomingValueForBlock(BB) != O->Lim)
          continue;
        if ((DC = dyn_cast<SCEVConstant>(
                 SE.getMinusSCEV(PS, SE.getSCEV(&Ph))))) {
          PathOnly.insert(A.I); // fact on this path only: never a guard
          break;
        }
      }
    if (!SzC || !DC || !DC->getAPInt().isNegative() ||
        DC->getAPInt().getSignificantBits() > 32)
      return false;
    int64_t D = DC->getAPInt().getSExtValue();
    int64_t Sz = SzC->getAPInt().getSExtValue();
    uint64_t M = 1;
    const SCEV *Diff = SE.getMinusSCEV(LS, SE.getSCEV(O->V));
    if (!isa<SCEVCouldNotCompute>(Diff)) {
      APInt CM = SE.getConstantMultiple(Diff);
      if (CM.getActiveBits() <= 32)
        M = CM.getZExtValue();
    }
    Align AQ = getKnownAlignment(O->V, DL, Br, nullptr, &DT);
    Align AL = getKnownAlignment(O->Lim, DL, Br, nullptr, &DT);
    M = std::max<uint64_t>(M, std::min(AQ, AL).value());
    if (D + Sz > 0 || uint64_t(-D) > M)
      return false;
    addHit(Hits, O->V, O->Lim, 1, memannot::IS_Unpaired, A,
           Shape | SH_PtrRange, 0, /*LenEnd=*/true);
    ++S.LowerPtr;
    return true;
  }

  void rangeAccess(const Acc &A, const Orient *O, bool Dom, const SCEV *EC,
                   Loop *L, ICmpInst *IC, CondBrInst *Br,
                   SmallVectorImpl<Hit> &Hits) {
    const SCEV *PS = SE.getSCEV(A.Ptr);
    auto *B0 = dyn_cast<SCEVUnknown>(SE.getPointerBase(PS));
    if (!B0)
      return;
    Value *Root = B0->getValue();
    const SCEV *Off = minus(PS, B0);
    if (!Off)
      return;
    Type *IT = Off->getType();
    unsigned Shape = A.ViaCall ? SH_Call : 0;
    if (lowerPtr(A, O, Dom, IC->getParent(), Br, Hits, Shape))
      return;
    // 1. Direct: the access ends at or below the compared value.
    // [LLM-generated] Round 6: K (+1 if strict) <= (E - P) / Div with the
    // access at P + c, c + size <= K * Div: the accesses lie in [P, E).
    if (Dom && O && InferUnpaired && isa<ConstantInt>(O->V)) {
      Value *PE, *PP;
      uint64_t Div;
      auto *SzC = dyn_cast<SCEVConstant>(A.Size);
      if (SzC && ptrDiffParts(O->Lim, PE, PP, Div) &&
          PP->getType() == A.Ptr->getType()) {
        uint64_t K = cast<ConstantInt>(O->V)->getZExtValue() + (O->Strict ? 1 : 0);
        auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, SE.getSCEV(PP)));
        if (D && !D->getAPInt().isNegative() && K < (1u << 20) &&
            D->getAPInt().getZExtValue() + SzC->getAPInt().getZExtValue() <=
                K * Div) {
          uint64_t Str = memannot::IS_Unpaired;
          if (InferPtrDiff && ptrDiffPair(PP, O->Lim, Div))
            Str = memannot::IS_PtrDiff;
          addHit(Hits, PP, O->Lim, Div, Str, A, Shape | SH_PtrRange);
          ++S.KDiff;
        }
      }
    }
    if (Dom && O && !isa<Constant>(O->V)) {
      if (O->V->getType()->isPointerTy()) {
        // (b) [p', p' + size) <= V (+1 if strict) <= Lim = gep(R, n).
        const SCEV *VS = SE.getSCEV(O->V);
        if (O->Strict)
          VS = SE.getAddExpr(VS, SE.getOne(IT));
        const SCEV *End = SE.getAddExpr(PS, A.Size);
        auto *LG = dyn_cast<GEPOperator>(O->Lim->stripPointerCasts());
        if (constLE(End, VS) && LG && LG->getNumIndices() == 1 &&
            LG->getOperand(1)->getType()->isIntegerTy() &&
            forwardFrom(A.Ptr, LG->getPointerOperand())) {
          Value *R = LG->getPointerOperand();
          uint64_t Esz =
              DL.getTypeAllocSize(LG->getSourceElementType()).getFixedValue();
          if (Esz) {
            MatchR M = matchBase(R, LG->getOperand(1), Esz, false, Br);
            if (!M.Str && InferUnpaired)
              M.Str = memannot::IS_Unpaired;
            if (M.Str) {
              addHit(Hits, R, LG->getOperand(1), Esz, M.Str, A,
                     Shape | SH_PtrRange);
              return;
            }
          }
        }
        // [LLM-generated] Round 7: p + k <= E (p + k < E) with E unrelated
        // to p (ip6opt "opt + 2 > lim", a walk pointer): the access at
        // p + c ends at or below p + k (+1). p + k is an inbounds or nuw gep
        // of p with k >= 0, so p <= p + k <= E: the accesses lie in [p, E).
        // Limit E - p (unpaired).
        if (InferUnpaired && constLE(End, VS) &&
            O->Lim->getType() == Root->getType()) {
          auto *VG = dyn_cast<GEPOperator>(O->V);
          auto *KC = dyn_cast<SCEVConstant>(
              SE.getMinusSCEV(SE.getSCEV(O->V), SE.getSCEV(Root)));
          auto *OC = dyn_cast<SCEVConstant>(Off);
          if (VG && (VG->isInBounds() || VG->hasNoUnsignedWrap()) && KC &&
              OC && !KC->getAPInt().isNegative() &&
              !OC->getAPInt().isNegative() &&
              KC->getAPInt().getActiveBits() < 32 &&
              SE.getPointerBase(SE.getSCEV(O->V)) == B0) {
            addHit(Hits, Root, O->Lim, 1, memannot::IS_Unpaired, A,
                   Shape | SH_PtrRange, 0, /*LenEnd=*/true);
            ++S.PtrPlusK;
            return;
          }
        }
        // [LLM-generated] Round 6: p < E with E not derived from the base (a
        // parameter or loaded end). The access [p + c, p + c + size) ends at
        // or below E when c + size <= the common alignment a of p and E (E - p
        // is then a positive multiple of a), or c + size <= 1. The offset from
        // the root must be provably non-negative and non-wrapping; the
        // accesses then lie in [Root, E). Limit E - Root (unpaired).
        if (InferUnpaired && O->Strict) {
          auto *SzC = dyn_cast<SCEVConstant>(A.Size);
          auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, SE.getSCEV(O->V)));
          uint64_t Al = 1;
          if (SzC && D && !D->getAPInt().isNegative()) {
            Align AP = getKnownAlignment(O->V, DL, A.I, nullptr, &DT);
            if (auto *LdI = dyn_cast<LoadInst>(A.I); LdI && D->isZero())
              AP = std::max(AP, LdI->getAlign());
            if (auto *StI = dyn_cast<StoreInst>(A.I); StI && D->isZero())
              AP = std::max(AP, StI->getAlign());
            Align AE = getKnownAlignment(O->Lim, DL, Br, nullptr, &DT);
            Al = std::min(AP, AE).value();
          }
          bool OffOK = false;
          SmallPtrSet<const Value *, 16> Seen;
          if (auto *OC = dyn_cast<SCEVConstant>(Off))
            OffOK = !OC->getAPInt().isNegative();
          else if (auto *OR = dyn_cast<SCEVAddRecExpr>(Off)) {
            auto *PR = dyn_cast<SCEVAddRecExpr>(PS);
            auto *StC2 = dyn_cast<SCEVConstant>(OR->getStepRecurrence(SE));
            OffOK = OR->isAffine() && StC2 &&
                    StC2->getAPInt().isStrictlyPositive() &&
                    (OR->hasNoUnsignedWrap() || OR->hasNoSelfWrap() ||
                     (PR && (PR->hasNoUnsignedWrap() || PR->hasNoSelfWrap()))) &&
                    provedNN(OR->getStart(), Seen, 0);
          }
          if (SzC && D && OffOK &&
              D->getAPInt().getZExtValue() + SzC->getAPInt().getZExtValue() <=
                  std::max<uint64_t>(Al, 1) &&
              O->Lim->getType() == Root->getType()) {
            addHit(Hits, Root, O->Lim, 1, memannot::IS_Unpaired, A,
                   Shape | SH_PtrRange, 0, /*LenEnd=*/true);
            ++S.PtrLt;
            return;
          }
        }
      } else if (O->V->getType()->isIntegerTy() &&
                 O->V->getType()->getIntegerBitWidth() <=
                     IT->getIntegerBitWidth()) {
        // (d) and byte indices: off + size <= V (+1 if strict) <= Lim.
        const SCEV *VS = SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT);
        if (O->Strict)
          VS = SE.getAddExpr(VS, SE.getOne(IT));
        const SCEV *End = plus(Off, A.Size);
        // [LLM-generated] Round 7: a byte offset compared with a constant
        // (pp < parts + 4 as idx <= 15) and known to be a multiple of 2^tz
        // reaches at most the largest multiple of 2^tz below the bound K, so
        // an access of size <= 2^tz stays below K. Limit K bytes.
        // (Off is V itself under an unsigned compare with a small constant,
        // so it is in [0, K) on this edge.)
        if (End && isa<ConstantInt>(O->Lim) &&
            SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT) == Off)
          if (auto *SzC = dyn_cast<SCEVConstant>(A.Size)) {
            const APInt &LV = cast<ConstantInt>(O->Lim)->getValue();
            if (LV.getActiveBits() < 40 && !O->Signed) {
              uint64_t K = LV.getZExtValue() + (O->Strict ? 0 : 1); // Off < K
              uint32_t TZ =
                  std::min<uint32_t>(SE.getMinTrailingZeros(Off), 16);
              uint64_t Max = K ? ((K - 1) >> TZ) << TZ : 0;
              if (K && Max + SzC->getAPInt().getZExtValue() <= K) {
                Value *KC = ConstantInt::get(IT, K);
                MatchR M = matchBase(Root, KC, 1, false, Br);
                if (!M.Str && InferUnpaired)
                  M.Str = memannot::IS_Unpaired;
                if (M.Str) {
                  ++S.AlignedOff;
                  addHit(Hits, Root, KC, 1, M.Str, A, Shape);
                  return;
                }
              }
            }
          }
        // [LLM-generated] Round 7: the rest of a buffer, string::copy: the
        // access at Root + pos of length (Lim - pos) or umin(Lim - pos, ..)
        // after pos <= Lim (unsigned): it ends at or below Root + Lim (no
        // wrap: the length is at most the true difference Lim - pos).
        if (!O->Signed && O->Lim->getType()->isIntegerTy() &&
            O->Lim->getType()->getIntegerBitWidth() <= IT->getIntegerBitWidth() &&
            Off == SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT)) {
          const SCEV *LS = SE.getNoopOrZeroExtend(SE.getSCEV(O->Lim), IT);
          SmallVector<const SCEV *, 4> Parts;
          if (auto *UM = dyn_cast<SCEVUMinExpr>(A.Size))
            for (const SCEV *X : UM->operands())
              Parts.push_back(X);
          else
            Parts.push_back(A.Size);
          bool Rest = any_of(Parts, [&](const SCEV *X) {
            return X->getType() == IT && SE.getAddExpr(Off, X) == LS;
          });
          if (Rest) {
            MatchR M = matchBase(Root, O->Lim, 1, false, Br);
            if (!M.Str && InferUnpaired && !M.Wrap)
              M.Str = memannot::IS_Unpaired;
            if (M.Str) {
              ++S.RestCopy;
              addHit(Hits, Root, O->Lim, 1, M.Str, A, Shape);
              return;
            }
          }
        }
        // [LLM-generated] Round 7: an element-count copy, length n * esz
        // after n <= N (n < N): the access [Root + c, Root + c + n * esz)
        // ends at or below Root + c + N * esz. The product must not wrap
        // (nuw), and n must be unsigned or proved non-negative. Base Root + c,
        // limit N elements of esz bytes.
        if (auto *SzM = dyn_cast<SCEVMulExpr>(A.Size))
          if (SzM->getNumOperands() == 2 &&
              (SzM->hasNoUnsignedWrap() || A.MulNUW) &&
              (!O->Signed || nonNeg(O->V, Br)))
            if (auto *EC2 = dyn_cast<SCEVConstant>(SzM->getOperand(0)))
              if (auto *OC = dyn_cast<SCEVConstant>(Off))
                if (SzM->getOperand(1) ==
                        SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT) &&
                    !OC->getAPInt().isNegative() &&
                    OC->getAPInt().getActiveBits() < 32 &&
                    EC2->getAPInt().getActiveBits() <= 16 &&
                    !EC2->getAPInt().isZero() &&
                    O->Lim->getType()->isIntegerTy() &&
                    O->Lim->getType()->getIntegerBitWidth() <=
                        IT->getIntegerBitWidth()) {
                  uint64_t Esz = EC2->getAPInt().getZExtValue();
                  int64_t C = OC->getAPInt().getSExtValue();
                  MatchR M = C ? MatchR() : matchBase(Root, O->Lim, Esz, O->Signed, Br);
                  if (!M.Str && InferUnpaired && !M.Wrap)
                    M.Str = memannot::IS_Unpaired;
                  if (M.Str) {
                    ++S.CountCopy;
                    addHit(Hits, Root, O->Lim, Esz, M.Str, A, Shape, C);
                    return;
                  }
                }
        if (End && SE.isKnownNonNegative(Off) && constLE(End, VS)) {
          MatchR M = matchBase(Root, O->Lim, 1, O->Signed, Br);
          if (!M.Str && InferUnpaired && !M.Wrap)
            M.Str = memannot::IS_Unpaired;
          if (M.Str) {
            addHit(Hits, Root, O->Lim, 1, M.Str, A, Shape);
            return;
          }
        }
      }
    }
    // 2. Loop: the access offset is an affine recurrence of this loop and the
    //    exit count of the check bounds the iteration.
    // [LLM-generated] Round 6: iterator loops, p != end. The exit test is
    // X == E with X = {s + c, +, step} a non-wrapping recurrence of this
    // loop, E loop invariant, and the access at X - c with size <= c. In a
    // loop that must make progress the execution leaves through this test
    // when X reaches E (or earlier through another exit), and X increases
    // without wrapping, so every access ends at or below E: the accesses lie
    // in [Root, E). Limit E - Root bytes, materialized as a capability
    // difference.
    // [LLM-generated] Round 7: "X reaches E" holds only when the loop cannot
    // leave otherwise: the end test is its only exit and every instruction
    // in it transfers execution to its successor (no call that may not
    // return or unwind). Then a start beyond E never ends without UB. With
    // another exit a start past E runs until that exit, outside [Root, E):
    // this needs the valid-range assumption (-cheri-infer-bounds-range-order).
    bool EqRule = CurEqExit && L && L->contains(A.I) && isMustProgress(L) &&
                  IC->getOperand(0)->getType()->isPointerTy();
    if (EqRule && !orderOK(L, Br)) {
      ++S.OrderRej;
      EqRule = false;
    }
    if (EqRule) {
      auto *SzC = dyn_cast<SCEVConstant>(A.Size);
      auto *OR = dyn_cast<SCEVAddRecExpr>(Off);
      SmallPtrSet<const Value *, 16> Seen;
      auto *PR = dyn_cast<SCEVAddRecExpr>(PS);
      // [LLM-generated] Round 6: countdown, *--p after p != first. The
      // compared X = {.., +, -st} (no self-wrap) reaches the lower bound E
      // exactly (the loop must progress), so X >= E in every iteration and
      // X >= E + st where the test passed. With the access at Phi + d' of a
      // header phi of the same step: it ends at or below the phi's start U
      // when d' + size <= 0, and starts at or above E when (Dom: st) - x0 +
      // d' >= 0 (X = Phi + x0). Accesses in [E, U); limit U - E.
      if (SzC && PR && PR->getLoop() == L && PR->isAffine() &&
          L->getLoopPreheader())
        if (auto *St = dyn_cast<SCEVConstant>(PR->getStepRecurrence(SE));
            St && St->getAPInt().isNegative() && St->getAPInt().sge(-4096))
          for (unsigned XI : {0u, 1u}) {
            Value *X = IC->getOperand(XI), *E = IC->getOperand(1 - XI);
            auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X));
            if (!XR || XR->getLoop() != L || !XR->hasNoSelfWrap() ||
                XR->getStepRecurrence(SE) != St ||
                !SE.isLoopInvariant(SE.getSCEV(E), L) ||
                E->getType() != Root->getType())
              continue;
            int64_t StV = -St->getAPInt().getSExtValue();
            int64_t Sz = SzC->getAPInt().getSExtValue();
            for (PHINode &Ph : L->getHeader()->phis()) {
              if (Ph.getType() != A.Ptr->getType())
                continue;
              auto *PhR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(&Ph));
              if (!PhR || PhR->getLoop() != L ||
                  PhR->getStepRecurrence(SE) != St)
                continue;
              auto *Dp = dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, PhR));
              auto *X0 = dyn_cast<SCEVConstant>(SE.getMinusSCEV(XR, PhR));
              if (!Dp || !X0 || Dp->getAPInt().getSignificantBits() > 32 ||
                  X0->getAPInt().getSignificantBits() > 32)
                continue;
              int64_t D1 = Dp->getAPInt().getSExtValue();
              int64_t X0v = X0->getAPInt().getSExtValue();
              bool DomA = DT.dominates(BasicBlockEdge(Br->getParent(),
                                                      L->contains(Br->getSuccessor(0))
                                                          ? Br->getSuccessor(0)
                                                          : Br->getSuccessor(1)),
                                       A.I->getParent());
              if (D1 + Sz > 0 || (DomA ? StV : 0) - X0v + D1 < 0)
                continue;
              Value *U = Ph.getIncomingValueForBlock(L->getLoopPreheader());
              addHit(Hits, E, U, 1, memannot::IS_Unpaired, A,
                     Shape | SH_LoopEC | SH_PtrRange | SH_Countdown, 0,
                     /*LenEnd=*/true);
              ++S.EndLoop;
              return;
            }
          }
      if (!OR || OR->getLoop() != L || !OR->isAffine() ||
          !(OR->hasNoUnsignedWrap() || OR->hasNoSelfWrap() ||
            (PR && (PR->hasNoUnsignedWrap() || PR->hasNoSelfWrap()))) ||
          !provedNN(OR->getStart(), Seen, 0))
        SzC = nullptr;
      for (unsigned XI : {0u, 1u}) {
        Value *X = IC->getOperand(XI), *E = IC->getOperand(1 - XI);
        auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X));
        auto *XSt = XR ? dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE))
                       : nullptr;
        if (!SzC || !XR || XR->getLoop() != L || !XSt ||
            !XSt->getAPInt().isStrictlyPositive() ||
            !SE.isLoopInvariant(SE.getSCEV(E), L) ||
            !(XR->hasNoUnsignedWrap() || XR->hasNoSelfWrap()))
          continue;
        auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(XR, PS));
        // [LLM-generated] Round 7: after the test passed (X != E, X reaches E
        // by whole steps) X + step <= E, so an access at X - d needs only
        // size <= d + step (*++p after ++p != end: d = 0).
        bool DomOk = DT.dominates(
            BasicBlockEdge(Br->getParent(), L->contains(Br->getSuccessor(0))
                                                ? Br->getSuccessor(0)
                                                : Br->getSuccessor(1)),
            A.I->getParent());
        if (!D || D->getAPInt().isNegative() ||
            D->getAPInt().getActiveBits() > 32 ||
            (D->getAPInt().ult(SzC->getAPInt()) &&
             !(DomOk && D->getAPInt().getZExtValue() + XSt->getAPInt().getZExtValue() >=
                            SzC->getAPInt().getZExtValue())))
          continue;
        addHit(Hits, Root, E, 1, memannot::IS_Unpaired, A,
               Shape | SH_LoopEC | SH_PtrRange, 0, /*LenEnd=*/true);
        ++S.EndLoop;
        return;
      }
    }
    if (!EC)
      return;
    auto *AR = dyn_cast<SCEVAddRecExpr>(Off);
    if (!AR || AR->getLoop() != L || !AR->isAffine())
      return;
    auto *StC = dyn_cast<SCEVConstant>(AR->getStepRecurrence(SE));
    if (!StC || !StC->getAPInt().isStrictlyPositive())
      return;
    const SCEV *Start = AR->getStart();
    auto *PAR = dyn_cast<SCEVAddRecExpr>(PS);
    bool NoWrap = AR->hasNoUnsignedWrap() || AR->hasNoSelfWrap() ||
                  (PAR && (PAR->hasNoUnsignedWrap() || PAR->hasNoSelfWrap()));
    // [LLM-generated] Round 6: a start proved non-negative at loop entry
    // (entry guards, value tracking through sext/zext), and nsw with such a
    // start and a positive step (values stay in [0, signed max]: no
    // unsigned wrap either).
    bool StartNN = SE.isKnownNonNegative(Start);
    if (!StartNN) {
      StartNN = SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_SGE, Start,
                                            SE.getZero(Start->getType()));
      if (!StartNN) {
        SmallPtrSet<const Value *, 16> Seen;
        StartNN = provedNN(Start, Seen, 0);
      }
    }
    if (StartNN &&
        (AR->hasNoSignedWrap() || (PAR && PAR->hasNoSignedWrap())))
      NoWrap = true;
    if (!NoWrap || !StartNN || !SE.isLoopInvariant(A.Size, L))
      return;
    if (EC->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
      return;
    // The bound is computed in twice the width, so it cannot wrap: an exit
    // count like n - 1 of a do-while with n == 0 is 2^64 - 1 there, not -1
    // folded back to a small number.
    Type *WT = IntegerType::get(F.getContext(), 2 * IT->getIntegerBitWidth());
    auto W = [&](const SCEV *X) { return SE.getZeroExtendExpr(X, WT); };
    if (!compatible(Start, EC) || !compatible(A.Size, EC))
      return;
    // Widen the exit count. C + X with a negative constant C widens to
    // C + zext(X) only when X >= -C, proved from "X + k != 0" tests on the
    // edges into the loop (the rotated-loop guards: n != 0, n - 1 != 0).
    const SCEV *ECw = W(EC);
    // [LLM-generated] Round 6: widen structurally where the parts provably
    // do not wrap, so that a variable start and an exit count like C - x
    // cancel (append-to-array loops: for (i = n; i < MAX; i++) a[i] = ..).
    std::function<const SCEV *(const SCEV *, unsigned)> Wd =
        [&](const SCEV *X, unsigned D) -> const SCEV * {
      if (D > 6)
        return W(X);
      SmallPtrSet<const Value *, 16> Seen;
      if (isa<SCEVSignExtendExpr>(X) || isa<SCEVZeroExtendExpr>(X)) {
        const SCEV *Y = cast<SCEVCastExpr>(X)->getOperand(0);
        if (isa<SCEVZeroExtendExpr>(X) || provedNN(Y, Seen, 0))
          return Wd(Y, D + 1); // already WT-wide
        return W(X);
      }
      auto *N = dyn_cast<SCEVNAryExpr>(X);
      if (!N || !(isa<SCEVAddExpr>(N) || isa<SCEVMulExpr>(N)))
        return W(X);
      // C + (-1 * Y): C - Y with 0 <= Y <= C at loop entry.
      if (auto *Add = dyn_cast<SCEVAddExpr>(N))
        if (Add->getNumOperands() == 2)
          if (auto *C = dyn_cast<SCEVConstant>(Add->getOperand(0)))
            if (auto *M = dyn_cast<SCEVMulExpr>(Add->getOperand(1)))
              if (M->getNumOperands() == 2 &&
                  M->getOperand(0) ==
                      SE.getMinusOne(M->getOperand(0)->getType()) &&
                  !C->getAPInt().isNegative()) {
                const SCEV *Y = M->getOperand(1);
                if (provedNN(Y, Seen, 0) &&
                    (SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_ULE, Y, C) ||
                     SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_SLE, Y, C)))
                  return SE.getMinusSCEV(SE.getZeroExtendExpr(C, WT),
                                         Wd(Y, D + 1));
                return W(X);
              }
      if (!N->hasNoSignedWrap() || !provedNN(X, Seen, 0))
        return W(X);
      SmallVector<SCEVUse, 4> Ops;
      for (const SCEV *Op : N->operands())
        Ops.push_back(Wd(Op, D + 1));
      return isa<SCEVAddExpr>(N) ? SE.getAddExpr(Ops) : SE.getMulExpr(Ops);
    };
    const SCEV *ECs = nullptr; // structural variant, tried in addition
    if (!isa<SCEVConstant>(EC)) {
      const SCEV *E2 = Wd(EC, 0);
      if (E2 != ECw)
        ECs = E2;
    }
    if (auto *Add = dyn_cast<SCEVAddExpr>(EC))
      if (auto *C = dyn_cast<SCEVConstant>(Add->getOperand(0)))
        if (C->getAPInt().isNegative() && C->getAPInt().sge(-4)) {
          SmallVector<SCEVUse, 4> Rest(Add->operands().begin() + 1,
                                       Add->operands().end());
          const SCEV *R = SE.getAddExpr(Rest);
          uint64_t NegC = -C->getAPInt().getSExtValue();
          SmallPtrSet<const SCEV *, 8> NZ = entryNonZero(L);
          bool OK = true;
          for (uint64_t J = 0; J < NegC && OK; ++J)
            OK = NZ.count(SE.getAddExpr(R, SE.getConstant(R->getType(),
                                                          -J, true)));
          // [LLM-generated] Round 7: or zext(Y) with Y >=s NegC on entry (the
          // rotated guard "n > 1" before a loop to n - 1): Y >=s NegC > 0
          // implies Y >=u NegC, and zext keeps it.
          const SCEV *RIn = R;
          if (auto *ZX = dyn_cast<SCEVZeroExtendExpr>(R))
            RIn = ZX->getOperand(0);
          if (!OK && RIn != R)
            OK = SE.isLoopEntryGuardedByCond(
                L, ICmpInst::ICMP_SGE, RIn,
                SE.getConstant(RIn->getType(), NegC));
          if (OK || SE.isLoopEntryGuardedByCond(
                        L, ICmpInst::ICMP_UGE, R,
                        SE.getConstant(R->getType(), NegC)))
            ECw = SE.getAddExpr(W(R), SE.getConstant(WT, -NegC, true));
        }
    // After the test in the same iteration: k <= EC - 1; before it: k <= EC.
    const SCEV *K = Dom ? SE.getMinusSCEV(ECw, SE.getOne(WT)) : ECw;
    const SCEV *MaxEnd = SE.getAddExpr(
        SE.getAddExpr(W(Start), SE.getMulExpr(K, W(StC))), W(A.Size));
    const SCEV *Ks =
        ECs ? (Dom ? SE.getMinusSCEV(ECs, SE.getOne(WT)) : ECs) : nullptr;
    const SCEV *MaxEndS =
        Ks ? SE.getAddExpr(SE.getAddExpr(Wd(Start, 0),
                                         SE.getMulExpr(Ks, W(StC))),
                           W(A.Size))
           : nullptr;
    // (MaxEnd is re-read by ProvedLE; round 6 rebases it below.)
    auto ProvedLE1 = [&](const SCEV *ME, const SCEV *Lim) {
      if (!compatible(ME, Lim))
        return false;
      if (auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(Lim, ME)))
        return !D->getAPInt().isNegative();
      if (!SE.isAvailableAtLoopEntry(ME, L) ||
          !SE.isAvailableAtLoopEntry(Lim, L))
        return false;
      return SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_ULE, ME, Lim);
    };
    auto ProvedLE = [&](const SCEV *Lim) {
      return ProvedLE1(MaxEnd, Lim) || (MaxEndS && ProvedLE1(MaxEndS, Lim));
    };
    // Candidate limits: the compare's operands, the (ptr, int) parameters,
    // the allocation's size operand.
    SmallVector<Value *, 6> Ns;
    for (Value *X : IC->operands())
      if (X->getType()->isIntegerTy())
        Ns.push_back(X);
    if (isa<Argument>(Root))
      for (Argument &Arg : F.args())
        if (Arg.getType()->isIntegerTy())
          Ns.push_back(&Arg);
    if (std::optional<Fact> Fc = factOf(Root)) {
      if (Fc->SizeV)
        Ns.push_back(Fc->SizeV);
      if (auto *BC = dyn_cast_or_null<SCEVConstant>(Fc->Bytes))
        Ns.push_back(ConstantInt::get(IT, BC->getAPInt().getZExtValue()));
      if (auto *CC = dyn_cast_or_null<SCEVConstant>(Fc->Count))
        Ns.push_back(ConstantInt::get(IT, CC->getAPInt().getZExtValue()));
    }
    uint64_t Step = StC->getAPInt().getZExtValue();
    bool Countdown = false, SameIV = false;
    for (Value *X : IC->operands())
      if (X->getType()->isIntegerTy())
        if (auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X)))
          if (XR->getLoop() == L) {
            if (auto *XS = dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE)))
              Countdown |= XS->getAPInt().isNegative();
            if (XR->getType()->getIntegerBitWidth() <=
                IT->getIntegerBitWidth()) {
              const SCEV *XE = SE.getNoopOrSignExtend(XR, IT);
              const SCEV *XZ = SE.getNoopOrZeroExtend(XR, IT);
              for (const SCEV *Y : {XE, XZ})
                SameIV |= Y == Off ||
                          SE.getMulExpr(Y, SE.getConstant(IT, Step)) == Off;
            }
          }
    unsigned LShape = Shape | SH_LoopEC | (Countdown ? SH_Countdown : 0) |
                      (SameIV ? 0 : SH_Coind);
    if (IC->getOperand(0)->getType()->isPointerTy())
      LShape |= SH_PtrRange;
    Value *FirstN = nullptr; // [LLM-generated] round 6: first proved limit
    uint64_t FirstEsz = 0;
    for (Value *N : Ns) {
      if (N->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
        continue;
      for (uint64_t Esz : {uint64_t(1), Step}) {
        const SCEV *LimB = SE.getMulExpr(W(SE.getSCEV(N)),
                                         SE.getConstant(WT, Esz));
        if (!ProvedLE(LimB))
          continue;
        MatchR M = matchBase(Root, N, Esz, false, Br);
        if (M.Str) {
          addHit(Hits, Root, N, Esz, M.Str, A, LShape);
          return;
        }
        if (!FirstN) {
          FirstN = N;
          FirstEsz = Esz;
        }
        if (Step == 1)
          break;
      }
    }
    if (FirstN && InferUnpaired) {
      addHit(Hits, Root, FirstN, FirstEsz, memannot::IS_Unpaired, A, LShape);
      return;
    }
    // [LLM-generated] Round 6: a constant start inside the object (a field
    // array, s->a[i]): the accesses lie in [Root + c, Root + c + K * step +
    // size); prove that end against the compare's own operand from Root + c.
    auto *SC = dyn_cast<SCEVConstant>(Start);
    if (!SC || !SC->getAPInt().isStrictlyPositive() ||
        SC->getAPInt().getActiveBits() > 40)
      return;
    MaxEnd = SE.getAddExpr(SE.getMulExpr(K, W(StC)), W(A.Size));
    if (Ks)
      MaxEndS = SE.getAddExpr(SE.getMulExpr(Ks, W(StC)), W(A.Size));
    for (Value *N : IC->operands()) {
      if (!N->getType()->isIntegerTy() ||
          N->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth() ||
          (!isa<ConstantInt>(N) && !InferUnpaired))
        continue;
      for (uint64_t Esz : {Step, uint64_t(1)}) {
        if (!ProvedLE(SE.getMulExpr(W(SE.getSCEV(N)), SE.getConstant(WT, Esz))))
          continue;
        ++S.Rebased;
        addHit(Hits, Root, N, Esz,
               isa<ConstantInt>(N) && InferCheckRange ? memannot::IS_CheckRange
                                                      : memannot::IS_Unpaired,
               A, LShape, SC->getAPInt().getSExtValue());
        return;
      }
    }
  }

  /// SCEVs known non-zero on entry to \p L: from "V ==/!= C" branches whose
  /// "differs" edge dominates the header. Holds V - C.
  SmallPtrSet<const SCEV *, 8> entryNonZero(Loop *L) {
    SmallPtrSet<const SCEV *, 8> NZ;
    BasicBlock *H = L->getHeader();
    for (DomTreeNode *N = DT.getNode(H)->getIDom(); N; N = N->getIDom()) {
      auto *Br = dyn_cast<CondBrInst>(N->getBlock()->getTerminator());
      if (!Br)
        continue;
      auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
      if (!IC || !IC->isEquality() || !IC->getOperand(0)->getType()->isIntegerTy())
        continue;
      auto *C = dyn_cast<ConstantInt>(IC->getOperand(1));
      if (!C)
        continue;
      BasicBlock *Diff = Br->getSuccessor(IC->getPredicate() == ICmpInst::ICMP_EQ);
      if (Diff == Br->getSuccessor(IC->getPredicate() != ICmpInst::ICMP_EQ) ||
          !DT.dominates(BasicBlockEdge(N->getBlock(), Diff), H))
        continue;
      NZ.insert(SE.getMinusSCEV(SE.getSCEV(IC->getOperand(0)), SE.getConstant(C)));
      // [LLM-generated] Round 6: an exact division of a non-zero value is
      // non-zero (vector size (end - begin) >> 3 after end - begin != 0).
      if (C->isZero())
        for (User *U : IC->getOperand(0)->users())
          if (auto *BO = dyn_cast<PossiblyExactOperator>(U))
            if (BO->isExact() && BO->getOperand(0) == IC->getOperand(0) &&
                isa<ConstantInt>(BO->getOperand(1)) &&
                (BO->getOpcode() == Instruction::AShr ||
                 BO->getOpcode() == Instruction::LShr ||
                 BO->getOpcode() == Instruction::SDiv ||
                 BO->getOpcode() == Instruction::UDiv))
              NZ.insert(SE.getSCEV(BO));
    }
    return NZ;
  }

  void matchedRange(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC,
                    BasicBlock *Ok, BasicBlock *Fail, Hit &H) {
    ++S.Matched;
    ++S.Match[H.Str];
    CallBase *NoRet;
    FailKind FK = failKind(&BB, Ok, Fail, NoRet);
    ++S.Fail[FK];
    S.ShapePtrRange += !!(H.Shape & SH_PtrRange);
    S.ShapeCall += !!(H.Shape & SH_Call);
    S.ShapeLoopEC += !!(H.Shape & SH_LoopEC);
    S.ShapeCoind += !!(H.Shape & SH_Coind);
    S.ShapeCountdown += !!(H.Shape & SH_Countdown);
    S.ShapeEqLatch += !!(H.Shape & SH_EqLatch);
    if (auto *LC = dyn_cast<ConstantInt>(H.Len)) {
      unsigned AddrBits =
          DL.getIndexSizeInBits(H.Base->getType()->getPointerAddressSpace());
      if (constExact(AddrBits, LC->getZExtValue() * H.Esz,
                     H.Base->getPointerAlignment(DL).value()))
        ++S.AllocExact;
      else
        ++S.AllocInexact;
    } else
      ++S.AllocDynamic;
    LLVM_DEBUG({
      dbgs() << "cheri-infer: " << F.getName() << ": " << *IC << " -> match "
             << StrengthName[H.Str] << " fail=" << FailName[FK] << " shape=";
      const char *SN[] = {"ptr_range", "call", "loop_ec", "coinduction",
                          "countdown", "eq_latch"};
      for (unsigned K = 0; K < 6; ++K)
        if (H.Shape & (1u << K))
          dbgs() << SN[K] << ",";
      dbgs() << " guards=" << H.Accs.size() << where(IC, Br) << "\n";
    });
    if (!InferLabel) {
      ++S.CensusOnly;
      return;
    }
    if (!avail(H.Base, Br) || !avail(H.Len, Br) || Fail->isEHPad() ||
        !(H.Len->getType()->isIntegerTy() || H.LenEnd)) {
      ++S.NoCarrier;
      return;
    }
    Plan Pl{&BB, Fail, nullptr, H.Base, H.Len, H.Esz,
            memannot::CHK_Index | memannot::CHKF_Inferred |
                (H.Str << memannot::CHKF_StrengthShift),
            {}};
    if (NoRet && Fail->getSinglePredecessor() == &BB &&
        !isa<IntrinsicInst>(NoRet) && !memannot::hasMemCheck(*NoRet) &&
        !isa<CallBrInst>(NoRet))
      Pl.Carrier = NoRet;
    Pl.BaseOff = H.BaseOff;
    Pl.LenEnd = H.LenEnd;
    for (Instruction *I : H.Accs)
      if (!PathOnly.count(I) && !I->getMetadata(memannot::GuardMD) &&
          Guarded.insert(I).second)
        Pl.Guards.push_back(I);
    Plans.push_back(std::move(Pl));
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
    if (SignedNNUsed)
      ++S.ShapeSignedNN;
    if (Str == memannot::IS_CheckRange)
      ++S.ShapeCheckRange;
    if (Str == memannot::IS_PtrDiff)
      ++(LastPtrDiff == 1 ? S.PtrDiffDerived : S.PtrDiffFields);
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                      << " -> match " << StrengthName[Str] << " fail="
                      << FailName[FK] << " shape="
                      << (SignedNNUsed ? "signed_nn," : "")
                      << (Str == memannot::IS_CheckRange ? "check_range," : "")
                      << " guards=" << Out.size() << where(IC, Br) << "\n");
    if (!InferLabel) {
      ++S.CensusOnly;
      return;
    }
    Value *Base = Out[0].Base;
    // [LLM-generated] Round 5: a base (or limit) computed only after the
    // check (span / string_view load data after the size test) gets its
    // llvm.mem.fact in the in-range region instead: at the first guard of the
    // guards' common dominator, which the in-range edge dominates. The fact
    // holds there (the compare passed); the failure path is untouched.
    Instruction *OkAt = nullptr;
    if (O.Lim->getType()->isIntegerTy() &&
        (!avail(Base, Br) || !avail(O.Lim, Br)) && InferOkCarrier) {
      BasicBlock *NCD = Out[0].G->getParent();
      for (const Found &Fd : Out)
        NCD = DT.findNearestCommonDominator(NCD, Fd.G->getParent());
      Instruction *At = NCD->getTerminator();
      for (const Found &Fd : Out)
        if (Fd.G->getParent() == NCD && Fd.G->comesBefore(At))
          At = Fd.G;
      if (DT.dominates(BasicBlockEdge(&BB, O.Ok), NCD) && avail(Base, At) &&
          avail(O.Lim, At))
        OkAt = At;
    }
    if (!OkAt && (!avail(Base, Br) || !avail(O.Lim, Br) || O.Fail->isEHPad() ||
                  !O.Lim->getType()->isIntegerTy())) {
      ++S.NoCarrier;
      return;
    }
    Plan P{&BB, O.Fail, nullptr, Base, O.Lim, Out[0].Esz,
           memannot::CHK_Index | memannot::CHKF_Inferred |
               (Str << memannot::CHKF_StrengthShift),
           {}};
    P.OkAt = OkAt;
    P.LenPlus1 = Out[0].Incl;
    if (!OkAt && NoRet && O.Fail->getSinglePredecessor() == &BB &&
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
      if (AllDom && !PathOnly.count(Fd.G) &&
          !Fd.G->getMetadata(memannot::GuardMD) &&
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
      // [LLM-generated] Round 6: a rebased base, materialized right after
      // the root (so it dominates the check and its accesses).
      if (P.BaseOff) {
        Instruction *IP = nullptr;
        if (auto *BI = dyn_cast<Instruction>(P.Base)) {
          if (!BI->isTerminator())
            IP = isa<PHINode>(BI) ? &*BI->getParent()->getFirstInsertionPt()
                                  : BI->getNextNode();
        } else {
          IP = &*F.getEntryBlock().getFirstInsertionPt();
        }
        if (!IP)
          { ++S.NoMaterialize; continue; }
        Type *IdxT = DL.getIndexType(P.Base->getType());
        P.Base = GetElementPtrInst::Create(
            Type::getInt8Ty(Ctx), P.Base, {ConstantInt::get(IdxT, P.BaseOff)},
            "infer.base", IP->getIterator());
      }
      // Where the marker goes: the in-range region, the failure path's
      // noreturn call, or an llvm.mem.fact on the failure edge. C error
      // handling (return, goto, skip): no user code runs, the error path
      // itself is untouched. A shared failure block gets its own edge block
      // so the marker's single predecessor is the check.
      Instruction *At = P.OkAt ? P.OkAt : P.Carrier;
      if (!At) {
        BasicBlock *&Into = EdgeBlock[{P.Pred, P.Fail}];
        if (!Into) {
          Into = P.Fail;
          if (P.Fail->getSinglePredecessor() != P.Pred) {
            Into = SplitEdge(P.Pred, P.Fail);
            ++S.SplitEdges;
          }
        }
        At = &*Into->getFirstInsertionPt();
      }
      // [LLM-generated] Round 6: a limit n + 1 of an inclusive check (no
      // wrap: proved or the stated assumption) and a limit end - base, right
      // before the marker (base and limit are available there).
      if (P.LenPlus1)
        P.Len = BinaryOperator::CreateNUWAdd(
            P.Len, ConstantInt::get(P.Len->getType(), 1), "infer.len",
            At->getIterator());
      if (P.LenEnd) {
        Function *DiffF = Intrinsic::getOrInsertDeclaration(
            &M, Intrinsic::cheri_cap_diff, {I64});
        P.Len = CallInst::Create(DiffF, {P.Len, P.Base}, "infer.len",
                                 At->getIterator());
      }
      Value *In[] = {P.Base, P.Len, ConstantInt::get(I64, P.Esz),
                     ConstantInt::get(I64, Site), ConstantInt::get(I64, P.Kind)};
      OperandBundleDef OB(memannot::TagCheck.str(), In);
      Function *FactF =
          Intrinsic::getOrInsertDeclaration(&M, Intrinsic::mem_fact);
      if (P.OkAt) {
        CallInst::Create(FactF, {}, {OB}, "", P.OkAt->getIterator());
        ++S.LabeledOk;
      } else if (P.Carrier) {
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
        CallInst::Create(FactF, {}, {OB}, "", At->getIterator());
        ++S.LabeledFact;
      }
      MDNode *G = MDNode::get(
          Ctx, {ConstantAsMetadata::get(ConstantInt::get(I64, Site))});
      for (Instruction *GI : P.Guards)
        GI->setMetadata(memannot::GuardMD, G);
    }
    return true;
  }

  // [LLM-generated] Round 9: a folded clamp. `if (len > n) len = n;` before
  // memcpy(d, s, len) is folded into len = umin(x, n) (possibly through one
  // sext/zext, both monotone in unsigned order). Then [d, d + len) and
  // [s, s + len) lie in [., . + ext(n)): a check with no failure edge. The
  // label goes right before the access (llvm.mem.fact, unpaired).
  // The limit is the constant operand if there is one, else the second.
  void tryClamps() {
    if (!InferUnpaired)
      return;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || Guarded.count(CB))
        continue;
      Value *P = nullptr, *L = nullptr;
      if (auto *MI = dyn_cast<AnyMemIntrinsic>(CB)) {
        P = MI->getRawDest();
        L = MI->getLength();
      } else if (Function *Fn = CB->getCalledFunction()) {
        LibFunc LF;
        if (TLI.getLibFunc(*Fn, LF) && TLI.has(LF) &&
            (LF == LibFunc_memchr || LF == LibFunc_memcmp ||
             LF == LibFunc_bcmp) && CB->arg_size() == 3) {
          P = CB->getArgOperand(0);
          L = CB->getArgOperand(2);
        }
      }
      if (!P || !L || !L->getType()->isIntegerTy())
        continue;
      Value *Inner = L;
      Instruction::CastOps Cast = Instruction::CastOpsEnd;
      if (auto *CI = dyn_cast<CastInst>(L);
          CI && (isa<SExtInst>(CI) || isa<ZExtInst>(CI))) {
        Cast = CI->getOpcode();
        Inner = CI->getOperand(0);
      }
      Value *A, *B;
      if (!match(Inner, m_UMin(m_Value(A), m_Value(B))))
        continue;
      Value *N = isa<Constant>(A) ? A : B;
      if (isa<Constant>(N) && Cast != Instruction::CastOpsEnd)
        N = ConstantFoldCastOperand(Cast, cast<Constant>(N), L->getType(), DL);
      else if (Cast != Instruction::CastOpsEnd)
        N = CastInst::Create(Cast, N, L->getType(), "infer.clamp",
                             CB->getIterator());
      if (!N)
        continue;
      ++S.Matched;
      ++S.Match[memannot::IS_Unpaired];
      ++S.Clamp;
      LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": "
                        << *cast<Instruction>(Inner)
                        << " -> match unpaired fail=clamp shape=call, guards=1"
                        << where(cast<Instruction>(Inner), CB) << "\n");
      if (!InferLabel) {
        ++S.CensusOnly;
        continue;
      }
      Plan Pl{CB->getParent(), nullptr, nullptr, P, N, 1,
              memannot::CHK_Index | memannot::CHKF_Inferred |
                  (memannot::IS_Unpaired << memannot::CHKF_StrengthShift),
              {}};
      // Labeled only: the call is not tagged as guarded (the label's base is
      // the destination; the source has its own, unlabeled, range).
      Pl.OkAt = CB;
      Plans.push_back(std::move(Pl));
    }
  }

  bool run() {
    for (BasicBlock &BB : F)
      census(BB);
    tryClamps();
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
     << " mul_may_wrap=" << S.MulMayWrap << " candidates_eq=" << S.CandEq
     << " candidates_ptr=" << S.CandPtr
     << " shape_signed_nn=" << S.ShapeSignedNN
     << " shape_ptr_range=" << S.ShapePtrRange
     << " shape_call=" << S.ShapeCall << " shape_loop_ec=" << S.ShapeLoopEC
     << " shape_coinduction=" << S.ShapeCoind
     << " shape_countdown=" << S.ShapeCountdown
     << " shape_eq_latch=" << S.ShapeEqLatch
     << " shape_check_range=" << S.ShapeCheckRange
     << " scev_guard=" << S.ScevGuard << " memlen_rej=" << S.MemLenRej
     << " ptr_diff_derived=" << S.PtrDiffDerived
     << " ptr_diff_fields=" << S.PtrDiffFields
     << " ptr_diff_rej=" << S.PtrDiffRej << " deref_small=" << S.DerefSmall
     << " loaded_select=" << S.LoadedSelect
     << " loaded_written=" << S.LoadedWritten << " labeled_ok=" << S.LabeledOk
     << " rebased=" << S.Rebased << " incl_proved=" << S.InclProved
     << " incl_assumed=" << S.InclAssumed << " end_loop=" << S.EndLoop << " loop_ptr_lt=" << S.LoopPtrLt << " lower_ptr=" << S.LowerPtr << " clamp=" << S.Clamp << " phi_fwd=" << S.PhiFwd << " k_diff=" << S.KDiff
     << " ptr_lt=" << S.PtrLt << " no_materialize=" << S.NoMaterialize << " width_rej=" << S.WidthRej << " aligned_off=" << S.AlignedOff << " order_proved=" << S.OrderProved << " order_assumed=" << S.OrderAssumed << " order_rej=" << S.OrderRej << " non_empty_int=" << S.NonEmptyInt << " non_empty_ptr=" << S.NonEmptyPtr << " diff_len=" << S.DiffLen << " count_copy=" << S.CountCopy << " rest_copy=" << S.RestCopy << " ptr_plus_k=" << S.PtrPlusK
     << "\n";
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

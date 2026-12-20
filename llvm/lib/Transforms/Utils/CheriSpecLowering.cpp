//===- CheriSpecLowering.cpp - CHERI run-time checks of spec facts --------===//
// [LLM-generated] RC-58: the CHERI half of the spec annotations (moved here
// from CheriInferBoundsChecks, RC-45..RC-57). The recognizer and the
// contract prover only record facts about the spec annotations they use:
//  - llvm.mem.fact ["mem.span"(B, E, i64 esz, i64 info, i64 seq[, X, S])]
//    just before the instruction a check belongs before: (B, E) a pair of
//    whole esz elements read from a spec annotation (E an end, or a count
//    for kind 'c'); info: the kind in bits 0..7 ('v' a vector's begin/end
//    read in one state, 's' a slot store's value and the slot's end, 'a' a
//    store through X that may write the slot S, 'c' a string invariant's
//    (pointer, size) at its use), bit 8: the prover proved the end of the
//    stored value begin + (X - begin) (EndOk), bits 10..11 the origin
//    (CHKO_Spec);
//  - !cheri.spec.span: per function, its spec pairs ("pair": arg, end arg,
//    esz; the entry pairs the prover kept, checked at every caller or at
//    entry), slots ("slot") and entry checks ("entry", seq);
//  - !cheri.spec.rt: facts present (with -cheri-contract-spec-checks), one
//    node per batch ("vec": -cheri-contract-spec-vec was on);
//  - spec vector candidates (RC-58): a 'v' fact carries its candidate in
//    info bits 32.. (and bit 9, IfFail, marks a check recorded for the
//    reading without the candidate, also in bits 32..); the candidate's use
//    (the bounds check's branch) has !cheri.spec.use !{cand...}, and each
//    bounds check labeled with origin spec by one is in !cheri.spec.vec
//    !{site, cand, kind without it (0: no label)}.
// This pass makes every CHERI decision on them: it emits the run-time checks
// (capability tag, base, length and address reads, llvm.trap), narrows
// entry pairs instead where that is sound (-cheri-contract-spec-narrow:
// CSetBounds, CSetAddr rebuilds), and proves or cuts slot store checks
// (-cheri-contract-spec-slot-proofs), in the recording order (seq), then
// drops the facts. It also decides which spec vector candidates are
// verified (RC-58, specVecPays): the others' 'v' checks are dropped and
// their labels go back to the kind without the candidate. CheriBoundsLowering runs it first (so in llc right after
// the recognizer, as the recognizer's own emission ran before); opt
// -passes=cheri-spec-lowering runs it alone.
//===----------------------------------------------------------------------===//
#include "llvm/Transforms/Utils/CheriSpecLowering.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/CheriInferBoundsChecks.h"
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace llvm;
using namespace llvm::PatternMatch;

#define DEBUG_TYPE "cheri-spec-lowering"

// [LLM-generated] RC-58: the options of the CHERI decisions on spec facts,
// moved here with them from CheriInferBoundsChecks (same names).
static cl::opt<bool> ContractSpecNarrow(
    "cheri-contract-spec-narrow", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-47: with -cheri-contract-spec-checks, check "
             "an entry pair (begin, end) by narrowing begin to [begin, end) "
             "(CSetBounds: a request outside begin's capability clears the "
             "tag, so the first access faults) instead of the software check, "
             "where that changes nothing else: every access through begin is "
             "proved inside [begin, end) (a recognizer guard to end, or a "
             "dominating p < end with whole elements; then a residual element "
             "divisibility check), begin's bounds are never read, and no value "
             "derived from begin leaves the function (except to a callee with "
             "the same pair annotation). A pair narrowed is checked. On by default (RC-50; "
             "=false: off)"));
static cl::opt<bool> ContractSpecSlotProofs(
    "cheri-contract-spec-slot-proofs", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-49: with -cheri-contract-spec-checks, prove "
             "a slot store check of RC-45 statically (and drop it) where the "
             "stored value is the function's entry pair begin moved up by "
             "whole elements to at most the pair's end (dominating compares, "
             "loop steps), the entry pair holding; and cut it to one compare "
             "where the value is begin + (X - begin) for a reload X of a "
             "callee's slot of the same end. Narrowed (-cheri-contract-spec-"
             "narrow) pairs then also check begin <= end at entry. On by default (RC-50; "
             "=false: off)"));
static cl::opt<bool> ContractSpecNarrowSlots(
    "cheri-contract-spec-narrow-slots", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-47, RC-48: with -cheri-contract-spec-narrow, "
             "also narrow a pair whose begin-derived values leave the "
             "function (an out-parameter slot store, another store, a "
             "return, a call): each such value is rebuilt from the original "
             "begin with its address (CSetAddr), so the receiver gets exactly "
             "the capability it got before, and the pair is then checked at "
             "entry by the narrowed capability's tag. On by default (RC-50; =false: such a "
             "pair keeps the software check)"));
// [LLM-generated] RC-58: verify every spec vector candidate (a check after
// each of its pairs of loads) instead of only those specVecPays; then every
// check the recognizer labeled with such a pair stays paired (origin spec),
// so -cheri-infer-elide-paired may remove it. Sound (the pair is checked
// before any use) but it may cost more than it removes: off by default.
static cl::opt<bool> SpecVecVerifyAll(
    "cheri-spec-vec-verify-all", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] RC-58: with -cheri-contract-spec-vec, verify "
             "every vector candidate at its loads, also where the checks do "
             "not pay (off by default)"));

namespace {
// [LLM-generated] RC-58: the spec pairs and slots of the facts
// (!cheri.spec.span), as the recognizer's spec database held them: (function,
// arg, end arg, esz).
struct SpecFacts {
  std::set<std::tuple<const Function *, unsigned, unsigned, uint64_t>> Pair,
      Slot;
};
SpecFacts *CurSpec = nullptr;
// [LLM-generated] RC-45 (-cheri-contract-spec-checks): a run-time check to
// emit. Kind 'e': an entry check of the pair (B, E) (At is the entry block's
// first instruction; one check per function); 's': an end pair (B, E)
// before the store At; 'c': a count pair (B, N = E) before At.
// [LLM-generated] RC-56 'v': an end pair (B, E) read from one vector (spec
// "vec"), before At (just after the later of the two loads).
// 'a': an end pair (B, E) before the store At through X when X's address
// is S's (a store that may write the slot S).
struct SpecRt {
  char Kind;
  Instruction *At;
  Value *B, *E;
  uint64_t Esz;
  Value *X = nullptr, *S = nullptr;
  // [LLM-generated] RC-49: the prover proved the end of the stored value
  // begin + (X - begin) (a reload of a callee's slot of the same end) pair
  // with E: only "X >= begin" is left (see specSlotStoreProved)
  bool EndOk = false;
  // [LLM-generated] RC-58: the spec vector candidate of a 'v' check, or
  // (IfFail) of a check needed only without it
  uint64_t Cand = 0;
  bool IfFail = false;
};
std::vector<SpecRt> SpecRtChecks;
// emitted by the last emitSpecChecks: functions with an entry check, entry
// pairs, store checks, count checks
unsigned SpecRtEntryFns = 0, SpecRtEntry = 0, SpecRtStore = 0, SpecRtCount = 0;
unsigned SpecRtVec = 0; // [LLM-generated] RC-56: 'v' checks emitted
unsigned SpecRtVecWindow = 0; // [LLM-generated] RC-66 step 7: dropped by the window rule
unsigned SpecRtVecHoisted = 0; // [LLM-generated] RC-66 step 7: moved to a window's first read
// [LLM-generated] RC-58: spec vector candidates (verified), bounds checks
// labeled by one (verified: paired)
unsigned SpecVecCands = 0, SpecVecCandsPaid = 0, SpecVecLabeled = 0,
         SpecVecPaired = 0;
// [LLM-generated] RC-47: entry pairs narrowed (residual element checks,
// narrowed begins passed to a callee of the same pair) and kept as software
// checks per reason
unsigned SpecRtNarrow = 0, SpecRtNarrowResid = 0, SpecRtNarrowPassed = 0;
unsigned SpecRtNarrowRebuilt = 0, SpecRtNarrowEager = 0; // [LLM-generated] RC-48
// [LLM-generated] RC-49: slot store checks proved (dropped), cut to one
// compare, and kept (with the reason)
unsigned SpecRtSlotProved = 0, SpecRtSlotCut = 0;
std::map<std::string, unsigned> SpecRtSlotWhy;
std::map<std::string, unsigned> SpecRtNarrowWhy;
} // namespace

// [LLM-generated] RC-45: P's tag, base <= address <= top (Addr, Top: P's
// address and top). The top is base + length (CGetTop is not implemented
// everywhere: QEMU-CHERI here traps on it as an illegal instruction; the
// length saturates, so a full capability's top is 2^64 - 1).
static Value *rtCapOk(IRBuilder<> &B, Value *P, Value *&Addr, Value *&Top) {
  Type *I64 = B.getInt64Ty();
  Value *Tag = B.CreateIntrinsic(Intrinsic::cheri_cap_tag_get, {}, {P});
  Value *Base = B.CreateIntrinsic(Intrinsic::cheri_cap_base_get, {I64}, {P});
  Addr = B.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {I64}, {P});
  Top = B.CreateAdd(
      Base, B.CreateIntrinsic(Intrinsic::cheri_cap_length_get, {I64}, {P}));
  return B.CreateAnd(Tag, B.CreateAnd(B.CreateICmpULE(Base, Addr),
                                      B.CreateICmpULE(Addr, Top)));
}
// X a multiple of Esz
static Value *rtWhole(IRBuilder<> &B, Value *X, uint64_t Esz) {
  if (Esz <= 1)
    return B.getTrue();
  Value *R = isPowerOf2_64(Esz) ? B.CreateAnd(X, Esz - 1) : B.CreateURem(X, B.getInt64(Esz));
  return B.CreateICmpEQ(R, B.getInt64(0));
}
// [P, E) a valid range of whole Esz elements: empty (equal addresses; any
// tag, as a null pair), or P tagged, base(P) <= P <= E <= top(P), E - P a
// multiple of Esz. (E's own tag and bounds are not needed: only P is
// dereferenced, E is compared.)
static Value *rtPairOk(IRBuilder<> &B, Value *P, Value *E, uint64_t Esz) {
  Value *AP, *Top;
  Value *Cap = rtCapOk(B, P, AP, Top);
  Value *AE = B.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {B.getInt64Ty()}, {E});
  Value *In = B.CreateAnd(B.CreateICmpULE(AP, AE), B.CreateICmpULE(AE, Top));
  Value *Ok = B.CreateAnd(Cap, B.CreateAnd(In, rtWhole(B, B.CreateSub(AE, AP), Esz)));
  return B.CreateOr(B.CreateICmpEQ(AP, AE), Ok, "cheri.spec.pair.ok");
}
// [P, P + N * Esz) in P's capability: N == 0, or P tagged, base(P) <= P <=
// top(P), N <= (top(P) - P) / Esz.
static Value *rtCountOk(IRBuilder<> &B, Value *P, Value *N, uint64_t Esz) {
  Value *AP, *Top;
  Value *Cap = rtCapOk(B, P, AP, Top);
  Value *N64 = B.CreateZExtOrTrunc(N, B.getInt64Ty());
  Value *Room = B.CreateSub(Top, AP);
  if (Esz > 1)
    Room = isPowerOf2_64(Esz) ? B.CreateLShr(Room, Log2_64(Esz))
                              : B.CreateUDiv(Room, B.getInt64(Esz));
  Value *Ok = B.CreateAnd(Cap, B.CreateICmpULE(N64, Room));
  return B.CreateOr(B.CreateICmpEQ(N64, B.getInt64(0)), Ok, "cheri.spec.count.ok");
}
// before At: unless Ok, trap (a cold block: llvm.trap, unreachable; the
// trap the C library's hardening checks use)
static void rtTrap(Value *Ok, Instruction *At, DebugLoc Loc) {
  IRBuilder<> B(At);
  MDBuilder MDB(At->getContext());
  Instruction *T = SplitBlockAndInsertIfThen(B.CreateNot(Ok), At, true,
                                             MDB.createUnlikelyBranchWeights());
  T->getParent()->setName("cheri.spec.trap");
  IRBuilder<> TB(T);
  CallInst *C = TB.CreateCall(Intrinsic::getOrInsertDeclaration(
      At->getModule(), Intrinsic::trap));
  C->setDoesNotReturn();
  C->setDebugLoc(Loc);
}
// above the recognizer's "mem.check" markers just before At (void calls,
// so the checked values stay defined), keeping a marker in its guard's block
static Instruction *rtAbove(Instruction *At) {
  while (auto *C = dyn_cast_or_null<CallInst>(At->getPrevNode())) {
    Function *Fn = C->getCalledFunction();
    if (!Fn || !Fn->getName().starts_with("llvm.mem.fact"))
      break;
    At = C;
  }
  return At;
}
static DebugLoc rtLoc(Instruction *At) {
  if (At->getDebugLoc())
    return At->getDebugLoc();
  if (DISubprogram *SP = At->getFunction()->getSubprogram())
    return DILocation::get(SP->getContext(), SP->getScopeLine(), 0, SP);
  return DebugLoc();
}
// [LLM-generated] RC-47 (-cheri-contract-spec-narrow): check the entry pair
// (Bg, En) of whole Esz elements by narrowing Bg instead of the software
// check. CSetBounds(Bg, En - Bg) (ISAv9, this QEMU: no trap) clears the tag
// when [Bg, En) is not inside Bg's capability (base <= Bg, Bg <= En,
// En <= top; En - Bg wraps when En < Bg), and an untagged Bg stays
// untagged: then the first access through the narrowed pointer faults (a
// capability fault where the software check executed llvm.trap). Tag,
// base <= Bg <= En <= top are so checked at the first use; an empty pair
// (Bg == En, null too) has no access, as before (no false fault: the narrow
// does not trap). Sound and invisible otherwise when, over the values
// derived from Bg (GEP, phi, select, casts; with slots, also the reloads of
// a slot of the same end, whose values are this function's own or checked
// by their stores):
//  - every load/store through one is proved inside [Bg, En): a recognizer
//    guard whose check bounds the access by [p, En) with p >= Bg, or the
//    pointer >= Bg (no-unsigned-wrap steps), a whole number of elements from
//    Bg, accessed for <= Esz bytes, and < En on every path (a dominating
//    "p <u En", or on each incoming edge of its phi); the latter needs
//    (En - Bg) a multiple of Esz, which the narrow does not check: a residual
//    and/sub/branch to llvm.trap keeps that part of the software check;
//  - nothing reads a capability property but the address (address, cap.diff,
//    compares, ptrtoint);
//  - no narrowed value leaves the function (RC-48). A derived value V that
//    does (passed to a direct callee whose own pair annotation is (that
//    argument, the same En); with -cheri-contract-spec-narrow-slots also a
//    store to an out-parameter slot, any other store, a return or any other
//    call) is rebuilt at that use from the original Bg: CSetAddr(Bg,
//    address(V)). V is Bg moved up by no-unsigned-wrap steps, or one step
//    from Bg by any offset, each a CIncOffset of Bg's capability, so V has
//    Bg's bounds and permissions and V's address; its tag is Bg's while
//    every address on the way is representable, and the representable
//    region is an interval holding Bg, so while V's is: CSetAddr gives the
//    same capability (the same tag rule as one CIncOffset). The receiver (the caller through a slot, a callee, a field's
//    reader) so gets exactly what it got without the narrow, and a callee
//    of the same annotation narrows from the true original itself (no
//    chain of narrowed callees). What a rebuilt value carries may rest on
//    the pair (a callee's pair proven at this call, a slot or field fact, a
//    returned end), so such a function checks the pair at entry: the
//    narrowed capability's tag (CSetBounds' authority check: Bg tagged,
//    base <= Bg, Bg + (En - Bg) <= top), whole elements, or an empty pair,
//    else llvm.trap (the RC-45 entry check's verdict in an and/branch).
//    Slot reloads are not derived values: they load what was stored, the
//    original capabilities.
// The bounds may round outward (inexact): every in-function access is proved
// inside [Bg, En), so the slack is never used by this function, and no
// narrowed value leaves it; the authority check is on the requested bounds,
// not the rounded ones (a request outside Bg's capability clears the tag).
// Returns null when narrowed, else why not.
static const char *specNarrowEntry(Argument *Bg, Argument *En, uint64_t Esz,
                                   unsigned &Resid, unsigned &Passed,
                                   unsigned &Rebuilt, unsigned &Eager,
                                   bool BgLE = false) {
  Function &F = *Bg->getParent();
  const DataLayout &DL = F.getDataLayout();
  if (!Esz)
    return "esz";
  // slots of the same end
  SmallPtrSet<Value *, 2> Slots, OtherSlots;
  if (CurSpec)
    for (auto &[Fc, Si, Qi, E] : CurSpec->Slot)
      if (Fc == &F)
        (Qi == En->getArgNo() && E == Esz ? Slots : OtherSlots)
            .insert(F.getArg(Si));
  // the derived values (from Bg)
  DenseMap<Value *, unsigned> Root;
  SmallVector<Value *, 16> WL;
  auto Add = [&](Value *V, unsigned R) {
    unsigned &X = Root[V];
    if ((X | R) != X) {
      X |= R;
      WL.push_back(V);
    }
  };
  Add(Bg, 1);
  SmallVector<Instruction *, 8> Acc; // loads/stores through one
  SmallVector<Use *, 8> Esc;         // uses that leave: rebuilt (RC-48)
  const bool Rb = ContractSpecNarrowSlots;
  unsigned NPassed = 0;
  {
    while (!WL.empty()) {
      Value *V = WL.pop_back_val();
      for (Use &U : V->uses()) {
        auto *I = dyn_cast<Instruction>(U.getUser());
        if (!I)
          return "other_use";
        unsigned R = Root[V];
        if (isa<GetElementPtrInst>(I)) {
          if (U.getOperandNo() != 0)
            return "other_use";
          Add(I, R);
        } else if (isa<PHINode>(I) || isa<BitCastInst>(I) ||
                   isa<AddrSpaceCastInst>(I)) {
          Add(I, R);
        } else if (auto *SI = dyn_cast<SelectInst>(I)) {
          if (U.getOperandNo() == 0)
            return "other_use";
          Add(SI, R);
        } else if (isa<LoadInst>(I)) {
          Acc.push_back(I);
        } else if (auto *St = dyn_cast<StoreInst>(I)) {
          if (U.getOperandNo() == 1) {
            Acc.push_back(I);
          } else if (Rb) {
            Esc.push_back(&U);
          } else {
            return Slots.count(St->getPointerOperand())        ? "slot"
                   : OtherSlots.count(St->getPointerOperand()) ? "slot_other"
                                                               : "escape_store";
          }
        } else if (isa<ICmpInst>(I) || isa<PtrToIntInst>(I)) {
        } else if (isa<ReturnInst>(I)) {
          if (!Rb)
            return "escape_ret";
          Esc.push_back(&U);
        } else if (auto *CB = dyn_cast<CallBase>(I)) {
          if (CB->isBundleOperand(U.getOperandNo())) {
            // recognizer markers (llvm.mem.fact "mem.check") and the like
            if (!CB->getCalledFunction() ||
                CB->getCalledFunction()->getIntrinsicID() != Intrinsic::mem_fact)
              return "other_use";
          } else if (CB->isCallee(&U)) {
            return "other_use";
          } else if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
            switch (II->getIntrinsicID()) {
            case Intrinsic::cheri_cap_address_get:
            case Intrinsic::cheri_cap_diff:
              break;
            default:
              if (II->isDebugOrPseudoInst() || II->isLifetimeStartOrEnd())
                break;
              return II->getCalledFunction()->getName().starts_with(
                         "llvm.cheri.")
                         ? "cap_read"
                         : "intrinsic";
            }
          } else {
            // a callee with the same pair annotation, given the same end
            // (or, rebuilding, any callee): it receives the value rebuilt
            // from the original Bg (RC-48), as without the narrow
            Function *G = CB->getCalledFunction();
            unsigned A = U.getOperandNo();
            bool Same = false;
            if (G && CurSpec && A < CB->arg_size())
              for (auto &[Fc, Pa, Pq, E] : CurSpec->Pair)
                if (Fc == G && Pa == A && E == Esz && Pq < CB->arg_size() &&
                    CB->getArgOperand(Pq) == En)
                  Same = true;
            if (!Same && !Rb)
              return "escape_call";
            NPassed += Same;
            Esc.push_back(&U);
          }
        } else {
          return "other_use";
        }
      }
    }
  }
  // a mixed phi/select (a derived and an underived incoming): its accesses
  // and escapes could not be told apart
  for (auto &[V, R] : Root)
    if (auto *PN = dyn_cast<PHINode>(V)) {
      for (Value *In : PN->incoming_values())
        if (!Root.count(In))
          return "mixed";
    } else if (auto *SI = dyn_cast<SelectInst>(V)) {
      if (!Root.count(SI->getTrueValue()) || !Root.count(SI->getFalseValue()))
        return "mixed";
    }
  // per value: >= Bg (Low) and a whole number of elements from Bg (Al), an
  // optimistic fixpoint (loops)
  DenseMap<Value *, std::pair<bool, bool>> P;
  for (auto &[V, R] : Root)
    P[V] = {true, true};
  for (bool Ch = true; Ch;) {
    Ch = false;
    for (auto &[V, R] : Root) {
      bool Low = true, Al = true;
      if (V == Bg) {
      } else if (auto *G = dyn_cast<GetElementPtrInst>(V)) {
        auto Q = P.lookup(G->getPointerOperand());
        unsigned BW = DL.getIndexTypeSizeInBits(G->getType());
        SmallMapVector<Value *, APInt, 4> VarOff;
        APInt COff(BW, 0);
        bool Ok = G->collectOffset(DL, BW, VarOff, COff);
        Low = Q.first && G->hasNoUnsignedWrap();
        Al = Q.second && Ok && COff.urem(Esz) == 0;
        for (auto &[X, Sc] : VarOff)
          Al &= Sc.urem(Esz) == 0;
      } else if (auto *PN = dyn_cast<PHINode>(V)) {
        for (Value *In : PN->incoming_values()) {
          auto Q = P.lookup(In);
          Low &= Q.first;
          Al &= Q.second;
        }
      } else if (auto *SI = dyn_cast<SelectInst>(V)) {
        for (Value *In : {SI->getTrueValue(), SI->getFalseValue()}) {
          auto Q = P.lookup(In);
          Low &= Q.first;
          Al &= Q.second;
        }
      } else if (auto *CI = dyn_cast<CastInst>(V)) {
        auto Q = P.lookup(CI->getOperand(0));
        Low = Q.first;
        Al = Q.second;
      }
      auto &Cur = P[V];
      if ((Cur.first && !Low) || (Cur.second && !Al)) {
        Cur = {Cur.first && Low, Cur.second && Al};
        Ch = true;
      }
    }
  }
  // every access proved inside [Bg, En)
  DominatorTree DT(F);
  DenseMap<uint64_t, std::tuple<Value *, Value *, uint64_t>> Marks;
  for (Instruction &I : instructions(F))
    if (auto *CB = dyn_cast<CallBase>(&I))
      if (auto OB = CB->getOperandBundle(memannot::TagCheck))
        if (OB->Inputs.size() >= 5)
          if (auto *K = dyn_cast<ConstantInt>(OB->Inputs[4].get()))
            if (memannot::isInferredCheckKind(K->getZExtValue()))
              if (auto *St = dyn_cast<ConstantInt>(OB->Inputs[3].get()))
                if (auto *E = dyn_cast<ConstantInt>(OB->Inputs[2].get()))
                  Marks[St->getZExtValue()] = {OB->Inputs[0].get(),
                                               OB->Inputs[1].get(),
                                               E->getZExtValue()};
  // L * e == En - M
  auto EndLen = [&](Value *L, Value *M, uint64_t E) {
    using namespace PatternMatch;
    Value *X = L, *D = nullptr;
    if (auto *Z = dyn_cast<ZExtInst>(X))
      X = Z->getOperand(0);
    const APInt *C;
    if (E > 1) {
      if (match(X, m_LShr(m_Value(D), m_APInt(C))) ||
          match(X, m_AShr(m_Value(D), m_APInt(C)))) {
        if (C->uge(63) || (uint64_t(1) << C->getZExtValue()) != E)
          return false;
      } else if (match(X, m_UDiv(m_Value(D), m_APInt(C))) ||
                 match(X, m_SDiv(m_Value(D), m_APInt(C)))) {
        if (C->getActiveBits() > 63 || C->getZExtValue() != E)
          return false;
      } else
        return false;
      X = D;
    }
    if (auto *II = dyn_cast<IntrinsicInst>(X))
      return II->getIntrinsicID() == Intrinsic::cheri_cap_diff &&
             II->getArgOperand(0) == En && II->getArgOperand(1) == M;
    Value *A, *B2;
    if (match(X, m_Sub(m_Value(A), m_Value(B2)))) {
      auto Addr = [](Value *V) -> Value * {
        if (auto *PI = dyn_cast<PtrToIntInst>(V))
          return PI->getOperand(0);
        if (auto *II = dyn_cast<IntrinsicInst>(V))
          if (II->getIntrinsicID() == Intrinsic::cheri_cap_address_get)
            return II->getArgOperand(0);
        return nullptr;
      };
      return Addr(A) == En && Addr(B2) == M;
    }
    return false;
  };
  // the edge From -> To implies V <u En
  auto EdgeLt = [&](BasicBlock *From, BasicBlock *To, Value *V) {
    auto *Br = dyn_cast<BranchInst>(From->getTerminator());
    if (!Br || !Br->isConditional() ||
        Br->getSuccessor(0) == Br->getSuccessor(1))
      return false;
    auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
    if (!IC)
      return false;
    ICmpInst::Predicate Pr = Br->getSuccessor(0) == To
                                 ? IC->getPredicate()
                                 : IC->getInversePredicate();
    Value *A = IC->getOperand(0), *B2 = IC->getOperand(1);
    return (Pr == ICmpInst::ICMP_ULT && A == V && B2 == En) ||
           (Pr == ICmpInst::ICMP_UGT && A == En && B2 == V);
  };
  // V <u En at I: a dominating edge
  auto DomLt = [&](Value *V, Instruction *I) {
    DomTreeNode *N = DT.getNode(I->getParent());
    for (; N && N->getIDom(); N = N->getIDom()) {
      BasicBlock *D = N->getIDom()->getBlock();
      for (BasicBlock *S : successors(D))
        if (DT.dominates(BasicBlockEdge(D, S), I->getParent()) &&
            EdgeLt(D, S, V))
          return true;
    }
    return false;
  };
  auto Lt = [&](Value *V, Instruction *I) {
    if (DomLt(V, I))
      return true;
    if (auto *PN = dyn_cast<PHINode>(V)) {
      for (unsigned K = 0; K < PN->getNumIncomingValues(); ++K) {
        BasicBlock *In = PN->getIncomingBlock(K);
        Value *X = PN->getIncomingValue(K);
        if (!EdgeLt(In, PN->getParent(), X) && !DomLt(X, In->getTerminator()))
          return false;
      }
      return true;
    }
    return false;
  };
  auto Site = [](Instruction *I) -> std::optional<uint64_t> {
    if (!I)
      return std::nullopt;
    if (MDNode *G = I->getMetadata(memannot::GuardMD))
      if (G->getNumOperands() == 1)
        if (auto *C = mdconst::dyn_extract<ConstantInt>(G->getOperand(0)))
          return C->getZExtValue();
    return std::nullopt;
  };
  bool NeedResid = false;
  for (Instruction *I : Acc) {
    Value *Ptr = getLoadStorePointerOperand(I);
    Type *T = isa<LoadInst>(I) ? I->getType()
                               : cast<StoreInst>(I)->getValueOperand()->getType();
    bool Ok = false;
    for (std::optional<uint64_t> S :
         {Site(I), Site(dyn_cast<Instruction>(Ptr))}) {
      if (!S)
        continue;
      auto It = Marks.find(*S);
      if (It == Marks.end())
        continue;
      auto [M, L, E] = It->second;
      if (Root.count(M) && P.lookup(M).first && EndLen(L, M, E)) {
        Ok = true;
        break;
      }
    }
    if (!Ok) {
      auto Q = P.lookup(Ptr);
      if (!Q.first)
        return "below";
      if (!Q.second || !T->isSized() || DL.getTypeStoreSize(T) > Esz)
        return "elem";
      if (!Lt(Ptr, I))
        return "access";
      NeedResid |= Esz > 1;
    }
  }
  // a value rebuilt from Bg is Bg moved up only (its addresses on the way
  // between Bg's and its own), or one step from Bg (CIncOffset by any
  // offset: the same capability as CSetAddr to its address), or a phi or
  // select of such (an optimistic fixpoint, loops)
  if (!Esc.empty()) {
    DenseMap<Value *, bool> Reb;
    for (auto &[V, R] : Root)
      Reb[V] = true;
    for (bool Ch = true; Ch;) {
      Ch = false;
      for (auto &[V, R] : Root) {
        bool X = true;
        if (V == Bg) {
        } else if (auto *G = dyn_cast<GetElementPtrInst>(V)) {
          X = P.lookup(V).first || G->getPointerOperand() == Bg;
        } else if (auto *PN = dyn_cast<PHINode>(V)) {
          for (Value *In : PN->incoming_values())
            X &= Reb.lookup(In);
        } else if (auto *SI = dyn_cast<SelectInst>(V)) {
          X = Reb.lookup(SI->getTrueValue()) && Reb.lookup(SI->getFalseValue());
        } else if (auto *CI = dyn_cast<CastInst>(V)) {
          X = Reb.lookup(CI->getOperand(0));
        } else {
          X = false;
        }
        if (Reb[V] && !X) {
          Reb[V] = false;
          Ch = true;
        }
      }
    }
    for (Use *U : Esc)
      if (!Reb.lookup(U->get()))
        return "rebuild_low";
  }
  // --- rewrite --------------------------------------------------------------
  Instruction *At = &*F.getEntryBlock().getFirstNonPHIOrDbgOrAlloca();
  IRBuilder<> B(At);
  Type *I64 = B.getInt64Ty();
  Value *Len = B.CreateIntrinsic(Intrinsic::cheri_cap_diff, {I64}, {En, Bg});
  Value *NB = B.CreateIntrinsic(Intrinsic::cheri_cap_bounds_set, {I64},
                                {Bg, Len}, nullptr, "cheri.spec.narrow");
  Passed += NPassed;
  // the leaving values rebuilt from the original Bg (Bg itself stays Bg)
  SmallPtrSet<Use *, 8> KeepBg;
  SmallPtrSet<Instruction *, 8> Built;
  for (Use *U : Esc) {
    if (U->get() == Bg) {
      KeepBg.insert(U);
      continue;
    }
    IRBuilder<> EB(cast<Instruction>(U->getUser()));
    Value *A = EB.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {I64},
                                  {U->get()});
    Value *R0 = EB.CreateIntrinsic(Intrinsic::cheri_cap_address_set, {I64},
                                   {Bg, A}, nullptr, "cheri.spec.rebuild.set");
    // RC-50: a sealed Bg (CSetAddr/CIncOffset clear the tag of a sealed
    // capability, even to the same address) stays Bg when V has its
    // address, as the unmodified program's V does when it is Bg itself
    Value *AB = EB.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {I64},
                                   {Bg});
    Value *R = EB.CreateSelect(EB.CreateICmpEQ(A, AB), Bg, R0,
                               "cheri.spec.rebuild");
    for (Value *X : {R0, AB, R})
      Built.insert(cast<Instruction>(X));
    Built.insert(cast<Instruction>(cast<SelectInst>(R)->getCondition()));
    U->set(R);
    ++Rebuilt;
  }
  Bg->replaceUsesWithIf(NB, [&](Use &U) {
    auto *I = dyn_cast<Instruction>(U.getUser());
    return I && I != NB && I != Len && !Built.count(I) && !KeepBg.count(&U);
  });
  if (!Esc.empty()) {
    // the pair checked at entry: NB tagged (Bg tagged, [Bg, En) inside its
    // capability) and whole elements, or empty
    Value *Tag = B.CreateIntrinsic(Intrinsic::cheri_cap_tag_get, {}, {NB});
    Value *TW = B.CreateAnd(Tag, rtWhole(B, Len, Esz));
    if (BgLE) // RC-49: Bg <= En (Len wraps if En < Bg); slot proofs rest on it
      TW = B.CreateAnd(TW, B.CreateNot(B.CreateICmpULT(En, Bg)));
    Value *Ok = B.CreateOr(TW, B.CreateICmpEQ(Len, B.getInt64(0)),
                           "cheri.spec.narrow.ok");
    // RC-50: a sealed Bg (CSetBounds clears its tag; the unmodified program
    // faults at an access through it, which the narrowed one does too) is
    // not a failure: only checked when the fast verdict fails, whole
    // elements and Bg <= En as before
    MDBuilder MDB(At->getContext());
    Instruction *Slow = SplitBlockAndInsertIfThen(
        B.CreateNot(Ok), At, false, MDB.createUnlikelyBranchWeights());
    Slow->getParent()->setName("cheri.spec.narrow.sealed");
    IRBuilder<> SB(Slow);
    Value *Sl = SB.CreateIntrinsic(Intrinsic::cheri_cap_sealed_get, {}, {Bg});
    Value *Ok2 = SB.CreateAnd(
        SB.CreateAnd(Sl, rtWhole(SB, Len, Esz)),
        SB.CreateNot(SB.CreateICmpULT(En, Bg)));
    rtTrap(Ok2, Slow, rtLoc(At));
    ++Eager;
  } else if (NeedResid) {
    // (En - Bg) a whole number of elements (an empty pair: 0)
    rtTrap(rtWhole(B, Len, Esz), At, rtLoc(At));
    ++Resid;
  }
  return nullptr;
}

// [LLM-generated] RC-49 (-cheri-contract-spec-slot-proofs): V, a value
// stored to a slot of the pair end En (whole Esz elements), is end-paired
// with En: the capability [V, En) valid, V <= En, whole elements. Proven
// statically when the function's entry pair (Bg, En) holds (checked at its
// callers or at entry: Bg tagged, base(Bg) <= Bg <= En <= top(Bg), En - Bg
// whole elements, or Bg == En) and V is Bg moved up to at most En:
//  - V is built only from Bg by GEPs, phis, selects and casts (else "mixed");
//  - Low: V >= Bg (every GEP no-unsigned-wrap, so each step moves up);
//  - Al: V - Bg a whole number of elements (constant and scaled offsets
//    multiples of Esz; the unmodified program's V and the narrowed program's
//    rebuilt one are Bg's capability at V's address, so the same pair);
//  - Le: V <= En at the store: V is Bg; or a dominating compare of V with En
//    (< or <=; a phi's incoming values on their own edges); or V = W + k, a
//    constant 0 < k <= Esz, W <u En at the GEP and W whole (En - W is a
//    positive multiple of Esz, so at least k); or a phi/select of such.
// Then V's address is within [Bg, En] inside Bg's bounds, so it is
// representable and V keeps Bg's tag and bounds, base(V) = base(Bg) <= V,
// En <= top(V): rtPairOk(V, En) holds (V == En passes as the empty range,
// whatever its tag). Returns null when proved, else why not.
static const char *specSlotStoreProved(Instruction *At, Value *V, Argument *Bg,
                                       Argument *En, uint64_t Esz,
                                       DominatorTree &DT) {
  Function &F = *Bg->getParent();
  const DataLayout &DL = F.getDataLayout();
  if (!Esz)
    return "esz";
  SmallPtrSet<Value *, 16> Nodes;
  SmallVector<Value *, 16> WL;
  auto Add = [&](Value *X) {
    if (Nodes.insert(X).second)
      WL.push_back(X);
  };
  Add(V);
  while (!WL.empty()) {
    Value *X = WL.pop_back_val();
    if (X == Bg) {
    } else if (auto *G = dyn_cast<GetElementPtrInst>(X)) {
      Add(G->getPointerOperand());
    } else if (auto *PN = dyn_cast<PHINode>(X)) {
      for (Value *In : PN->incoming_values())
        Add(In);
    } else if (auto *SI = dyn_cast<SelectInst>(X)) {
      Add(SI->getTrueValue());
      Add(SI->getFalseValue());
    } else if (isa<BitCastInst>(X) || isa<AddrSpaceCastInst>(X)) {
      Add(cast<Instruction>(X)->getOperand(0));
    } else {
      return "mixed";
    }
    if (Nodes.size() > 64)
      return "big";
  }
  // Low and Al, an optimistic fixpoint (loops)
  DenseMap<Value *, std::pair<bool, bool>> P;
  for (Value *X : Nodes)
    P[X] = {true, true};
  for (bool Ch = true; Ch;) {
    Ch = false;
    for (Value *X : Nodes) {
      bool Low = true, Al = true;
      if (X == Bg) {
      } else if (auto *G = dyn_cast<GetElementPtrInst>(X)) {
        auto Q = P.lookup(G->getPointerOperand());
        unsigned BW = DL.getIndexTypeSizeInBits(G->getType());
        SmallMapVector<Value *, APInt, 4> VarOff;
        APInt COff(BW, 0);
        bool Ok = G->collectOffset(DL, BW, VarOff, COff);
        Low = Q.first && G->hasNoUnsignedWrap();
        Al = Q.second && Ok && COff.urem(Esz) == 0;
        for (auto &[Y, Sc] : VarOff)
          Al &= Sc.urem(Esz) == 0;
      } else if (auto *PN = dyn_cast<PHINode>(X)) {
        for (Value *In : PN->incoming_values()) {
          auto Q = P.lookup(In);
          Low &= Q.first;
          Al &= Q.second;
        }
      } else if (auto *SI = dyn_cast<SelectInst>(X)) {
        for (Value *In : {SI->getTrueValue(), SI->getFalseValue()}) {
          auto Q = P.lookup(In);
          Low &= Q.first;
          Al &= Q.second;
        }
      } else if (auto *CI = dyn_cast<CastInst>(X)) {
        auto Q = P.lookup(CI->getOperand(0));
        Low = Q.first;
        Al = Q.second;
      }
      auto &Cur = P[X];
      if ((Cur.first && !Low) || (Cur.second && !Al)) {
        Cur = {Cur.first && Low, Cur.second && Al};
        Ch = true;
      }
    }
  }
  if (!P.lookup(V).first)
    return "low";
  if (!P.lookup(V).second)
    return "align";
  // the edge From -> To implies X < En (Strict) or X <= En (unsigned)
  // the compare IC, true (Taken) or false, implies X < En (Strict) or
  // X <= En (unsigned)
  auto PredCmp = [&](ICmpInst *IC, bool Taken, Value *X, bool Strict) {
    ICmpInst::Predicate Pr =
        Taken ? IC->getPredicate() : IC->getInversePredicate();
    Value *A = IC->getOperand(0), *B2 = IC->getOperand(1);
    if ((Pr == ICmpInst::ICMP_ULT && A == X && B2 == En) ||
        (Pr == ICmpInst::ICMP_UGT && A == En && B2 == X))
      return true;
    return !Strict && ((Pr == ICmpInst::ICMP_ULE && A == X && B2 == En) ||
                       (Pr == ICmpInst::ICMP_UGE && A == En && B2 == X));
  };
  auto EdgeCmp = [&](BasicBlock *From, BasicBlock *To, Value *X, bool Strict) {
    auto *Br = dyn_cast<BranchInst>(From->getTerminator());
    if (!Br || !Br->isConditional() ||
        Br->getSuccessor(0) == Br->getSuccessor(1))
      return false;
    auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
    return IC && PredCmp(IC, Br->getSuccessor(0) == To, X, Strict);
  };
  auto DomCmp = [&](Value *X, Instruction *I, bool Strict) {
    DomTreeNode *N = DT.getNode(I->getParent());
    for (; N && N->getIDom(); N = N->getIDom()) {
      BasicBlock *D = N->getIDom()->getBlock();
      for (BasicBlock *S : successors(D))
        if (DT.dominates(BasicBlockEdge(D, S), I->getParent()) &&
            EdgeCmp(D, S, X, Strict))
          return true;
    }
    return false;
  };
  auto Cmp = [&](Value *X, Instruction *I, bool Strict) {
    if (DomCmp(X, I, Strict))
      return true;
    if (auto *PN = dyn_cast<PHINode>(X)) {
      for (unsigned K = 0; K < PN->getNumIncomingValues(); ++K) {
        BasicBlock *In = PN->getIncomingBlock(K);
        Value *Y = PN->getIncomingValue(K);
        if (!EdgeCmp(In, PN->getParent(), Y, Strict) &&
            !DomCmp(Y, In->getTerminator(), Strict))
          return false;
      }
      return true;
    }
    return false;
  };
  SmallPtrSet<Value *, 8> InProg;
  std::function<bool(Value *, Instruction *)> Le = [&](Value *X,
                                                      Instruction *I) -> bool {
    if (X == Bg || Cmp(X, I, false))
      return true;
    if (auto *G = dyn_cast<GetElementPtrInst>(X)) {
      unsigned BW = DL.getIndexTypeSizeInBits(G->getType());
      APInt Off(BW, 0);
      if (!G->accumulateConstantOffset(DL, Off) || Off.isNegative())
        return false;
      Value *W = G->getPointerOperand();
      if (Off.isZero())
        return Le(W, G);
      return Off.ule(Esz) && P.lookup(W).second && Cmp(W, G, true);
    }
    if (auto *PN = dyn_cast<PHINode>(X)) {
      if (!InProg.insert(X).second)
        return true;
      bool Ok = true;
      for (unsigned K = 0; K < PN->getNumIncomingValues() && Ok; ++K) {
        BasicBlock *In = PN->getIncomingBlock(K);
        Value *Y = PN->getIncomingValue(K);
        Ok = EdgeCmp(In, PN->getParent(), Y, false) ||
             Le(Y, In->getTerminator());
      }
      InProg.erase(X);
      return Ok;
    }
    if (auto *SI = dyn_cast<SelectInst>(X)) {
      // an arm the select's own compare bounds (select (A <= En), A, ...)
      auto *IC = dyn_cast<ICmpInst>(SI->getCondition());
      return (Le(SI->getTrueValue(), I) ||
              (IC && PredCmp(IC, true, SI->getTrueValue(), false))) &&
             (Le(SI->getFalseValue(), I) ||
              (IC && PredCmp(IC, false, SI->getFalseValue(), false)));
    }
    if (auto *CI = dyn_cast<CastInst>(X))
      return Le(CI->getOperand(0), I);
    return false;
  };
  return Le(V, At) ? nullptr : "le";
}

// [LLM-generated] RC-45: emit the recorded run-time checks (after the
// prover and the recognizer, which so never see them): one entry check per
// function (its unproven pairs together), then each store and count check
// before its instruction.
static bool emitSpecChecks() {
  SpecRtEntryFns = SpecRtEntry = SpecRtStore = SpecRtCount = 0;
  SpecRtVec = 0;
  SpecRtNarrow = SpecRtNarrowResid = SpecRtNarrowPassed = 0;
  SpecRtNarrowRebuilt = SpecRtNarrowEager = 0;
  SpecRtNarrowWhy.clear();
  MapVector<Function *, SmallVector<const SpecRt *, 2>> Entry;
  SmallPtrSet<const SpecRt *, 8> Narrowed;
  SpecRtSlotProved = SpecRtSlotCut = 0;
  SpecRtSlotWhy.clear();
  // [LLM-generated] RC-49: slot store checks proved (dropped) or cut to
  // "X >= begin" (the value operand's X), with the entry pair's begin they
  // rest on. Decided on the IR as the recognizer left it, before any narrow.
  DenseMap<const SpecRt *, Argument *> SlotProved;
  DenseMap<const SpecRt *, std::pair<Value *, Argument *>> SlotCut;
  if (ContractSpecSlotProofs && CurSpec) {
    DenseMap<Function *, std::unique_ptr<DominatorTree>> DTs;
    for (const SpecRt &C : SpecRtChecks) {
      if ((C.Kind != 's' && C.Kind != 'a') || !isa<StoreInst>(C.At) ||
          !isa<Argument>(C.E))
        continue;
      Function *F = C.At->getFunction();
      Value *V = cast<StoreInst>(C.At)->getValueOperand();
      const char *Why = "no_pair";
      // the pair of this end that the entry holds (checked at the callers or
      // at entry), a multiple of the slot's element size
      for (auto &[Fc, A, Q, PE] : CurSpec->Pair) {
        if (Fc != F || F->getArg(Q) != C.E || !C.Esz || PE % C.Esz)
          continue;
        Argument *Bg = F->getArg(A);
        auto &DT = DTs[F];
        if (!DT)
          DT = std::make_unique<DominatorTree>(*F);
        Why = specSlotStoreProved(C.At, V, Bg, cast<Argument>(C.E), C.Esz, *DT);
        if (!Why) {
          SlotProved[&C] = Bg;
          break;
        }
        // begin + (X - begin), X proven end-paired by the prover: X >= begin
        if (C.EndOk)
          if (auto *G = dyn_cast<GetElementPtrInst>(V))
            if (G->getPointerOperand() == Bg)
              if (auto *D = dyn_cast<IntrinsicInst>(G->getOperand(1))) {
                SlotCut[&C] = {D->getArgOperand(0), Bg};
                Why = nullptr;
                break;
              }
      }
      LLVM_DEBUG(dbgs() << "cheri-spec-slot: " << F->getName() << " store("
                        << C.Kind << ", " << V->getName() << " "
                        << (isa<Instruction>(V)
                                ? cast<Instruction>(V)->getOpcodeName()
                                : "arg")
                        << "): "
                        << (Why ? std::string("kept: ") + Why
                                : SlotCut.count(&C) ? std::string("cut")
                                                    : std::string("proved"))
                        << "\n");
      if (Why)
        ++SpecRtSlotWhy[Why];
    }
  }
  // [LLM-generated] RC-47: entry pairs narrowed instead (before the store
  // checks, which read the stored values' capabilities: those are emitted
  // on the values the stores then hold)
  if (ContractSpecNarrow) {
    DenseMap<const Value *, unsigned> BgUses;
    for (const SpecRt &C : SpecRtChecks)
      if (C.Kind == 'e')
        ++BgUses[C.B];
    for (const SpecRt &C : SpecRtChecks)
      if (C.Kind == 'e' && isa<Argument>(C.B) && isa<Argument>(C.E)) {
        unsigned Eager0 = SpecRtNarrowEager;
        // RC-49: the eager check also tests Bg <= En only when a slot proof
        // rests on this pair (the RC-48 check suffices for the rest)
        bool BgLE = false;
        for (auto &KV : SlotProved)
          BgLE |= KV.second == C.B;
        for (auto &KV : SlotCut)
          BgLE |= KV.second.second == C.B;
        const char *Why =
            BgUses[C.B] > 1 ? "shared"
                            : specNarrowEntry(cast<Argument>(C.B),
                                              cast<Argument>(C.E), C.Esz,
                                              SpecRtNarrowResid,
                                              SpecRtNarrowPassed,
                                              SpecRtNarrowRebuilt,
                                              SpecRtNarrowEager, BgLE);
        // RC-49: a narrow that checks only at the first access (no value
        // leaves the function) is no entry check the slot proofs can rest on
        if (!Why && SpecRtNarrowEager == Eager0) {
          for (auto It = SlotProved.begin(); It != SlotProved.end();) {
            auto Cur = It++;
            if (Cur->second == C.B)
              SlotProved.erase(Cur);
          }
          for (auto It = SlotCut.begin(); It != SlotCut.end();) {
            auto Cur = It++;
            if (Cur->second.second == C.B)
              SlotCut.erase(Cur);
          }
        }
        LLVM_DEBUG(dbgs() << "cheri-spec-narrow: "
                          << C.At->getFunction()->getName() << " pair("
                          << cast<Argument>(C.B)->getArgNo() << ", "
                          << cast<Argument>(C.E)->getArgNo() << ", esz="
                          << C.Esz << "): "
                          << (Why ? std::string("kept: ") + Why
                                  : std::string("narrowed"))
                          << "\n");
        if (Why)
          ++SpecRtNarrowWhy[Why];
        else {
          ++SpecRtNarrow;
          Narrowed.insert(&C);
        }
      }
  }
  for (const SpecRt &C : SpecRtChecks)
    if (C.Kind == 'e' && !Narrowed.count(&C))
      Entry[C.At->getFunction()].push_back(&C);
  for (const SpecRt &C : SpecRtChecks) {
    if (C.Kind == 'e')
      continue;
    Instruction *At = rtAbove(C.At);
    IRBuilder<> B(At);
    if ((C.Kind == 's' || C.Kind == 'a') && SlotProved.count(&C)) {
      ++SpecRtSlotProved; // RC-49: the entry pair makes the store's pair
      continue;
    }
    if (C.Kind == 's' || C.Kind == 'a') {
      Type *I64 = B.getInt64Ty();
      Instruction *Trap = At;
      Value *AX = nullptr, *AS = nullptr;
      if (C.Kind == 'a' && ContractSpecSlotProofs) {
        AX = B.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {I64}, {C.X});
        AS = B.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {I64}, {C.S});
        // RC-49: the check (a store that may write the slot) is done only
        // where its address is the slot's: one compare and a branch
        // otherwise, not the whole pair check computed and discarded
        MDBuilder MDB(At->getContext());
        Trap = SplitBlockAndInsertIfThen(B.CreateICmpEQ(AX, AS), At, false,
                                         MDB.createUnlikelyBranchWeights());
        Trap->getParent()->setName("cheri.spec.slot.alias");
        B.SetInsertPoint(Trap);
      }
      // (RC-47: the value the store holds now, after a narrow)
      Value *Ok = nullptr;
      if (auto It = SlotCut.find(&C); It != SlotCut.end()) {
        // RC-49: the value is begin + (X - begin) with X end-paired: only
        // X >= begin is left
        Ok = B.CreateICmpUGE(It->second.first, It->second.second);
        ++SpecRtSlotCut;
      } else {
        Ok = rtPairOk(B, cast<StoreInst>(C.At)->getValueOperand(), C.E, C.Esz);
        ++SpecRtStore;
      }
      if (C.Kind == 'a' && !ContractSpecSlotProofs) {
        AX = B.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {I64}, {C.X});
        AS = B.CreateIntrinsic(Intrinsic::cheri_cap_address_get, {I64}, {C.S});
        Ok = B.CreateOr(B.CreateICmpNE(AX, AS), Ok, "cheri.spec.slot.ok");
      }
      rtTrap(Ok, Trap, rtLoc(C.At));
    } else if (C.Kind == 'v') { // [LLM-generated] RC-56
      rtTrap(rtPairOk(B, C.B, C.E, C.Esz), At, rtLoc(C.At));
      ++SpecRtVec;
    } else {
      rtTrap(rtCountOk(B, C.B, C.E, C.Esz), At, rtLoc(C.At));
      ++SpecRtCount;
    }
  }
  for (auto &[F, Cs] : Entry) {
    // after the entry block's static allocas (which stay there)
    BasicBlock &EB = F->getEntryBlock();
    Instruction *At = &*EB.getFirstNonPHIOrDbgOrAlloca();
    for (Instruction &I : make_early_inc_range(make_range(At->getIterator(), EB.end())))
      if (auto *AI = dyn_cast<AllocaInst>(&I); AI && AI->isStaticAlloca())
        AI->moveBefore(At->getIterator());
    IRBuilder<> B(At);
    Value *Ok = nullptr;
    for (const SpecRt *C : Cs) {
      Value *O = rtPairOk(B, C->B, C->E, C->Esz);
      Ok = Ok ? B.CreateAnd(Ok, O) : O;
      ++SpecRtEntry;
    }
    rtTrap(Ok, At, rtLoc(At));
    ++SpecRtEntryFns;
  }
  bool Changed = !SpecRtChecks.empty();
  SpecRtChecks.clear();
  return Changed;
}


// [LLM-generated] RC-56 (moved here from the recognizer's specVec in RC-58):
// a vector candidate's checks are worth it only when they run less often
// than the use: the use is in a loop L, some pair is read outside L, and a
// pair read in L is read on some iterations only (its block does not
// dominate the use's). Otherwise a check per use costs more than the bounds
// check it pairs.
static bool specVecPays(ArrayRef<std::pair<Instruction *, Instruction *>> Leaves,
                        Instruction *Ctx, DominatorTree &DT, LoopInfo &LI) {
  Loop *L = LI.getLoopFor(Ctx->getParent());
  if (!L)
    return false;
  bool Outside = false;
  for (auto [LB, LE] : Leaves) {
    if (!L->contains(LB->getParent()))
      Outside = true;
    else if (DT.dominates(LB->getParent(), Ctx->getParent()))
      return false;
  }
  return Outside;
}

// [LLM-generated] RC-66 step 7 (-cheri-contract-inv): the window rule of
// the s0.4 holding rule for the 'v' pair checks. A 'v' check verifies the
// (begin, end) pair read from one object's two fields; a later read of the
// same two field addresses needs no check of its own when the earlier check
// is emitted, its place dominates the later loads, and no instruction on any
// path from that place to them may change the fields: then the later loads
// read the very values verified. Conservative writers: every call that may
// write memory (also an unseen one that cannot reach the object: D5 is not
// used here), atomics and fences, memory intrinsics, and stores unless they
// provably write another object; a store of a pointer into the object (an
// escape, rule 3 of 2.7) also ends the window. The first read after a
// boundary keeps its check; only the later ones are dropped.
static const Value *rtObj(const Value *Ptr) {
  return getUnderlyingObject(Ptr->stripPointerCasts(), 0);
}
// [LLM-generated] RC-71 (unified u0.2 3.1 P5): a distinct object without
// front-end assertions. LLVM's isIdentifiedObject also accepts a noalias
// argument (C restrict) and any noalias call (__attribute__((malloc))); here an
// argument counts only when byval (the caller's copy) or carrying a trusted
// producer's proved k=borrow,mut (rustc &mut T), and a call only when it is an
// allocation (allockind, set by LLVM for library allocators).
static bool rtDistinct(const Value *V) {
  if (isa<AllocaInst>(V) || isa<GlobalValue>(V))
    return isIdentifiedObject(V);
  if (auto *A = dyn_cast<Argument>(V)) {
    if (A->hasByValAttr())
      return true;
    auto O = memannot::getOwn(
        A->getParent()->getAttributes().getParamAttrs(A->getArgNo()));
    return O && O->K == memannot::OwnFact::K_Borrow && O->Mut &&
           O->Status == memannot::FS_Proved &&
           O->Origin == memannot::FO_Type;
  }
  if (auto *CB = dyn_cast<CallBase>(V))
    return isNoAliasCall(V) && CB->getFnAttr(Attribute::AllocKind).isValid();
  return false;
}
static bool rtWindowWriter(const Instruction &I, const Value *Obj) {
  if (auto *SI = dyn_cast<StoreInst>(&I)) {
    if (!SI->isSimple())
      return true;
    if (rtObj(SI->getValueOperand()) == Obj)
      return true; // publishes the object
    const Value *U = rtObj(SI->getPointerOperand());
    if (U == Obj)
      return true;
    bool Apart = (rtDistinct(U) && rtDistinct(Obj)) ||
                 (isa<AllocaInst>(U) && isa<Argument>(Obj));
    return !Apart;
  }
  if (isa<FenceInst>(I) || isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I))
    return true;
  if (auto *LI = dyn_cast<LoadInst>(&I))
    return !LI->isUnordered();
  if (auto *II = dyn_cast<IntrinsicInst>(&I))
    switch (II->getIntrinsicID()) {
    case Intrinsic::mem_fact: // a fact marker: no memory effect
    case Intrinsic::assume:
    case Intrinsic::experimental_noalias_scope_decl:
    case Intrinsic::dbg_declare:
    case Intrinsic::dbg_value:
    case Intrinsic::dbg_label:
      return false;
    default:
      break;
    }
  return I.mayWriteToMemory();
}
// the field address: (base, constant offset)
static std::pair<const Value *, int64_t> rtField(const LoadInst *L) {
  const DataLayout &DL = L->getDataLayout();
  APInt O(DL.getIndexTypeSizeInBits(L->getPointerOperandType()), 0);
  const Value *B = L->getPointerOperand()->stripAndAccumulateConstantOffsets(
      DL, O, /*AllowNonInbounds=*/false);
  return {B, O.getSExtValue()};
}
// no writer on any path from From (included: the check is before it) to To
// (excluded); From dominates To
static bool rtWindowClear(Instruction *From, Instruction *To, const Value *Obj,
                          DominatorTree &DT) {
  if (From->getFunction() != To->getFunction() || From == To ||
      !DT.dominates(From, To))
    return false;
  // (block, last instruction to examine, backwards; null: none)
  SmallVector<std::pair<BasicBlock *, Instruction *>, 16> Work{
      {To->getParent(), To->getPrevNode()}};
  SmallPtrSet<BasicBlock *, 16> Done;
  unsigned Steps = 0;
  while (!Work.empty()) {
    auto [BB, P] = Work.pop_back_val();
    bool Stop = false;
    for (; P; P = P->getPrevNode()) {
      if (++Steps > 4096)
        return false;
      if (rtWindowWriter(*P, Obj))
        return false;
      if (P == From) {
        Stop = true;
        break;
      }
    }
    if (Stop)
      continue;
    if (BB->isEntryBlock())
      return false;
    for (BasicBlock *Pr : predecessors(BB))
      if (Done.insert(Pr).second)
        Work.push_back({Pr, Pr->getTerminator()});
  }
  return true;
}

// [LLM-generated] RC-58: read the facts (in recording order), drop them, and
// emit the checks as the recognizer did.
// [LLM-generated] Init ABI i0.1 option E3 (unified u0.2 6): the run-time tag
// check at an untrusted init claim. A claim with CF_Init | CF_Untrusted says
// "these bytes hold an initialised T"; every load of a non-null capability
// (!nonnull: a reference, Box or NonNull field of T) whose address derives from
// the claim (through GEPs, casts, phis, selects and nested claims) must load a
// tagged capability. The check is placed at the load, not at the claim, so it
// stays after the program's own initialising stores even if the (memory-free)
// claim is hoisted. An untagged value traps. Status rule: CF_Verified (or any
// proved fact) never removes the check. Off by default.
static cl::opt<bool> InitClaimCheck(
    "cheri-init-claim-check", cl::init(false), cl::Hidden,
    cl::desc("Tag-check the non-null capability loads derived from an "
             "untrusted CF_Init claim (trap if untagged)"));

static unsigned runInitClaimChecks(Function &F) {
  const DataLayout &DL = F.getDataLayout();
  SmallSetVector<LoadInst *, 8> Loads;
  for (Instruction &I : instructions(F)) {
    if (!memannot::isMemClaim(&I))
      continue;
    auto *CB = cast<CallBase>(&I);
    auto *FlagsC = dyn_cast<ConstantInt>(CB->getArgOperand(2));
    if (!FlagsC)
      continue;
    uint64_t Flags = FlagsC->getZExtValue();
    if (!(Flags & memannot::CF_Init) || !(Flags & memannot::CF_Untrusted))
      continue;
    SmallVector<const Value *, 16> Work{CB};
    SmallPtrSet<const Value *, 16> Seen{CB};
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      for (const User *U : V->users()) {
        if (auto *LI = dyn_cast<LoadInst>(U)) {
          if (LI->getPointerOperand() == V && DL.isFatPointer(LI->getType()) &&
              LI->hasMetadata(LLVMContext::MD_nonnull))
            Loads.insert(const_cast<LoadInst *>(LI));
          continue;
        }
        bool Through = isa<GetElementPtrInst, CastInst, PHINode, SelectInst>(U);
        if (auto *C = dyn_cast<CallBase>(U))
          Through = memannot::isMemClaim(C) && C->getArgOperand(0) == V;
        if (Through && Seen.insert(U).second)
          Work.push_back(U);
      }
    }
  }
  if (Loads.empty())
    return 0;
  Module &M = *F.getParent();
  Function *TagF =
      Intrinsic::getOrInsertDeclaration(&M, Intrinsic::cheri_cap_tag_get);
  for (LoadInst *LI : Loads) {
    IRBuilder<> B(LI->getNextNode());
    Value *Tag = B.CreateCall(TagF, {LI});
    auto *Bad = cast<Instruction>(B.CreateNot(Tag));
    Instruction *Then = SplitBlockAndInsertIfThen(Bad, Bad->getNextNode(),
                                                  /*Unreachable=*/true);
    IRBuilder<> TB(Then);
    TB.CreateIntrinsic(Intrinsic::trap, {});
  }
  return Loads.size();
}

bool memannot::runCheriSpecLowering(Module &M) {
  if (InitClaimCheck)
    for (Function &F : M)
      if (!F.isDeclaration())
        runInitClaimChecks(F);
  NamedMDNode *RT = M.getNamedMetadata("cheri.spec.rt");
  if (!RT)
    return false;
  SpecVecCands = SpecVecCandsPaid = SpecVecLabeled = SpecVecPaired = 0;
  SpecRtVecWindow = SpecRtVecHoisted = 0;
  bool Vec = false;
  for (MDNode *N : RT->operands())
    for (const MDOperand &O : N->operands())
      if (auto *S = dyn_cast<MDString>(O.get()))
        Vec |= S->getString() == "vec";
  auto Int = [](const MDOperand &O) {
    return mdconst::extract<ConstantInt>(O)->getZExtValue();
  };
  SpecFacts Facts;
  std::map<uint64_t, SpecRt> BySeq;
  if (NamedMDNode *NM = M.getNamedMetadata("cheri.spec.span")) {
    for (MDNode *N : NM->operands()) {
      StringRef K = cast<MDString>(N->getOperand(0))->getString();
      auto *F = cast<Function>(
          cast<ConstantAsMetadata>(N->getOperand(1))->getValue());
      unsigned A = Int(N->getOperand(2)), Q = Int(N->getOperand(3));
      uint64_t Esz = Int(N->getOperand(4));
      if (K == "pair")
        Facts.Pair.insert({F, A, Q, Esz});
      else if (K == "slot")
        Facts.Slot.insert({F, A, Q, Esz});
      else // "entry": At, as recorded, only names the function
        BySeq[Int(N->getOperand(5))] = {'e', nullptr, F->getArg(A),
                                         F->getArg(Q), Esz};
    }
    NM->eraseFromParent();
  }
  RT->eraseFromParent();
  auto IsSpan = [](const Instruction *I) {
    auto *II = dyn_cast<IntrinsicInst>(I);
    return II && II->getIntrinsicID() == Intrinsic::mem_fact &&
           II->getOperandBundle(memannot::TagSpan);
  };
  SmallVector<Instruction *, 16> Dead;
  for (Function &F : M)
    for (Instruction &I : instructions(F)) {
      if (!IsSpan(&I))
        continue;
      auto OB = *cast<CallBase>(I).getOperandBundle(memannot::TagSpan);
      Instruction *At = I.getNextNode();
      while (IsSpan(At))
        At = At->getNextNode();
      uint64_t Info = cast<ConstantInt>(OB.Inputs[3])->getZExtValue();
      SpecRt C{char(Info & 0xff), At, OB.Inputs[0].get(), OB.Inputs[1].get(),
               cast<ConstantInt>(OB.Inputs[2])->getZExtValue()};
      if (OB.Inputs.size() == 7) {
        C.X = OB.Inputs[5].get();
        C.S = OB.Inputs[6].get();
      }
      C.EndOk = Info & 0x100;
      C.IfFail = Info & 0x200;
      C.Cand = Info >> 32;
      BySeq[cast<ConstantInt>(OB.Inputs[4])->getZExtValue()] = C;
      Dead.push_back(&I);
    }
  for (Instruction *I : Dead)
    I->eraseFromParent();
  // [LLM-generated] RC-58: the spec vector candidates: their uses and their
  // pairs of loads; verified where specVecPays (on the IR as the recognizer
  // left it: before any check is emitted here)
  std::map<uint64_t, Instruction *> UseOf;
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (MDNode *N = I.getMetadata("cheri.spec.use")) {
        for (const MDOperand &O : N->operands())
          UseOf[Int(O)] = &I;
        I.setMetadata("cheri.spec.use", nullptr);
      }
  std::map<uint64_t, SmallVector<std::pair<Instruction *, Instruction *>, 4>>
      Leaves;
  for (auto &[Seq, C] : BySeq)
    if (C.Kind == 'v' && C.Cand)
      Leaves[C.Cand].push_back(
          {cast<Instruction>(C.B), cast<Instruction>(C.E)});
  std::map<uint64_t, bool> Pays;
  {
    std::map<Function *, std::pair<std::unique_ptr<DominatorTree>,
                                   std::unique_ptr<LoopInfo>>>
        Ana;
    for (auto &[Cand, Ls] : Leaves) {
      Instruction *Use = UseOf.count(Cand) ? UseOf[Cand] : nullptr;
      bool P = false;
      if (Use) {
        auto &[DT, LI] = Ana[Use->getFunction()];
        if (!DT) {
          DT = std::make_unique<DominatorTree>(*Use->getFunction());
          LI = std::make_unique<LoopInfo>(*DT);
        }
        P = SpecVecVerifyAll || specVecPays(Ls, Use, *DT, *LI);
      }
      Pays[Cand] = P;
      ++SpecVecCands;
      SpecVecCandsPaid += P;
    }
  }
  std::set<std::tuple<char, const Instruction *, const Value *, const Value *,
                      uint64_t>>
      Seen;
  for (auto &[Seq, C] : BySeq) {
    if (C.Kind == 'e')
      C.At = &cast<Argument>(C.B)->getParent()->getEntryBlock().front();
    else {
      // a candidate's 'v' checks when verified, the checks of the reading
      // without it when not; one check per (kind, place, pair) as recorded
      if (C.Cand && (C.IfFail == Pays[C.Cand]))
        continue;
      if (C.Kind != 'a' && !Seen.insert({C.Kind, C.At, C.B, C.E, C.Esz}).second)
        continue;
    }
    SpecRtChecks.push_back(C);
  }
  // [LLM-generated] RC-66 step 7: the window rule (rtWindowClear) under
  // -cheri-contract-inv: a 'v' check whose loads read the fields an earlier
  // emitted 'v' check verified, with no writer in between, is dropped.
  if (memannot::cheriContractInvEnabled()) {
    std::map<Function *, std::unique_ptr<DominatorTree>> DTs;
    auto GetDT = [&](Function *F) -> DominatorTree & {
      auto &D = DTs[F];
      if (!D)
        D = std::make_unique<DominatorTree>(*F);
      return *D;
    };
    // hoist: a 'v' check moves to the first read of the same two fields
    // (a pair of loads in one block with no writer between them) that
    // dominates its loads with no writer on the way (a window's first read;
    // the values read there are the ones the check verified)
    for (SpecRt &C : SpecRtChecks) {
      auto *LB = dyn_cast<LoadInst>(C.B), *LE = dyn_cast<LoadInst>(C.E);
      if (C.Kind != 'v' || !LB || !LE)
        continue;
      Function *F = LB->getFunction();
      DominatorTree &DT = GetDT(F);
      const Value *Obj = rtObj(LB->getPointerOperand());
      auto FB = rtField(LB), FE = rtField(LE);
      SmallVector<LoadInst *, 8> Bs, Es;
      for (Instruction &I : instructions(*F))
        if (auto *L = dyn_cast<LoadInst>(&I); L && L->isSimple()) {
          if (L->getType() == LB->getType() && rtField(L) == FB)
            Bs.push_back(L);
          else if (L->getType() == LE->getType() && rtField(L) == FE)
            Es.push_back(L);
        }
      LoadInst *BB0 = nullptr, *BE0 = nullptr;
      Instruction *BAt = nullptr;
      for (LoadInst *B0 : Bs)
        for (LoadInst *E0 : Es) {
          if (B0->getParent() != E0->getParent())
            continue;
          Instruction *Ea = B0->comesBefore(E0) ? B0 : E0;
          Instruction *La = Ea == B0 ? E0 : B0;
          Instruction *At0 = La->getNextNode();
          if (!At0 || At0 == C.At || !rtWindowClear(Ea, La, Obj, DT) ||
              !DT.dominates(At0, C.At) || !rtWindowClear(At0, LB, Obj, DT) ||
              !rtWindowClear(At0, LE, Obj, DT))
            continue;
          if (!BAt || DT.dominates(At0, BAt)) {
            BB0 = B0;
            BE0 = E0;
            BAt = At0;
          }
        }
      if (BAt) {
        C.B = BB0;
        C.E = BE0;
        C.At = BAt;
        ++SpecRtVecHoisted;
      }
    }
    std::vector<SpecRt> Kept;
    for (const SpecRt &C : SpecRtChecks) {
      bool Drop = false;
      auto *LB = dyn_cast<LoadInst>(C.B), *LE = dyn_cast<LoadInst>(C.E);
      if (C.Kind == 'v' && LB && LE) {
        DominatorTree &DT = GetDT(LB->getFunction());
        const Value *Obj = rtObj(LB->getPointerOperand());
        for (const SpecRt &K : Kept) {
          auto *KB = dyn_cast<LoadInst>(K.B), *KE = dyn_cast<LoadInst>(K.E);
          if (K.Kind != 'v' || !KB || !KE || K.Esz != C.Esz ||
              KB->getFunction() != LB->getFunction() ||
              KB->getType() != LB->getType() || KE->getType() != LE->getType() ||
              rtField(KB) != rtField(LB) || rtField(KE) != rtField(LE))
            continue;
          if ((K.At == C.At && K.B == C.B && K.E == C.E) ||
              (rtWindowClear(K.At, LB, Obj, DT) &&
               rtWindowClear(K.At, LE, Obj, DT))) {
            Drop = true;
            break;
          }
        }
      }
      if (Drop)
        ++SpecRtVecWindow;
      else
        Kept.push_back(C);
    }
    SpecRtChecks = std::move(Kept);
  }
  // the bounds checks labeled by a candidate not verified: the kind without
  // it, or no label
  if (NamedMDNode *VM = M.getNamedMetadata("cheri.spec.vec")) {
    std::map<uint64_t, uint64_t> Revert; // site -> kind
    for (MDNode *N : VM->operands()) {
      ++SpecVecLabeled;
      if (Pays[Int(N->getOperand(1))])
        ++SpecVecPaired;
      else
        Revert[Int(N->getOperand(0))] = Int(N->getOperand(2));
    }
    VM->eraseFromParent();
    if (!Revert.empty())
      for (Function &F : M)
        for (Instruction &I : make_early_inc_range(instructions(F))) {
          if (MDNode *G = I.getMetadata(memannot::GuardMD);
              G && Revert.count(Int(G->getOperand(0))) &&
              !Revert[Int(G->getOperand(0))])
            I.setMetadata(memannot::GuardMD, nullptr);
          auto *CB = dyn_cast<CallBase>(&I);
          if (!CB)
            continue;
          auto OB = CB->getOperandBundle(memannot::TagCheck);
          if (!OB)
            continue;
          auto It = Revert.find(
              cast<ConstantInt>(OB->Inputs[3])->getZExtValue());
          if (It == Revert.end())
            continue;
          if (It->second) {
            const_cast<Use &>(OB->Inputs[4])
                .set(ConstantInt::get(OB->Inputs[4]->getType(), It->second));
            continue;
          }
          if (auto *II = dyn_cast<IntrinsicInst>(CB);
              II && II->getIntrinsicID() == Intrinsic::mem_fact) {
            II->eraseFromParent();
            continue;
          }
          SmallVector<OperandBundleDef, 2> Bs;
          CB->getOperandBundlesAsDefs(Bs);
          erase_if(Bs, [](const OperandBundleDef &D) {
            return D.getTag() == memannot::TagCheck;
          });
          CallBase *N = CallBase::Create(CB, Bs, CB->getIterator());
          N->copyMetadata(*CB);
          N->takeName(CB);
          CB->replaceAllUsesWith(N);
          CB->eraseFromParent();
        }
  }
  CurSpec = &Facts;
  emitSpecChecks();
  CurSpec = nullptr;
  // the recognizer's RC-45..RC-56 spec_rt_* stats (they were on its line)
  std::string Line;
  raw_string_ostream OS(Line);
  OS << "cheri-spec-lowering: " << M.getModuleIdentifier()
     << " spec_rt_entry_fns=" << SpecRtEntryFns
     << " spec_rt_entry_pairs=" << SpecRtEntry
     << " spec_rt_store=" << SpecRtStore << " spec_rt_sso=" << SpecRtCount;
  if (Vec) // RC-56
    OS << " spec_rt_vec=" << SpecRtVec;
  if (memannot::cheriContractInvEnabled()) // RC-66 step 7
    OS << " spec_rt_vec_window=" << SpecRtVecWindow
       << " spec_rt_vec_hoisted=" << SpecRtVecHoisted;
  if (ContractSpecNarrow) { // RC-47
    OS << " spec_rt_narrow=" << SpecRtNarrow
       << " spec_rt_narrow_resid=" << SpecRtNarrowResid
       << " spec_rt_narrow_passed=" << SpecRtNarrowPassed
       << " spec_rt_narrow_rebuilt=" << SpecRtNarrowRebuilt
       << " spec_rt_narrow_eager=" << SpecRtNarrowEager;
    for (auto &[W, N] : SpecRtNarrowWhy)
      OS << " spec_rt_kept_" << W << "=" << N;
  }
  if (ContractSpecSlotProofs) { // RC-49
    OS << " spec_rt_slot_proved=" << SpecRtSlotProved
       << " spec_rt_slot_cut=" << SpecRtSlotCut;
    for (auto &[W, N] : SpecRtSlotWhy)
      OS << " spec_rt_slotkept_" << W << "=" << N;
  }
  if (Vec) // RC-58
    OS << " spec_vec_cands=" << SpecVecCands
       << " spec_vec_cands_verified=" << SpecVecCandsPaid
       << " spec_vec_labeled=" << SpecVecLabeled
       << " spec_vec_paired=" << SpecVecPaired;
  OS << "\n";
  memannot::emitInferStatsLine(Line);
  return true;
}

PreservedAnalyses CheriSpecLoweringPass::run(Module &M,
                                             ModuleAnalysisManager &) {
  return memannot::runCheriSpecLowering(M) ? PreservedAnalyses::none()
                                           : PreservedAnalyses::all();
}

//===- CheriBoundsLowering.cpp - M5r R2 late CHERI bounds decisions -------===//
// [LLM-generated] CHERI M5r R2.
//
// The decision half of the late CHERI pass (RISCVCheriBoundsLowering runs it
// before LoopStrengthReduce, at every opt level). rustc and the generic
// passes only carry facts; every CHERI decision is made here, per check and
// per claim, following the Track A rule:
//   1. a fact or proof shows the access cannot go out of bounds: no software
//      check change and no narrow (class-1 sites whose "mem.check" marker the
//      optimizer already deleted; skip mode: alloc_inbounds-proved bases);
//   2. the check needs finer grain than a capability can express (raw sites,
//      Never/Dynamic lengths, borrows): keep the software check;
//   3. a capability narrow subsumes the check: insert the narrow from the
//      "mem.check" marker (base, len, esz) before the !mem.guard GEP and
//      remove the software check.
// Policies (module flag "cheri.bounds-policy" from rustc, overridden by
// -cheri-bounds-policy): default (one production lowering; elide is the same
// policy), off, narrow, ub (M5.0 elide upper bound), drop (late drop,
// measurement only). [LLM-generated] The default policy always narrows a
// linked check unless the capability is proved to have those bounds already;
// cost only chooses how (two-version an inexact dynamic length, or keep the
// compare next to a rounded narrow). It removes the software check only when
// the narrowed bounds are proved exact for the check and the function is
// compiled with panic=abort (module flag "cheri.panic" from rustc, or a
// nounwind function); with panic=unwind the check stays, because removing it
// turns a catchable panic into a trap. -cheri-skip-narrow=false (local/m5
// option) is the noskip mode. Claims are lowered independently of the policy:
// an untrusted claim becomes llvm.cheri.cap.bounds.set unless discharged
// (CF_Verified or an allocation-bounded operand; never for CK_Param).
//===----------------------------------------------------------------------===//
#include "llvm/Transforms/Utils/MemAnnotCensus.h"
#include "llvm/Transforms/Utils/CheriSpecLowering.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/LoopSimplify.h"
#include "llvm/Transforms/Utils/LoopUtils.h"
#include "llvm/Transforms/Utils/CheriSkipNarrow.h"
#include "llvm/Transforms/Utils/Local.h"

using namespace llvm;

static cl::opt<std::string> PolicyOpt(
    "cheri-bounds-policy", cl::init(""), cl::Hidden,
    cl::desc("Override the cheri.bounds-policy module flag: off, narrow, "
             "default (elide is the same), ub, drop"));
// [LLM-generated] Measurement override of the panic strategy: abort or unwind.
static cl::opt<std::string> PanicOpt(
    "cheri-bounds-panic", cl::init(""), cl::Hidden,
    cl::desc("Override the panic strategy used by the default bounds policy: "
             "abort or unwind (default: the cheri.panic module flag from "
             "rustc, else abort only in nounwind functions)"));
static cl::opt<bool> ClaimNarrow(
    "cheri-claim-narrow", cl::init(true), cl::Hidden,
    cl::desc("Lower untrusted llvm.mem.claim to capability narrows (R2)"));
static cl::opt<bool> LenRange(
    "cheri-bounds-len-range", cl::init(true), cl::Hidden,
    cl::desc("Classify a run-time length whose known-bits maximum is "
             "always exact as Always (R2; M5.0 used static types only)"));
static cl::opt<bool> CoverageCheck(
    "cheri-bounds-coverage", cl::init(true), cl::Hidden,
    cl::desc("R3 (D19): remove a check only if every access in its success "
             "region that depends on the checked index is covered"));
// [LLM-generated] RC-56
static cl::opt<bool> ElideChain(
    "cheri-infer-elide-chain", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-56: with -cheri-infer-elide-paired, the "
             "first guarded access of an elided check may also be in a block "
             "reached from the in-range block through up to four blocks "
             "that do nothing observable and end in another trap-only check "
             "or an unconditional branch (each entered only from the one "
             "before): when the elided check would fail, the program still "
             "traps (at that check or at the access) before anything "
             "observable. false: the in-range block only (RC-46)"));
static cl::opt<bool> Relink(
    "cheri-bounds-relink", cl::init(true), cl::Hidden,
    cl::desc("R3 (D19): re-link markers whose guard was merged (e.g. sunk "
             "into a common successor) by site group and index PHI"));
static cl::opt<bool> ClaimCoalesce(
    "cheri-claim-coalesce", cl::init(true), cl::Hidden,
    cl::desc("R3 (D20): one narrow for constant-size claims of one base in a "
             "block whose ranges form one contiguous extent"));
static cl::opt<bool> SingleTagTest(
    "cheri-bounds-single-tag-test", cl::init(true), cl::Hidden,
    cl::desc("R4 (D22): two-version sites merge the exact and rounded "
             "capability with a PHI (one tag test) instead of a select"));
static cl::opt<bool> SplitMerged(
    "cheri-bounds-split-merged", cl::init(true), cl::Hidden,
    cl::desc("R4 (D26): one marker per conditional predecessor of a shared "
             "panic block"));
static cl::opt<bool> AdoptOrphans(
    "cheri-bounds-adopt", cl::init(true), cl::Hidden,
    cl::desc("R4 (D26): a marker adopts guards of proved-away sites that "
             "index its base with its checked index"));
static cl::opt<bool> BorrowDeref(
    "cheri-bounds-borrow-deref", cl::init(true), cl::Hidden,
    cl::desc("R4: a borrow check whose borrow is only dereferenced in the Ok "
             "block, with no side effect before the access, is treated as an "
             "access check (Vec/SmallVec Index borrows after inlining)"));
static cl::opt<bool> RecoverConst(
    "cheri-bounds-recover-const", cl::init(true), cl::Hidden,
    cl::desc("R5 (D30): a split marker whose index is a constant on its edge "
             "recovers the constant-offset accesses of its base in its Ok "
             "block, or in a block the success edge dominates, as guards "
             "(fully unrolled loops; D113)"));
static cl::opt<bool> TrapMap(
    "cheri-trap-map", cl::init(true), cl::Hidden,
    cl::desc("R5 (trap->panic): tag the accesses whose software check was "
             "removed with !pcsections \"cheri_trap_map\" (pc -> panic "
             "location) for the runtime's CHERI-fault handler"));
// [LLM-generated] M5r R6 (D46): a user (unsafe, manual) exact narrowing of a
// tagged capability whose result is untagged (the requested bounds are not
// inside the parent: the ub memcpy s7b) faults at the narrowing instead of at
// a later access (in memcpy), through a mapped load: the trap map names the
// function and kind 5 so the handler reports where the narrowing failed.
static cl::opt<bool> NarrowTagCheck(
    "cheri-narrow-tag-check", cl::init(false), cl::Hidden,
    cl::desc("M5r R6 (D46): fault at a user exact narrowing that loses the "
             "tag (diagnostic; costs a tag test per manual narrowing)"));
static cl::opt<bool> NarrowTagCheckUserFrame(
    "cheri-narrow-tag-check-user-frame", cl::init(true), cl::Hidden,
    cl::desc("M5r R7 (D54): the D46 trap record names the innermost inlined "
             "frame outside the Rust library"));
static cl::opt<bool> NarrowTagCheckConst(
    "cheri-narrow-tag-check-const", cl::init(false), cl::Hidden,
    cl::desc("M5r R8 (D61): also tag-check narrowings with a constant length"));
static cl::opt<bool> NarrowTagCheckHoist(
    "cheri-narrow-tag-check-hoist", cl::init(true), cl::Hidden,
    cl::desc("M5r R8 (D61): hoist loop-invariant checked narrowings to the "
             "preheader"));
static cl::opt<bool> NarrowTagCheckLazy(
    "cheri-narrow-tag-check-lazy", cl::init(true), cl::Hidden,
    cl::desc("M5r R9 (D66): branch on the narrowed result's tag first and read "
             "the input's tag only on the cold path"));
static cl::opt<bool> NarrowTagCheckMapUses(
    "cheri-narrow-tag-check-map-uses", cl::init(true), cl::Hidden,
    cl::desc("M5r R10 (D70): a narrowing whose result is only ever accessed "
             "(loads/stores through it, GEPs/PHIs of it, compares) gets no "
             "explicit check; its accesses carry the kind-5 trap record so a "
             "tag fault there reports the narrowing"));
static unsigned NarrowTagSkippedConst = 0, NarrowTagHoisted = 0, NarrowTagLazy = 0,
                NarrowTagMapped = 0;
// [LLM-generated] R10 (D70): the accesses through N if N never escapes (every
// derived value is a GEP/PHI of N-derived values used only by loads, stores
// as the address, compares, or more of those). Empty optional: escapes.
static User *NarrowEsc = nullptr;
static cl::opt<bool> NarrowTagDebug("cheri-narrow-tag-check-debug", cl::init(false),
                                    cl::Hidden);
static std::optional<SmallVector<Instruction *, 8>>
narrowAccessesOnly(Instruction *N) {
  SmallPtrSet<Value *, 16> D;
  SmallVector<Value *, 16> Work{N};
  SmallVector<PHINode *, 4> Phis;
  SmallVector<SelectInst *, 4> Sels;
  SmallVector<Instruction *, 8> Acc;
  D.insert(N);
  while (!Work.empty()) {
    Value *V = Work.pop_back_val();
    for (User *U : V->users()) {
      auto *I = dyn_cast<Instruction>(U);
      NarrowEsc = U;
      if (!I)
        return std::nullopt;
      if (auto *L = dyn_cast<LoadInst>(I)) {
        if (L->getPointerOperand() != V)
          return std::nullopt;
        Acc.push_back(L);
      } else if (auto *S = dyn_cast<StoreInst>(I)) {
        if (S->getPointerOperand() != V || S->getValueOperand() == V)
          return std::nullopt;
        Acc.push_back(S);
      } else if (isa<ICmpInst>(I)) {
        continue;
      } else if (auto *G = dyn_cast<GetElementPtrInst>(I)) {
        if (G->getPointerOperand() != V)
          return std::nullopt;
        if (D.insert(G).second)
          Work.push_back(G);
      } else if (auto *C = dyn_cast<CallBase>(I);
                 C && C->getCalledFunction() &&
                 C->getCalledFunction()->getName().starts_with("llvm.mem.claim") &&
                 C->getArgOperand(0) == V &&
                 llvm::count(C->args(), V) == 1) {
        // [LLM-generated] R11 (D76): a rustc claim fact returns its pointer
        // argument unchanged; follow it like a GEP.
        if (D.insert(C).second)
          Work.push_back(C);
      } else if (auto *C = dyn_cast<CallBase>(I);
                 C && C->getCalledFunction() &&
                 (C->getCalledFunction()->getIntrinsicID() == Intrinsic::trap ||
                  // [LLM-generated] R13 (D81): k5_fields_sum's slice-iterator
                  // select of two N-derived arms is used by an `assume`
                  // "nonnull" bundle and a rustc "mem.alloc_inbounds" fact:
                  // also facts, not accesses.
                  C->getCalledFunction()->getIntrinsicID() == Intrinsic::assume ||
                  C->getCalledFunction()->getName().starts_with("llvm.mem.fact")) &&
                 llvm::count(C->args(), V) == 0) {
        // [LLM-generated] R12 (D78/D76b): V only appears in an operand bundle
        // (the "mem.check" record of a bounds trap): a fact, not an access.
        continue;
      } else if (auto *Sel = dyn_cast<SelectInst>(I);
                 Sel && Sel->getCondition() != V) {
        // [LLM-generated] R12 (D78/D76b): a select between N-derived values
        // and values with the same underlying base as N's input; the other
        // arm is checked below (like a PHI incoming).
        if (D.insert(Sel).second) {
          Sels.push_back(Sel);
          Work.push_back(Sel);
        }
      } else if (auto *P = dyn_cast<PHINode>(I)) {
        if (D.insert(P).second) {
          Phis.push_back(P);
          Work.push_back(P);
        }
      } else {
        return std::nullopt;
      }
    }
  }
  for (PHINode *P : Phis)
    for (Value *In : P->incoming_values())
      if (!D.count(In))
        return std::nullopt;
  auto Base = [](Value *X) {
    for (;;) {
      X = X->stripPointerCasts();
      if (auto *G = dyn_cast<GetElementPtrInst>(X))
        X = G->getPointerOperand();
      else if (auto *C = dyn_cast<CallBase>(X);
               C && C->getCalledFunction() &&
               (C->getCalledFunction()->getName().starts_with("llvm.mem.claim") ||
                C->getCalledFunction()->getIntrinsicID() ==
                    Intrinsic::cheri_cap_bounds_set_exact ||
                C->getCalledFunction()->getIntrinsicID() ==
                    Intrinsic::cheri_cap_bounds_set))
        X = C->getArgOperand(0);
      else
        return X;
    }
  };
  Value *NB = Base(N->getOperand(0));
  for (SelectInst *Sel : Sels)
    for (Value *In : {Sel->getTrueValue(), Sel->getFalseValue()})
      if (!D.count(In) && Base(In) != NB) {
        NarrowEsc = Sel;
        return std::nullopt;
      }
  return Acc;
}
static unsigned NarrowTagChecks = 0;
static void runNarrowTagCheck(Module &M) {
  if (!NarrowTagCheck)
    return;
  LLVMContext &Ctx = M.getContext();
  unsigned Seq = 0x40000; // distinct from the marker records' seq (20 bits)
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<IntrinsicInst *, 4> Ns;
    for (Instruction &I : instructions(F))
      if (auto *II = dyn_cast<IntrinsicInst>(&I))
        if (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact)
          Ns.push_back(II);
    std::unique_ptr<DominatorTree> DT;
    std::unique_ptr<LoopInfo> LI;
    if (!Ns.empty() && NarrowTagCheckHoist) {
      DT = std::make_unique<DominatorTree>(F);
      LI = std::make_unique<LoopInfo>(*DT);
    }
    for (IntrinsicInst *N : Ns) {
      // R8 (D61): a constant length is the common safe case (a field or
      // array of known size); only variable lengths are checked unless
      // -cheri-narrow-tag-check-const.
      if (!NarrowTagCheckConst && isa<ConstantInt>(N->getArgOperand(1))) {
        ++NarrowTagSkippedConst;
        continue;
      }
      // R8 (D61): a narrowing with loop-invariant operands whose block runs
      // on every iteration moves to the preheader with its check (the first
      // iteration would have run it; the value is the same every time).
      if (LI)
        while (Loop *L = LI->getLoopFor(N->getParent())) {
          BasicBlock *PH = L->getLoopPreheader();
          if (!PH || !L->isLoopInvariant(N->getArgOperand(0)) ||
              !L->isLoopInvariant(N->getArgOperand(1)))
            break;
          SmallVector<BasicBlock *, 4> Exiting;
          L->getExitingBlocks(Exiting);
          bool Dom = true;
          for (BasicBlock *E : Exiting)
            Dom &= DT->dominates(N->getParent(), E);
          if (!Dom)
            break;
          N->moveBefore(PH->getTerminator()->getIterator());
          ++NarrowTagHoisted;
        }
      std::string File = F.getName().str();
      unsigned Line = 0, Col = 0;
      if (const DILocation *DL = N->getDebugLoc()) {
        // R7 (D54): with line tables the narrowing usually sits in an inlined
        // library wrapper (core::arch::cheri); report the innermost frame
        // outside the Rust library (the user's call), else the innermost one.
        if (NarrowTagCheckUserFrame)
          for (const DILocation *D = DL; D; D = D->getInlinedAt()) {
            // The file may be relative to the DIFile directory (rustc emits
            // "src/../../stdarch/..." under ".../library/core"): test both.
            std::string FN = (D->getDirectory() + "/" + D->getFilename()).str();
            StringRef F(FN);
            if (!F.contains("library/core/") && !F.contains("library/alloc/") &&
                !F.contains("library/std/") && !F.contains("/stdarch/") &&
                !F.contains("library/portable-simd/")) {
              DL = D;
              break;
            }
          }
        File = DL->getFilename().str();
        Line = DL->getLine();
        Col = DL->getColumn();
      }
      if (File.size() > 31)
        File = File.substr(File.size() - 31);
      File.resize(32, '\0');
      Type *I32 = Type::getInt32Ty(Ctx);
      Metadata *Aux[] = {
          ConstantAsMetadata::get(ConstantInt::get(I32, 0x7ca9f00d)),
          ConstantAsMetadata::get(ConstantInt::get(I32, Line)),
          ConstantAsMetadata::get(ConstantInt::get(I32, Col)),
          ConstantAsMetadata::get(ConstantInt::get(I32, 5 | (++Seq << 12))),
          ConstantAsMetadata::get(ConstantDataArray::getString(Ctx, File, false))};
      MDNode *MD = MDNode::get(
          Ctx, {MDString::get(Ctx, "cheri_trap_map"), MDNode::get(Ctx, Aux)});
      if (NarrowTagCheckMapUses)
        if (auto Acc = narrowAccessesOnly(N)) {
          // R10 (D70): an untagged result faults at its first access anyway;
          // map that access to the narrowing instead of testing every time.
          for (Instruction *A : *Acc)
            if (!A->getMetadata(LLVMContext::MD_pcsections))
              A->setMetadata(LLVMContext::MD_pcsections, MD);
          ++NarrowTagMapped;
          continue;
        } else if (NarrowTagDebug) {
          if (NarrowEsc) NarrowEsc->print(errs());
        }
      Instruction *After = N->getNextNode();
      IRBuilder<> B(After);
      Function *TagF =
          Intrinsic::getOrInsertDeclaration(&M, Intrinsic::cheri_cap_tag_get);
      Value *In = N->getArgOperand(0);
      Instruction *Then;
      if (NarrowTagCheckLazy) {
        // R9 (D66): test the result's tag first; the input's tag is read only
        // on the (cold) untagged-result path. The hot path is one tag read and
        // one branch per narrowing instead of two of each (same trap set).
        Value *NoTag = B.CreateNot(B.CreateCall(TagF, {N}));
        Instruction *Cold = SplitBlockAndInsertIfThen(NoTag, After, false);
        IRBuilder<> CB(Cold);
        Then = SplitBlockAndInsertIfThen(CB.CreateCall(TagF, {In}), Cold, true);
        ++NarrowTagLazy;
      } else {
        // [LLM-generated] Named steps: nested call arguments have no fixed
        // evaluation order in C++, so the IR order depended on the host compiler.
        Value *InTag = B.CreateCall(TagF, {In});
        Value *NoTag = B.CreateNot(B.CreateCall(TagF, {N}));
        Value *Lost = B.CreateAnd(InTag, NoTag);
        Then = SplitBlockAndInsertIfThen(Lost, After, true);
      }
      IRBuilder<> TB(Then);
      LoadInst *L = TB.CreateLoad(Type::getInt8Ty(Ctx), N, /*isVolatile=*/true);
      L->setMetadata(LLVMContext::MD_pcsections, MD);
      ++NarrowTagChecks;
    }
  }
}

// [LLM-generated] M5r R6 (D49, fixes D32): mem facts on a borrow guard do
// not make the borrow escape (SmallVec Index::index after inlining).
// [LLM-generated] Round 3 trial (default off): narrow the guarded accesses
// of inferred C checks to the proved (base, n * esz) range. The C compare
// and its branch always stay; only the accesses the recognizer proved get
// the narrowed capability. A length that is not an allocation size is
// clamped to what the capability still covers, so the narrow never asks for
// more than the source has (which would clear the tag).
static cl::opt<bool> InferNarrow(
    "cheri-infer-narrow", cl::init(false), cl::Hidden,
    cl::desc("Narrow the accesses guarded by inferred C bounds checks "
             "(trial; the compare is kept)"));

// [LLM-generated] RC-46; RC-58: moved here from CheriInferBoundsChecks,
// which now only records each inferred check's pair origin
// (CHKF_OriginMask, a fact): whether a pair with an origin is used to elide
// the check is this pass's decision.
static cl::opt<bool> InferElidePaired(
    "cheri-infer-elide-paired", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-46: replace a trap-only inferred check whose "
             "(base, limit) pair has an origin (proven, the allocation, or a "
             "spec annotation checked at run time or not used unchecked; never "
             "an assumed pair) by an exact narrow of the base to the pair and "
             "drop the compare. On by default (RC-50; =false: off)"));

static cl::opt<bool> BorrowFactUsers(
    "cheri-bounds-borrow-fact-users", cl::init(true), cl::Hidden,
    cl::desc("M5r R6 (D49): ignore mem.fact users of a borrow guard when "
             "testing that the borrow is only dereferenced"));
// [LLM-generated] Loop versioning of two-versioned checks: largest loop (in
// instructions, nested loops included) that is cloned. A bigger loop keeps
// the rounded narrow and the software compare instead.
static cl::opt<unsigned> LoopVersionLimit(
    "cheri-bounds-loop-version-limit", cl::init(1000), cl::Hidden,
    cl::desc("Max instructions in a loop cloned for CHERI bounds loop "
             "versioning (default 1000)"));
static cl::opt<std::string> StatsOut(
    "cheri-bounds-stats-out", cl::init(""), cl::Hidden,
    cl::desc("Append one line of per-module decision counts to this file"));

namespace {
// [LLM-generated] P_Default is the one production lowering: narrow every
// linked check unless the capability is proved to have those bounds already,
// and remove the software check only when the (exact) bounds are proved to
// cover it and a panic in that function cannot be caught (panic=abort).
// P_Elide is kept as a spelling of P_Default. off, narrow, ub and drop are
// measurement settings.
enum Policy { P_Off, P_Narrow, P_Default, P_UB, P_Drop };
enum Exactness { E_Always, E_Never, E_Dynamic };

struct Stats {
  unsigned Markers = 0, Merged = 0, Raw = 0, Borrow = 0, Unlinked = 0,
           Narrowed = 0, Skipped = 0, Removed = 0, TwoVersion = 0,
           Kept = 0, Guards = 0, NoEdge = 0, Hoisted = 0, CSEd = 0, AlreadyNarrow = 0;
  unsigned TwoVersionInLoop = 0, SplitMarkers = 0, Adopted = 0, BorrowDeref = 0;
  unsigned Uncovered = 0, Relinked = 0, RelinkGuards = 0, ParentFirst = 0;
  unsigned Recovered = 0, RecoveredMarkers = 0, TrapMapped = 0;
  unsigned Inferred = 0; // [LLM-generated] C checks kept as inferred (v1)
  // [LLM-generated] round 3 -cheri-infer-narrow trial
  unsigned InfDiffBytes = 0, InfShiftClamp = 0; // [LLM-generated] round 5
  unsigned InfNarrowed = 0, InfExact = 0, InfClamped = 0, InfGuards = 0,
           InfSkipped = 0;
  // [LLM-generated] RC-46 -cheri-infer-elide-paired
  unsigned ElideSound = 0, ElideRemoved = 0, ElideHoisted = 0,
           ElideNotTrap = 0, ElideNoCmp = 0, ElideNoGuard = 0,
           ElideInexact = 0, ElideChained = 0; // [LLM-generated] RC-56
  // [LLM-generated] RC-58: the census of inferred alloc-strength pairs with a
  // constant limit, exact or not under CSetBounds (was the recognizer's
  // alloc_exact / alloc_inexact, from a copy of this pass's rule)
  unsigned InfAllocExact = 0, InfAllocInexact = 0;
  unsigned Claims = 0, ClaimNarrowed = 0, ClaimVerified = 0, ClaimProof = 0,
           ClaimCoalesced = 0, CoalesceGroups = 0;
  unsigned AlreadyExact = 0, OriginNarrow = 0; // [LLM-generated]
  // [LLM-generated] loop versioning of two-versioned checks
  unsigned LoopVersioned = 0, LoopVersionChecks = 0, LoopFallback = 0;
};

uint64_t rv64LLVMMask(uint64_t Len) {
  if (Len == 0)
    return ~0ULL;
  uint64_t Slice = Len >> 13;
  unsigned E = Slice ? 64 - llvm::countl_zero(Slice) : 0;
  bool IE = E != 0 || ((Len >> 12) & 1);
  unsigned EP = IE ? E + 3 : 0;
  return EP >= 64 ? 0 : ~0ULL << EP;
}
// Hardware-correct RV64 ISAv9 (MW=14) mask (as M5.0's rv64_alignment_mask).
uint64_t rv64Mask(uint64_t Len) {
  uint64_t M = rv64LLVMMask(Len);
  return rv64LLVMMask((Len + ~M) & M);
}

Exactness constExactness(unsigned AddrBits, uint64_t Bytes, uint64_t Align) {
  if (AddrBits == 64) {
    if (Bytes <= 4095)
      return E_Always;
    uint64_t M = rv64Mask(Bytes);
    if (Bytes & ~M)
      return E_Never;
    return Align >= (~M) + 1 ? E_Always : E_Dynamic;
  }
  return Bytes <= 511 ? E_Always : E_Dynamic; // CHERIoT
}

using Builder = IRBuilder<ConstantFolder, IRBuilderCallbackInserter>;

// [LLM-generated] Forward declaration for proved-param claim discharge.
static bool isProvedSpanParamAlreadyBounded(const Argument &A,
                                            const DataLayout &DL);

struct Lowering {
  Module &M;
  SmallVector<WeakTrackingVH, 32> Created; // pure instructions this pass made; [LLM-generated] weak, since a later deletion can remove one
  Builder Bld;
  Builder &mk(Instruction *At) {
    Bld.SetInsertPoint(At);
    return Bld;
  }
  const DataLayout &DL;
  Policy Pol;
  bool Skip;
  Stats S;
  DenseSet<const Value *> Facts; // values with a mem.alloc_inbounds fact

  // [LLM-generated] A two-version candidate inside a loop, deferred from
  // runChecks to versionLoops (after placeNarrows). Nothing is emitted for it
  // until then: either its loop is versioned on the hoisted tag test(s), or
  // it falls back to a rounded narrow with the software compare kept.
  struct LoopCand {
    BasicBlock *Pred, *Ok;
    Value *Base, *Len;
    Value *ParentBase = nullptr, *ParentLen = nullptr;
    uint64_t Esz;
    std::optional<uint64_t> CB;
    SmallVector<GetElementPtrInst *, 2> Guards;
    bool Live = true;
  };
  SmallVector<LoopCand, 8> LoopCands;

  Lowering(Module &M, Policy Pol, bool Skip)
      : M(M),
        Bld(M.getContext(), ConstantFolder(),
            IRBuilderCallbackInserter(
                [this](Instruction *I) { Created.push_back(I); })),
        DL(M.getDataLayout()), Pol(Pol), Skip(Skip) {}

  // ---- proofs -------------------------------------------------------------
  bool hasAllocInbounds(const Value *V) {
    for (unsigned D = 0; D < 16; ++D) {
      V = V->stripPointerCasts();
      if (Facts.count(V))
        return true;
      if (const auto *A = dyn_cast<Argument>(V))
        return A->getParent()->getAttributes().hasParamAttr(
            A->getArgNo(), memannot::TagAllocInbounds);
      if (memannot::isTriviallyAllocInbounds(V, DL))
        return true;
      if (const auto *GEP = dyn_cast<GEPOperator>(V)) {
        if (!GEP->isInBounds())
          return false;
        V = GEP->getPointerOperand();
        continue;
      }
      return false;
    }
    return false;
  }

  // True when claim C is proved to start at offset 0 of its base and to
  // claim exactly the base's full bounds, so dropping it loses nothing:
  //  - alloca or defined global: the claim is object-exact (offset 0,
  //    constant length equal to the allocation size);
  //  - parameter: offset 0 and the length equals the parameter's "mem.span"
  //    extent, a constant byte size (n=cN * esz) or a length argument times
  //    esz (n=aK, len=aK); dereferenceable(N) is only a lower bound and
  //    does not qualify;
  //  - result of cheri.cap.bounds.set / bounds.set.exact: offset 0 and the
  //    length is the same value or constant as the bounds set there;
  //  - result of an earlier claim: offset 0 and the same length, since that
  //    claim's result is bounded by its own claimed length (narrowed) or,
  //    when it was discharged, covers its base exactly (same rule);
  //  - any other allocation-bounded base (a mem.alloc_inbounds fact whose
  //    size is not recorded, a load, ...): not proved, so not discharged.
  bool claimCoversFullBaseBounds(CallBase *C) {
    Value *Len = C->getArgOperand(1);
    const auto *LenC = dyn_cast<ConstantInt>(Len);
    const Value *P = C->getArgOperand(0);
    APInt Off(DL.getIndexTypeSizeInBits(P->getType()), 0);
    const Value *Base =
        P->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/true);
    if (!Off.isZero())
      return false;
    Base = Base->stripPointerCasts();
    auto SameLen = [&](const Value *Other) {
      if (Other == Len)
        return true;
      const auto *OC = dyn_cast<ConstantInt>(Other);
      return LenC && OC && LenC->getValue() == OC->getValue();
    };
    // An init claim says more than the allocation (the bytes hold an
    // initialised value); narrowing keeps that requirement visible.
    if (auto *FC = dyn_cast<ConstantInt>(C->getArgOperand(2));
        FC && (FC->getZExtValue() & memannot::CF_Init))
      return false;
    if (isa<AllocaInst>(Base) || isa<GlobalVariable>(Base))
      return memannot::isClaimObjectExact(*C, DL);
    if (const auto *A = dyn_cast<Argument>(Base)) {
      std::optional<memannot::SpanFact> Span =
          memannot::getSpan(A->getParent()->getAttributes().getParamAttrs(
              A->getArgNo()));
      if (!Span)
        return false;
      if (Span->Extent == memannot::SpanFact::EK_Const)
        return LenC && LenC->getZExtValue() == Span->N * Span->ElemSize;
      if (Span->Extent == memannot::SpanFact::EK_Arg &&
          Span->N < A->getParent()->arg_size()) {
        const Argument *LA = A->getParent()->getArg(Span->N);
        if (Span->ElemSize == 1)
          return SameLen(LA);
        if (!LenC)
          return false;
        if (const auto *LC = dyn_cast<ConstantInt>(LA))
          return LenC->getZExtValue() == LC->getZExtValue() * Span->ElemSize;
      }
      return false;
    }
    if (const auto *II = dyn_cast<IntrinsicInst>(Base))
      if (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
          II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact)
        return SameLen(II->getArgOperand(1));
    if (memannot::isMemClaim(Base))
      return SameLen(cast<CallBase>(Base)->getArgOperand(1));
    return false;
  }

  bool allocBounded(const Value *V, SmallPtrSetImpl<const Value *> &Seen,
                    unsigned D) {
    if (D > 32)
      return false;
    V = V->stripPointerCasts();
    if (!Seen.insert(V).second)
      return true;
    if (Facts.count(V))
      return true;
    if (const auto *A = dyn_cast<Argument>(V))
      return A->getParent()->getAttributes().hasParamAttr(
          A->getArgNo(), memannot::TagAllocInbounds);
    if (isa<AllocaInst>(V) || isa<GlobalVariable>(V))
      return true;
    if (memannot::isMemClaim(V))
      return true; // narrowed or discharged by this pass
    if (const auto *GEP = dyn_cast<GEPOperator>(V))
      return allocBounded(GEP->getPointerOperand(), Seen, D + 1);
    if (const auto *PN = dyn_cast<PHINode>(V)) {
      for (const Value *In : PN->incoming_values())
        if (!allocBounded(In, Seen, D + 1))
          return false;
      return true;
    }
    if (const auto *SI = dyn_cast<SelectInst>(V))
      return allocBounded(SI->getTrueValue(), Seen, D + 1) &&
             allocBounded(SI->getFalseValue(), Seen, D + 1);
    if (const auto *II = dyn_cast<IntrinsicInst>(V))
      switch (II->getIntrinsicID()) {
      case Intrinsic::cheri_cap_address_set:
      case Intrinsic::cheri_cap_offset_set:
      case Intrinsic::ptrmask:
        return allocBounded(II->getArgOperand(0), Seen, D + 1);
      case Intrinsic::cheri_cap_bounds_set:
      case Intrinsic::cheri_cap_bounds_set_exact:
        return true;
      default:
        return false;
      }
    return false;
  }

  // ---- IR helpers ---------------------------------------------------------
  // X*c, X<<k and the same constant compare equal.
  static bool sameBytes(Value *A, Value *B) {
    using namespace PatternMatch;
    if (A == B)
      return true;
    auto Split = [](Value *V, Value *&X, uint64_t &C) {
      const APInt *K;
      if (match(V, m_Mul(m_Value(X), m_APInt(K))) && K->getActiveBits() <= 64) {
        C = K->getZExtValue();
        return true;
      }
      if (match(V, m_Shl(m_Value(X), m_APInt(K))) && K->ult(63)) {
        C = 1ULL << K->getZExtValue();
        return true;
      }
      X = V;
      C = 1;
      return true;
    };
    if (auto *CA = dyn_cast<ConstantInt>(A))
      if (auto *CB = dyn_cast<ConstantInt>(B))
        return CA->getValue() == CB->getValue();
    Value *XA, *XB;
    uint64_t CA, CB;
    Split(A, XA, CA);
    Split(B, XB, CB);
    return XA == XB && CA == CB;
  }

  Value *narrow(Builder &B, Value *Base, Value *Bytes, bool Exact) {
    // Rule 1: the base is already narrowed to exactly these bytes (e.g. a
    // manual bounds_set_exact): no second narrow.
    // A claim only narrows further. R3: a claim this pass narrowed is also
    // looked through to its original operand, so a check narrow after a claim
    // narrow (claims run first) still sees a manual narrow under the claim
    // (R2 parity for k5_sub_index ub; claim lengths are not structurally
    // equal to check lengths, D24).
    auto Already = [&](Value *Inner) {
      auto *II = dyn_cast<IntrinsicInst>(Inner);
      return II &&
             (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact ||
              (!Exact && II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set)) &&
             sameBytes(II->getArgOperand(1), Bytes);
    };
    Value *Inner = Base->stripPointerCasts();
    while (memannot::isMemClaim(Inner)) {
      auto *CB = cast<CallBase>(Inner);
      auto It = ClaimOrig.find(CB);
      if (It != ClaimOrig.end() && Already(It->second->stripPointerCasts())) {
        ++S.AlreadyNarrow;
        return Base;
      }
      Inner = CB->getArgOperand(0)->stripPointerCasts();
    }
    if (Already(Inner)) {
      ++S.AlreadyNarrow;
      return Base;
    }
    if (!Exact) {
      auto ItS = DischargedSuffixLen.find(Base->stripPointerCasts());
      if (ItS == DischargedSuffixLen.end())
        ItS = DischargedSuffixLen.find(Inner);
      if (ItS != DischargedSuffixLen.end() && sameBytes(ItS->second, Bytes)) {
        ++S.AlreadyNarrow;
        return Base;
      }
    }
    Function *F = Intrinsic::getOrInsertDeclaration(
        &M,
        Exact ? Intrinsic::cheri_cap_bounds_set_exact
              : Intrinsic::cheri_cap_bounds_set,
        {Bytes->getType()});
    CallInst *N = B.CreateCall(F, {Base, Bytes});
    // R3 (D23): name the origin of this pass's narrows the way M5.0 named its
    // early ones, so tests on emitted IR can tell them apart. No pass reads it.
    if (NarrowTag)
      N->setMetadata(NarrowTag, MDNode::get(M.getContext(), {}));
    return N;
  }
  const char *NarrowTag = nullptr;
  DenseMap<CallBase *, Value *> ClaimOrig; // claim -> operand before narrowing
  // [LLM-generated] Discharged shrinking loop-suffix PHIs and backedge tails
  // whose hardware upper bound already equals addr + Len (and whose uses never
  // underflow below addr), so runChecks does not re-emit a redundant narrow.
  DenseMap<Value *, Value *> DischargedSuffixLen;
  // Entry claims (Param) are M3.0's entry narrows; every other claim kind is
  // a conversion (M3.3 contract) narrow.
  static const char *claimTag(CallBase *C) {
    auto *FC = dyn_cast<ConstantInt>(C->getArgOperand(2));
    if (FC && (FC->getZExtValue() & memannot::CF_KindMask) == memannot::CK_Param)
      return "cheri.entry_narrow";
    return "cheri.contract_narrow";
  }

  Exactness exactness(Value *Base, Value *Len, uint64_t Esz,
                      std::optional<uint64_t> &ConstBytes) {
    unsigned AddrBits =
        DL.getIndexSizeInBits(Base->getType()->getPointerAddressSpace());
    if (auto *C = dyn_cast<ConstantInt>(Len)) {
      ConstBytes = C->getZExtValue() * Esz;
      return constExactness(AddrBits, *ConstBytes,
                            Base->getPointerAlignment(DL).value());
    }
    if (LenRange) {
      KnownBits K = computeKnownBits(Len, DL);
      APInt Max = K.getMaxValue();
      bool Ov = false;
      APInt MaxBytes = Max.umul_ov(APInt(Max.getBitWidth(), Esz), Ov);
      if (!Ov && MaxBytes.ule(AddrBits == 64 ? 4095 : 511))
        return E_Always;
    }
    return E_Dynamic;
  }


  // ---- checks -------------------------------------------------------------
  struct Marker {
    CallBase *Panic;
    Value *Base, *Len;
    uint64_t Esz, Site, Kind;
    BasicBlock *Pred = nullptr; // single conditional predecessor
    BasicBlock *Ok = nullptr;
    Value *ParentBase = nullptr, *ParentLen = nullptr; // range markers (R3)
    Value *Index = nullptr; // the checked index, from Pred's compare (R3)
    ConstantInt *ConstIdx = nullptr; // R5 (D30): constant index on this edge
    SmallVector<GetElementPtrInst *, 2> Recov; // R5 (D30): its recovered guards
    SmallVector<GetElementPtrInst *, 2> Group; // re-linked shared guards
    // [LLM-generated] M6.2 D112: guards whose pointer is a PHI that carries
    // Base on this marker's success edge. Narrowed on that incoming only.
    SmallVector<GetElementPtrInst *, 2> PhiBase;
  };

  // R4: the borrow made by each guard is only used as the address of loads
  // and stores (directly or through constant-offset GEPs) in the Ok block,
  // and nothing before the last such access in that block can write memory,
  // unwind or not return. A fault at the access is then indistinguishable
  // from the panic at the borrow (nothing observable happens in between).
  static bool borrowOnlyDereferenced(const Marker &Mk,
                                     ArrayRef<GetElementPtrInst *> Gs) {
    if (!Mk.Ok || Gs.empty() || !Mk.Group.empty())
      return false;
    SmallPtrSet<const Instruction *, 8> Acc;
    for (GetElementPtrInst *G : Gs) {
      if (G->getParent() != Mk.Ok)
        return false;
      SmallVector<const Value *, 8> WL{G};
      while (!WL.empty()) {
        const Value *V = WL.pop_back_val();
        for (const User *U : V->users()) {
          auto *I = dyn_cast<Instruction>(U);
          if (!I || I->getParent() != Mk.Ok)
            return false;
          // R6 (D32/D49): a fact on the borrow (mem.alloc_inbounds after
          // inlining an index operator) is an annotation, stripped below.
          if (BorrowFactUsers && memannot::isMemFact(I))
            continue;
          if (auto *GG = dyn_cast<GetElementPtrInst>(I)) {
            if (GG->getPointerOperand() != V || !GG->hasAllConstantIndices())
              return false;
            WL.push_back(GG);
          } else if (auto *L = dyn_cast<LoadInst>(I)) {
            if (L->isVolatile())
              return false;
            Acc.insert(L);
          } else if (auto *St = dyn_cast<StoreInst>(I)) {
            if (St->getPointerOperand() != V || St->isVolatile())
              return false;
            Acc.insert(St);
          } else
            return false;
        }
      }
    }
    if (Acc.empty())
      return false;
    unsigned Left = Acc.size();
    for (const Instruction &I : *Mk.Ok) {
      if (Acc.count(&I)) {
        if (--Left == 0)
          return true;
        continue;
      }
      if (isa<DbgInfoIntrinsic>(I) || I.isLifetimeStartOrEnd() ||
          isa<AssumeInst>(I) || memannot::isMemClaim(&I) ||
          (BorrowFactUsers && memannot::isMemFact(&I)))
        continue;
      if (I.mayWriteToMemory() || I.mayThrow() || !I.willReturn())
        return false;
    }
    return false;
  }

  // R3: the index X of `X <u Len` (or `Len >u X`) that holds on the Ok edge.
  static Value *checkedIndex(const Marker &Mk) {
    using namespace PatternMatch;
    if (!Mk.Pred)
      return nullptr;
    auto *Br = cast<CondBrInst>(Mk.Pred->getTerminator());
    CmpPredicate P;
    Value *A, *B;
    if (!match(Br->getCondition(), m_ICmp(P, m_Value(A), m_Value(B))))
      return nullptr;
    ICmpInst::Predicate Pr = P;
    if (Br->getSuccessor(0) != Mk.Ok)
      Pr = ICmpInst::getInversePredicate(Pr);
    if (Pr == ICmpInst::ICMP_ULT && sameBound(B, Mk.Len))
      return A;
    if (Pr == ICmpInst::ICMP_UGT && sameBound(A, Mk.Len))
      return B;
    // [LLM-generated] Hoisted loop guard in the `<=` form: the success edge
    // has X <=u Len (Len >=u X). X is then an exclusive end, not an index:
    // it is only the checked bound if every access this check guards is at
    // an index strictly below X, which the caller verifies
    // (exclusiveEndGuards) once the guards are known.
    if (Pr == ICmpInst::ICMP_ULE && sameBound(B, Mk.Len))
      return A;
    if (Pr == ICmpInst::ICMP_UGE && sameBound(A, Mk.Len))
      return B;
    return nullptr;
  }

  // [LLM-generated] True when the marker's success compare is the `<=`
  // (exclusive end) form above.
  static bool isExclusiveEndCheck(const Marker &Mk) {
    using namespace PatternMatch;
    if (!Mk.Pred)
      return false;
    auto *Br = cast<CondBrInst>(Mk.Pred->getTerminator());
    CmpPredicate P;
    Value *A, *B;
    if (!match(Br->getCondition(), m_ICmp(P, m_Value(A), m_Value(B))))
      return false;
    ICmpInst::Predicate Pr = P;
    if (Br->getSuccessor(0) != Mk.Ok)
      Pr = ICmpInst::getInversePredicate(Pr);
    return (Pr == ICmpInst::ICMP_ULE && sameBound(B, Mk.Len)) ||
           (Pr == ICmpInst::ICMP_UGE && sameBound(A, Mk.Len));
  }

  // [LLM-generated] I is proved < X on every execution of G: I is the
  // induction variable of the loop containing G, starts at 0, steps by 1,
  // and the loop leaves the block of G (or its latch) when I + 1 == X, so
  // G runs only while I + 1 <= X, i.e. I < X.
  static bool indexBelowEnd(Value *I, Value *X, GetElementPtrInst *G,
                            LoopInfo &LI) {
    auto *PN = dyn_cast<PHINode>(I);
    if (!PN || PN->getNumIncomingValues() != 2) {
      return false;
    }
    Loop *L = LI.getLoopFor(PN->getParent());
    if (!L || L->getHeader() != PN->getParent() ||
        !L->contains(G->getParent())) {
      return false;
    }
    Value *Step = nullptr;
    for (unsigned K = 0; K != 2; ++K) {
      Value *In = PN->getIncomingValue(K);
      if (L->contains(PN->getIncomingBlock(K)))
        Step = In;
      else if (!match(In, PatternMatch::m_Zero())) {
        return false;
      }
    }
    if (!Step || !match(Step, PatternMatch::m_Add(PatternMatch::m_Specific(PN),
                                                 PatternMatch::m_One()))) {
      return false;
    }
    auto ExitOn = [&](BasicBlock *BB) {
      auto *Br = dyn_cast<CondBrInst>(BB->getTerminator());
      if (!Br)
        return false;
      CmpPredicate P;
      Value *A, *B;
      if (!match(Br->getCondition(),
                 PatternMatch::m_ICmp(P, PatternMatch::m_Value(A),
                                      PatternMatch::m_Value(B))) ||
          P != ICmpInst::ICMP_EQ)
        return false;
      if (!((A == Step && B == X) || (B == Step && A == X)))
        return false;
      // The exit must leave G's block path: one successor outside the loop
      // or outside the block's successors that reach G... Simpler: one
      // successor is not in the loop, and G is in the loop.
      return !L->contains(Br->getSuccessor(0)) ||
             !L->contains(Br->getSuccessor(1));
    };
    if (ExitOn(G->getParent()))
      return true;
    if (BasicBlock *Latch = L->getLoopLatch())
      if (Latch != G->getParent() && L->contains(G->getParent()) &&
          ExitOn(Latch))
        return true;
    return false;
  }

  // [LLM-generated] Every guard of the marker indexes strictly below the
  // exclusive end X, so X <= Len implies each accessed index < Len.
  static bool exclusiveEndGuards(const Marker &Mk,
                                 ArrayRef<GetElementPtrInst *> Gs,
                                 LoopInfo &LI) {
    if (!Mk.Index || Gs.empty())
      return false;
    for (GetElementPtrInst *G : Gs) {
      if (G->getNumIndices() != 1)
        return false;
      if (!indexBelowEnd(G->idx_begin()->get(), Mk.Index, G, LI))
        return false;
    }
    return true;
  }

  // The bound operand of the compare is the marker's length, or both are
  // constants of different integer widths whose unsigned value is at most the length
  // (rustc records the length as i64, while -O2 narrows a constant-length
  // compare to i32). An unsigned `idx <u C` with C <= Len proves
  // zext(idx) < Len, so the checked index is still in bounds of the object.
  static bool sameBound(Value *Bound, Value *Len) {
    if (Bound == Len)
      return true;
    auto *BC = dyn_cast<ConstantInt>(Bound);
    auto *LC = dyn_cast<ConstantInt>(Len);
    if (!BC || !LC || BC->getBitWidth() == LC->getBitWidth())
      return false;
    // Compare the unsigned values at a common width.
    unsigned W = std::max(BC->getBitWidth(), LC->getBitWidth());
    return BC->getValue().zext(W).ule(LC->getValue().zext(W));
  }

  // [LLM-generated] Panic strategy of the function being lowered. rustc
  // records it in the "cheri.panic" module flag ("abort" / "unwind");
  // -cheri-bounds-panic overrides it. Without either, a nounwind function
  // cannot propagate a panic to a catcher, so a trap is equivalent there;
  // otherwise the conservative answer is unwind (keep the check).
  bool panicIsAbort(const Function &F) const {
    StringRef P = PanicOpt;
    if (P.empty())
      if (auto *MD = dyn_cast_or_null<MDString>(M.getModuleFlag("cheri.panic")))
        P = MD->getString();
    if (P == "abort")
      return true;
    if (P == "unwind")
      return false;
    return F.doesNotThrow();
  }

  // [LLM-generated] Bytes from V to the end of the allocation V points into,
  // when V is a constant offset into a fixed-size stack or global object.
  std::optional<uint64_t> objectBytesFrom(const Value *V) {
    APInt Off(DL.getIndexTypeSizeInBits(V->getType()), 0);
    const Value *Base =
        V->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/true);
    std::optional<TypeSize> Size;
    if (const auto *AI = dyn_cast<AllocaInst>(Base)) {
      Size = AI->getAllocationSize(DL);
    } else if (const auto *GV = dyn_cast<GlobalVariable>(Base)) {
      if (!GV->isDeclaration() || GV->getValueType()->isSized())
        Size = DL.getTypeAllocSize(GV->getValueType());
    }
    if (!Size || Size->isScalable() || Off.isNegative())
      return std::nullopt;
    uint64_t Sz = Size->getFixedValue();
    if (Off.getZExtValue() > Sz)
      return std::nullopt;
    return Sz - Off.getZExtValue();
  }

  static std::optional<uint64_t> constBytesOf(const Value *Bytes) {
    if (const auto *C = dyn_cast<ConstantInt>(Bytes))
      if (C->getBitWidth() <= 64)
        return C->getZExtValue();
    return std::nullopt;
  }

  // [LLM-generated] The capability V is proved to be bounded exactly to
  // [address(V), address(V) + Bytes) (Bytes a constant), so an access through
  // V + k traps in hardware iff k >= Bytes (or k < 0):
  //  - V is a constant offset into a fixed-size stack or global object whose
  //    remaining size is Bytes, and that size is exactly representable;
  //  - V is an exact bounds set (ours or a user's) of Bytes bytes on a
  //    capability that was tagged, or a rounded one of Bytes bytes where
  //    Bytes is always representable;
  //  - V is a llvm.mem.claim (or pointer cast) of such a value;
  //  - V is a PHI whose every incoming value is such a capability, or a
  //    sub-slice claim "p + c of c' bytes" of one, where c + c' is the
  //    incoming's own exact length (the claim then ends where the incoming
  //    ends; a rounded claim could end past it, so only exact claims count).
  // Function parameters are not included: a "mem.span" on a parameter is a
  // contract about validity, and unless an entry claim narrowed the
  // parameter, its capability carries the caller's bounds.
  bool exactLenIs(const Value *V, uint64_t Bytes, unsigned Depth,
                  SmallPtrSetImpl<const Value *> &Seen) {
    if (Depth > 12 || !V || !Seen.insert(V).second)
      return false;
    unsigned AddrBits =
        DL.getIndexSizeInBits(V->getType()->getPointerAddressSpace());
    auto Always = [&](uint64_t B, const Value *At) {
      return constExactness(AddrBits, B, At->getPointerAlignment(DL).value()) ==
             E_Always;
    };
    if (const auto *BC = dyn_cast<BitCastInst>(V)) {
      Seen.erase(V);
      return exactLenIs(BC->getOperand(0), Bytes, Depth + 1, Seen);
    }
    if (memannot::isMemClaim(V)) {
      auto *C = cast<CallBase>(V);
      auto It = ClaimOrig.find(const_cast<CallBase *>(C));
      if (It != ClaimOrig.end()) {
        // Lowered to a narrow: the claim's operand is that narrow. The
        // capability before the claim may be wider, so it is not consulted.
        Seen.erase(V);
        return exactLenIs(C->getArgOperand(0), Bytes, Depth + 1, Seen);
      }
      Seen.erase(V);
      return exactLenIs(C->getArgOperand(0), Bytes, Depth + 1, Seen);
    }
    if (const auto *II = dyn_cast<IntrinsicInst>(V)) {
      if (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact) {
        if (auto B = constBytesOf(II->getArgOperand(1)))
          return *B == Bytes;
        return false;
      }
      if (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set) {
        if (auto B = constBytesOf(II->getArgOperand(1)))
          return *B == Bytes && Always(Bytes, II);
        return false;
      }
    }
    if (auto Obj = objectBytesFrom(V))
      if (*Obj == Bytes && Always(Bytes, V))
        return true;
    if (const auto *PN = dyn_cast<PHINode>(V)) {
      if (PN->getNumIncomingValues() == 0)
        return false;
      for (unsigned I = 0, N = PN->getNumIncomingValues(); I != N; ++I) {
        const Value *In = PN->getIncomingValue(I);
        if (In == PN)
          continue;
        if (exactLenIs(In, Bytes, Depth + 1, Seen))
          continue;
        // Sub-slice claim at constant offset c of c' bytes, with
        // c + c' == the incoming's exact length: same end.
        const Value *X = In;
        while (isa<BitCastInst>(X) || memannot::isMemClaim(X))
          X = isa<BitCastInst>(X) ? cast<BitCastInst>(X)->getOperand(0)
                                  : cast<CallBase>(X)->getArgOperand(0);
        const auto *CI = dyn_cast<IntrinsicInst>(X);
        if (!CI || (CI->getIntrinsicID() != Intrinsic::cheri_cap_bounds_set_exact &&
                    CI->getIntrinsicID() != Intrinsic::cheri_cap_bounds_set))
          return false;
        auto C1 = constBytesOf(CI->getArgOperand(1));
        if (!C1)
          return false;
        if (CI->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set &&
            !Always(*C1, CI))
          return false;
        int64_t Off = 0;
        const Value *Src = CI->getArgOperand(0);
        // Look through a claim wrapper on the source.
        while (memannot::isMemClaim(Src))
          Src = cast<CallBase>(Src)->getArgOperand(0);
        const Value *PB = GetPointerBaseWithConstantOffset(Src, Off, DL);
        if (Off < 0)
          return false;
        // PB must be the PHI (advanced pointer) or another exact value.
        if (PB != PN && !exactLenIs(PB, (uint64_t)Off + *C1, Depth + 1, Seen))
          return false;
        if ((uint64_t)Off + *C1 != Bytes)
          return false;
      }
      return true;
    }
    return false;
  }

  // [LLM-generated] See exactLenIs. Only constant checked lengths.
  bool alreadyExactBounds(const Marker &Mk) {
    if (Mk.ParentBase)
      return false;
    auto *L = dyn_cast<ConstantInt>(Mk.Len);
    if (!L || Mk.Esz == 0)
      return false;
    uint64_t Bytes = L->getZExtValue() * Mk.Esz;
    if (Bytes == 0)
      return false;
    SmallPtrSet<const Value *, 16> Seen;
    if (exactLenIs(Mk.Base, Bytes, 0, Seen))
      return true;
    // A field at a constant offset inside a fixed-size object: the checked
    // length is the field's, which is smaller than the object; not exact.
    return false;
  }

  // R3: V is X or computed from X by a short chain of integer arithmetic.
  static bool dependsOn(const Value *V, const Value *X, unsigned D = 0) {
    if (V == X)
      return true;
    if (D > 4)
      return false;
    if (const auto *BO = dyn_cast<BinaryOperator>(V))
      return dependsOn(BO->getOperand(0), X, D + 1) ||
             dependsOn(BO->getOperand(1), X, D + 1);
    if (const auto *C = dyn_cast<CastInst>(V))
      return dependsOn(C->getOperand(0), X, D + 1);
    if (const auto *PN = dyn_cast<PHINode>(V))
      return D == 0 && is_contained(PN->incoming_values(), X);
    return false;
  }

  // R3 (D19, design 3.3.1): every memory access in the region the success
  // edge dominates whose address depends on the checked index must be
  // covered: by a !mem.guard GEP (its own check decides it) or by a guard
  // this pass narrows. Otherwise removing the check could leave an access
  // that only the software check protected (e.g. a GVN-merged check).
  bool covered(const Marker &Mk, DominatorTree &DT,
               const SmallPtrSetImpl<GetElementPtrInst *> &Narrowed) {
    if (!CoverageCheck)
      return true;
    if (!Mk.Index && Mk.ConstIdx)
      return coveredConst(Mk, DT, Narrowed);
    if (!Mk.Index)
      return false;
    BasicBlockEdge E(Mk.Pred, Mk.Ok);
    auto AddrOK = [&](Value *Ptr) {
      for (unsigned D = 0; D < 4; ++D) {
        auto *G = dyn_cast<GetElementPtrInst>(Ptr);
        if (!G)
          return true;
        if (G->getMetadata(memannot::GuardMD) || Narrowed.count(G))
          return true;
        for (Value *Idx : G->indices())
          if (dependsOn(Idx, Mk.Index))
            return false;
        Ptr = G->getPointerOperand();
      }
      return true;
    };
    for (BasicBlock &BB : *Mk.Pred->getParent()) {
      if (!DT.dominates(E, &BB))
        continue;
      for (Instruction &I : BB) {
        if (Value *Ptr = getLoadStorePointerOperand(&I)) {
          if (!AddrOK(Ptr))
            return false;
        } else if (auto *CB = dyn_cast<CallBase>(&I)) {
          for (Value *A : CB->args())
            if (A->getType()->isPointerTy() && !AddrOK(A))
              return false;
        }
      }
    }
    return true;
  }

  // R5 (D30): coverage for a constant-index marker. Every access in the
  // region its success edge dominates whose address is the marker's base
  // plus anything must go through a guard (its own, a recovered one of a
  // sibling marker, or a !mem.guard GEP); a call taking a pointer derived
  // from the base is not covered.
  bool coveredConst(const Marker &Mk, DominatorTree &DT,
                    const SmallPtrSetImpl<GetElementPtrInst *> &Narrowed) {
    BasicBlockEdge E(Mk.Pred, Mk.Ok);
    auto FromBase = [&](Value *P) {
      return getUnderlyingObject(P, 8) == getUnderlyingObject(Mk.Base, 8);
    };
    // A guard GEP, or an address computed from a capability this pass (or
    // an earlier one) already narrowed: the hardware checks it.
    auto IsGuard = [&](Value *P) {
      for (unsigned D = 0; D < 6; ++D) {
        if (auto *G = dyn_cast<GetElementPtrInst>(P)) {
          if (G->getMetadata(memannot::GuardMD) || Narrowed.count(G) ||
              RecoveredG.count(G))
            return true;
          P = G->getPointerOperand();
        } else if (auto *CI = dyn_cast<CallBase>(P)) {
          return CI->doesNotAccessMemory() && P != Mk.Base;
        } else if (auto *PN = dyn_cast<PHINode>(P)) {
          return PN->getName().starts_with("cheri.cap");
        } else
          return false;
      }
      return false;
    };
    for (BasicBlock &BB : *Mk.Pred->getParent()) {
      if (!DT.dominates(E, &BB))
        continue;
      for (Instruction &I : BB) {
        if (Value *Ptr = getLoadStorePointerOperand(&I)) {
          if (FromBase(Ptr) && !IsGuard(Ptr))
            return false;
        } else if (auto *CB = dyn_cast<CallBase>(&I)) {
          if (CB == Mk.Panic || memannot::isMemFact(CB) || isa<DbgInfoIntrinsic>(CB) ||
              CB->doesNotAccessMemory())
            continue;
          for (Value *A : CB->args())
            if (A->getType()->isPointerTy() && FromBase(A))
              return false;
        }
      }
    }
    return true;
  }

  // R5 (D30): the Ok edge of Mk's compare excludes the constant K as an
  // out-of-range index: `Len != K` (an unrolled `icmp eq` loop exit; the
  // earlier unrolled checks give Len >= K) or `K <u Len`.
  static bool edgeExcludes(const Marker &Mk, ConstantInt *K) {
    using namespace PatternMatch;
    auto *Br = cast<CondBrInst>(Mk.Pred->getTerminator());
    CmpPredicate P;
    Value *A, *B;
    if (!match(Br->getCondition(), m_ICmp(P, m_Value(A), m_Value(B))))
      return false;
    ICmpInst::Predicate Pr = P;
    if (Br->getSuccessor(0) != Mk.Ok)
      Pr = ICmpInst::getInversePredicate(Pr);
    auto IsK = [&](Value *V) {
      auto *C = dyn_cast<ConstantInt>(V);
      return C && C->getValue() == K->getValue();
    };
    if (Pr == ICmpInst::ICMP_NE)
      return (A == Mk.Len && IsK(B)) || (B == Mk.Len && IsK(A));
    if (Pr == ICmpInst::ICMP_ULT)
      return IsK(A) && B == Mk.Len;
    if (Pr == ICmpInst::ICMP_UGT)
      return A == Mk.Len && IsK(B);
    return false;
  }

  static bool sameInt(const ConstantInt *A, const ConstantInt *B) {
    return A && B && A->getBitWidth() == B->getBitWidth() &&
           A->getValue() == B->getValue();
  }

  // [LLM-generated] M6.2 D112. Pred's icmp, normalized to the success edge,
  // still names a runtime length and the constant index K it excludes:
  // `runtime != K`, `K <u runtime`, or `runtime >u K`. An `eq` that is true
  // on the success edge does not exclude K.
  static bool foldedEdge(const Marker &Mk, Value *&Runtime, ConstantInt *&K) {
    using namespace PatternMatch;
    auto *Br = cast<CondBrInst>(Mk.Pred->getTerminator());
    CmpPredicate P;
    Value *A, *B;
    if (!match(Br->getCondition(), m_ICmp(P, m_Value(A), m_Value(B))))
      return false;
    ICmpInst::Predicate Pr = P;
    if (Br->getSuccessor(0) != Mk.Ok)
      Pr = ICmpInst::getInversePredicate(Pr);
    auto AsRuntime = [](Value *V) -> Value * {
      if (isa<Constant>(V) || !V->getType()->isIntegerTy())
        return nullptr;
      return V;
    };
    Runtime = nullptr;
    K = nullptr;
    if (Pr == ICmpInst::ICMP_NE) {
      if (Value *R = AsRuntime(A))
        if (auto *CK = dyn_cast<ConstantInt>(B)) {
          Runtime = R;
          K = CK;
          return true;
        }
      if (Value *R = AsRuntime(B))
        if (auto *CK = dyn_cast<ConstantInt>(A)) {
          Runtime = R;
          K = CK;
          return true;
        }
      return false;
    }
    if (Pr == ICmpInst::ICMP_ULT) {
      auto *CK = dyn_cast<ConstantInt>(A);
      Value *R = AsRuntime(B);
      if (!CK || !R)
        return false;
      Runtime = R;
      K = CK;
      return true;
    }
    if (Pr == ICmpInst::ICMP_UGT) {
      Value *R = AsRuntime(A);
      auto *CK = dyn_cast<ConstantInt>(B);
      if (!CK || !R)
        return false;
      Runtime = R;
      K = CK;
      return true;
    }
    return false;
  }

  static Value *edgePanicIndex(const Marker &Mk) {
    if (Mk.Panic->arg_size() < 1)
      return nullptr;
    Value *IdxV = Mk.Panic->getArgOperand(0);
    if (auto *PN = dyn_cast<PHINode>(IdxV))
      if (PN->getParent() == Mk.Panic->getParent() && Mk.Pred)
        return PN->getIncomingValueForBlock(Mk.Pred);
    return IdxV;
  }

  // [LLM-generated] M6.2 D112. The panic-block bundle length was folded to the
  // failing edge's constant (often 0). The predecessor icmp still names the
  // runtime length and the constant index K. Put that length back so
  // recoverConst / NarrowKeep cannot treat the folded constant as the object
  // length. K must also be the panic index, and the folded constant must be
  // K (the value that edge actually forces). A length the icmp does not name
  // is left alone.
  static void restoreFoldedLen(SmallVectorImpl<Marker> &Ms, DominatorTree &DT) {
    if (!RecoverConst)
      return;
    for (Marker &Mk : Ms) {
      auto *Folded = dyn_cast<ConstantInt>(Mk.Len);
      if (!Folded || !Mk.Pred || Mk.Index || !Mk.Group.empty() || Mk.Esz == 0 ||
          (Mk.Kind & memannot::CHKF_KindMask) != memannot::CHK_Index)
        continue;
      Value *Runtime = nullptr;
      ConstantInt *K = nullptr;
      if (!foldedEdge(Mk, Runtime, K) || !K || !Runtime)
        continue;
      if (K->getValue().getActiveBits() > 32 || !sameInt(Folded, K) ||
          Runtime->getType() != Folded->getType())
        continue;
      auto *IdxK = dyn_cast<ConstantInt>(edgePanicIndex(Mk));
      if (!sameInt(IdxK, K))
        continue;
      if (auto *LI = dyn_cast<Instruction>(Runtime))
        if (!DT.dominates(LI, Mk.Pred->getTerminator()))
          continue;
      Mk.Len = Runtime;
    }
  }

  // [LLM-generated] M6.2 D112. True when PN carries Mk.Base on an incoming
  // edge dominated by Mk's success edge (the pointer the checked path uses).
  static bool phiCarriesBase(const Marker &Mk, PHINode *PN, DominatorTree &DT) {
    if (!PN || !Mk.Pred || !Mk.Ok || PN == Mk.Base)
      return false;
    BasicBlockEdge E(Mk.Pred, Mk.Ok);
    for (unsigned I = 0, N = PN->getNumIncomingValues(); I != N; ++I)
      if (PN->getIncomingValue(I) == Mk.Base &&
          DT.dominates(E, PN->getOperandUse(I)))
        return true;
    return false;
  }

  // R5 (D30): base-wide guard recovery for fully unrolled loops. After full
  // unrolling the per-iteration accesses are constant-offset GEPs of the
  // base (or the base itself) and carry no !mem.guard, and the exit tests
  // are `icmp eq Len, K`. A split marker whose panic index is the constant K
  // on its edge, and whose edge excludes K, adopts the accesses of its Ok
  // block at exactly base + K * esz (access size <= esz) as its guards. A
  // narrow of (base, Len * esz) then traps exactly where the compare would
  // have panicked.
  //
  // [LLM-generated] M6.2 D113. The same access may sit below Ok, still
  // dominated by the success edge (an is_less length compare in Ok, with
  // the v[0] load on the equal-length successor). Walk only the dominator
  // subtree of Ok, and only blocks DominatorTree::dominates(Edge, BB)
  // accepts. Depth is the dominator-tree distance from Ok. Stop at
  // RecovDomDepth and after RecovDomBlocks blocks; the first match in that
  // order is the guard. An access the success edge does not dominate is
  // never taken. The D112 preconditions (folded length, K active bits,
  // esz, index-check only) are unchanged.
  static constexpr unsigned RecovDomDepth = 4;
  static constexpr unsigned RecovDomBlocks = 8;

  void recoverConst(SmallVectorImpl<Marker> &Ms,
                    DenseMap<uint64_t, SmallVector<GetElementPtrInst *, 2>> &Guards,
                    DominatorTree &DT) {
    if (!RecoverConst)
      return;
    for (Marker &Mk : Ms) {
      if (!Mk.Pred || Mk.Index || !Mk.Group.empty() ||
          (Mk.Kind & memannot::CHKF_KindMask) != memannot::CHK_Index ||
          Mk.Esz == 0 || Mk.Panic->arg_size() < 2)
        continue;
      bool Has = false;
      for (GetElementPtrInst *G : Guards.lookup(Mk.Site))
        Has |= G->getPointerOperand() == Mk.Base && !RecoveredG.count(G);
      if (Has)
        continue;
      Value *IdxV = Mk.Panic->getArgOperand(0);
      if (auto *PN = dyn_cast<PHINode>(IdxV))
        if (PN->getParent() == Mk.Panic->getParent())
          IdxV = PN->getIncomingValueForBlock(Mk.Pred);
      auto *K = dyn_cast<ConstantInt>(IdxV);
      if (!K || K->getValue().getActiveBits() > 32 || !edgeExcludes(Mk, K))
        continue;
      if (auto *LI = dyn_cast<Instruction>(Mk.Len))
        if (LI->getParent() == Mk.Ok)
          continue;
      int64_t Want = (int64_t)(K->getZExtValue() * Mk.Esz);
      auto MatchAcc = [&](Instruction &I) -> bool {
        Value *P = getLoadStorePointerOperand(&I);
        if (!P)
          return false;
        if (auto *SI = dyn_cast<StoreInst>(&I))
          if (SI->getValueOperand() == Mk.Base)
            return false;
        int64_t C = 0;
        if (P != Mk.Base) {
          auto *G = dyn_cast<GetElementPtrInst>(P);
          if (!G || G->getPointerOperand() != Mk.Base)
            return false;
          APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
          if (!G->accumulateConstantOffset(DL, Off))
            return false;
          C = Off.getSExtValue();
        }
        Type *T = isa<LoadInst>(&I) ? I.getType()
                                    : cast<StoreInst>(&I)->getValueOperand()->getType();
        return C == Want &&
               DL.getTypeStoreSize(T).getKnownMinValue() <= Mk.Esz;
      };
      SmallVector<Instruction *, 2> Acc;
      for (Instruction &I : *Mk.Ok)
        if (MatchAcc(I))
          Acc.push_back(&I);
      // D113: Ok had no const-index access. Look further, nearest first,
      // only where the success edge dominates.
      if (Acc.empty() && Mk.Ok) {
        BasicBlockEdge Edge(Mk.Pred, Mk.Ok);
        DomTreeNode *Root = DT.getNode(Mk.Ok);
        if (Root && DT.dominates(Edge, Mk.Ok)) {
          SmallVector<DomTreeNode *, 8> Cur, Next;
          for (DomTreeNode *C : *Root) {
            if (Cur.size() >= RecovDomBlocks)
              break;
            if (DT.dominates(Edge, C->getBlock()))
              Cur.push_back(C);
          }
          unsigned Visited = 0;
          for (unsigned Depth = 1; Depth <= RecovDomDepth && Acc.empty();
               ++Depth) {
            Next.clear();
            for (DomTreeNode *N : Cur) {
              if (!Acc.empty() || Visited >= RecovDomBlocks)
                break;
              BasicBlock *BB = N->getBlock();
              if (!DT.dominates(Edge, BB))
                continue;
              ++Visited;
              for (Instruction &I : *BB) {
                if (!MatchAcc(I))
                  continue;
                // The narrow is inserted at this access and uses the
                // length. Both must dominate it; a success-edge-dominated
                // block usually does, since the compare already uses them.
                if (auto *LI = dyn_cast<Instruction>(Mk.Len))
                  if (!DT.dominates(LI, &I))
                    continue;
                if (auto *BI = dyn_cast<Instruction>(Mk.Base))
                  if (!DT.dominates(BI, &I))
                    continue;
                Acc.push_back(&I);
                break;
              }
              if (!Acc.empty() || Depth == RecovDomDepth)
                continue;
              for (DomTreeNode *C : *N) {
                if (Next.size() >= RecovDomBlocks)
                  break;
                if (DT.dominates(Edge, C->getBlock()))
                  Next.push_back(C);
              }
            }
            if (Next.empty() || Visited >= RecovDomBlocks)
              break;
            Cur.swap(Next);
          }
        }
      }
      if (Acc.empty())
        continue;
      for (Instruction *I : Acc) {
        unsigned PI = isa<LoadInst>(I) ? 0 : 1;
        Value *P = I->getOperand(PI);
        auto *G = dyn_cast<GetElementPtrInst>(P);
        if (!G || G->getParent() != Mk.Ok || !G->hasOneUse()) {
          // A private guard GEP for this access (the original may be
          // shared, or the access may use the base directly).
          IRBuilder<> IB(I);
          G = cast<GetElementPtrInst>(IB.CreateGEP(
              IB.getInt8Ty(), Mk.Base, IB.getInt64(Want), "cheri.recovered"));
          I->setOperand(PI, G);
        }
        Mk.Recov.push_back(G);
        RecoveredG.insert(G);
        ++S.Recovered;
      }
      Mk.ConstIdx = K;
      ++S.RecoveredMarkers;
    }
  }
  SmallPtrSet<GetElementPtrInst *, 16> RecoveredG;

  // R3 (D19): a marker whose guard GEP was merged with another site's (e.g.
  // SimplifyCFG sinking two `store out[i]` into a common block drops both
  // !mem.guard ids) is re-linked to the merged GEP G when G indexes the same
  // base with the same element size and every incoming value of G's index
  // PHI is the checked index of a same-(base, len, esz) marker whose success
  // edge dominates that incoming block.
  void relink(SmallVectorImpl<Marker> &Ms, DominatorTree &DT,
              const DenseMap<uint64_t, SmallVector<GetElementPtrInst *, 2>> &Guards,
              Function &F) {
    if (!Relink)
      return;
    auto HasGuard = [&](const Marker &Mk) {
      for (GetElementPtrInst *G : Guards.lookup(Mk.Site)) {
        if (G->getPointerOperand() == Mk.Base)
          return true;
        // [LLM-generated] M6.2 D112: the guard survived, but its pointer is a
        // PHI that carries Mk.Base on the success edge.
        if (phiCarriesBase(Mk, dyn_cast<PHINode>(G->getPointerOperand()), DT))
          return true;
      }
      return false;
    };
    SmallVector<unsigned, 4> Unlinked;
    for (unsigned I = 0; I < Ms.size(); ++I)
      if (Ms[I].Pred && Ms[I].Index && !HasGuard(Ms[I]))
        Unlinked.push_back(I);
    if (Unlinked.empty())
      return;
    for (Instruction &I : instructions(F)) {
      auto *G = dyn_cast<GetElementPtrInst>(&I);
      if (!G || G->getMetadata(memannot::GuardMD) || G->getNumIndices() != 1)
        continue;
      // [LLM-generated] M6.2 D112: a PHI base is not one object for every
      // incoming edge. Adopted below, not as a shared Group narrow.
      if (isa<PHINode>(G->getPointerOperand()))
        continue;
      auto *PN = dyn_cast<PHINode>(G->idx_begin()->get());
      if (!PN)
        continue;
      SmallVector<unsigned, 4> Members;
      bool All = true;
      for (unsigned K = 0; K < PN->getNumIncomingValues() && All; ++K) {
        Value *V = PN->getIncomingValue(K);
        BasicBlock *In = PN->getIncomingBlock(K);
        bool Found = false;
        for (unsigned U : Unlinked) {
          Marker &Mk = Ms[U];
          if (Mk.Base != G->getPointerOperand() || Mk.Index != V ||
              DL.getTypeAllocSize(G->getSourceElementType()) != Mk.Esz)
            continue;
          // The success edge must dominate the PHI's incoming edge (for a
          // PHI use, dominates(Edge, Use) tests the edge In -> PN's block).
          (void)In;
          if (!DT.dominates(BasicBlockEdge(Mk.Pred, Mk.Ok), PN->getOperandUse(K)))
            continue;
          if (!is_contained(Members, U))
            Members.push_back(U);
          Found = true;
          break;
        }
        All = Found;
      }
      if (!All || Members.size() < 2)
        continue;
      // Same object and length for the whole group; base/len dominate G.
      Marker &M0 = Ms[Members[0]];
      bool Same = true;
      for (unsigned U : Members)
        Same &= Ms[U].Len == M0.Len;
      for (Value *V : {M0.Base, M0.Len})
        if (auto *VI = dyn_cast<Instruction>(V))
          Same &= DT.dominates(VI, G);
      if (!Same)
        continue;
      for (unsigned U : Members)
        Ms[U].Group.push_back(G);
      ++S.Relinked;
      S.RelinkGuards += Members.size();
    }
    // [LLM-generated] M6.2 D112. A guard whose !mem.guard was dropped and whose
    // pointer is a PHI of bases. Accept it when the success edge's incoming is
    // this marker's base and the index is the checked index. The narrow
    // rewrites only that incoming.
    for (Instruction &I : instructions(F)) {
      auto *G = dyn_cast<GetElementPtrInst>(&I);
      if (!G || G->getMetadata(memannot::GuardMD) || G->getNumIndices() != 1)
        continue;
      auto *BasePN = dyn_cast<PHINode>(G->getPointerOperand());
      if (!BasePN)
        continue;
      Value *Idx = G->idx_begin()->get();
      for (unsigned U : Unlinked) {
        Marker &Mk = Ms[U];
        if (Mk.Index != Idx || !phiCarriesBase(Mk, BasePN, DT))
          continue;
        if (DL.getTypeAllocSize(G->getSourceElementType()) != Mk.Esz)
          continue;
        if (auto *CZ = dyn_cast<ConstantInt>(Mk.Len))
          if (CZ->isZero())
            continue;
        bool Dom = true;
        for (Value *V : {Mk.Base, Mk.Len})
          if (auto *VI = dyn_cast<Instruction>(V))
            Dom &= DT.dominates(VI, G);
        if (!Dom || is_contained(Mk.PhiBase, G))
          continue;
        Mk.PhiBase.push_back(G);
        ++S.Relinked;
        break;
      }
    }
  }

  // R4 (D26): a guard GEP whose own check the optimizer proved redundant
  // against another site's check (GVN: `i ^ 1 < 8` and `i < 8` are the same
  // compare) has no marker left. It is adopted by the marker whose success
  // edge dominates it and whose compare checks exactly its index against the
  // same object: same base, one index equal to the checked index, element
  // size equal to the marker's. Narrowing it to (base, len * esz) is then the
  // hardware form of that very compare.
  void adopt(SmallVectorImpl<Marker> &Ms, DominatorTree &DT,
             DenseMap<uint64_t, SmallVector<GetElementPtrInst *, 2>> &Guards) {
    if (!AdoptOrphans)
      return;
    DenseSet<uint64_t> Live;
    for (Marker &Mk : Ms)
      Live.insert(Mk.Site);
    SmallVector<std::pair<uint64_t, GetElementPtrInst *>, 4> Add;
    for (auto &[Site, Gs] : Guards) {
      if (Live.count(Site))
        continue;
      for (GetElementPtrInst *G : Gs) {
        if (G->getNumIndices() != 1)
          continue;
        for (Marker &Mk : Ms) {
          if (!Mk.Pred || !Mk.Index || G->getPointerOperand() != Mk.Base ||
              G->idx_begin()->get() != Mk.Index ||
              DL.getTypeAllocSize(G->getSourceElementType()) != Mk.Esz ||
              !DT.dominates(BasicBlockEdge(Mk.Pred, Mk.Ok), G->getParent()))
            continue;
          if (auto *LI = dyn_cast<Instruction>(Mk.Len))
            if (!DT.dominates(LI, G))
              continue;
          Add.push_back({Mk.Site, G});
          ++S.Adopted;
          break;
        }
      }
    }
    for (auto &[Site, G] : Add)
      Guards[Site].push_back(G);
  }

  // [LLM-generated] C bounds recognizer v1. Before any decision, take
  // !mem.guard off the GEPs of inferred C checks, so coverage, adoption,
  // relinking and recovery for front-end checks see exactly the IR they would
  // see without the recognizer (an inferred guard is not narrowed, so it must
  // not count as hardware-checked). The bundles stay until stripAnnotations.
  void dropInferredGuards(Function &F) {
    DenseSet<uint64_t> Sites;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (auto OB = CB->getOperandBundle(memannot::TagCheck))
          if (OB->Inputs.size() >= 5)
            if (auto *K = dyn_cast<ConstantInt>(OB->Inputs[4].get()))
              if (memannot::isInferredCheckKind(K->getZExtValue()))
                if (auto *St = dyn_cast<ConstantInt>(OB->Inputs[3].get()))
                  Sites.insert(St->getZExtValue());
    if (Sites.empty())
      return;
    for (Instruction &I : instructions(F))
      if (MDNode *G = I.getMetadata(memannot::GuardMD))
        if (G->getNumOperands() == 1)
          if (auto *C = mdconst::dyn_extract<ConstantInt>(G->getOperand(0)))
            if (Sites.count(C->getZExtValue())) {
              InfGuardsBySite[C->getZExtValue()].push_back(&I);
              I.setMetadata(memannot::GuardMD, nullptr);
            }
  }
  DenseMap<uint64_t, SmallVector<Instruction *, 2>> InfGuardsBySite;

  // [LLM-generated] Round 3 -cheri-infer-narrow. V is Base, or reached from
  // Base only through GEPs, PHIs and selects (a pointer that walks forward
  // from Base, as the recognizer proved).
  static bool derivesFrom(Value *V, Value *Base,
                          SmallPtrSetImpl<Value *> &Seen) {
    if (V == Base)
      return true;
    if (!Seen.insert(V).second)
      return true; // loop-carried
    if (auto *G = dyn_cast<GEPOperator>(V))
      return derivesFrom(G->getPointerOperand(), Base, Seen);
    if (auto *PN = dyn_cast<PHINode>(V)) {
      for (Value *In : PN->incoming_values())
        if (!derivesFrom(In, Base, Seen))
          return false;
      return true;
    }
    if (auto *SI = dyn_cast<SelectInst>(V))
      return derivesFrom(SI->getTrueValue(), Base, Seen) &&
             derivesFrom(SI->getFalseValue(), Base, Seen);
    return false;
  }

  void narrowInferred(Function &F) {
    if (!InferNarrow || InfGuardsBySite.empty())
      return;
    DominatorTree DT(F);
    struct IM {
      Value *Base, *Len;
      uint64_t Esz, Site, Str;
    };
    SmallVector<IM, 8> Ms;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (auto OB = CB->getOperandBundle(memannot::TagCheck))
          if (OB->Inputs.size() >= 5) {
            auto *K = dyn_cast<ConstantInt>(OB->Inputs[4].get());
            auto *E = dyn_cast<ConstantInt>(OB->Inputs[2].get());
            auto *St = dyn_cast<ConstantInt>(OB->Inputs[3].get());
            if (K && E && St && memannot::isInferredCheckKind(K->getZExtValue()))
              Ms.push_back({OB->Inputs[0].get(), OB->Inputs[1].get(),
                            E->getZExtValue(), St->getZExtValue(),
                            (K->getZExtValue() & memannot::CHKF_StrengthMask) >>
                                memannot::CHKF_StrengthShift});
          }
    for (IM &Mk : Ms) {
      auto It = InfGuardsBySite.find(Mk.Site);
      if (It == InfGuardsBySite.end() || !DL.isFatPointer(Mk.Base->getType()) ||
          !Mk.Len->getType()->isIntegerTy()) {
        ++S.InfSkipped;
        continue;
      }
      // Guards whose capability can be swapped without changing anything but
      // the bounds of the proved accesses.
      SmallVector<std::pair<Instruction *, unsigned>, 4> Uses; // (user, operand)
      for (Instruction *G : It->second) {
        if (auto *GEP = dyn_cast<GetElementPtrInst>(G)) {
          if (GEP->getPointerOperand() != Mk.Base)
            continue;
          bool OK = !GEP->user_empty();
          for (User *U : GEP->users()) {
            Type *T = nullptr;
            if (auto *L = dyn_cast<LoadInst>(U))
              T = L->getType();
            else if (auto *SI = dyn_cast<StoreInst>(U))
              T = SI->getValueOperand() == GEP ? nullptr
                                                : SI->getValueOperand()->getType();
            if (!T || !T->isSized() || DL.getTypeStoreSize(T) > Mk.Esz)
              OK = false;
          }
          if (OK)
            Uses.push_back({GEP, 0});
          continue;
        }
        auto Try = [&](unsigned OpNo) {
          SmallPtrSet<Value *, 8> Seen;
          if (derivesFrom(G->getOperand(OpNo), Mk.Base, Seen))
            Uses.push_back({G, OpNo});
        };
        if (auto *L = dyn_cast<LoadInst>(G))
          Try(L->getPointerOperandIndex());
        else if (auto *SI = dyn_cast<StoreInst>(G))
          Try(SI->getPointerOperandIndex());
        else if (auto *CB = dyn_cast<CallBase>(G)) {
          if (!CB->use_empty() && CB->getType()->isPointerTy())
            continue; // a returned pointer would carry the narrow
          // Pointer arguments the call accesses for exactly the length
          // argument (strlcpy reads its source to the NUL: not that one).
          SmallVector<unsigned, 2> LenArgs;
          if (isa<MemTransferInst>(CB))
            LenArgs = {0, 1};
          else if (isa<MemSetInst>(CB))
            LenArgs = {0};
          else if (Function *Fn = CB->getCalledFunction()) {
            StringRef N = Fn->getName();
            if (N == "memcpy" || N == "memmove" || N == "memcmp" ||
                N == "bcmp" || N == "bcopy")
              LenArgs = {0, 1};
            else if (N == "memset" || N == "bzero" || N == "memchr" ||
                     N == "strlcpy" || N == "strlcat" || N == "strncpy" ||
                     N == "snprintf" || N == "vsnprintf" || N == "fgets" ||
                     N == "fgets_unlocked")
              LenArgs = {0};
          }
          // Only when exactly one of them comes from Base: that is the one
          // the recognizer proved.
          SmallVector<unsigned, 2> From;
          for (unsigned A : LenArgs) {
            SmallPtrSet<Value *, 8> Seen;
            if (A < CB->arg_size() &&
                DL.isFatPointer(CB->getArgOperand(A)->getType()) &&
                derivesFrom(CB->getArgOperand(A), Mk.Base, Seen))
              From.push_back(A);
          }
          if (From.size() == 1)
            Uses.push_back({G, From[0]});
        }
      }
      if (Uses.empty()) {
        ++S.InfSkipped;
        continue;
      }
      BasicBlock *NCD = Uses[0].first->getParent();
      for (auto &U : Uses)
        NCD = DT.findNearestCommonDominator(NCD, U.first->getParent());
      Instruction *At = NCD->getTerminator();
      for (auto &U : Uses)
        if (U.first->getParent() == NCD && U.first->comesBefore(At))
          At = U.first;
      auto Avail = [&](Value *V) {
        auto *I = dyn_cast<Instruction>(V);
        return !I || DT.dominates(I, At);
      };
      if (!Avail(Mk.Base) || !Avail(Mk.Len)) {
        ++S.InfSkipped;
        continue;
      }
      // Out of loops whose header has no preheader (rotated loops entered
      // from a test block), to the header's immediate dominator: the narrow
      // does not trap and Base and Len are available there.
      {
        LoopInfo LI(DT);
        while (Loop *L = LI.getLoopFor(At->getParent())) {
          DomTreeNode *ID = DT.getNode(L->getHeader())->getIDom();
          if (!ID)
            break;
          Instruction *T = ID->getBlock()->getTerminator();
          auto AvailT = [&](Value *V) {
            auto *I = dyn_cast<Instruction>(V);
            return !I || DT.dominates(I, T);
          };
          if (!AvailT(Mk.Base) || !AvailT(Mk.Len))
            break;
          At = T;
        }
      }
      Builder &B = mk(At);
      Type *IT = DL.getIndexType(Mk.Base->getType());
      Value *Bytes = B.CreateZExtOrTrunc(Mk.Len, IT);
      // [LLM-generated] Round 4 fix: saturate len * esz. The fact only
      // claims idx < len; a wrapped product (len from a pointer difference or
      // a parameter) would narrow below a proved access. Round 5: the clamped
      // path below uses cheaper equivalent forms; this one is for allocation
      // pairs and the non-power-of-two fallback.
      auto SatBytes = [&]() -> Value * {
        if (Mk.Esz == 1)
          return Bytes;
        if (auto *CB = dyn_cast<ConstantInt>(Bytes)) {
          bool Ov = false;
          APInt P = CB->getValue().umul_ov(
              APInt(CB->getType()->getIntegerBitWidth(), Mk.Esz), Ov);
          return ConstantInt::get(IT, Ov ? APInt::getAllOnes(P.getBitWidth())
                                         : P);
        }
        Value *MO = B.CreateBinaryIntrinsic(Intrinsic::umul_with_overflow,
                                            Bytes,
                                            ConstantInt::get(IT, Mk.Esz));
        return B.CreateSelect(B.CreateExtractValue(MO, 1),
                              Constant::getAllOnesValue(IT),
                              B.CreateExtractValue(MO, 0));
      };
      std::optional<uint64_t> CBytes;
      Exactness Ex = exactness(Mk.Base, Mk.Len, Mk.Esz, CBytes);
      // An allocation-bounded pair (the base is the allocation): no clamp.
      bool AllocPair = Mk.Str == memannot::IS_AllocBytes ||
                       Mk.Str == memannot::IS_ElemCount ||
                       (Mk.Str == memannot::IS_ConstN &&
                        (isa<GlobalVariable>(Mk.Base->stripPointerCasts()) ||
                         isa<AllocaInst>(Mk.Base->stripPointerCasts())));
      Value *NB;
      if (AllocPair) {
        NB = narrow(B, Mk.Base, SatBytes(), Ex == E_Always);
      } else {
        // Clamp to the bytes the capability still covers; a base outside its
        // own bounds keeps its capability unchanged.
        Function *LenF = Intrinsic::getOrInsertDeclaration(
            &M, Intrinsic::cheri_cap_length_get, {IT});
        Function *OffF = Intrinsic::getOrInsertDeclaration(
            &M, Intrinsic::cheri_cap_offset_get, {IT});
        Value *CapLen = B.CreateCall(LenF, {Mk.Base});
        Value *Off = B.CreateCall(OffF, {Mk.Base});
        Value *In = B.CreateICmpULE(Off, CapLen);
        Value *Rem = B.CreateSub(CapLen, Off);
        // [LLM-generated] Round 5: umin(sat(len * esz), rem) in cheaper,
        // equal-or-wider forms (never narrower than a proved access):
        //  - len = X / esz (lshr/udiv): len * esz <= X_u, no wrap: umin(X, rem).
        //    (ashr/sdiv): len * esz wraps only for X <s 0; then X_u >= 2^63,
        //    and with every guard an inbounds GEP of base each proved access
        //    lies in one allocated object (< 2^63 bytes) from base: umin(X, rem).
        //  - esz = 2^k: len > rem >> k ? rem : len << k (== umin(sat, rem)).
        //  - otherwise the saturating multiply.
        Value *Clamped = nullptr;
        if (Mk.Esz != 1 && !isa<ConstantInt>(Bytes)) {
          using namespace PatternMatch;
          Value *L = Mk.Len, *X = nullptr;
          const APInt *C;
          bool Signed = false;
          if (match(L, m_LShr(m_Value(X), m_APInt(C))) ||
              (Signed = match(L, m_AShr(m_Value(X), m_APInt(C))))) {
            if (C->uge(63) || (uint64_t(1) << C->getZExtValue()) != Mk.Esz)
              X = nullptr;
          } else if (match(L, m_UDiv(m_Value(X), m_APInt(C))) ||
                     (Signed = match(L, m_SDiv(m_Value(X), m_APInt(C))))) {
            if (C->getActiveBits() > 63 || C->getZExtValue() != Mk.Esz)
              X = nullptr;
          }
          if (X && X->getType() != IT)
            X = nullptr;
          if (X && Signed)
            for (auto &[G, OpNo] : Uses) {
              auto *GG = dyn_cast<GetElementPtrInst>(G);
              if (!GG || !GG->isInBounds())
                X = nullptr;
            }
          if (X) {
            Clamped = B.CreateBinaryIntrinsic(Intrinsic::umin, X, Rem);
            ++S.InfDiffBytes;
          } else if (isPowerOf2_64(Mk.Esz)) {
            Constant *K = ConstantInt::get(IT, Log2_64(Mk.Esz));
            Value *Big = B.CreateICmpUGT(Bytes, B.CreateLShr(Rem, K));
            Clamped = B.CreateSelect(Big, Rem, B.CreateShl(Bytes, K, "", true));
            ++S.InfShiftClamp;
          }
        }
        if (!Clamped)
          Clamped = B.CreateBinaryIntrinsic(Intrinsic::umin, SatBytes(), Rem);
        Value *N = narrow(B, Mk.Base, Clamped, Ex == E_Always);
        NB = B.CreateSelect(In, N, Mk.Base);
        ++S.InfClamped;
      }
      if (Ex == E_Always)
        ++S.InfExact;
      ++S.InfNarrowed;
      for (auto &[G, OpNo] : Uses) {
        if (isa<GetElementPtrInst>(G)) {
          G->setOperand(OpNo, NB);
        } else {
          Builder &GB = mk(G);
          Value *P = G->getOperand(OpNo);
          Function *AG = Intrinsic::getOrInsertDeclaration(
              &M, Intrinsic::cheri_cap_address_get, {IT});
          Function *AS = Intrinsic::getOrInsertDeclaration(
              &M, Intrinsic::cheri_cap_address_set, {IT});
          G->setOperand(OpNo, GB.CreateCall(AS, {NB, GB.CreateCall(AG, {P})}));
        }
        ++S.InfGuards;
      }
    }
    InfGuardsBySite.clear();
  }

  // [LLM-generated] RC-46 (-cheri-infer-elide-paired; RC-58: a pair with an
  // origin, CHKF_OriginMask, was RC-46's CHKF_PairSound).
  // An inferred check whose pair is sound (never an assumed one) and whose
  // only failure is a trap (llvm.trap, llvm.ubsantrap or abort(); not an
  // exception, a message, an error return or a loop exit, which are program
  // logic) is replaced by the hardware check: the base of its first guarded
  // access is narrowed exactly to [base, base + limit * esz) and the compare
  // goes. Sound when
  //  - the compare is exactly "index <u limit" on the edge to the access
  //    (ult/ugt either way round, or <= limit - 1 for a constant limit), and
  //    the access is base[index] (a one-index GEP of the element size, every
  //    user a load or store of at most esz bytes through it): then the
  //    access is out of the narrowed bounds exactly when the check fails;
  //  - the access is the first thing the in-range block does that could be
  //    observed (nothing before it writes memory, calls, unwinds or may not
  //    return), and that block is entered only from the check: the trap
  //    becomes the capability fault of the access, with nothing in between;
  //  - the narrow is exact (limit * esz statically representable), so it
  //    neither widens the access range nor clears the tag; the sound pair
  //    makes [base, base + limit * esz) lie inside the capability of base,
  //    so an in-range access never faults.
  // The narrow is placed at the check, or above loops whose header is
  // dominated by the base and the limit (the hoisted form: no per-iteration
  // work at all). Other guarded accesses of the check keep their capability
  // (they are in range whenever the narrowed access was).
  void elidePaired(Function &F) {
    SmallVector<CallBase *, 8> Ms;
    if (!InferElidePaired)
      return;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (auto OB = CB->getOperandBundle(memannot::TagCheck))
          if (OB->Inputs.size() >= 5)
            if (auto *K = dyn_cast<ConstantInt>(OB->Inputs[4].get()))
              if (memannot::isInferredCheckKind(K->getZExtValue()) &&
                  memannot::checkOrigin(K->getZExtValue()) !=
                      memannot::CHKO_None)
                Ms.push_back(CB);
    if (Ms.empty())
      return;
    // [LLM-generated] RC-56: B only fails a check: markers, values used
    // only there, one trap call (llvm.trap, llvm.ubsantrap, abort()) and
    // unreachable.
    auto TrapOnly = [&](BasicBlock *B) {
      if (!isa<UnreachableInst>(B->getTerminator()))
        return false;
      bool Trap = false;
      for (Instruction &I : *B) {
        if (isa<DbgInfoIntrinsic>(I) || isa<UnreachableInst>(I))
          continue;
        auto *C = dyn_cast<CallInst>(&I);
        if (C && C->getOperandBundle(memannot::TagCheck) &&
            isa<IntrinsicInst>(C) &&
            cast<IntrinsicInst>(C)->getIntrinsicID() == Intrinsic::mem_fact)
          continue;
        if (!C) {
          if (I.mayHaveSideEffects() ||
              !llvm::all_of(I.users(), [&](User *U) {
                return cast<Instruction>(U)->getParent() == B;
              }))
            return false;
          continue;
        }
        Function *Fn = C->getCalledFunction();
        bool T = Fn && (Fn->getIntrinsicID() == Intrinsic::trap ||
                        Fn->getIntrinsicID() == Intrinsic::ubsantrap ||
                        (Fn->getName() == "abort" && Fn->isDeclaration()));
        if (!T || Trap)
          return false;
        Trap = true;
      }
      return Trap;
    };
    for (CallBase *CB : Ms) {
      ++S.ElideSound;
      auto OB = *CB->getOperandBundle(memannot::TagCheck);
      Value *Base = OB.Inputs[0].get(), *Len = OB.Inputs[1].get();
      auto *E = dyn_cast<ConstantInt>(OB.Inputs[2].get());
      auto *St = dyn_cast<ConstantInt>(OB.Inputs[3].get());
      if (!E || !St || !DL.isFatPointer(Base->getType()) ||
          !Len->getType()->isIntegerTy()) {
        ++S.ElideNoGuard;
        continue;
      }
      uint64_t Esz = E->getZExtValue(), Site = St->getZExtValue();
      // The failure block: only this marker, the trap and unreachable.
      BasicBlock *P = CB->getParent();
      bool Trap = false, Other = false;
      for (Instruction &I : *P) {
        if (isa<DbgInfoIntrinsic>(I) || isa<UnreachableInst>(I))
          continue;
        auto *C = dyn_cast<CallInst>(&I);
        if (!C || C != CB) {
          // Values computed only for the marker (an end-pair length).
          if (!I.mayHaveSideEffects() &&
              llvm::all_of(I.users(), [&](User *U) {
                return cast<Instruction>(U)->getParent() == P;
              }))
            continue;
        }
        if (!C) {
          Other = true;
          continue;
        }
        if (C == CB && isa<IntrinsicInst>(C) &&
            cast<IntrinsicInst>(C)->getIntrinsicID() == Intrinsic::mem_fact)
          continue;
        Function *Fn = C->getCalledFunction();
        bool T = Fn && (Fn->getIntrinsicID() == Intrinsic::trap ||
                        Fn->getIntrinsicID() == Intrinsic::ubsantrap ||
                        (Fn->getName() == "abort" && Fn->isDeclaration()));
        if (!T || Trap)
          Other = true;
        Trap |= T;
      }
      if (!Trap || Other || !isa<UnreachableInst>(P->getTerminator())) {
        ++S.ElideNotTrap;
        continue;
      }
      BasicBlock *Pr = P->getSinglePredecessor();
      auto *Br = Pr ? dyn_cast<BranchInst>(Pr->getTerminator()) : nullptr;
      auto *IC = Br && Br->isConditional() ? dyn_cast<ICmpInst>(Br->getCondition())
                                           : nullptr;
      if (!IC || Br->getSuccessor(0) == Br->getSuccessor(1)) {
        ++S.ElideNoCmp;
        continue;
      }
      bool FailOnTrue = Br->getSuccessor(0) == P;
      BasicBlock *Ok = Br->getSuccessor(FailOnTrue ? 1 : 0);
      // The in-range condition as "Idx <u Lim".
      ICmpInst::Predicate OkP =
          FailOnTrue ? IC->getInversePredicate() : IC->getPredicate();
      Value *A = IC->getOperand(0), *B = IC->getOperand(1);
      Value *Idx = nullptr, *Lim = nullptr;
      std::optional<APInt> LimC;
      auto Plus1 = [&](Value *V) {
        if (auto *C = dyn_cast<ConstantInt>(V))
          if (!C->getValue().isMaxValue())
            LimC = C->getValue() + 1;
      };
      switch (OkP) {
      case ICmpInst::ICMP_ULT: Idx = A; Lim = B; break;
      case ICmpInst::ICMP_UGT: Idx = B; Lim = A; break;
      case ICmpInst::ICMP_ULE: Idx = A; Plus1(B); break;
      case ICmpInst::ICMP_UGE: Idx = B; Plus1(A); break;
      default: break;
      }
      if (Lim)
        if (auto *C = dyn_cast<ConstantInt>(Lim))
          LimC = C->getValue();
      auto *LenC = dyn_cast<ConstantInt>(Len);
      bool LimOk =
          Idx && ((Lim && Lim == Len) ||
                  (LimC && LenC && LimC->getActiveBits() <= 64 &&
                   LimC->getZExtValue() == LenC->getZExtValue()) ||
                  (Lim && isa<ZExtInst>(Lim) &&
                   cast<ZExtInst>(Lim)->getOperand(0) == Len) ||
                  (Lim && isa<ZExtInst>(Len) &&
                   cast<ZExtInst>(Len)->getOperand(0) == Lim));
      if (!LimOk) {
        ++S.ElideNoCmp;
        continue;
      }
      if (Ok->getSinglePredecessor() != Pr) {
        ++S.ElideNoGuard;
        continue;
      }
      // The first guarded access of the in-range block, with nothing
      // observable before it.
      auto It = InfGuardsBySite.find(Site);
      auto IsIdx = [&](Value *V) {
        if (V == Idx)
          return true;
        if (auto *X = dyn_cast<CastInst>(V))
          return (isa<ZExtInst>(X) || isa<SExtInst>(X)) &&
                 X->getOperand(0) == Idx;
        return false;
      };
      GetElementPtrInst *G = nullptr;
      bool Clean = true;
      // [LLM-generated] RC-56: G's accesses, and its member GEPs
      SmallVector<Instruction *, 4> Mem;
      SmallVector<GetElementPtrInst *, 2> Fields;
      // [LLM-generated] RC-56: the block of the access (Ok, or a block
      // chained from it, -cheri-infer-elide-chain)
      BasicBlock *AccB = Ok;
      for (unsigned Hop = 0; It != InfGuardsBySite.end(); ++Hop) {
        for (Instruction &I : *AccB) {
          if (isa<DbgInfoIntrinsic>(I))
            continue;
          if (auto *GG = dyn_cast<GetElementPtrInst>(&I))
            if (llvm::is_contained(It->second, GG) &&
                GG->getPointerOperand() == Base && GG->getNumIndices() == 1 &&
                DL.getTypeAllocSize(GG->getSourceElementType()) == Esz &&
                IsIdx(GG->getOperand(1)) && !GG->user_empty()) {
              bool Acc = true;
              Mem.clear();
              Fields.clear();
              // a load or store through Ptr (Off bytes into the element) in
              // AccB that stays inside the element
              auto MemUse = [&](User *U, Value *Ptr, uint64_t Off) {
                Type *T = nullptr;
                if (auto *L = dyn_cast<LoadInst>(U))
                  T = L->getParent() == AccB && !L->isVolatile() ? L->getType()
                                                                 : nullptr;
                else if (auto *SI = dyn_cast<StoreInst>(U))
                  T = SI->getValueOperand() == Ptr || SI->isVolatile() ||
                              SI->getParent() != AccB
                          ? nullptr
                          : SI->getValueOperand()->getType();
                if (!T || !T->isSized() || DL.getTypeStoreSize(T) > Esz ||
                    Off > Esz - DL.getTypeStoreSize(T))
                  return false;
                Mem.push_back(cast<Instruction>(U));
                return true;
              };
              for (User *U : GG->users()) {
                // [LLM-generated] RC-56: a member of the element (a constant
                // offset GEP in AccB, every user an access inside it)
                auto *FG = dyn_cast<GetElementPtrInst>(U);
                if (FG && ElideChain) {
                  APInt FO(DL.getIndexTypeSizeInBits(FG->getType()), 0);
                  if (FG->getParent() != AccB || FG->user_empty() ||
                      FG->getPointerOperand() != GG ||
                      !FG->accumulateConstantOffset(DL, FO) ||
                      FO.isNegative() || FO.uge(Esz)) {
                    Acc = false;
                    continue;
                  }
                  for (User *FU : FG->users())
                    Acc &= MemUse(FU, FG, FO.getZExtValue());
                  Fields.push_back(FG);
                  continue;
                }
                Acc &= MemUse(U, GG, 0);
              }
              if (Acc) {
                G = GG;
                break;
              }
            }
          if (I.mayHaveSideEffects() ||
              !isGuaranteedToTransferExecutionToSuccessor(&I)) {
            Clean = false;
            break;
          }
        }
        if (G || !Clean || !ElideChain || Hop >= 4)
          break;
        // nothing in AccB is observable: on to the in-range successor of
        // the check it ends in (its other successor trap-only), or to its
        // only successor, entered only from AccB
        auto *T = dyn_cast<BranchInst>(AccB->getTerminator());
        BasicBlock *N = nullptr;
        if (T && T->isUnconditional())
          N = T->getSuccessor(0);
        else if (T && T->getSuccessor(0) != T->getSuccessor(1)) {
          if (TrapOnly(T->getSuccessor(0)))
            N = T->getSuccessor(1);
          else if (TrapOnly(T->getSuccessor(1)))
            N = T->getSuccessor(0);
        }
        if (!N || N == Ok || N->getSinglePredecessor() != AccB)
          break;
        AccB = N;
      }
      // The access through G must come before anything observable too.
      if (G && Clean) {
        Instruction *First = nullptr;
        for (Instruction *U : Mem) // (RC-56: through member GEPs too)
          if (!First || U->comesBefore(First))
            First = U;
        for (Instruction *I = G->getNextNode(); I && I != First;
             I = I->getNextNode())
          if (!isa<DbgInfoIntrinsic>(I) &&
              (I->mayHaveSideEffects() ||
               !isGuaranteedToTransferExecutionToSuccessor(I)))
            Clean = false;
      }
      if (!G || !Clean) {
        ++S.ElideNoGuard;
        continue;
      }
      std::optional<uint64_t> CBytes;
      if (exactness(Base, Len, Esz, CBytes) != E_Always) {
        ++S.ElideInexact;
        continue;
      }
      // Where the narrow goes: at the check, or above the loops it is in.
      DominatorTree DT(F);
      Instruction *At = Br;
      bool Hoisted = false;
      {
        LoopInfo LI(DT);
        while (Loop *L = LI.getLoopFor(At->getParent())) {
          DomTreeNode *ID = DT.getNode(L->getHeader())->getIDom();
          if (!ID)
            break;
          Instruction *T = ID->getBlock()->getTerminator();
          auto AvailT = [&](Value *V) {
            auto *I = dyn_cast<Instruction>(V);
            return !I || DT.dominates(I, T);
          };
          if (!AvailT(Base) || !AvailT(Len))
            break;
          At = T;
          Hoisted = true;
        }
      }
      Builder &Bd = mk(At);
      Type *IT = DL.getIndexType(Base->getType());
      Value *Bytes = CBytes ? ConstantInt::get(IT, *CBytes)
                            : Bd.CreateNUWMul(Bd.CreateZExtOrTrunc(Len, IT),
                                              ConstantInt::get(IT, Esz));
      NarrowTag = "cheri.inferred_elide";
      Value *NB = narrow(Bd, Base, Bytes, true);
      NarrowTag = "cheri.inferred_narrow";
      G->setOperand(0, NB);
      // The index is no longer known in range: no inbounds claim on it.
      G->setNoWrapFlags(GEPNoWrapFlags::none());
      for (GetElementPtrInst *FG : Fields) // [LLM-generated] RC-56
        FG->setNoWrapFlags(GEPNoWrapFlags::none());
      // Drop the compare and the trap.
      P->removePredecessor(Pr);
      BranchInst::Create(Ok, Br->getIterator());
      Br->eraseFromParent();
      if (IC->use_empty())
        IC->eraseFromParent();
      if (pred_empty(P))
        DeleteDeadBlock(P);
      InfGuardsBySite.erase(Site);
      ++S.ElideRemoved;
      if (AccB != Ok)
        ++S.ElideChained;
      if (Hoisted)
        ++S.ElideHoisted;
    }
  }

  void runChecks(Function &F) {
    SmallVector<Marker, 8> Markers;
    DenseMap<uint64_t, SmallVector<GetElementPtrInst *, 2>> Guards;
    for (Instruction &I : instructions(F)) {
      if (auto *GEP = dyn_cast<GetElementPtrInst>(&I))
        if (MDNode *G = I.getMetadata(memannot::GuardMD))
          if (G->getNumOperands() == 1)
            if (auto *C = mdconst::dyn_extract<ConstantInt>(G->getOperand(0)))
              Guards[C->getZExtValue()].push_back(GEP);
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      auto OB = CB->getOperandBundle(memannot::TagCheck);
      if (!OB)
        continue;
      ++S.Markers;
      BasicBlock *P = CB->getParent();
      // R4 (D26): a panic block that several checks share (SimplifyCFG/GVN
      // merged their panics; differing bundle inputs became PHIs in P) is
      // split into one marker per conditional predecessor, with the inputs
      // that predecessor contributes. R2/R3 kept every merged check.
      SmallVector<BasicBlock *, 4> Preds;
      if (BasicBlock *Pr = P->getSinglePredecessor())
        Preds.push_back(Pr);
      else if (SplitMerged)
        for (BasicBlock *Pr : predecessors(P))
          if (!is_contained(Preds, Pr))
            Preds.push_back(Pr);
      if (Preds.empty())
        Preds.push_back(nullptr);
      bool Split = Preds.size() > 1;
      bool Any = false;
      for (BasicBlock *Pr : Preds) {
        auto In = [&](unsigned K) -> Value * {
          Value *V = OB->Inputs[K].get();
          if (auto *PN = dyn_cast<PHINode>(V))
            if (PN->getParent() == P && Pr)
              return PN->getIncomingValueForBlock(Pr);
          return V;
        };
        auto *Esz = dyn_cast<ConstantInt>(In(2));
        auto *Site = dyn_cast<ConstantInt>(In(3));
        auto *Kind = dyn_cast<ConstantInt>(In(4));
        // [LLM-generated] C bounds recognizer v1: an inferred C check is
        // kept under every policy (off/narrow/elide/ub/drop) and gets no
        // marker, so it is never removed, two-versioned or narrowed. Its
        // guards lost !mem.guard in dropInferredGuards().
        if (Kind && memannot::isInferredCheckKind(Kind->getZExtValue())) {
          ++S.Inferred;
          Any = true;
          continue;
        }
        if (!Esz || !Site || !Kind)
          continue;
        Value *Base = In(0), *Len = In(1);
        if (!DL.isFatPointer(Base->getType()) ||
            (isa<PHINode>(Base) && cast<PHINode>(Base)->getParent() == P))
          continue; // not a capability: nothing to decide
        Marker Mk{CB, Base, Len, Esz->getZExtValue(), Site->getZExtValue(),
                  Kind->getZExtValue()};
        if (OB->Inputs.size() >= 7 && DL.isFatPointer(In(5)->getType())) {
          Mk.ParentBase = In(5);
          Mk.ParentLen = In(6);
        }
        if (Pr)
          if (auto *Br = dyn_cast<CondBrInst>(Pr->getTerminator()))
            if (Br->getSuccessor(0) != Br->getSuccessor(1)) {
              Mk.Pred = Pr;
              Mk.Ok = Br->getSuccessor(Br->getSuccessor(0) == P ? 1 : 0);
            }
        if (Split && !Mk.Pred)
          continue;
        Mk.Index = checkedIndex(Mk);
        Markers.push_back(Mk);
        Any = true;
        if (Split)
          ++S.SplitMarkers;
      }
      if (!Any)
        ++S.Merged; // checks merged by the optimizer: keep
    }
    if (Markers.empty())
      return;
    DominatorTree DT(F);
    LoopInfo LI(DT); // computed before this pass changes the CFG
    // D112: before relink / recoverConst, so a path-folded bundle length is
    // not used as the object length.
    restoreFoldedLen(Markers, DT);
    relink(Markers, DT, Guards, F);
    // Guards this pass will narrow (for the coverage check): every marker's
    // own guards and the re-linked group guards.
    SmallPtrSet<GetElementPtrInst *, 16> Narrowable;
    for (Marker &Mk : Markers)
      for (GetElementPtrInst *G : Mk.Group)
        Narrowable.insert(G);
    adopt(Markers, DT, Guards);
    RecoveredG.clear();
    recoverConst(Markers, Guards, DT);
    SmallPtrSet<GetElementPtrInst *, 8> Done;
    SmallVector<BasicBlock *, 4> DeadPanics;
    SmallVector<WeakTrackingVH, 4> DeadConds; // [LLM-generated] see removeCheck
    for (Marker &Mk : Markers) {
      unsigned CK = Mk.Kind & memannot::CHKF_KindMask;
      bool Borrow = Mk.Kind & memannot::CHKF_Borrow;
      bool RawSite = CK == memannot::CHK_RawChecked;
      // Guards of this marker: same site, same base.
      SmallVector<GetElementPtrInst *, 2> Mine, OnEdge;
      // R5 (D30): a constant-index marker owns exactly its recovered guards.
      for (GetElementPtrInst *G : Mk.Recov)
        if (!Done.count(G)) {
          Mine.push_back(G);
          OnEdge.push_back(G);
        }
      for (GetElementPtrInst *G : Guards.lookup(Mk.Site)) {
        // [LLM-generated] M6.2 D112: a PHI base matches only on the success
        // edge. It is not Mine: replacing the GEP pointer would narrow every
        // incoming edge.
        // A GEP whose pointer is Mk.Base itself is an ordinary guard of this
        // marker even when that base is a PHI (a loop-carried slice pointer):
        // rewriting this GEP's pointer operand does not touch the PHI.
        if (G->getPointerOperand() != Mk.Base)
        if (auto *PN = dyn_cast<PHINode>(G->getPointerOperand())) {
          if (phiCarriesBase(Mk, PN, DT) && !is_contained(Mk.PhiBase, G) &&
              Mk.Esz != 0) {
            bool Zero = false;
            if (auto *CZ = dyn_cast<ConstantInt>(Mk.Len))
              Zero = CZ->isZero();
            bool Dom = true;
            if (auto *LI = dyn_cast<Instruction>(Mk.Len))
              Dom = DT.dominates(LI, G);
            if (!Zero && Dom)
              Mk.PhiBase.push_back(G);
          }
          continue;
        }
        if (Mk.ConstIdx)
          break;
        if (Done.count(G) || G->getPointerOperand() != Mk.Base)
          continue;
        if (auto *LI = dyn_cast<Instruction>(Mk.Len))
          if (!DT.dominates(LI, G))
            continue;
        Mine.push_back(G);
        if (Mk.Pred && DT.dominates(BasicBlockEdge(Mk.Pred, Mk.Ok),
                                    G->getParent()))
          OnEdge.push_back(G);
      }
      // Re-linked group guards count as on-edge: the group's checks jointly
      // dominate every path into them (relink()).
      SmallVector<GetElementPtrInst *, 2> GroupG;
      for (GetElementPtrInst *G : Mk.Group)
        if (!Done.count(G))
          GroupG.push_back(G);
      // D112: drop a still-constant 0 so a folded panic length is never the
      // narrow. A restored runtime length is not a constant.
      SmallVector<GetElementPtrInst *, 2> PhiG;
      for (GetElementPtrInst *G : Mk.PhiBase) {
        if (Done.count(G))
          continue;
        if (auto *CZ = dyn_cast<ConstantInt>(Mk.Len))
          if (CZ->isZero())
            continue;
        PhiG.push_back(G);
      }
      S.Guards += Mine.size() + PhiG.size();
      if (Pol == P_Drop) {
        if (Mk.Pred) {
          removeCheck(Mk, DeadPanics, DeadConds);
          ++S.Removed;
        } else
          ++S.Kept;
        continue;
      }
      if (Borrow)
        ++S.Borrow;
      if (RawSite)
        ++S.Raw;
      // [LLM-generated] Range-slice check (CHK_RangeEnd, e.g. slice_index_fail):
      // when start == 0, -O2 folds away the 0-offset GEP so there is no
      // !mem.guard GEP, only the subslice llvm.mem.claim (or a GEP feeding it)
      // in Mk.Ok. Narrow Mk.Base before that claim when not already exact, and
      // elide the software check ONLY when start == 0, end == const K > 0,
      // panic=abort, exact bounds are proved, and Mk.Ok unconditionally
      // loads/stores >= K*Esz bytes at offset 0 before anything observable.
      if (Mine.empty() && Mk.Group.empty() && PhiG.empty() &&
          CK == memannot::CHK_RangeEnd && Mk.Ok && Mk.Esz != 0) {
        auto FindRangeClaim = [&]() -> CallBase * {
          for (Instruction &I : *Mk.Ok) {
            if (!memannot::isMemClaim(&I))
              continue;
            auto *CI = cast<CallBase>(&I);
            Value *Ptr = CI->getArgOperand(0);
            if (Ptr == Mk.Base)
              return CI;
            if (auto *G = dyn_cast<GetElementPtrInst>(Ptr))
              if (G->getPointerOperand() == Mk.Base)
                return CI;
          }
          return nullptr;
        };
        if (CallBase *Claim = FindRangeClaim()) {
          std::optional<uint64_t> CB;
          Exactness Ex = exactness(Mk.Base, Mk.Len, Mk.Esz, CB);
          bool Proved = hasAllocInbounds(Mk.Base);
          bool AlreadyExact = Pol == P_Default && alreadyExactBounds(Mk);
          bool Exact = (Ex == E_Always);
          auto NarrowRange = [&]() {
            if (AlreadyExact)
              return;
            if (Pol == P_Narrow && Skip && Proved) {
              ++S.Skipped;
              return;
            }
            Instruction *InsPt = Claim;
            Value *Ptr = Claim->getArgOperand(0);
            if (auto *G = dyn_cast<GetElementPtrInst>(Ptr);
                G && G->getPointerOperand() == Mk.Base)
              InsPt = G;
            if (auto *LI = dyn_cast<Instruction>(Mk.Len))
              if (!DT.dominates(LI, InsPt))
                return;
            Builder &B = mk(InsPt);
            Value *Bytes = CB ? B.getInt64(*CB)
                              : (Mk.Esz == 1
                                     ? Mk.Len
                                     : B.CreateMul(
                                           Mk.Len,
                                           ConstantInt::get(Mk.Len->getType(),
                                                            Mk.Esz),
                                           "", true, true));
            Value *N = narrow(B, Mk.Base, Bytes, Exact);
            if (InsPt == Claim)
              Claim->setArgOperand(0, N);
            else
              InsPt->setOperand(0, N);
          };
          auto CanElideRange = [&]() -> bool {
            if (Pol != P_Default || !panicIsAbort(F) || !Mk.Pred)
              return false;
            if (!AlreadyExact && Ex != E_Always)
              return false;
            if (Mk.Panic->arg_size() < 3)
              return false;
            auto *CStart = dyn_cast<ConstantInt>(Mk.Panic->getArgOperand(0));
            auto *CEnd = dyn_cast<ConstantInt>(Mk.Panic->getArgOperand(1));
            if (!CStart || !CStart->isZero() || !CEnd || CEnd->isZero())
              return false;
            if (Mk.Panic->getArgOperand(2) != Mk.Len)
              return false;
            uint64_t K = CEnd->getZExtValue();
            // Verify Mk.Pred's branch condition is len >= K (fail iff len < K).
            auto *Br = dyn_cast<CondBrInst>(Mk.Pred->getTerminator());
            if (!Br)
              return false;
            auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
            if (!IC)
              return false;
            bool TrueToOk = (Br->getSuccessor(0) == Mk.Ok);
            ICmpInst::Predicate P =
                TrueToOk ? IC->getPredicate() : IC->getInversePredicate();
            Value *LHS = IC->getOperand(0), *RHS = IC->getOperand(1);
            if (RHS == Mk.Len) {
              std::swap(LHS, RHS);
              P = ICmpInst::getSwappedPredicate(P);
            }
            auto *CR = dyn_cast<ConstantInt>(RHS);
            if (LHS != Mk.Len || !CR)
              return false;
            uint64_t CVal = CR->getZExtValue();
            bool MatchesLenGeK =
                (P == ICmpInst::ICMP_UGE && CVal == K) ||
                (P == ICmpInst::ICMP_UGT && CVal == K - 1);
            if (!MatchesLenGeK)
              return false;
            // Verify Claim is at offset 0 and Mk.Ok unconditionally accesses
            // >= K * Mk.Esz bytes at offset 0 before any observable instruction.
            if (Claim->getArgOperand(0) != Mk.Base)
              return false;
            uint64_t NeedBytes = K * Mk.Esz;
            for (const Instruction &I : *Mk.Ok) {
              if (auto *L = dyn_cast<LoadInst>(&I)) {
                if (!L->isVolatile() &&
                    (L->getPointerOperand() == Claim ||
                     L->getPointerOperand() == Mk.Base) &&
                    DL.getTypeStoreSize(L->getType()) >= NeedBytes)
                  return true;
              } else if (auto *St = dyn_cast<StoreInst>(&I)) {
                if (!St->isVolatile() &&
                    (St->getPointerOperand() == Claim ||
                     St->getPointerOperand() == Mk.Base) &&
                    DL.getTypeStoreSize(St->getValueOperand()->getType()) >=
                        NeedBytes)
                  return true;
              }
              if (isa<DbgInfoIntrinsic>(I) || I.isLifetimeStartOrEnd() ||
                  isa<AssumeInst>(I) || memannot::isMemClaim(&I) ||
                  memannot::isMemFact(&I))
                continue;
              if (I.mayWriteToMemory() || I.mayThrow() || !I.willReturn())
                return false;
            }
            return false;
          };
          NarrowRange();
          if (CanElideRange()) {
            removeCheck(Mk, DeadPanics, DeadConds);
            ++S.Removed;
          } else {
            ++S.Kept;
          }
          continue;
        }
      }
      if (Mine.empty() && Mk.Group.empty() && PhiG.empty()) {
        ++S.Unlinked; // no guard left: nothing to narrow, keep the check
        continue;
      }
      // D112: recoverConst can invent a guard while the only length left is
      // the folded panic constant 0. Do not exact or narrow to that.
      if (Mk.ConstIdx)
        if (auto *CZ = dyn_cast<ConstantInt>(Mk.Len))
          if (CZ->isZero()) {
            ++S.Unlinked;
            continue;
          }
      std::optional<uint64_t> CB;
      Exactness Ex = exactness(Mk.Base, Mk.Len, Mk.Esz, CB);
      // R4: a dereference-only borrow is lowered as an access check when the
      // check can then be removed outright (ub, or an exact narrow). Under
      // elide a Dynamic site would be two-versioned, which costs more than
      // the kept compare (measured: k_vec_hist +1173 instret).
      if (Borrow && BorrowDeref && Pol != P_Narrow &&
          (Pol == P_UB || Ex == E_Always) &&
          borrowOnlyDereferenced(Mk, Mine)) {
        Borrow = false;
        ++S.BorrowDeref;
      }
      bool Proved = hasAllocInbounds(Mk.Base);
      auto BytesAt = [&](Builder &B) -> Value * {
        if (CB)
          return B.getInt64(*CB);
        Value *L = Mk.Len;
        return Mk.Esz == 1 ? L
                           : B.CreateMul(L, ConstantInt::get(L->getType(),
                                                             Mk.Esz),
                                         "", /*NUW=*/true, /*NSW=*/true);
      };
      // R3 (design 3.3.3): a range marker narrows its parent first, then
      // the subrange from the narrowed parent (M5.0 s7b: a subrange narrow
      // from a wider capability can silently succeed past the parent).
      auto BaseAt = [&](Builder &B) -> Value * {
        Value *Base = Mk.Base;
        if (Mk.ParentBase && Mk.ParentLen) {
          Value *PL = Mk.ParentLen;
          if (Mk.Esz != 1)
            PL = B.CreateMul(PL, ConstantInt::get(PL->getType(), Mk.Esz), "",
                             true, true);
          Value *NP = narrow(B, Mk.ParentBase, PL, false);
          Function *AG = Intrinsic::getOrInsertDeclaration(
              &M, Intrinsic::cheri_cap_address_get, {B.getInt64Ty()});
          // [LLM-generated] Named steps: fixed order independent of the host
          // compiler (see the narrow tag check above).
          Value *BaseA = B.CreateCall(AG, {Mk.Base});
          Value *ParentA = B.CreateCall(AG, {Mk.ParentBase});
          Value *Off = B.CreateSub(BaseA, ParentA);
          Base = B.CreateGEP(B.getInt8Ty(), NP, Off);
          ++S.ParentFirst;
        }
        return Base;
      };
      auto NarrowAt = [&](Builder &B, bool Exact, Value *Bytes = nullptr,
                          Value *Base = nullptr) -> Value * {
        return narrow(B, Base ? Base : BaseAt(B), Bytes ? Bytes : BytesAt(B),
                      Exact);
      };
      // Narrow at each guard and keep the check (narrow mode, Never sites,
      // borrows in narrow mode); skippable with a proof (rule 1).
      auto NarrowKeep = [&](bool Exact) {
        if (Skip && Proved) {
          ++S.Skipped;
          return;
        }
        // [LLM-generated] Loop-carried slice: narrow once per incoming edge
        // of the pointer PHI instead of every iteration (rounded).
        if (!Exact && narrowLoopPhiIncomings(Mk, Mine, DT, Done))
          return;
        for (GetElementPtrInst *G : Mine) {
          Builder &B = mk(G);
          G->setOperand(0, NarrowAt(B, Exact));
          Done.insert(G);
        }
        for (GetElementPtrInst *G : GroupG) {
          Builder &B = mk(G);
          G->setOperand(0, NarrowAt(B, Exact));
          Done.insert(G);
        }
        // D112: narrow only the success-edge incoming of a PHI base. The
        // other incomings keep their pointer. A constant 0 length is not a
        // narrow (PhiG already dropped it).
        if (Mk.Pred && Mk.Ok)
          for (GetElementPtrInst *G : PhiG) {
            auto *PN = dyn_cast<PHINode>(G->getPointerOperand());
            if (!PN)
              continue;
            BasicBlockEdge E(Mk.Pred, Mk.Ok);
            for (unsigned I = 0, N = PN->getNumIncomingValues(); I != N; ++I) {
              if (PN->getIncomingValue(I) != Mk.Base)
                continue;
              if (!DT.dominates(E, PN->getOperandUse(I)))
                continue;
              Instruction *Term = PN->getIncomingBlock(I)->getTerminator();
              if (auto *LI = dyn_cast<Instruction>(Mk.Len))
                if (!DT.dominates(LI, Term))
                  continue;
              if (auto *BI = dyn_cast<Instruction>(Mk.Base))
                if (!DT.dominates(BI, Term))
                  continue;
              Builder &PB = mk(Term);
              PN->setIncomingValue(I, NarrowAt(PB, Exact));
            }
          }
        ++S.Narrowed;
      };
      // D112: a PHI-base guard is narrowed on one incoming only. That does not
      // cover every use of the GEP, so it does not justify removing the check
      // (and must not turn on two-version under narrow; narrow never removes).
      bool CanRemove = Mk.Pred && PhiG.empty() && OnEdge.size() == Mine.size() &&
                       (!OnEdge.empty() || !Mk.Group.empty()) &&
                       !Borrow && dominatesTerm(DT, Mk);
      // [LLM-generated] An exclusive-end (`<=`) guard only stands for the
      // accesses if each of them is at an index strictly below that end.
      if (CanRemove && isExclusiveEndCheck(Mk)) {
        SmallVector<GetElementPtrInst *, 4> All;
        All.append(Mine.begin(), Mine.end());
        All.append(GroupG.begin(), GroupG.end());
        if (!exclusiveEndGuards(Mk, All, LI))
          CanRemove = false;
      }
      if (CanRemove && Pol != P_Narrow) {
        SmallPtrSet<GetElementPtrInst *, 16> Cov(Narrowable);
        for (GetElementPtrInst *G : Mine)
          Cov.insert(G);
        if (!covered(Mk, DT, Cov)) {
          CanRemove = false;
          ++S.Uncovered;
        }
      }
      // Group guards cannot be two-versioned per predecessor: elide removes
      // a grouped check only when the narrow is exact by construction.
      if (CanRemove && !Mk.Group.empty() && Pol == P_Default && Ex != E_Always)
        CanRemove = false;
      if (Pol == P_Narrow) {
        if (RawSite) {
          ++S.Kept;
          continue;
        }
        // [LLM-generated] Skip the narrow only when proved unnecessary: the
        // capability already has exactly the checked bounds.
        if (alreadyExactBounds(Mk))
          ++S.AlreadyExact;
        else
          NarrowKeep(Ex == E_Always);
        ++S.Kept;
        continue;
      }
      // elide / ub
      if (Borrow || (RawSite && Pol != P_UB) || !CanRemove) {
        if (!CanRemove && !Borrow && !RawSite)
          ++S.NoEdge;
        // [LLM-generated] The default policy still gives the guarded
        // accesses the check's bounds when the check itself must stay
        // (unless the narrow is proved unnecessary, NarrowKeep's skip rule).
        // A PHI-base guard is narrowed on its success incoming only, as in
        // narrow mode.
        if (Pol == P_Default && !RawSite &&
            !(Skip && hasAllocInbounds(Mk.Base))) {
          NarrowKeep(Ex == E_Always);
        }
        ++S.Kept;
        continue;
      }
      // [LLM-generated] Default policy: the guarded capability already has
      // exactly the checked bounds (proved), so no narrow is emitted.
      bool AlreadyExact = Pol == P_Default && alreadyExactBounds(Mk);
      // [LLM-generated] Default policy: removing the check turns a panic
      // into a trap; only when a panic cannot be caught (panic=abort).
      bool RemoveOK = Pol != P_Default || panicIsAbort(F);
      Builder &B = mk(Mk.Pred->getTerminator());
      auto RewriteGroup = [&](bool Exact) {
        for (GetElementPtrInst *G : GroupG) {
          Builder &GB = mk(G);
          rewriteGuards({G}, NarrowAt(GB, Exact), Done);
        }
      };
      if (Ex == E_Always || (Pol == P_UB && Ex == E_Dynamic)) {
        if (AlreadyExact) {
          ++S.AlreadyExact; // proved: the capability already has these bounds
        } else {
          if (!OnEdge.empty())
            rewriteGuards(OnEdge, NarrowAt(B, true), Done);
          RewriteGroup(true);
        }
        if (RemoveOK) {
          tagTraps(Mk, OnEdge);
          tagTraps(Mk, GroupG);
          removeCheck(Mk, DeadPanics, DeadConds);
          ++S.Removed;
        } else
          ++S.Kept;
      } else if (Pol == P_UB) { // Never
        if (!OnEdge.empty())
          rewriteGuards(OnEdge, NarrowAt(B, false), Done);
        RewriteGroup(false);
        tagTraps(Mk, OnEdge);
        tagTraps(Mk, GroupG);
        removeCheck(Mk, DeadPanics, DeadConds);
        ++S.Removed;
      } else if (Ex == E_Dynamic && AlreadyExact) {
        // [LLM-generated] The guarded capability is proved to have exactly
        // the checked bounds already (see alreadyExactBounds): the hardware
        // check on the access enforces this check, with no new narrow. Under
        // panic=unwind the compare stays (a trap is not a catchable panic).
        if (RemoveOK) {
          tagTraps(Mk, OnEdge);
          removeCheck(Mk, DeadPanics, DeadConds);
          ++S.Removed;
        } else
          ++S.Kept;
        ++S.AlreadyExact;
      } else if (Ex == E_Dynamic &&
                 !twoVersionPays(Mk, LI, OnEdge.size())) {
        // [LLM-generated] Two-versioning does not pay here. Cost only picks
        // how the check is enforced: narrow as narrow mode does (rounded)
        // and keep the software compare. The narrow is skipped only when
        // proved unnecessary (NarrowKeep's skip rule).
        NarrowKeep(false);
        ++S.Kept;
      } else if (Ex == E_Dynamic && LI.getLoopFor(Mk.Pred)) {
        // [LLM-generated] In a loop, a per-site tag branch runs every
        // iteration even when the narrow and tag test are hoisted. Defer the
        // site: versionLoops clones the loop into a fast copy (checks
        // deleted, exact-narrowed capability) and a slow copy (rounded
        // narrow, checks kept), chosen once in the preheader. Under
        // panic=unwind the check may not become a trap: narrow and keep it.
        if (!RemoveOK || Mk.ParentBase) {
          NarrowKeep(false);
          ++S.Kept;
          continue;
        }
        LoopCand C;
        C.Pred = Mk.Pred;
        C.Ok = Mk.Ok;
        C.Base = Mk.Base;
        C.Len = Mk.Len;
        C.Esz = Mk.Esz;
        C.CB = CB;
        C.Guards.append(OnEdge.begin(), OnEdge.end());
        for (GetElementPtrInst *G : C.Guards)
          Done.insert(G);
        LoopCands.push_back(std::move(C));
        continue;
      } else if (Ex == E_Dynamic && !RemoveOK) {
        // [LLM-generated] Outside a loop, two-versioning skips the compare on
        // the tagged fast path, which turns a panic into a trap. Under
        // panic=unwind the check may not become a trap: narrow once
        // (rounded) and keep the software compare, as when two-versioning
        // does not pay.
        NarrowKeep(false);
        ++S.Kept;
        continue;
      } else if (Ex == E_Dynamic) {
        Value *Bytes = BytesAt(B);
        Value *Base = BaseAt(B);
        Value *Exact = NarrowAt(B, true, Bytes, Base);
        Function *TagF = Intrinsic::getOrInsertDeclaration(
            &M, Intrinsic::cheri_cap_tag_get);
        Value *Tag = B.CreateCall(TagF, {Exact});
        // M5.0 shape: branch on the tag first; only the untagged (inexact)
        // path keeps the software check and computes the rounded narrow:
        //   Pred: br tag, Join, Slow   Slow: rounded; br cond, Join, Panic
        //   Join: cap = phi [exact, Pred], [rounded, Slow]
        // R4 (D22): the capability is a PHI, not a select on the tag, so the
        // tag is tested once (R2/R3 lowered the select to a second branch).
        auto *Br = cast<CondBrInst>(Mk.Pred->getTerminator());
        BasicBlock *P = Mk.Panic->getParent();
        BasicBlock *Slow = BasicBlock::Create(F.getContext(), "cheri.slowcheck",
                                              &F, P);
        BasicBlock *Join = Mk.Ok;
        bool NeedJoin = !SingleTagTest || Mk.Ok->getSinglePredecessor() != Mk.Pred;
        if (SingleTagTest && NeedJoin) {
          Join = BasicBlock::Create(F.getContext(), "cheri.twoversion", &F,
                                    Mk.Ok);
          UncondBrInst::Create(Mk.Ok, Join);
          for (PHINode &PN : Mk.Ok->phis())
            PN.replaceIncomingBlockWith(Mk.Pred, Join);
        }
        Br->removeFromParent();
        Br->insertInto(Slow, Slow->end());
        if (Join != Mk.Ok)
          for (unsigned K = 0; K < 2; ++K)
            if (Br->getSuccessor(K) == Mk.Ok)
              Br->setSuccessor(K, Join);
        CondBrInst::Create(Tag, Join, Slow, Mk.Pred);
        for (PHINode &PN : P->phis())
          PN.replaceIncomingBlockWith(Mk.Pred, Slow);
        if (SingleTagTest) {
          if (Join == Mk.Ok)
            for (PHINode &PN : Mk.Ok->phis())
              PN.addIncoming(PN.getIncomingValueForBlock(Mk.Pred), Slow);
          Value *Rounded = NarrowAt(mk(Br), false, Bytes, Base);
          PHINode *Cap = PHINode::Create(Exact->getType(), 2, "cheri.cap",
                                         Join->begin());
          Cap->addIncoming(Exact, Mk.Pred);
          Cap->addIncoming(Rounded, Slow);
          rewriteGuards(OnEdge, Cap, Done);
          tagTraps(Mk, OnEdge);
        } else {
          Value *Rounded = NarrowAt(B, false, Bytes, Base);
          Value *Cap = B.CreateSelect(Tag, Exact, Rounded);
          rewriteGuards(OnEdge, Cap, Done);
          tagTraps(Mk, OnEdge);
          for (PHINode &PN : Mk.Ok->phis())
            PN.addIncoming(PN.getIncomingValueForBlock(Mk.Pred), Slow);
        }
        if (LI.getLoopFor(Mk.Pred))
          ++S.TwoVersionInLoop;
        ++S.TwoVersion;
      } else { // elide, Never: rounded narrow, keep the check
        NarrowKeep(false);
        ++S.Kept;
      }
    }
    SmallPtrSet<BasicBlock *, 4> Gone; // R4: split markers share a panic block
    for (BasicBlock *BB : DeadPanics)
      if (Gone.insert(BB).second && pred_empty(BB))
        DeleteDeadBlock(BB);
    // [LLM-generated] Now delete the compares whose branches were removed,
    // if nothing uses them any more.
    for (WeakTrackingVH &H : DeadConds)
      if (auto *CI = dyn_cast_if_present<Instruction>(H))
        if (CI->getParent() && CI->use_empty() &&
            isInstructionTriviallyDead(CI))
          RecursivelyDeleteTriviallyDeadInstructions(CI);
  }

  // Two-versioning an E_Dynamic site replaces the compare and its branch
  // with an exact narrow, a tag test and a branch, and keeps the compare on
  // the untagged path. That pays off when the narrow and the tag test run
  // less often than the check: the check is in a loop and both Base and Len
  // are invariant in it, so placeNarrows hoists the narrow (and the tag
  // test, whose operand is then invariant too) to the preheader. It also
  // pays off when one check guards several accesses, which then share the
  // one narrowed capability. A single access whose check runs as often as
  // the narrow would is cheaper left as the compare.
  static bool twoVersionPays(const Marker &Mk, LoopInfo &LI,
                             unsigned Guards) {
    if (Guards > 1)
      return true;
    for (Loop *L = LI.getLoopFor(Mk.Pred); L; L = L->getParentLoop())
      if (L->getLoopPreheader() && L->isLoopInvariant(Mk.Base) &&
          L->isLoopInvariant(Mk.Len))
        return true;
    return false;
  }

  static bool dominatesTerm(DominatorTree &DT, const Marker &Mk) {
    Instruction *T = Mk.Pred->getTerminator();
    for (Value *V : {Mk.Base, Mk.Len})
      if (auto *I = dyn_cast<Instruction>(V))
        if (!DT.dominates(I, T))
          return false;
    return true;
  }

  // R5 (trap->panic): the panic location of a marker, read from the
  // `&'static Location` argument of its panic call: { &str file, u32 line,
  // u32 col } (purecap: file cap at 0, len at 16, line at 32, col at 36).
  // The record is !{i32 MAGIC, i32 line, i32 col, i32 kind, [32 x i8] file
  // tail}; a runtime parses pc deltas up to a MAGIC word, then the record.
  MDNode *trapRecord(const Marker &Mk) {
    LLVMContext &Ctx = M.getContext();
    for (unsigned A = Mk.Panic->arg_size(); A-- > 0;) {
      auto *G = dyn_cast<GlobalVariable>(Mk.Panic->getArgOperand(A)->stripPointerCasts());
      if (!G || !G->hasDefinitiveInitializer() || !DL.isFatPointer(G->getType()))
        continue;
      auto *ST = dyn_cast<StructType>(G->getValueType());
      if (!ST || DL.getTypeAllocSize(ST) < 40)
        continue;
      Constant *Init = G->getInitializer();
      auto At = [&](uint64_t Off, Type *T) -> Constant * {
        return ConstantFoldLoadFromConst(Init, T, APInt(64, Off), DL);
      };
      auto *Line = dyn_cast_or_null<ConstantInt>(At(32, Type::getInt32Ty(Ctx)));
      auto *Col = dyn_cast_or_null<ConstantInt>(At(36, Type::getInt32Ty(Ctx)));
      auto *Len = dyn_cast_or_null<ConstantInt>(At(16, Type::getInt64Ty(Ctx)));
      if (!Line || !Col || !Len || Line->isZero())
        continue;
      std::string File;
      if (auto *CS = dyn_cast<ConstantStruct>(Init))
        if (auto *FG = dyn_cast<GlobalVariable>(CS->getOperand(0)->stripPointerCasts()))
          if (FG->hasDefinitiveInitializer())
            if (auto *CD = dyn_cast<ConstantDataSequential>(FG->getInitializer()))
              if (CD->isString())
                File = CD->getAsString().take_front(Len->getZExtValue()).str();
      if (File.size() > 31) // R6 (D47): always NUL-terminated
        File = File.substr(File.size() - 31);
      File.resize(32, '\0');
      Type *I32 = Type::getInt32Ty(Ctx);
      Metadata *Aux[] = {
          ConstantAsMetadata::get(ConstantInt::get(I32, 0x7ca9f00d)),
          ConstantAsMetadata::get(Line), ConstantAsMetadata::get(Col),
          ConstantAsMetadata::get(ConstantInt::get(
              I32, (Mk.Kind & memannot::CHKF_KindMask) |
                       // R6 (D45): log2 element size for the handler's message
                       (uint64_t(Mk.Esz && isPowerOf2_64(Mk.Esz) ? Log2_64(Mk.Esz) & 0xf : 0xf) << 8) |
                       (uint64_t(++TrapSeq) << 12))),
          ConstantAsMetadata::get(ConstantDataArray::getString(Ctx, File, false))};
      return MDNode::get(Ctx, {MDString::get(Ctx, "cheri_trap_map"),
                               MDNode::get(Ctx, Aux)});
    }
    return nullptr;
  }
  unsigned TrapSeq = 0;
  void tagTraps(const Marker &Mk, ArrayRef<GetElementPtrInst *> Gs) {
    if (!TrapMap || Gs.empty())
      return;
    MDNode *MD = trapRecord(Mk);
    if (!MD)
      return;
    SmallVector<Value *, 8> WL(Gs.begin(), Gs.end());
    SmallPtrSet<Value *, 16> Seen;
    while (!WL.empty()) {
      Value *V = WL.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      for (User *U : V->users()) {
        auto *I = dyn_cast<Instruction>(U);
        if (!I)
          continue;
        if (isa<GetElementPtrInst>(I) || isa<CastInst>(I)) {
          WL.push_back(I);
          continue;
        }
        if ((getLoadStorePointerOperand(I) == V || isa<AnyMemIntrinsic>(I)) &&
            !I->getMetadata(LLVMContext::MD_pcsections)) {
          I->setMetadata(LLVMContext::MD_pcsections, MD);
          ++S.TrapMapped;
        }
      }
    }
  }

  static void rewriteGuards(ArrayRef<GetElementPtrInst *> Gs, Value *Cap,
                            SmallPtrSetImpl<GetElementPtrInst *> &Done) {
    for (GetElementPtrInst *G : Gs) {
      G->setOperand(0, Cap);
      // The software check is gone: an out-of-range index is now caught by
      // the capability, so the GEP may leave the object.
      G->setNoWrapFlags(GEPNoWrapFlags::none());
      Done.insert(G);
    }
  }


  // [LLM-generated] Loop-carried slice pointer: the checked base B is a PHI
  // in the loop header, and the checked length Ln is a PHI with the same
  // incoming blocks, so on each incoming edge the pointer and the length
  // arrive together. Narrowing B itself runs every iteration. Instead,
  // narrow each incoming pointer to its own incoming length, once per edge
  // (the edge is outside the loop, or runs once per iteration but the
  // incoming is often already a claim narrowed to that length, in which
  // case nothing is added). Only rounded narrows: the length is dynamic.
  // Returns true when it handled the site.
  bool narrowLoopPhiIncomings(const Marker &Mk,
                              ArrayRef<GetElementPtrInst *> Gs,
                              DominatorTree &DT,
                              SmallPtrSetImpl<GetElementPtrInst *> &Done) {
    auto *BP = dyn_cast<PHINode>(Mk.Base);
    auto *LP = dyn_cast<PHINode>(Mk.Len);
    if (!BP || !LP || BP->getParent() != LP->getParent() ||
        BP->getNumIncomingValues() != LP->getNumIncomingValues() ||
        Mk.Esz == 0 || Gs.empty() || Mk.ParentBase)
      return false;
    for (GetElementPtrInst *G : Gs)
      if (G->getPointerOperand() != BP)
        return false;
    for (unsigned I = 0, N = BP->getNumIncomingValues(); I != N; ++I) {
      BasicBlock *PB = BP->getIncomingBlock(I);
      if (LP->getBasicBlockIndex(PB) < 0 || PB->getTerminator()->getNumSuccessors() != 1)
        return false;
      Value *L = LP->getIncomingValueForBlock(PB);
      if (auto *LI = dyn_cast<Instruction>(L))
        if (!(LI->getParent() == PB || DT.dominates(LI, PB->getTerminator())))
          return false;
    }
    for (unsigned I = 0, N = BP->getNumIncomingValues(); I != N; ++I) {
      BasicBlock *PB = BP->getIncomingBlock(I);
      Value *P = BP->getIncomingValue(I);
      Value *L = LP->getIncomingValueForBlock(PB);
      // Already narrowed to this length by a bounds set of L * esz.
      if (auto *II = dyn_cast<IntrinsicInst>(P))
        if (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
            II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact) {
          Value *BL = II->getArgOperand(1);
          if (BL == L && Mk.Esz == 1) {
            ++S.AlreadyExact;
            continue;
          }
          if (auto *Mul = dyn_cast<BinaryOperator>(BL))
            if (Mul->getOpcode() == Instruction::Mul && Mk.Esz != 1 &&
                ((Mul->getOperand(0) == L &&
                  match(Mul->getOperand(1),
                        PatternMatch::m_SpecificInt(Mk.Esz))) ||
                 (Mul->getOperand(1) == L &&
                  match(Mul->getOperand(0),
                        PatternMatch::m_SpecificInt(Mk.Esz)))))
              continue;
        }
      Builder &B = mk(PB->getTerminator());
      Value *Bytes = L;
      if (Mk.Esz != 1) {
        if (L->getType() != B.getInt64Ty())
          Bytes = B.CreateZExtOrTrunc(L, B.getInt64Ty());
        Bytes = B.CreateMul(Bytes, B.getInt64(Mk.Esz), "", true, true);
      } else if (L->getType() != B.getInt64Ty())
        Bytes = B.CreateZExtOrTrunc(L, B.getInt64Ty());
      Value *Nn = narrow(B, P, Bytes, false);
      BP->setIncomingValue(I, Nn);
    }
    for (GetElementPtrInst *G : Gs)
      Done.insert(G);
    ++S.Narrowed;
    return true;
  }

  void removeCheck(const Marker &Mk, SmallVectorImpl<BasicBlock *> &Dead,
                   SmallVectorImpl<WeakTrackingVH> &DeadConds) {
    auto *Br = cast<CondBrInst>(Mk.Pred->getTerminator());
    Value *C = Br->getCondition();
    BasicBlock *P = Mk.Panic->getParent();
    P->removePredecessor(Mk.Pred);
    UncondBrInst::Create(Mk.Ok, Br->getIterator());
    Br->eraseFromParent();
    // [LLM-generated] Do not delete the dead compare (or anything it uses)
    // here: a later marker can still hold it (its index, length or base), and
    // deleting it now left that marker with a dangling pointer. Queue it and
    // delete it, if still dead, once every marker has been processed.
    if (auto *CI = dyn_cast<Instruction>(C))
      DeadConds.push_back(CI);
    Dead.push_back(P);
  }

  // ---- claims -------------------------------------------------------------
  // [LLM-generated] RC-64: an unproven SAFETY claim whose pointer must keep its
  // provenance and bounds (the callee returns a pointer derived from it, or a C
  // string): trap unless Bytes == 0 or the capability is tagged and
  // [offset, offset + Bytes) lies within its length.
  void checkClaim(CallBase *C) {
    Value *P = C->getArgOperand(0);
    Type *IT = DL.getIndexType(P->getType());
    IRBuilder<> B(C);
    Value *Bytes = B.CreateZExtOrTrunc(C->getArgOperand(1), IT);
    Function *TagF =
        Intrinsic::getOrInsertDeclaration(&M, Intrinsic::cheri_cap_tag_get);
    Function *LenF = Intrinsic::getOrInsertDeclaration(
        &M, Intrinsic::cheri_cap_length_get, {IT});
    Function *OffF = Intrinsic::getOrInsertDeclaration(
        &M, Intrinsic::cheri_cap_offset_get, {IT});
    Value *Tag = B.CreateCall(TagF, {P});
    Value *Len = B.CreateCall(LenF, {P});
    Value *Off = B.CreateCall(OffF, {P});
    Value *InOff = B.CreateICmpULE(Off, Len);
    Value *Fits = B.CreateICmpULE(Bytes, B.CreateSub(Len, Off));
    Value *Ok = B.CreateOr(B.CreateICmpEQ(Bytes, ConstantInt::get(IT, 0)),
                           B.CreateAnd(Tag, B.CreateAnd(InOff, Fits)));
    Instruction *Then =
        SplitBlockAndInsertIfThen(B.CreateNot(Ok), C, /*Unreachable=*/true);
    IRBuilder<> TB(Then);
    TB.CreateIntrinsic(Intrinsic::trap, {});
  }

  // [LLM-generated] Returns true when a constant-size claim C = claim(P, Bytes)
  // is 100% observationally and speculatively equivalent to P without emitting
  // csetbounds:
  //   1. Every transitive use of C (through constant non-negative GEPs and
  //      same-size non-CheckOnly chained claims) is either a non-escaping
  //      LoadInst/StoreInst in C's basic block whose [Off, Off+Sz) lies within
  //      [0, Bytes), or an annotation-only intrinsic (mem.fact / assume /
  //      noalias.scope.decl). No pointer escapes and no dynamic indexing occurs.
  //   2. Unconditional accesses in C's basic block (with no intervening
  //      may-throw or call instruction between C and the access) cover both
  //      byte 0 (Off == 0) and byte Bytes-1 (Off + Sz == Bytes), so CHERI
  //      hardware directly checks tag(P) && base(P) <= addr(P) &&
  //      addr(P) + Bytes <= top(P) — identical trap behavior to csetbounds.
  // [LLM-generated] Returns true when use U is metadata/annotation-only
  // (assume, noalias.scope.decl, mem.fact, or a "mem.check" operand bundle)
  // and therefore never dereferences or escapes the pointer at runtime.
  static bool isAnnotationOnlyUse(const Use &U) {
    if (auto *II = dyn_cast<IntrinsicInst>(U.getUser())) {
      Intrinsic::ID ID = II->getIntrinsicID();
      if (ID == Intrinsic::assume ||
          ID == Intrinsic::experimental_noalias_scope_decl ||
          memannot::isMemFact(II))
        return true;
    }
    if (auto *CB = dyn_cast<CallBase>(U.getUser())) {
      if (U.getOperandNo() >= CB->arg_size()) {
        auto OB = CB->getOperandBundleForOperand(U.getOperandNo());
        if (OB.getTagName() == "mem.check")
          return true;
      }
    }
    return false;
  }

  // [LLM-generated] Returns true when a constant-size claim C = claim(P, Bytes)
  // is completely self-checked by hardware accesses in C's basic block:
  //   1. Every non-annotation use reachable from C (through constant-offset
  //      GEPs and nested non-CheckOnly sub-claims within [0, Lim)) is a
  //      LoadInst/StoreInst in C's basic block whose [Off, Off+Sz) lies within
  //      its enclosing claim's [0, Lim) (and thus [0, Bytes)). No pointer
  //      escapes and no dynamic indexing occurs.
  //   2. Unconditional accesses in C's basic block (with no intervening
  //      may-throw, may-diverge, or non-pure call between C and LastAccess)
  //      cover both byte 0 (Off == 0) and byte Bytes-1 (Off + Sz == Bytes),
  //      so CHERI hardware directly checks tag(P) && base(P) <= addr(P) &&
  //      addr(P) + Bytes <= top(P).
  // Any nested sub-claims reached are recorded in SubClaims and are likewise
  // soundly discharged because [SubOff, SubOff+SubBytes) <= [0, Bytes).
  bool isSelfCheckedLocalAccessClaim(
      CallBase *C, uint64_t Bytes,
      SmallVectorImpl<CallBase *> &SubClaims) {
    if (Bytes == 0 || Bytes > 4096)
      return false;
    BasicBlock *BB = C->getParent();
    struct Item { Value *V; int64_t Off; uint64_t Lim; };
    SmallVector<Item, 8> Work;
    SmallPtrSet<const Value *, 16> Visited;
    SmallVector<CallBase *, 8> FoundSubs;
    Work.push_back({C, 0, Bytes});
    Visited.insert(C);
    bool TouchesStart = false, TouchesEnd = false;
    Instruction *LastAccess = nullptr;

    while (!Work.empty()) {
      auto [V, Off, Lim] = Work.pop_back_val();
      for (Use &U : V->uses()) {
        if (isAnnotationOnlyUse(U))
          continue;
        User *Usr = U.getUser();
        if (auto *SubC = dyn_cast<CallBase>(Usr)) {
          if (memannot::isMemClaim(SubC) && SubC->getArgOperand(0) == V) {
            auto *SubBC = dyn_cast<ConstantInt>(SubC->getArgOperand(1));
            auto *SubFC = dyn_cast<ConstantInt>(SubC->getArgOperand(2));
            uint64_t SubF = SubFC ? SubFC->getZExtValue() : memannot::CF_Untrusted;
            if (SubBC && !(SubF & memannot::CF_CheckOnly)) {
              uint64_t SubB = SubBC->getZExtValue();
              if (SubB > 0 && Off >= 0 &&
                  static_cast<uint64_t>(Off) + SubB <= Lim) {
                FoundSubs.push_back(SubC);
                if (Visited.insert(SubC).second)
                  Work.push_back({SubC, Off, static_cast<uint64_t>(Off) + SubB});
                continue;
              }
            }
          }
          return false;
        }
        if (auto *GEP = dyn_cast<GetElementPtrInst>(Usr)) {
          if (GEP->getPointerOperand() != V)
            return false;
          APInt GOff(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
          if (!GEP->accumulateConstantOffset(DL, GOff))
            return false;
          int64_t NewOff = Off + GOff.getSExtValue();
          if (NewOff < 0 || static_cast<uint64_t>(NewOff) >= Lim)
            return false;
          if (Visited.insert(GEP).second)
            Work.push_back({GEP, NewOff, Lim});
          continue;
        }
        Type *Ty = nullptr;
        Instruction *MemI = nullptr;
        if (auto *LI = dyn_cast<LoadInst>(Usr)) {
          if (LI->getPointerOperand() != V || LI->getParent() != BB)
            return false;
          Ty = LI->getType();
          MemI = LI;
        } else if (auto *SI = dyn_cast<StoreInst>(Usr)) {
          if (SI->getPointerOperand() != V || SI->getValueOperand() == V ||
              SI->getParent() != BB)
            return false;
          Ty = SI->getValueOperand()->getType();
          MemI = SI;
        } else {
          return false;
        }
        if (!Ty->isSized() || DL.getTypeStoreSize(Ty).isScalable())
          return false;
        uint64_t Sz = DL.getTypeStoreSize(Ty).getFixedValue();
        if (Sz == 0 || Off < 0 || static_cast<uint64_t>(Off) + Sz > Lim)
          return false;
        if (Off == 0)
          TouchesStart = true;
        if (static_cast<uint64_t>(Off) + Sz == Bytes)
          TouchesEnd = true;
        if (!LastAccess || LastAccess->comesBefore(MemI))
          LastAccess = MemI;
      }
    }
    if (!TouchesStart || !TouchesEnd || !LastAccess)
      return false;
    // Ensure no intervening call/may-throw instruction between C and LastAccess
    // could exit before the hardware-checked accesses run. Pure non-exiting
    // scalar intrinsics (e.g. bswap, fshl) cannot throw, diverge, or access
    // memory.
    for (Instruction *I = C->getNextNode(); I && I != LastAccess;
         I = I->getNextNode()) {
      if (I->mayThrow())
        return false;
      if (auto *CB = dyn_cast<CallBase>(I)) {
        if (memannot::isMemClaim(CB) || memannot::isMemFact(CB))
          continue;
        if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
          Intrinsic::ID ID = II->getIntrinsicID();
          if (ID == Intrinsic::assume ||
              ID == Intrinsic::experimental_noalias_scope_decl)
            continue;
          if (II->doesNotThrow() && II->willReturn() &&
              II->doesNotAccessMemory())
            continue;
        }
        return false;
      }
    }
    SubClaims.append(FoundSubs.begin(), FoundSubs.end());
    return true;
  }

  // [LLM-generated] Returns true when every non-annotation use reachable from
  // V (through constant-offset GEPs and non-CheckOnly sub-claims) is a
  // LoadInst/StoreInst statically confined to [0, Bytes) (and within any
  // nested sub-claim's own [SubOff, SubOff+SubBytes)). No pointer escapes, no
  // calls/returns/ptrtoint, and no dynamic indexing.
  bool isStaticallyConfinedAccessRoot(Value *Root, uint64_t Bytes) {
    if (Bytes == 0 || Bytes > 4096)
      return false;
    struct Item { Value *V; int64_t Off; uint64_t Lim; };
    SmallVector<Item, 8> Work;
    SmallPtrSet<const Value *, 16> Visited;
    Work.push_back({Root, 0, Bytes});
    Visited.insert(Root);
    while (!Work.empty()) {
      auto [V, Off, Lim] = Work.pop_back_val();
      for (Use &U : V->uses()) {
        if (isAnnotationOnlyUse(U))
          continue;
        User *Usr = U.getUser();
        if (auto *SubC = dyn_cast<CallBase>(Usr)) {
          if (memannot::isMemClaim(SubC) && SubC->getArgOperand(0) == V) {
            auto *SubBC = dyn_cast<ConstantInt>(SubC->getArgOperand(1));
            auto *SubFC = dyn_cast<ConstantInt>(SubC->getArgOperand(2));
            uint64_t SubF = SubFC ? SubFC->getZExtValue() : memannot::CF_Untrusted;
            if (SubBC && !(SubF & memannot::CF_CheckOnly)) {
              uint64_t SubB = SubBC->getZExtValue();
              if (SubB > 0 && Off >= 0 &&
                  static_cast<uint64_t>(Off) + SubB <= Lim) {
                if (Visited.insert(SubC).second)
                  Work.push_back({SubC, Off, static_cast<uint64_t>(Off) + SubB});
                continue;
              }
            }
          }
          return false;
        }
        if (auto *GEP = dyn_cast<GetElementPtrInst>(Usr)) {
          if (GEP->getPointerOperand() != V)
            return false;
          APInt GOff(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
          if (!GEP->accumulateConstantOffset(DL, GOff))
            return false;
          int64_t NewOff = Off + GOff.getSExtValue();
          if (NewOff < 0 || static_cast<uint64_t>(NewOff) >= Lim)
            return false;
          if (Visited.insert(GEP).second)
            Work.push_back({GEP, NewOff, Lim});
          continue;
        }
        Type *Ty = nullptr;
        if (auto *LI = dyn_cast<LoadInst>(Usr)) {
          if (LI->getPointerOperand() != V)
            return false;
          Ty = LI->getType();
        } else if (auto *SI = dyn_cast<StoreInst>(Usr)) {
          if (SI->getPointerOperand() != V || SI->getValueOperand() == V)
            return false;
          Ty = SI->getValueOperand()->getType();
        } else {
          return false;
        }
        if (!Ty->isSized() || DL.getTypeStoreSize(Ty).isScalable())
          return false;
        uint64_t Sz = DL.getTypeStoreSize(Ty).getFixedValue();
        if (Sz == 0 || Off < 0 || static_cast<uint64_t>(Off) + Sz > Lim)
          return false;
      }
    }
    return true;
  }

  // [LLM-generated] Returns true when constant-size claim C = claim(P, Bytes)
  // is a statically confined sub-slice [BaseOff, BaseOff+Bytes) of a parent
  // capability that remains narrowed to [0, ParentBytes) (either a kept claim
  // in KeptSet or an existing cheri.cap.bounds.set intrinsic). Because Parent
  // is narrowed, tag(Parent) already enforces [0, ParentBytes) >= [BaseOff,
  // BaseOff+Bytes), and static confinement ensures C cannot access outside
  // [0, Bytes) or escape. If matched via a kept claim, returns it in OutParent
  // so the caller pins it from later discharge.
  bool isConfinedSubClaimOfNarrowedParent(
      CallBase *C, uint64_t Bytes,
      const SmallPtrSetImpl<CallBase *> &KeptSet,
      CallBase *&OutParent) {
    OutParent = nullptr;
    if (Bytes == 0 || Bytes > 4096)
      return false;
    // Walk P backward through constant-offset GEPs and non-CheckOnly claims.
    Value *Cur = C->getArgOperand(0);
    int64_t BaseOff = 0;
    SmallPtrSet<const Value *, 16> Seen;
    Seen.insert(C);
    bool FoundParent = false;
    for (unsigned Depth = 0; Depth < 16 && Cur; ++Depth) {
      if (!Seen.insert(Cur).second)
        break;
      if (auto *ParentC = dyn_cast<CallBase>(Cur)) {
        if (KeptSet.count(ParentC)) {
          if (auto *PBC = dyn_cast<ConstantInt>(ParentC->getArgOperand(1))) {
            uint64_t PBytes = PBC->getZExtValue();
            if (BaseOff >= 0 &&
                static_cast<uint64_t>(BaseOff) + Bytes <= PBytes) {
              OutParent = ParentC;
              FoundParent = true;
              break;
            }
          }
        }
        if (auto *II = dyn_cast<IntrinsicInst>(ParentC)) {
          if (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
              II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact) {
            if (auto *PBC = dyn_cast<ConstantInt>(II->getArgOperand(1))) {
              uint64_t PBytes = PBC->getZExtValue();
              if (BaseOff >= 0 &&
                  static_cast<uint64_t>(BaseOff) + Bytes <= PBytes) {
                FoundParent = true;
                break;
              }
            }
          }
        }
        if (memannot::isMemClaim(ParentC)) {
          auto *FC = dyn_cast<ConstantInt>(ParentC->getArgOperand(2));
          uint64_t F = FC ? FC->getZExtValue() : memannot::CF_Untrusted;
          if (!(F & memannot::CF_CheckOnly)) {
            Cur = ParentC->getArgOperand(0);
            continue;
          }
        }
        break;
      }
      if (auto *GEP = dyn_cast<GetElementPtrInst>(Cur)) {
        APInt GOff(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
        if (!GEP->accumulateConstantOffset(DL, GOff))
          break;
        BaseOff += GOff.getSExtValue();
        Cur = GEP->getPointerOperand();
        continue;
      }
      break;
    }
    if (!FoundParent)
      return false;
    return isStaticallyConfinedAccessRoot(C, Bytes);
  }

  // [LLM-generated] Returns true when Value V is already narrowed to Len
  // (walking through same-length non-CheckOnly claims to a kept claim in
  // KeptSet or an existing cheri.cap.bounds.set intrinsic). If backed by a
  // kept claim, records it in Pinned.
  bool isValueNarrowedToLen(
      Value *V, Value *Len,
      const SmallPtrSetImpl<CallBase *> &KeptSet,
      SmallVectorImpl<CallBase *> &Pinned) {
    SmallPtrSet<const Value *, 8> Seen;
    for (unsigned Depth = 0; Depth < 8 && V; ++Depth) {
      if (!Seen.insert(V).second)
        return false;
      if (auto *CB = dyn_cast<CallBase>(V)) {
        if (KeptSet.count(CB) && CB->getArgOperand(1) == Len) {
          Pinned.push_back(CB);
          return true;
        }
        if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
          if ((II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
               II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact) &&
              II->getArgOperand(1) == Len)
            return true;
        }
        if (memannot::isMemClaim(CB) && CB->getArgOperand(1) == Len) {
          auto *FC = dyn_cast<ConstantInt>(CB->getArgOperand(2));
          uint64_t F = FC ? FC->getZExtValue() : memannot::CF_Untrusted;
          if (!(F & memannot::CF_CheckOnly)) {
            V = CB->getArgOperand(0);
            continue;
          }
        }
      }
      break;
    }
    return false;
  }

  // [LLM-generated] Returns true when a shrinking loop-carried suffix claim
  // C = claim(GEP(Phi, +K), LenNext) (in a single- or multi-block loop) is
  // soundly covered by Phi's already-narrowed entry capability:
  //   - C (through a single-use chain of same-length claims) feeds the
  //     backedge of a 2-incoming PHINode Phi whose header dominates C, and any
  //     other use of Tail is an exit PHINode whose every non-annotation use is
  //     a kept (undischarged) claim re-narrowing base to addr.
  //   - Phi's entry value Init is already narrowed to LenInit.
  //   - LenNext = LenPhi - K where LenPhi = phi [LenInit, EntryBB],
  //     [LenNext, BackBB], and K > 0 is constant.
  //   - Every use of Phi is one of:
  //       (a) StepGEP = GEP(Phi, +K),
  //       (b) an annotation-only use (assume / noalias / mem.fact / mem.check),
  //       (c) a constant-size claim on Phi with Bytes <= K that is either in
  //           DischargedLocal or in KeptSet (re-narrows base to addr), or
  //       (d) a direct constant-offset load/store (through constant-offset
  //           GEPs) with [Off, Off+Sz) <= [0, K).
  bool isDischargedLoopSuffixClaim(
      CallBase *C,
      const SmallPtrSetImpl<CallBase *> &DischargedLocal,
      const SmallPtrSetImpl<CallBase *> &KeptSet,
      SmallVectorImpl<CallBase *> &Pinned,
      DominatorTree &DT) {
    Value *LenNext = C->getArgOperand(1);
    // Walk single-use chain of same-length claims to the tail feeding the PHI.
    CallBase *Tail = C;
    while (Tail->hasOneUse()) {
      auto *NextC = dyn_cast<CallBase>(*Tail->user_begin());
      if (!NextC || !memannot::isMemClaim(NextC) ||
          NextC->getArgOperand(0) != Tail ||
          NextC->getArgOperand(1) != LenNext)
        break;
      auto *FC = dyn_cast<ConstantInt>(NextC->getArgOperand(2));
      if (!FC || (FC->getZExtValue() & memannot::CF_CheckOnly))
        return false;
      Tail = NextC;
    }

    // Find the head of C's chain (walking back through same-length claims) to
    // get StepGEP = GEP(Phi, +K).
    CallBase *Head = C;
    while (auto *PrevC = dyn_cast<CallBase>(Head->getArgOperand(0))) {
      if (!memannot::isMemClaim(PrevC) || PrevC->getArgOperand(1) != LenNext)
        break;
      Head = PrevC;
    }
    auto *StepGEP = dyn_cast<GetElementPtrInst>(Head->getArgOperand(0));
    if (!StepGEP)
      return false;
    auto *Phi = dyn_cast<PHINode>(StepGEP->getPointerOperand());
    if (!Phi || Phi->getNumIncomingValues() != 2)
      return false;
    BasicBlock *HeaderBB = Phi->getParent();
    if (!DT.dominates(HeaderBB, C->getParent()) ||
        !DT.dominates(HeaderBB, StepGEP->getParent()))
      return false;

    APInt StepOff(DL.getIndexSizeInBits(StepGEP->getPointerAddressSpace()), 0);
    if (!StepGEP->accumulateConstantOffset(DL, StepOff))
      return false;
    int64_t K = StepOff.getSExtValue();
    if (K <= 0)
      return false;

    // Identify Phi's backedge incoming value == Tail and verify any other user
    // of Tail is an exit PHI whose non-annotation uses are all kept claims.
    int BackIdx = -1;
    for (unsigned I = 0; I < 2; ++I) {
      if (Phi->getIncomingValue(I) == Tail) {
        BackIdx = static_cast<int>(I);
        break;
      }
    }
    if (BackIdx < 0)
      return false;
    int EntryIdx = 1 - BackIdx;
    BasicBlock *BackBB = Phi->getIncomingBlock(BackIdx);
    BasicBlock *EntryBB = Phi->getIncomingBlock(EntryIdx);
    Value *Init = Phi->getIncomingValue(EntryIdx);

    SmallVector<CallBase *, 4> LocalPinned;
    for (Use &U : Tail->uses()) {
      if (isAnnotationOnlyUse(U))
        continue;
      User *Usr = U.getUser();
      if (Usr == Phi)
        continue;
      // Optional exit PHI: every non-annotation use must be a kept claim
      // re-narrowing base to addr before any post-loop dereference.
      auto *ExitPhi = dyn_cast<PHINode>(Usr);
      if (!ExitPhi)
        return false;
      for (Use &EU : ExitPhi->uses()) {
        if (isAnnotationOnlyUse(EU))
          continue;
        auto *EC = dyn_cast<CallBase>(EU.getUser());
        if (!EC || !KeptSet.count(EC) || EC->getArgOperand(0) != ExitPhi)
          return false;
        LocalPinned.push_back(EC);
      }
    }

    // Verify LenNext = add LenPhi, -K where LenPhi = phi [LenInit, EntryBB],
    // [LenNext, BackBB].
    auto *SubInst = dyn_cast<BinaryOperator>(LenNext);
    if (!SubInst || SubInst->getOpcode() != Instruction::Add)
      return false;
    PHINode *LenPhi = nullptr;
    ConstantInt *StepC = nullptr;
    if ((LenPhi = dyn_cast<PHINode>(SubInst->getOperand(0))))
      StepC = dyn_cast<ConstantInt>(SubInst->getOperand(1));
    else if ((LenPhi = dyn_cast<PHINode>(SubInst->getOperand(1))))
      StepC = dyn_cast<ConstantInt>(SubInst->getOperand(0));
    if (!LenPhi || !StepC || LenPhi->getParent() != HeaderBB ||
        LenPhi->getNumIncomingValues() != 2 || StepC->getSExtValue() != -K)
      return false;
    if (LenPhi->getBasicBlockIndex(BackBB) < 0 ||
        LenPhi->getIncomingValueForBlock(BackBB) != LenNext)
      return false;
    if (LenPhi->getBasicBlockIndex(EntryBB) < 0)
      return false;
    Value *LenInit = LenPhi->getIncomingValueForBlock(EntryBB);

    // Verify Init is already narrowed to LenInit.
    if (!isValueNarrowedToLen(Init, LenInit, KeptSet, LocalPinned))
      return false;

    // Verify every use of Phi is StepGEP, annotation-only, a constant-size
    // claim with Bytes <= K (discharged local or kept), or a direct
    // constant-offset load/store within [0, K).
    for (Use &U : Phi->uses()) {
      if (isAnnotationOnlyUse(U))
        continue;
      User *Usr = U.getUser();
      if (Usr == StepGEP)
        continue;
      if (auto *UC = dyn_cast<CallBase>(Usr)) {
        if (memannot::isMemClaim(UC) && UC->getArgOperand(0) == Phi) {
          auto *BC = dyn_cast<ConstantInt>(UC->getArgOperand(1));
          if (BC && BC->getZExtValue() <= static_cast<uint64_t>(K)) {
            if (DischargedLocal.count(UC))
              continue;
            if (KeptSet.count(UC)) {
              LocalPinned.push_back(UC);
              continue;
            }
          }
        }
        return false;
      }
      // Direct constant-offset load/store on Phi or GEP(Phi, +Off) in [0, K).
      if (auto *LI = dyn_cast<LoadInst>(Usr)) {
        Type *Ty = LI->getType();
        if (LI->getPointerOperand() == Phi && Ty->isSized() &&
            !DL.getTypeStoreSize(Ty).isScalable()) {
          uint64_t Sz = DL.getTypeStoreSize(Ty).getFixedValue();
          if (Sz > 0 && Sz <= static_cast<uint64_t>(K))
            continue;
        }
        return false;
      }
      if (auto *SI = dyn_cast<StoreInst>(Usr)) {
        Type *Ty = SI->getValueOperand()->getType();
        if (SI->getPointerOperand() == Phi && SI->getValueOperand() != Phi &&
            Ty->isSized() && !DL.getTypeStoreSize(Ty).isScalable()) {
          uint64_t Sz = DL.getTypeStoreSize(Ty).getFixedValue();
          if (Sz > 0 && Sz <= static_cast<uint64_t>(K))
            continue;
        }
        return false;
      }
      if (auto *GEP = dyn_cast<GetElementPtrInst>(Usr)) {
        if (GEP->getPointerOperand() == Phi) {
          APInt GOff(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
          if (GEP->accumulateConstantOffset(DL, GOff)) {
            int64_t Off = GOff.getSExtValue();
            if (Off >= 0 && static_cast<uint64_t>(Off) < static_cast<uint64_t>(K) &&
                isStaticallyConfinedAccessRoot(GEP, static_cast<uint64_t>(K) - Off))
              continue;
          }
        }
        return false;
      }
      return false;
    }
    Pinned.append(LocalPinned.begin(), LocalPinned.end());
    DischargedSuffixLen[Phi] = LenPhi;
    DischargedSuffixLen[Tail] = LenNext;
    DischargedSuffixLen[C] = LenNext;
    return true;
  }

  void runClaims(Function &F) {
    SmallVector<CallBase *, 8> Claims;
    for (Instruction &I : instructions(F))
      if (memannot::isMemClaim(&I))
        Claims.push_back(cast<CallBase>(&I));
    bool Discharge = cheriSkipNarrowEnabled() && cheriContractDischargeEnabled();
    SmallVector<CallBase *, 8> ToNarrow;
    SmallPtrSet<CallBase *, 8> DischargedLocal;
    for (CallBase *C : Claims) {
      ++S.Claims;
      Value *P = C->getArgOperand(0);
      auto *FlagsC = dyn_cast<ConstantInt>(C->getArgOperand(2));
      uint64_t Flags = FlagsC ? FlagsC->getZExtValue() : memannot::CF_Untrusted;
      uint64_t Kind = Flags & memannot::CF_KindMask;
      if (!(Flags & memannot::CF_Untrusted) || !DL.isFatPointer(P->getType()))
        continue; // trusted or not a capability: identity (stripped later)
      if (Flags & memannot::CF_CheckOnly) {
        checkClaim(C); // RC-64: checked, not narrowed (stripped later)
        continue;
      }
      if (DischargedLocal.count(C)) {
        ++S.ClaimProof;
        continue;
      }
      // [LLM-generated] A proved slice/object parameter claim may be
      // discharged only when every caller is statically known to already pass
      // a capability bounded to that exact extent.
      if (Discharge && Kind == memannot::CK_Param) {
        if (auto *Arg = dyn_cast<Argument>(P)) {
          if (isProvedSpanParamAlreadyBounded(*Arg, DL)) {
            ++S.ClaimProof;
            continue;
          }
        }
      }
      if (Discharge && Kind != memannot::CK_Param) {
        if (Flags & memannot::CF_Verified) {
          ++S.ClaimVerified;
          continue;
        }
        SmallPtrSet<const Value *, 16> Seen;
        Seen.insert(C);
        // An allocation-bounded base only proves the claim when the claim
        // covers the whole bounds of that base. A subslice claim (&buf[..4]
        // of an 8-byte array, &a[..4] of an 8-byte array parameter, or a
        // 4-byte claim on a pointer already bounded to 8 bytes) is strictly
        // smaller than the base's bounds, so it must still narrow the
        // capability to the slice, even though the base itself is
        // allocation-bounded.
        if (allocBounded(P, Seen, 0) && claimCoversFullBaseBounds(C)) {
          ++S.ClaimProof;
          continue;
        }
      }
      // [LLM-generated] Non-escaping constant-size claim (any kind, including
      // inlined CK_Param) whose uses are all same-block constant-offset
      // loads/stores covering [0, Bytes): hardware directly checks the bounds.
      if (Discharge && !(Kind == memannot::CK_Param && isa<Argument>(P))) {
        if (auto *BC = dyn_cast<ConstantInt>(C->getArgOperand(1))) {
          SmallVector<CallBase *, 4> SubClaims;
          if (isSelfCheckedLocalAccessClaim(C, BC->getZExtValue(), SubClaims)) {
            DischargedLocal.insert(C);
            for (CallBase *Sub : SubClaims)
              DischargedLocal.insert(Sub);
            ++S.ClaimProof;
            continue;
          }
        }
      }
      ToNarrow.push_back(C);
    }
    // Filter out any nested sub-claims that were discharged after being pushed
    // earlier in the loop.
    if (Discharge && !DischargedLocal.empty()) {
      SmallVector<CallBase *, 8> Filtered;
      Filtered.reserve(ToNarrow.size());
      for (CallBase *C : ToNarrow) {
        if (DischargedLocal.count(C)) {
          ++S.ClaimProof;
          continue;
        }
        Filtered.push_back(C);
      }
      ToNarrow = std::move(Filtered);
    }
    // [LLM-generated] Second pass: discharge statically confined sub-claims
    // of a kept (undischarged) narrowed parent, and shrinking loop-carried
    // suffix claims whose parent PHI is already narrowed on entry.
    if (Discharge && !ToNarrow.empty()) {
      SmallPtrSet<CallBase *, 16> KeptSet(ToNarrow.begin(), ToNarrow.end());
      SmallPtrSet<CallBase *, 16> PinnedParents;
      SmallVector<CallBase *, 8> Kept;
      Kept.reserve(ToNarrow.size());
      for (CallBase *C : ToNarrow) {
        Value *P = C->getArgOperand(0);
        auto *FlagsC = dyn_cast<ConstantInt>(C->getArgOperand(2));
        uint64_t Flags = FlagsC ? FlagsC->getZExtValue() : memannot::CF_Untrusted;
        uint64_t Kind = Flags & memannot::CF_KindMask;
        if (!PinnedParents.count(C) &&
            !(Kind == memannot::CK_Param && isa<Argument>(P))) {
          if (auto *BC = dyn_cast<ConstantInt>(C->getArgOperand(1))) {
            CallBase *ParentC = nullptr;
            if (isConfinedSubClaimOfNarrowedParent(C, BC->getZExtValue(),
                                                   KeptSet, ParentC)) {
              if (ParentC)
                PinnedParents.insert(ParentC);
              KeptSet.erase(C);
              DischargedLocal.insert(C);
              ++S.ClaimProof;
              continue;
            }
          }
        }
        Kept.push_back(C);
      }
      ToNarrow = std::move(Kept);

      // Third pass: shrinking loop-carried suffix claims.
      DominatorTree DT(F);
      SmallVector<CallBase *, 8> FinalKept;
      FinalKept.reserve(ToNarrow.size());
      for (CallBase *C : ToNarrow) {
        auto *FlagsC = dyn_cast<ConstantInt>(C->getArgOperand(2));
        uint64_t Flags = FlagsC ? FlagsC->getZExtValue() : memannot::CF_Untrusted;
        uint64_t Kind = Flags & memannot::CF_KindMask;
        SmallVector<CallBase *, 4> Pinned;
        if (!PinnedParents.count(C) && Kind != memannot::CK_Param &&
            isDischargedLoopSuffixClaim(C, DischargedLocal, KeptSet, Pinned, DT)) {
          for (CallBase *PC : Pinned)
            PinnedParents.insert(PC);
          KeptSet.erase(C);
          ++S.ClaimProof;
          continue;
        }
        FinalKept.push_back(C);
      }
      ToNarrow = std::move(FinalKept);
    }
    SmallPtrSet<CallBase *, 8> DoneC;
    if (ClaimCoalesce)
      coalesceClaims(ToNarrow, DoneC);
    for (CallBase *C : ToNarrow) {
      if (DoneC.count(C))
        continue;
      Value *P = C->getArgOperand(0);
      Builder &B = mk(C);
      Value *Bytes = C->getArgOperand(1);
      if (Bytes->getType() != B.getInt64Ty())
        Bytes = B.CreateZExtOrTrunc(Bytes, B.getInt64Ty());
      NarrowTag = claimTag(C);
      Value *N = narrow(B, P, Bytes, false);
      if (N != P)
        ClaimOrig[C] = P;
      // The claim stays (its operand becomes the narrow) so the census and
      // stripAnnotations treat it as before; strip replaces it with N.
      C->setArgOperand(0, N);
      ++S.ClaimNarrowed;
    }
  }

  // R3 (D20): claims of constant size on one base (constant offsets) in the
  // same block with the same flags share narrows:
  //  * claims whose result is only used as the address of loads/stores that
  //    fit in the claimed bytes ("access-only", e.g. a fully unrolled store
  //    loop) and whose ranges form one contiguous extent share one narrow of
  //    the union: such an access is in bounds of either capability, so the
  //    wider bounds are not observable (no capability escapes);
  //  * any other claims share a narrow only with identical (offset, bytes)
  //    claims, so a capability that escapes keeps exactly its claimed bounds
  //    (tests/ui/cheri/qemu/export-entry-bounds.rs: a 32 B and a 64 B claim on
  //    one base must not both become 64 B).
  bool accessOnly(CallBase *C, uint64_t Bytes) {
    for (User *U : C->users()) {
      Type *Ty = nullptr;
      if (auto *LI = dyn_cast<LoadInst>(U))
        Ty = LI->getType();
      else if (auto *SI = dyn_cast<StoreInst>(U)) {
        if (SI->getValueOperand() == C)
          return false;
        Ty = SI->getValueOperand()->getType();
      } else
        return false;
      if (!Ty->isSized() || DL.getTypeStoreSize(Ty).isScalable() ||
          DL.getTypeStoreSize(Ty).getFixedValue() > Bytes)
        return false;
    }
    return true;
  }

  struct CItem { CallBase *C; int64_t Off; uint64_t Bytes; };

  // One narrow of [Lo, Hi) of Base before the first of Items; each claim
  // becomes an offset into it.
  void shareNarrow(Value *Base, ArrayRef<CItem> Items, int64_t Lo, int64_t Hi,
                   SmallPtrSetImpl<CallBase *> &DoneC) {
    CallBase *First = Items.front().C;
    for (const CItem &It : Items)
      if (It.C->comesBefore(First))
        First = It.C;
    if (auto *BI = dyn_cast<Instruction>(Base))
      if (BI->getParent() == First->getParent() && !BI->comesBefore(First))
        return;
    Builder &B = mk(First);
    NarrowTag = claimTag(First);
    Value *Start = Lo ? B.CreateGEP(B.getInt8Ty(), Base, B.getInt64(Lo)) : Base;
    Value *N = narrow(B, Start, B.getInt64(Hi - Lo), false);
    for (const CItem &It : Items) {
      Builder &CB = mk(It.C);
      Value *P = It.Off == Lo ? N
                              : CB.CreateGEP(CB.getInt8Ty(), N,
                                             CB.getInt64(It.Off - Lo));
      ClaimOrig[It.C] = It.C->getArgOperand(0);
      It.C->setArgOperand(0, P);
      DoneC.insert(It.C);
      ++S.ClaimNarrowed;
      ++S.ClaimCoalesced;
    }
    ++S.CoalesceGroups;
  }

  void coalesceClaims(ArrayRef<CallBase *> Cs, SmallPtrSetImpl<CallBase *> &DoneC) {
    MapVector<std::tuple<BasicBlock *, Value *, uint64_t>, SmallVector<CItem, 4>> G;
    for (CallBase *C : Cs) {
      auto *BC = dyn_cast<ConstantInt>(C->getArgOperand(1));
      auto *FC = dyn_cast<ConstantInt>(C->getArgOperand(2));
      if (!BC || !FC || BC->isZero() || BC->getValue().getActiveBits() > 32)
        continue;
      int64_t Off = 0;
      Value *Base = GetPointerBaseWithConstantOffset(C->getArgOperand(0), Off, DL);
      if (!Base || !DL.isFatPointer(Base->getType()))
        continue;
      G[{C->getParent(), Base, FC->getZExtValue()}].push_back(
          {C, Off, BC->getZExtValue()});
    }
    for (auto &[Key, Items] : G) {
      if (Items.size() < 2)
        continue;
      Value *Base = std::get<1>(Key);
      SmallVector<CItem, 4> Acc;
      MapVector<std::pair<int64_t, uint64_t>, SmallVector<CItem, 2>> Same;
      for (const CItem &It : Items) {
        if (accessOnly(It.C, It.Bytes))
          Acc.push_back(It);
        else
          Same[{It.Off, It.Bytes}].push_back(It);
      }
      if (Acc.size() >= 2) {
        SmallVector<CItem, 4> Sorted(Acc);
        llvm::sort(Sorted,
                   [](const CItem &A, const CItem &B) { return A.Off < B.Off; });
        int64_t Lo = Sorted.front().Off, Hi = Lo;
        bool Contig = true;
        for (const CItem &It : Sorted) {
          if (It.Off > Hi) {
            Contig = false;
            break;
          }
          Hi = std::max<int64_t>(Hi, It.Off + (int64_t)It.Bytes);
        }
        if (Contig && Hi - Lo <= (1 << 20))
          shareNarrow(Base, Acc, Lo, Hi, DoneC);
        else
          for (const CItem &It : Acc)
            Same[{It.Off, It.Bytes}].push_back(It);
      } else {
        for (const CItem &It : Acc)
          Same[{It.Off, It.Bytes}].push_back(It);
      }
      for (auto &[R, Its] : Same)
        if (Its.size() >= 2)
          shareNarrow(Base, Its, R.first, R.first + (int64_t)R.second, DoneC);
    }
  }


  // [LLM-generated] Bytes of the checked range (len * element size).
  Value *candBytes(Builder &B, LoopCand &C) {
    if (C.CB)
      return B.getInt64(*C.CB);
    Value *L = C.Len;
    return C.Esz == 1 ? L
                      : B.CreateMul(L, ConstantInt::get(L->getType(), C.Esz),
                                    "", /*NUW=*/true, /*NSW=*/true);
  }

  static bool definedOutside(Value *V, Loop *L) {
    auto *I = dyn_cast<Instruction>(V);
    return !I || !L->contains(I->getParent());
  }

  // [LLM-generated] Fallback: no loop versioning. Narrow once with a rounded
  // narrow placed before the loop (in the outermost preheader where base and
  // length are available and invariant), or at the guard if there is none,
  // and keep the software compare. The narrow is skipped only when proved
  // unnecessary (already exact bounds, or the skip rule's alloc_inbounds
  // proof).
  void loopFallback(LoopCand &C, DominatorTree &DT, LoopInfo &LI) {
    ++S.LoopFallback;
    if (alreadyExactCand(C)) {
      ++S.AlreadyExact;
      return;
    }
    if (Skip && hasAllocInbounds(C.Base)) {
      ++S.Skipped;
      return;
    }
    Instruction *At = nullptr;
    for (Loop *L = LI.getLoopFor(C.Pred); L; L = L->getParentLoop()) {
      BasicBlock *PH = L->getLoopPreheader();
      if (!PH || !L->isLoopInvariant(C.Base) || !L->isLoopInvariant(C.Len))
        continue;
      if (!definedOutside(C.Base, L) || !definedOutside(C.Len, L))
        continue;
      At = PH->getTerminator();
    }
    SmallVector<GetElementPtrInst *, 2> Guards;
    for (GetElementPtrInst *G : C.Guards)
      if (G && G->getParent())
        Guards.push_back(G);
    if (Guards.empty())
      return;
    if (!At)
      At = Guards.front();
    Builder &B = mk(At);
    Value *N = narrow(B, C.Base, candBytes(B, C), false);
    for (GetElementPtrInst *G : Guards)
      G->setOperand(0, N);
    ++S.Narrowed;
  }

  bool alreadyExactCand(LoopCand &C) {
    Marker Mk{nullptr, C.Base, C.Len, C.Esz, 0, 0};
    return alreadyExactBounds(Mk);
  }

  // [LLM-generated] Delete the software check of a candidate in the fast
  // copy: the branch goes to the success block unconditionally.
  static void dropCandCheck(BasicBlock *Pred, BasicBlock *Ok) {
    auto *Br = dyn_cast<CondBrInst>(Pred->getTerminator());
    if (!Br || (Br->getSuccessor(0) != Ok && Br->getSuccessor(1) != Ok))
      return;
    BasicBlock *Other =
        Br->getSuccessor(0) == Ok ? Br->getSuccessor(1) : Br->getSuccessor(0);
    if (Other == Ok)
      return;
    Other->removePredecessor(Pred);
    UncondBrInst::Create(Ok, Br->getIterator());
    Br->eraseFromParent();
  }

  void versionLoops(Function &F) {
    DominatorTree DT(F);
    LoopInfo LI(DT);
    SmallVector<LoopCand, 8> Cands = std::move(LoopCands);
    for (LoopCand &C : Cands)
    LoopCands.clear();

    // Target loop of each candidate: the outermost loop around it in which
    // base and length are invariant.
    auto TargetOf = [&](LoopCand &C) -> Loop * {
      Loop *Best = nullptr;
      for (Loop *L = LI.getLoopFor(C.Pred); L; L = L->getParentLoop())
        if (L->isLoopInvariant(C.Base) && L->isLoopInvariant(C.Len))
          Best = L;
      return Best;
    };

    // Outermost targets first, so that cloning an outer loop can record the
    // copies of candidates of inner loops.
    SmallVector<Loop *, 4> Targets;
    for (LoopCand &C : Cands)
      if (Loop *T = TargetOf(C))
        if (!is_contained(Targets, T))
          Targets.push_back(T);
    llvm::stable_sort(Targets, [](Loop *A, Loop *B) {
      return A->getLoopDepth() < B->getLoopDepth();
    });

    SmallPtrSet<Loop *, 4> Versioned;
    for (Loop *T : Targets) {
      // Loops containing T may have been cloned; T itself is never cloned by
      // an inner loop's versioning, but its preheader may change.
      bool OK = true;
      simplifyLoop(T, &DT, &LI, nullptr, nullptr, nullptr, false);
      if (!T->isLoopSimplifyForm() || !T->getLoopPreheader())
        OK = false;
      unsigned Size = 0;
      for (BasicBlock *BB : T->blocks())
        Size += BB->size();
      if (Size > LoopVersionLimit)
        OK = false;
      // Every candidate in T must be one of T's own (invariant) candidates
      // whose guards are all inside T and whose check has the plain shape.
      SmallVector<unsigned, 4> Mine;
      if (OK)
        for (unsigned I = 0; I < Cands.size(); ++I) {
          LoopCand &C = Cands[I];
          if (!C.Live || !C.Pred->getParent() || !T->contains(C.Pred))
            continue;
          if (TargetOf(C) != T || !T->contains(C.Ok)) {
            OK = false;
            break;
          }
          auto *Br = dyn_cast<CondBrInst>(C.Pred->getTerminator());
          if (!Br || C.Pred == C.Ok ||
              (Br->getSuccessor(0) != C.Ok && Br->getSuccessor(1) != C.Ok)) {
            OK = false;
            break;
          }
          bool GuardsIn = !C.Guards.empty();
          for (GetElementPtrInst *G : C.Guards)
            if (!G || !G->getParent() || !T->contains(G->getParent()) ||
                G->getPointerOperand() != C.Base)
              GuardsIn = false;
          if (!GuardsIn || !definedOutside(C.Base, T) ||
              !definedOutside(C.Len, T)) {
            OK = false;
            break;
          }
          Mine.push_back(I);
        }
      if (!OK || Mine.empty())
        continue;
      formLCSSARecursively(*T, DT, &LI, nullptr);
      versionOneLoop(T, Mine, Cands, DT, LI);
    }

    DT.recalculate(F);
    LI.releaseMemory();
    LI.analyze(DT);
    for (LoopCand &C : Cands)
      if (C.Live && C.Pred->getParent())
        loopFallback(C, DT, LI);
    LoopCands.clear();
    // [LLM-generated] The narrows made above are already placed before the
    // loop; do not leave them for the next function's placeNarrows.
    Created.clear();
  }

  void versionOneLoop(Loop *T, ArrayRef<unsigned> Mine,
                      SmallVectorImpl<LoopCand> &Cands, DominatorTree &DT,
                      LoopInfo &LI) {
    Function &F = *T->getHeader()->getParent();
    BasicBlock *PH = T->getLoopPreheader();
    // Split the preheader: the first part becomes the check block.
    BasicBlock *SlowPH = SplitBlock(PH, PH->getTerminator(), &DT, &LI);
    BasicBlock *CheckBB = PH;
    CheckBB->setName("cheri.loop.check");
    SlowPH->setName(T->getHeader()->getName() + ".slow.ph");

    // Exact narrows, tag tests and rounded narrows, once before the loop.
    Function *TagF = Intrinsic::getOrInsertDeclaration(
        &M, Intrinsic::cheri_cap_tag_get);
    Value *AllTags = nullptr;
    DenseMap<std::pair<Value *, Value *>, std::pair<Value *, Value *>> Caps;
    SmallVector<std::pair<Value *, Value *>, 4> PerCand; // exact, rounded
    for (unsigned I : Mine) {
      LoopCand &C = Cands[I];
      Builder &B = mk(CheckBB->getTerminator());
      Value *Bytes = candBytes(B, C);
      auto Key = std::make_pair(C.Base, Bytes);
      auto It = Caps.find(Key);
      Value *Exact, *Rounded;
      if (It != Caps.end()) {
        Exact = It->second.first;
        Rounded = It->second.second;
      } else {
        Exact = narrow(B, C.Base, Bytes, true);
        auto *TC = cast<Instruction>(B.CreateCall(TagF, {Exact}));
        Rounded = narrow(B, C.Base, Bytes, false);
        Value *Tag = TC;
        AllTags = AllTags ? B.CreateAnd(AllTags, Tag) : Tag;
        Caps[Key] = {Exact, Rounded};
      }
      PerCand.push_back({Exact, Rounded});
    }

    // Clone the loop (slow copy keeps the original checks).
    SmallVector<BasicBlock *, 8> ClonedBlocks;
    ValueToValueMapTy VMap;
    Loop *Fast = cloneLoopWithPreheader(SlowPH, CheckBB, T, VMap,
                                        ".cheri.fast", &LI, &DT, ClonedBlocks);
    remapInstructionsInBlocks(ClonedBlocks, VMap);
    BasicBlock *FastPH = cast<BasicBlock>(VMap[SlowPH]);

    // Exit PHIs: add the incoming from the cloned loop.
    SmallVector<BasicBlock *, 4> Exits;
    T->getExitBlocks(Exits);
    SmallPtrSet<BasicBlock *, 4> SeenE;
    for (BasicBlock *E : Exits) {
      if (!SeenE.insert(E).second)
        continue;
      for (PHINode &PN : E->phis()) {
        unsigned N = PN.getNumIncomingValues();
        for (unsigned K = 0; K < N; ++K) {
          BasicBlock *IB = PN.getIncomingBlock(K);
          if (!T->contains(IB))
            continue;
          Value *V = PN.getIncomingValue(K);
          if (Value *NV = VMap.lookup(V))
            V = NV;
          PN.addIncoming(V, cast<BasicBlock>(VMap[IB]));
        }
      }
    }

    // Branch once on the combined tag: fast copy when every exact narrow
    // kept the tag.
    Instruction *Term = CheckBB->getTerminator();
    CondBrInst::Create(AllTags, FastPH, SlowPH, Term->getIterator());
    Term->eraseFromParent();

    auto MapBB = [&](BasicBlock *BB) {
      return cast<BasicBlock>(VMap[BB]);
    };
    for (unsigned J = 0; J < Mine.size(); ++J) {
      LoopCand &C = Cands[Mine[J]];
      Value *Exact = PerCand[J].first, *Rounded = PerCand[J].second;
      // Slow copy (original): rounded narrow, check kept.
      for (GetElementPtrInst *G : C.Guards)
        G->setOperand(0, Rounded);
      // Fast copy: exact narrow, check deleted.
      BasicBlock *FPred = MapBB(C.Pred), *FOk = MapBB(C.Ok);
      for (GetElementPtrInst *G : C.Guards) {
        auto *FG = cast<GetElementPtrInst>(VMap[G]);
        FG->setOperand(0, Exact);
        FG->setNoWrapFlags(GEPNoWrapFlags::none());
      }
      dropCandCheck(FPred, FOk);
      C.Live = false;
      ++S.LoopVersionChecks;
    }
    // Candidates of inner loops were cloned: keep both copies pending.
    for (LoopCand &C : Cands) {
      if (!C.Live || is_contained(Mine, (unsigned)(&C - Cands.data())))
        continue;
      if (!T->contains(C.Pred))
        continue;
      LoopCand NC = C;
      NC.Pred = MapBB(C.Pred);
      NC.Ok = MapBB(C.Ok);
      for (GetElementPtrInst *&G : NC.Guards)
        G = cast<GetElementPtrInst>(VMap[G]);
      Cands.push_back(std::move(NC));
    }
    // Dead panic blocks in the fast copy.
    SmallVector<BasicBlock *, 4> Dead;
    for (BasicBlock *BB : ClonedBlocks)
      if (BB != FastPH && pred_empty(BB) && BB != &F.getEntryBlock())
        Dead.push_back(BB);
    for (BasicBlock *BB : Dead)
      DeleteDeadBlock(BB);
    ++S.LoopVersioned;
    (void)Fast;
  }

  // Place this pass's own narrows the way the generic passes placed M5.0's
  // early narrows: hoist loop-invariant ones to the preheader (csetbounds
  // does not trap, so this is safe) and reuse a dominating identical one.
  void placeNarrows(Function &F) {
    if (Created.empty())
      return;
    DominatorTree DT(F);
    LoopInfo LI(DT);
    // [LLM-generated] A constant exact narrow of a pointer defined in a
    // dominating block is loop-invariant back to that definition. Moving it
    // there runs it once where the (field) pointer is formed instead of at
    // every entry to an inner loop. Only when the length is always
    // representable, so executing it on paths that did not reach the
    // original site cannot trap on representability.
    for (WeakTrackingVH &H : Created) {
      auto *CI = dyn_cast_if_present<CallInst>(H);
      if (!CI || !CI->getParent() ||
          CI->getIntrinsicID() != Intrinsic::cheri_cap_bounds_set_exact)
        continue;
      auto *Def = dyn_cast<Instruction>(CI->getArgOperand(0));
      auto Len = constBytesOf(CI->getArgOperand(1));
      if (!Def || !Len || Def->getParent() == CI->getParent() ||
          Def->isTerminator() || isa<PHINode>(Def) || !DT.dominates(Def, CI))
        continue;
      unsigned AddrBits = DL.getIndexSizeInBits(
          CI->getType()->getPointerAddressSpace());
      if (constExactness(AddrBits, *Len,
                         Def->getPointerAlignment(DL).value()) != E_Always)
        continue;
      CI->moveAfter(Def);
      ++S.OriginNarrow;
    }
    DT.recalculate(F);
    LI.releaseMemory();
    LI.analyze(DT);
    for (WeakTrackingVH &H : Created) {
      auto *I = dyn_cast_if_present<Instruction>(H);
      if (!I || !I->getParent())
        continue; // [LLM-generated] deleted since it was created
      while (Loop *L = LI.getLoopFor(I->getParent())) {
        BasicBlock *PH = L->getLoopPreheader();
        if (!PH || !L->hasLoopInvariantOperands(I))
          break;
        I->moveBefore(PH->getTerminator()->getIterator());
        ++S.Hoisted;
      }
    }
    SmallPtrSet<Instruction *, 32> Mine;
    for (WeakTrackingVH &H : Created)
      if (auto *I = dyn_cast_if_present<Instruction>(H))
        Mine.insert(I);
    DenseMap<std::pair<Value *, std::pair<Value *, Value *>>,
             SmallVector<CallInst *, 2>> Seen;
    SmallVector<Instruction *, 8> Dead;
    DT.recalculate(F);
    ReversePostOrderTraversal<Function *> RPOT(&F);
    // R4: identical integer arithmetic this pass made (len * esz) first, so
    // the narrows that use it compare equal below.
    DenseMap<std::tuple<unsigned, Value *, Value *>, SmallVector<Instruction *, 2>> SeenBO;
    for (BasicBlock *BB : RPOT)
      for (Instruction &I : *BB) {
        auto *BO = dyn_cast<BinaryOperator>(&I);
        if (!BO || !Mine.count(BO))
          continue;
        auto &Bucket = SeenBO[{BO->getOpcode(), BO->getOperand(0), BO->getOperand(1)}];
        bool Replaced = false;
        for (Instruction *P : Bucket)
          if (DT.dominates(P, BO)) {
            BO->replaceAllUsesWith(P);
            Dead.push_back(BO);
            Replaced = true;
            break;
          }
        if (!Replaced)
          Bucket.push_back(BO);
      }
    for (BasicBlock *BB : RPOT)
      for (Instruction &I : *BB) {
        auto *CI = dyn_cast<CallInst>(&I);
        if (!CI || !Mine.count(CI) || CI->arg_size() != 2)
          continue;
        auto &Bucket = Seen[{CI->getCalledOperand(),
                             {CI->getArgOperand(0), CI->getArgOperand(1)}}];
        bool Replaced = false;
        for (CallInst *P : Bucket)
          if (DT.dominates(P, CI)) {
            CI->replaceAllUsesWith(P);
            Dead.push_back(CI);
            ++S.CSEd;
            Replaced = true;
            break;
          }
        if (!Replaced)
          Bucket.push_back(CI);
      }
    for (Instruction *I : Dead)
      I->eraseFromParent();
    Created.clear();
  }

  // [LLM-generated] RC-58: count the inferred checks whose pair has an
  // allocation strength (or a field pair) and a constant limit by whether
  // [base, base + limit * esz) is exactly representable (constExactness:
  // the one copy of the rule). Census only; on the markers as given.
  void censusInferred(Function &F) {
    const DataLayout &DL = M.getDataLayout();
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      auto OB = CB->getOperandBundle(memannot::TagCheck);
      if (!OB || OB->Inputs.size() < 5)
        continue;
      auto *K = dyn_cast<ConstantInt>(OB->Inputs[4].get());
      auto *LC = dyn_cast<ConstantInt>(OB->Inputs[1].get());
      auto *EC = dyn_cast<ConstantInt>(OB->Inputs[2].get());
      if (!K || !LC || !EC || !memannot::isInferredCheckKind(K->getZExtValue()))
        continue;
      uint64_t Str = (K->getZExtValue() & memannot::CHKF_StrengthMask) >>
                     memannot::CHKF_StrengthShift;
      if (Str != memannot::IS_AllocBytes && Str != memannot::IS_ElemCount &&
          Str != memannot::IS_ConstN && Str != memannot::IS_FieldPair)
        continue;
      Value *B = OB->Inputs[0].get();
      unsigned AddrBits =
          DL.getIndexSizeInBits(B->getType()->getPointerAddressSpace());
      ++(constExactness(AddrBits, LC->getZExtValue() * EC->getZExtValue(),
                        B->getPointerAlignment(DL).value()) == E_Always
             ? S.InfAllocExact
             : S.InfAllocInexact);
    }
  }

  void collectFacts(Function &F) {
    for (Instruction &I : instructions(F))
      if (auto *II = dyn_cast<IntrinsicInst>(&I))
        if (II->getIntrinsicID() == Intrinsic::mem_fact)
          for (unsigned B = 0, E = II->getNumOperandBundles(); B != E; ++B) {
            OperandBundleUse OBU = II->getOperandBundleAt(B);
            if (OBU.getTagName() == memannot::TagAllocInbounds &&
                !OBU.Inputs.empty())
              Facts.insert(OBU.Inputs[0]->stripPointerCasts());
          }
    // [LLM-generated] our C inference pass (cheri-infer-alloc-const)
    // records a proved access as !mem.alloc_inbounds on the load or store
    // itself. Read it like a rustc "mem.alloc_inbounds" fact on the accessed
    // pointer, so proved C accesses take part in the same discharge logic.
    for (Instruction &I : instructions(F))
      if (I.getMetadata(memannot::TagAllocInbounds)) {
        if (auto *LI = dyn_cast<LoadInst>(&I))
          Facts.insert(LI->getPointerOperand()->stripPointerCasts());
        else if (auto *SI = dyn_cast<StoreInst>(&I))
          Facts.insert(SI->getPointerOperand()->stripPointerCasts());
      }
  }

  void run() {
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      Facts.clear();
      ClaimOrig.clear();
      DischargedSuffixLen.clear();
      censusInferred(F);
      dropInferredGuards(F);
      collectFacts(F);
      // R3: claims first, so a check narrow of a claimed value to the same
      // bytes sees the claim's narrow and is not repeated (k5_sub_index).
      NarrowTag = "cheri.contract_narrow";
      if (ClaimNarrow)
        runClaims(F);
      NarrowTag = "cheri.access_narrow";
      if (Pol != P_Off)
        runChecks(F);
      NarrowTag = "cheri.inferred_narrow";
      elidePaired(F);
      narrowInferred(F);
      InfGuardsBySite.clear();
      NarrowTag = nullptr;
      placeNarrows(F);
      if (!LoopCands.empty()) {
        NarrowTag = "cheri.access_narrow";
        versionLoops(F);
        NarrowTag = nullptr;
      }
    }
    if (!StatsOut.empty() && (S.Markers || S.Claims || S.InfNarrowed || S.InfSkipped ||
                              S.ElideSound || S.InfAllocExact ||
                              S.InfAllocInexact)) {
      std::error_code EC;
      raw_fd_ostream OS(StatsOut, EC, sys::fs::OF_Append | sys::fs::OF_Text);
      if (!EC)
        OS << "cheri-bounds-lowering: " << M.getModuleIdentifier()
           << " policy=" << Pol << " skip=" << Skip << " markers=" << S.Markers
           << " merged=" << S.Merged << " raw=" << S.Raw
           << " borrow=" << S.Borrow << " unlinked=" << S.Unlinked
           << " guards=" << S.Guards << " narrowed=" << S.Narrowed
           << " skipped=" << S.Skipped << " removed=" << S.Removed
           << " twoversion=" << S.TwoVersion
           << " twoversion_loop=" << S.TwoVersionInLoop
           << " loop_versioned=" << S.LoopVersioned
           << " loop_version_checks=" << S.LoopVersionChecks
           << " loop_fallback=" << S.LoopFallback
           << " split=" << S.SplitMarkers << " adopted=" << S.Adopted << " borrow_deref=" << S.BorrowDeref << " noedge=" << S.NoEdge
           << " kept=" << S.Kept << " hoisted=" << S.Hoisted
           << " csed=" << S.CSEd << " already=" << S.AlreadyNarrow
           << " uncovered=" << S.Uncovered << " relinked=" << S.Relinked
           << " relink_markers=" << S.RelinkGuards
           << " parent_first=" << S.ParentFirst
           << " recovered=" << S.Recovered
           << " recovered_markers=" << S.RecoveredMarkers
           << " trap_mapped=" << S.TrapMapped
           << " narrow_tag_checks=" << NarrowTagChecks
           << " narrow_tag_const_skipped=" << NarrowTagSkippedConst
           << " narrow_tag_hoisted=" << NarrowTagHoisted
           << " narrow_tag_lazy=" << NarrowTagLazy
           << " narrow_tag_mapped=" << NarrowTagMapped << " claims=" << S.Claims
           << " claim_narrowed=" << S.ClaimNarrowed
           << " claim_verified=" << S.ClaimVerified
           << " claim_proof=" << S.ClaimProof
           << " claim_coalesced=" << S.ClaimCoalesced
           << " coalesce_groups=" << S.CoalesceGroups
           << " inferred_kept=" << S.Inferred;
      if (InferNarrow)
        OS << " inferred_narrowed=" << S.InfNarrowed
           << " inferred_exact=" << S.InfExact
           << " inferred_clamped=" << S.InfClamped
           << " inferred_guards=" << S.InfGuards
           << " inferred_skipped=" << S.InfSkipped
           << " inferred_diff_bytes=" << S.InfDiffBytes
           << " inferred_shift_clamp=" << S.InfShiftClamp;
      if (S.ElideSound)
        OS << " elide_sound=" << S.ElideSound
           << " elide_removed=" << S.ElideRemoved
           << " elide_hoisted=" << S.ElideHoisted
           << " elide_not_trap=" << S.ElideNotTrap
           << " elide_no_cmp=" << S.ElideNoCmp
           << " elide_no_guard=" << S.ElideNoGuard
           << " elide_inexact=" << S.ElideInexact
           << " elide_chained=" << S.ElideChained;
      if (S.InfAllocExact || S.InfAllocInexact) // [LLM-generated] RC-58
        OS << " inferred_alloc_exact=" << S.InfAllocExact
           << " inferred_alloc_inexact=" << S.InfAllocInexact;
      OS << "\n";
    }
  }
};

Policy readPolicy(Module &M) {
  StringRef P = PolicyOpt;
  if (P.empty())
    if (auto *MD = dyn_cast_or_null<MDString>(M.getModuleFlag("cheri.bounds-policy")))
      P = MD->getString();
  if (P == "narrow")
    return P_Narrow;
  if (P == "elide" || P == "default")
    return P_Default;
  if (P == "ub")
    return P_UB;
  if (P == "drop")
    return P_Drop;
  return P_Off;
}
} // namespace

// [LLM-generated] lower the remaining "mem.span" signature facts
// through the existing llvm.mem.claim path. cheri-infer-alloc-const already
// turns an st=assumed constant-size parameter span into an entry CK_Param
// claim and an st=assumed allocator return span into CK_Ret claims. Here,
// just before the claims are lowered:
//  - an st=assumed parameter span whose length is an argument (n=aK, n=bK,
//    len=aK[+C], n=aK+C) or an end-pointer argument (rng=aK, n=eK) becomes an
//    entry CK_Param claim of that many bytes (CK_Param is never discharged);
//  - an st=assumed return span of a defined function becomes a CK_Ret claim
//    before each return, and of a declaration a CK_Ret claim after each call;
//  - an st=proved span adds nothing: the proof discharges the obligation, so
//    no redundant software narrow or check is inserted (the capability's
//    hardware bounds still enforce safety).
// Only capabilities (fat pointers) are claimed. Span attributes stay as they
// are, as after the existing inference-emitted claims.
namespace {
struct SpanLen {
  enum Kind : uint8_t { L_Const, L_Arg, L_ArgAdd, L_End } K = L_Const;
  uint64_t C = 0;    ///< constant bytes, or bytes added to the argument
  unsigned Idx = 0;  ///< argument index
  uint64_t Mul = 1;  ///< element size for a count argument
};

static std::optional<SpanLen> spanLenOfExpr(const memannot::SpanExpr &E,
                                            bool Bytes, uint64_t Esz) {
  using memannot::SpanExpr;
  SpanLen L;
  uint64_t Scale = Bytes ? 1 : std::max<uint64_t>(Esz, 1);
  if (E.O == SpanExpr::E_Const) {
    L.K = SpanLen::L_Const;
    L.C = E.K * Scale;
    return L;
  }
  if (E.O == SpanExpr::E_Arg) {
    L.K = SpanLen::L_Arg;
    L.Idx = E.K;
    L.Mul = Scale;
    return L;
  }
  if (E.O == SpanExpr::E_Add && E.Kids.size() == 2) {
    const SpanExpr *A = &E.Kids[0], *C = &E.Kids[1];
    if (A->O != SpanExpr::E_Arg)
      std::swap(A, C);
    if (A->O != SpanExpr::E_Arg || C->O != SpanExpr::E_Const)
      return std::nullopt;
    L.K = SpanLen::L_ArgAdd;
    L.Idx = A->K;
    L.Mul = Scale;
    L.C = C->K * Scale;
    return L;
  }
  if (E.O == SpanExpr::E_Mul && E.Kids.size() == 2) {
    const SpanExpr *A = &E.Kids[0], *C = &E.Kids[1];
    if (A->O != SpanExpr::E_Arg)
      std::swap(A, C);
    if (A->O != SpanExpr::E_Arg || C->O != SpanExpr::E_Const)
      return std::nullopt;
    L.K = SpanLen::L_Arg;
    L.Idx = A->K;
    L.Mul = Scale * C->K;
    return L;
  }
  return std::nullopt;
}

// The byte length of an st=assumed "mem.span" value, if it has one this
// lowering can express from the arguments. std::nullopt: not assumed, or a
// form not handled here (C strings, field expressions, ...).
static std::optional<SpanLen> assumedSpanLen(StringRef V) {
  using namespace memannot;
  if (auto SF = parseSpan(V)) {
    if (SF->Status != FS_Assumed)
      return std::nullopt;
    SpanLen L;
    switch (SF->Extent) {
    case SpanFact::EK_Const:
      L.K = SpanLen::L_Const;
      L.C = SF->N * SF->ElemSize;
      return L;
    case SpanFact::EK_Arg:
      L.K = SpanLen::L_Arg;
      L.Idx = SF->N;
      L.Mul = SF->ElemSize;
      return L;
    case SpanFact::EK_Bytes:
      L.K = SpanLen::L_Arg;
      L.Idx = SF->N;
      L.Mul = 1;
      return L;
    case SpanFact::EK_End:
      L.K = SpanLen::L_End;
      L.Idx = SF->N;
      return L;
    default:
      return std::nullopt;
    }
  }
  auto Rs = parseSpanRels(V);
  if (!Rs)
    return std::nullopt;
  for (const SpanRel &R : *Rs) {
    if (R.Status != FS_Assumed)
      continue;
    if (R.F == SpanRel::RF_Len) {
      if (auto L = spanLenOfExpr(R.Len, R.Bytes, R.ElemSize))
        return L;
    } else if (R.F == SpanRel::RF_Range &&
               R.End.K == SpanPtrExpr::P_Arg && !R.End.Plus) {
      SpanLen L;
      L.K = SpanLen::L_End;
      L.Idx = R.End.A;
      return L;
    }
  }
  return std::nullopt;
}

static bool isAssumedSpan(const AttributeSet &AS) {
  Attribute A = AS.getAttribute(memannot::SpanAttr);
  return A.isValid() && A.isStringAttribute() &&
         assumedSpanLen(A.getValueAsString()).has_value();
}

// i64 byte count of L at insertion point B; Self is the claimed pointer (for
// an end-pointer length). Null if an argument is missing or not of the
// expected type.
static Value *spanLenBytes(IRBuilder<> &B, const SpanLen &L,
                           function_ref<Value *(unsigned)> GetArg,
                           Value *Self) {
  Type *I64 = B.getInt64Ty();
  auto ArgInt = [&](unsigned I) -> Value * {
    Value *A = GetArg(I);
    if (!A || !A->getType()->isIntegerTy())
      return nullptr;
    return A->getType() == I64 ? A : B.CreateZExtOrTrunc(A, I64);
  };
  switch (L.K) {
  case SpanLen::L_Const:
    return ConstantInt::get(I64, L.C);
  case SpanLen::L_Arg:
  case SpanLen::L_ArgAdd: {
    Value *A = ArgInt(L.Idx);
    if (!A)
      return nullptr;
    if (L.Mul != 1)
      A = B.CreateMul(A, ConstantInt::get(I64, L.Mul));
    if (L.K == SpanLen::L_ArgAdd)
      A = B.CreateAdd(A, ConstantInt::get(I64, L.C));
    return A;
  }
  case SpanLen::L_End: {
    Value *E = GetArg(L.Idx);
    if (!E || !E->getType()->isPointerTy() ||
        E->getType() != Self->getType())
      return nullptr;
    const DataLayout &DL = B.GetInsertBlock()->getModule()->getDataLayout();
    Value *EI = B.CreatePtrToInt(E, DL.getIntPtrType(E->getType()));
    Value *SI = B.CreatePtrToInt(Self, DL.getIntPtrType(Self->getType()));
    Value *D = B.CreateSub(EI, SI);
    return D->getType() == I64 ? D : B.CreateZExtOrTrunc(D, I64);
  }
  }
  return nullptr;
}

// [LLM-generated] Init-only placeholder spans. When a pointer parameter has
// no span yet, cheri-infer-init records the constant bytes read through it
// before any write as "n=c1,esz=<hi>,...,init=...,st=assumed,org=infer".
// That prefix is a minimum the caller must supply initialized, not
// necessarily the extent: a NUL-terminated string walk (sqlite3_stricmp)
// reads on past it. Narrowing the parameter to that prefix then traps on a
// later byte. The placeholder stays on the parameter, so initialization
// lowering still sees its init= requirement; it is just not materialized as
// a spatial claim when the body may access past the prefix.
static bool isInitPlaceholderSpan(StringRef V) {
  auto SF = memannot::parseSpan(V);
  return SF && SF->Extent == memannot::SpanFact::EK_Const &&
         SF->Init != memannot::SpanFact::IK_None &&
         SF->Origin == memannot::FO_Infer &&
         SF->Status == memannot::FS_Assumed;
}

// Constant byte offset of Ptr relative to Base, walking constant GEPs and
// pointer casts. std::nullopt if Ptr is not Base plus a constant offset.
static std::optional<int64_t> constOffsetFrom(const Value *Ptr,
                                             const Value *Base,
                                             const DataLayout &DL) {
  const Value *V = Ptr;
  int64_t Off = 0;
  for (unsigned D = 0; D < 32; ++D) {
    V = V->stripPointerCasts();
    if (V == Base)
      return Off;
    auto *G = dyn_cast<GEPOperator>(V);
    if (!G)
      return std::nullopt;
    APInt O(64, 0);
    if (!G->accumulateConstantOffset(DL, O))
      return std::nullopt;
    Off += O.getSExtValue();
    V = G->getPointerOperand();
  }
  return std::nullopt;
}

// [LLM-generated] True if some use of the pointer V, which is Root plus the
// constant byte offset Off, may read or write outside [0, Bytes) of Root.
// Accesses at non-constant offsets (variable indices, loop phis) count as
// possibly outside, and so do pointers passed to a callee, stored where the
// loaded copy cannot be followed, or returned: the capability keeps whatever
// bounds it was given, so a later user can read past the prefix. Derived
// pointers are followed through constant GEPs, casts, phis and selects whose
// inputs are all constant offsets, and through loads of a copy stored in an
// alloca or a global.
static bool mayAccessOutsideFrom(const Value *V, const Value *Root, int64_t Off,
                                 uint64_t Bytes, const DataLayout &DL,
                                 SmallPtrSetImpl<const Value *> &Seen,
                                 unsigned Depth) {
  if (Depth > 16)
    return true;
  if (!Seen.insert(V).second)
    return false;
  auto RangeOutside = [&](int64_t Lo, uint64_t Sz) {
    return Lo < 0 || (uint64_t)Lo + Sz > Bytes;
  };
  auto PtrOff = [&](const Value *Ptr) -> std::optional<int64_t> {
    auto O = constOffsetFrom(Ptr, V, DL);
    if (!O && Ptr->stripPointerCasts() != V)
      return std::nullopt;
    return Off + O.value_or(0);
  };
  for (const Use &U : V->uses()) {
    const User *Us = U.getUser();
    if (isa<BitCastInst, AddrSpaceCastInst>(Us) ||
        isa<BitCastOperator, AddrSpaceCastOperator>(Us)) {
      if (mayAccessOutsideFrom(Us, Root, Off, Bytes, DL, Seen, Depth))
        return true;
      continue;
    }
    if (const auto *G = dyn_cast<GEPOperator>(Us);
        G && G->getPointerOperand() == V) {
      APInt O(64, 0);
      if (!G->accumulateConstantOffset(DL, O))
        return true; // variable index
      if (mayAccessOutsideFrom(G, Root, Off + O.getSExtValue(), Bytes, DL, Seen,
                               Depth))
        return true;
      continue;
    }
    if (isa<PHINode, SelectInst>(Us)) {
      // Follow the merge only when every incoming pointer is Root plus the
      // same constant offset; otherwise the offset is not constant.
      const auto *PN = dyn_cast<PHINode>(Us);
      SmallVector<const Value *, 4> Ins;
      if (PN)
        for (const Value *In : PN->incoming_values())
          Ins.push_back(In);
      else {
        Ins.push_back(cast<SelectInst>(Us)->getTrueValue());
        Ins.push_back(cast<SelectInst>(Us)->getFalseValue());
      }
      for (const Value *In : Ins) {
        if (In == Us)
          continue;
        auto IO = constOffsetFrom(In, Root, DL);
        if (!IO || *IO != Off)
          return true;
      }
      if (mayAccessOutsideFrom(Us, Root, Off, Bytes, DL, Seen, Depth))
        return true;
      continue;
    }
    if (const auto *LI = dyn_cast<LoadInst>(Us)) {
      if (LI->getPointerOperand()->stripPointerCasts() != V &&
          constOffsetFrom(LI->getPointerOperand(), V, DL) == std::nullopt)
        return true;
      auto PO = PtrOff(LI->getPointerOperand());
      Type *T = LI->getType();
      if (!PO || !T->isSized() || T->isScalableTy())
        return true;
      if (RangeOutside(*PO, DL.getTypeStoreSize(T).getFixedValue()))
        return true;
      continue;
    }
    if (const auto *SI = dyn_cast<StoreInst>(Us)) {
      if (SI->getValueOperand()->stripPointerCasts() == V ||
          constOffsetFrom(SI->getValueOperand(), V, DL)) {
        // The pointer is stored. Follow loads of the slot when it is a
        // local alloca or a global that is only stored to here.
        const Value *Dst = SI->getPointerOperand()->stripPointerCasts();
        if (!isa<AllocaInst, GlobalVariable>(Dst))
          continue;
        for (const User *DU : Dst->users()) {
          if (const auto *DLI = dyn_cast<LoadInst>(DU)) {
            if (mayAccessOutsideFrom(DLI, Root, Off, Bytes, DL, Seen, Depth + 1))
              return true;
            continue;
          }
          if (const auto *DSI = dyn_cast<StoreInst>(DU))
            if (DSI->getPointerOperand()->stripPointerCasts() == Dst)
              continue;
          if (isa<BitCastInst, AddrSpaceCastInst, GEPOperator>(DU)) {
            for (const User *GU : DU->users())
              if (!isa<LoadInst, StoreInst>(GU))
                return true;
            continue;
          }
          if (isa<LifetimeIntrinsic>(DU))
            continue;
          return true;
        }
        continue;
      }
      auto PO = PtrOff(SI->getPointerOperand());
      Type *T = SI->getValueOperand()->getType();
      if (!PO || !T->isSized() || T->isScalableTy())
        return true;
      if (RangeOutside(*PO, DL.getTypeStoreSize(T).getFixedValue()))
        return true;
      continue;
    }
    if (const auto *CB = dyn_cast<CallBase>(Us)) {
      if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB))
        continue;
      Intrinsic::ID ID = CB->getIntrinsicID();
      if (ID == Intrinsic::cheri_cap_perms_and ||
          ID == Intrinsic::cheri_cap_bounds_set ||
          ID == Intrinsic::cheri_cap_bounds_set_exact ||
          ID == Intrinsic::mem_claim || memannot::isMemClaim(CB)) {
        if (mayAccessOutsideFrom(CB, Root, Off, Bytes, DL, Seen, Depth))
          return true;
        continue;
      }
      if (const auto *MI = dyn_cast<MemIntrinsic>(CB)) {
        auto *Len = dyn_cast<ConstantInt>(MI->getLength());
        if (!Len)
          return true;
        if (MI->getDest() == V ||
            constOffsetFrom(MI->getDest(), V, DL) ||
            MI->getDest()->stripPointerCasts() == V) {
          auto PO = PtrOff(MI->getDest());
          if (!PO || RangeOutside(*PO, Len->getZExtValue()))
            return true;
        }
        if (const auto *MT = dyn_cast<MemTransferInst>(MI))
          if (MT->getRawSource() == V ||
              constOffsetFrom(MT->getRawSource(), V, DL) ||
              MT->getRawSource()->stripPointerCasts() == V) {
            auto PO = PtrOff(MT->getRawSource());
            if (!PO || RangeOutside(*PO, Len->getZExtValue()))
              return true;
          }
        continue;
      }
      if (isa<IntrinsicInst>(CB) && ID != Intrinsic::not_intrinsic) {
        if (ID == Intrinsic::cheri_cap_address_get ||
            ID == Intrinsic::cheri_cap_address_set)
          return true;
        if (CB->mayReadOrWriteMemory())
          return true;
        continue;
      }
      // Passed to a callee: analyze the callee parameter when the callee is
      // known and defined. Otherwise the callee may read past the prefix.
      const Function *Callee = CB->getCalledFunction();
      if (!Callee || Callee->isDeclaration() || Callee->isVarArg()) {
        // Unknown callee. A derived pointer at or past the prefix, passed on,
        // means the object extends past the prefix.
        for (unsigned I = 0, E = CB->arg_size(); I < E; ++I) {
          const Value *Arg = CB->getArgOperand(I);
          if (Arg != V && Arg->stripPointerCasts() != V &&
              !constOffsetFrom(Arg, V, DL))
            continue;
          auto PO = PtrOff(Arg);
          if (PO && (*PO < 0 || (uint64_t)*PO >= Bytes))
            return true;
          // A variadic callee may walk a string passed as a variadic argument.
          if (Callee && Callee->isVarArg() && I >= Callee->arg_size() &&
              Bytes == 1)
            return true;
        }
        continue;
      }
      bool Matched = false;
      for (unsigned I = 0, E = CB->arg_size(); I < E; ++I) {
        const Value *Arg = CB->getArgOperand(I);
        if (Arg != V && Arg->stripPointerCasts() != V &&
            !constOffsetFrom(Arg, V, DL))
          continue;
        if (I >= Callee->arg_size())
          return true;
        auto PO = PtrOff(Arg);
        if (!PO)
          return true;
        Matched = true;
        if (mayAccessOutsideFrom(Callee->getArg(I), Root, *PO, Bytes, DL, Seen,
                                 Depth + 1))
          return true;
      }
      if (!Matched)
        return true;
      continue;
    }
    if (isa<ICmpInst, PtrToIntInst, PtrToAddrInst>(Us))
      continue;
    if (isa<ReturnInst>(Us))
      continue;
    return true;
  }
  return false;
}

static bool mayAccessOutside(const Argument *A, uint64_t Bytes,
                             const DataLayout &DL) {
  SmallPtrSet<const Value *, 32> Seen;
  return mayAccessOutsideFrom(A, A, 0, Bytes, DL, Seen, 0);
}


// [LLM-generated] A constant span whose byte size is the fixed size of the
// parameter's inferred struct type (!mem.arg_struct_type, sizes in
// !cheri.struct.sizes) is that struct's extent, even if cheri-infer-init
// attached an init= requirement to it. It is not an init-only prefix.
static bool spanIsFixedStructSize(const Argument &A, uint64_t Bytes) {
  const Function *F = A.getParent();
  MDNode *MD = F->getMetadata(memannot::ArgStructTypeMD);
  if (!MD || Bytes == 0)
    return false;
  StringRef Ty;
  for (unsigned I = 0; I + 1 < MD->getNumOperands(); I += 2) {
    auto *Idx = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(I));
    auto *Name = dyn_cast<MDString>(MD->getOperand(I + 1));
    if (Idx && Name && Idx->getZExtValue() == A.getArgNo())
      Ty = Name->getString();
  }
  if (Ty.empty())
    return false;
  const Module *M = F->getParent();
  if (NamedMDNode *NMD = M->getNamedMetadata("cheri.struct.sizes")) {
    for (MDNode *Op : NMD->operands()) {
      if (Op->getNumOperands() < 2)
        continue;
      auto *S = dyn_cast<MDString>(Op->getOperand(0));
      auto *FP = mdconst::dyn_extract_or_null<ConstantInt>(Op->getOperand(1));
      if (S && FP && S->getString() == Ty && FP->getZExtValue() == Bytes)
        return true;
    }
  }
  return false;
}

// [LLM-generated] Extract a SpanLen from a proved mem.span attribute (e.g.
// Rust slice/reference parameters) so materializeSpanClaims narrows entry
// parameters unless every caller is statically proved to pass an already-
// bounded capability of that exact extent.
static std::optional<SpanLen> provedSpanLen(StringRef V) {
  using namespace memannot;
  if (auto SF = parseSpan(V); SF && SF->Status == FS_Proved) {
    SpanLen L;
    switch (SF->Extent) {
    case SpanFact::EK_Const:
      if (SF->N == 0 || SF->ElemSize == 0)
        return std::nullopt;
      L.K = SpanLen::L_Const;
      L.C = SF->N * SF->ElemSize;
      return L;
    case SpanFact::EK_Arg:
      if (SF->ElemSize == 0)
        return std::nullopt;
      L.K = SpanLen::L_Arg;
      L.Idx = SF->N;
      L.Mul = SF->ElemSize;
      return L;
    case SpanFact::EK_Bytes:
      L.K = SpanLen::L_Arg;
      L.Idx = SF->N;
      L.Mul = 1;
      return L;
    case SpanFact::EK_End:
      L.K = SpanLen::L_End;
      L.Idx = SF->N;
      return L;
    default:
      return std::nullopt;
    }
  }
  if (auto Rs = parseSpanRels(V)) {
    for (const SpanRel &R : *Rs) {
      if (R.Status != FS_Proved)
        continue;
      if (R.F == SpanRel::RF_Len) {
        if (auto L = spanLenOfExpr(R.Len, R.Bytes, R.ElemSize))
          return L;
      } else if (R.F == SpanRel::RF_Range &&
                 R.End.K == SpanPtrExpr::P_Arg && !R.End.Plus) {
        SpanLen L;
        L.K = SpanLen::L_End;
        L.Idx = R.End.A;
        return L;
      }
    }
  }
  return std::nullopt;
}

// [LLM-generated] Returns true only when F has local linkage, has no address
// taken, and every direct call site passes an argument statically known to be
// bounded to A's exact proved span extent.
static bool isProvedSpanParamAlreadyBounded(const Argument &A,
                                            const DataLayout &DL) {
  const Function *F = A.getParent();
  if (!F || !F->hasLocalLinkage() || F->hasAddressTaken())
    return false;
  Attribute At =
      F->getAttributes().getParamAttrs(A.getArgNo()).getAttribute(
          memannot::SpanAttr);
  if (!At.isValid() || !At.isStringAttribute())
    return false;
  auto L = provedSpanLen(At.getValueAsString());
  if (!L)
    return false;
  bool SawCall = false;
  for (const User *U : F->users()) {
    const auto *CB = dyn_cast<CallBase>(U);
    if (!CB || CB->getCalledFunction() != F || A.getArgNo() >= CB->arg_size())
      return false;
    SawCall = true;
    const Value *Arg = CB->getArgOperand(A.getArgNo())->stripPointerCasts();
    if (L->K == SpanLen::L_Const) {
      if (const auto *AI = dyn_cast<AllocaInst>(Arg)) {
        auto Sz = AI->getAllocationSize(DL);
        if (Sz && !Sz->isScalable() && Sz->getFixedValue() == L->C)
          continue;
      }
      if (const auto *GV = dyn_cast<GlobalVariable>(Arg)) {
        Type *Ty = GV->getValueType();
        if (Ty->isSized() && !DL.getTypeStoreSize(Ty).isScalable() &&
            DL.getTypeStoreSize(Ty).getFixedValue() == L->C)
          continue;
      }
      if (const auto *Cl = dyn_cast<CallBase>(Arg);
          Cl && memannot::isMemClaim(Cl)) {
        if (const auto *BC = dyn_cast<ConstantInt>(Cl->getArgOperand(1));
            BC && BC->getZExtValue() == L->C)
          continue;
      }
      return false;
    }
    if (L->K == SpanLen::L_Arg && L->Mul == 1 && L->Idx < CB->arg_size()) {
      const Value *LenV = CB->getArgOperand(L->Idx);
      if (const auto *Cl = dyn_cast<CallBase>(Arg);
          Cl && memannot::isMemClaim(Cl) && Cl->getArgOperand(1) == LenV)
        continue;
      return false;
    }
    return false;
  }
  return SawCall;
}

static bool materializeSpanClaims(Module &M) {
  const DataLayout &DL = M.getDataLayout();
  Type *I64 = Type::getInt64Ty(M.getContext());
  bool Changed = false;
  auto IsClaim = [](const Value *V) { return memannot::isMemClaim(V); };

  // Parameters.
  for (Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic() || F.empty())
      continue;
    for (Argument &A : F.args()) {
      if (!A.getType()->isPointerTy() || !DL.isFatPointer(A.getType()) ||
          A.use_empty())
        continue;
      Attribute At =
          F.getAttributes().getParamAttrs(A.getArgNo()).getAttribute(
              memannot::SpanAttr);
      if (!At.isValid() || !At.isStringAttribute())
        continue;
      auto L = assumedSpanLen(At.getValueAsString());
      bool IsProved = false;
      if (!L) {
        L = provedSpanLen(At.getValueAsString());
        if (!L)
          continue;
        IsProved = true;
      }
      if (IsProved && isProvedSpanParamAlreadyBounded(A, DL))
        continue; // proved: discharged, no narrow
      if (llvm::any_of(A.users(), IsClaim))
        continue;
      // An init-only placeholder is a minimum, not the extent: do not
      // narrow the parameter to it when the body may access past it.
      if (L->K == SpanLen::L_Const && isInitPlaceholderSpan(At.getValueAsString()) &&
          !spanIsFixedStructSize(A, L->C) && mayAccessOutside(&A, L->C, DL))
        continue;
      // Uses of A collected before the length computation, which may itself
      // read A (end - p) and must keep reading the unclaimed pointer.
      SmallVector<Use *, 8> ToRep;
      for (Use &U : A.uses()) {
        auto *UI = dyn_cast<Instruction>(U.getUser());
        if (!UI)
          continue;
        if (auto *II = dyn_cast<IntrinsicInst>(UI))
          if (II->getIntrinsicID() == Intrinsic::mem_fact ||
              II->getIntrinsicID() == Intrinsic::mem_claim)
            continue;
        ToRep.push_back(&U);
      }
      IRBuilder<> B(&*F.getEntryBlock().getFirstInsertionPt());
      Value *Bytes = spanLenBytes(
          B, *L, [&](unsigned I) -> Value * {
            return I < F.arg_size() ? F.getArg(I) : nullptr;
          },
          &A);
      if (!Bytes)
        continue;
      uint64_t Flags = memannot::CK_Param | memannot::CF_Untrusted;
      Instruction *Claim = cast<Instruction>(B.CreateIntrinsic(
          Intrinsic::mem_claim, {A.getType()},
          {&A, Bytes, ConstantInt::get(I64, Flags)}, nullptr, "span.claim"));
      for (Use *U : ToRep)
        U->set(Claim);
      Changed = true;
    }
  }

  // Returns of defined functions.
  for (Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic() ||
        !F.getReturnType()->isPointerTy() ||
        !DL.isFatPointer(F.getReturnType()))
      continue;
    Attribute At = F.getAttributes().getRetAttrs().getAttribute(
        memannot::SpanAttr);
    if (!At.isValid() || !At.isStringAttribute())
      continue;
    auto L = assumedSpanLen(At.getValueAsString());
    if (!L)
      L = provedSpanLen(At.getValueAsString());
    if (!L)
      continue;
    for (BasicBlock &BB : F) {
      auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
      if (!RI)
        continue;
      Value *RV = RI->getReturnValue();
      if (!RV || !RV->getType()->isPointerTy() ||
          isa<ConstantPointerNull>(RV) || isa<UndefValue>(RV) ||
          memannot::isMemClaim(RV))
        continue;
      IRBuilder<> B(RI);
      Value *Bytes = spanLenBytes(
          B, *L, [&](unsigned I) -> Value * {
            return I < F.arg_size() ? F.getArg(I) : nullptr;
          },
          RV);
      if (!Bytes)
        continue;
      uint64_t Flags = memannot::CK_Ret | memannot::CF_Untrusted;
      Value *Claim = B.CreateIntrinsic(Intrinsic::mem_claim, {RV->getType()},
                                       {RV, Bytes, ConstantInt::get(I64, Flags)});
      RI->setOperand(0, Claim);
      Changed = true;
    }
  }

  // Returns of declarations: claim at the call sites.
  for (Function &F : M) {
    if (!F.isDeclaration() || F.isIntrinsic() ||
        !F.getReturnType()->isPointerTy() ||
        !DL.isFatPointer(F.getReturnType()))
      continue;
    Attribute At = F.getAttributes().getRetAttrs().getAttribute(
        memannot::SpanAttr);
    if (!At.isValid() || !At.isStringAttribute())
      continue;
    auto L = assumedSpanLen(At.getValueAsString());
    if (!L)
      continue;
    SmallVector<CallBase *, 8> Calls;
    for (User *U : F.users())
      if (auto *CB = dyn_cast<CallBase>(U))
        if (CB->getCalledFunction() == &F && !CB->use_empty())
          Calls.push_back(CB);
    for (CallBase *CB : Calls) {
      if (llvm::any_of(CB->users(), IsClaim))
        continue;
      Instruction *IP = nullptr;
      if (auto *CI = dyn_cast<CallInst>(CB))
        IP = CI->getNextNode();
      else if (auto *II = dyn_cast<InvokeInst>(CB))
        IP = &*II->getNormalDest()->getFirstInsertionPt();
      if (!IP)
        continue;
      IRBuilder<> B(IP);
      Value *Bytes = spanLenBytes(
          B, *L, [&](unsigned I) -> Value * {
            return I < CB->arg_size() ? CB->getArgOperand(I) : nullptr;
          },
          CB);
      if (!Bytes)
        continue;
      uint64_t Flags = memannot::CK_Ret | memannot::CF_Untrusted;
      Value *Claim = B.CreateIntrinsic(Intrinsic::mem_claim, {CB->getType()},
                                       {CB, Bytes, ConstantInt::get(I64, Flags)});
      CB->replaceUsesWithIf(Claim, [&](Use &U) {
        auto *Inst = dyn_cast<Instruction>(U.getUser());
        return U.getUser() != Claim && (!Inst || !memannot::isMemFact(Inst));
      });
      Changed = true;
    }
  }
  return Changed;
}

// [LLM-generated] Materialize llvm.mem.claim narrows for recovered struct
// spatial contracts (!cheri.struct.fields, mem.fields, !mem.arg_struct_fields,
// !mem.struct_fields):
//   - FK_TailLen / FK_TailEnd on a fat-pointer parameter: narrow the parameter
//     to TailOff + Len * ElemSize (or EndPtr - Param) at function entry (with
//     a null check when the parameter is not known nonnull).
//   - FK_LenField / FK_EndField on a fat-pointer LoadInst: narrow the loaded
//     pointer to Len * ElemSize (or select(ult(Ptr, End), End - Ptr, 0)).
// [LLM-generated] Software checks for intra-function C array-field bounds
// recovered by cheri-infer-struct-types (claims marked !mem.field_bound).
// Under default+abort the claim's capability narrow traps at an access outside
// the field. Under panic=unwind a hardware trap is not a catchable panic, so
// every access derived from such a claim also gets a software range check
// (0 <= offset && offset + size <= field bytes) that traps on failure.
static cl::opt<bool> PrintFieldBoundStats(
    "cheri-field-bound-stats", cl::init(false), cl::Hidden,
    cl::desc("Print count of array-field bound claims and unwind checks"));

static bool checkFieldBoundClaims(Module &M) {
  const DataLayout &DL = M.getDataLayout();
  StringRef PanicStr = PanicOpt;
  if (PanicStr.empty())
    if (auto *MD = dyn_cast_or_null<MDString>(M.getModuleFlag("cheri.panic")))
      PanicStr = MD->getString();
  Policy Pol = readPolicy(M);
  bool SoftwareCheck = (Pol == P_Default && PanicStr == "unwind");
  unsigned Claims = 0, Checks = 0;
  SmallVector<CallBase *, 16> FC;
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (memannot::isMemClaim(CB) && CB->getMetadata("mem.field_bound"))
          FC.push_back(CB);
  Claims = FC.size();
  if (SoftwareCheck) {
    Type *I64 = Type::getInt64Ty(M.getContext());
    for (CallBase *C : FC) {
      Value *Len = C->getArgOperand(1);
      SmallVector<std::pair<Value *, int64_t>, 8> W{{C, 0}};
      SmallVector<std::pair<Value *, std::optional<int64_t>>, 8> Dyn{{C, 0}};
      // Track derived pointers: constant offset, or a single dynamic index.
      struct D { Value *V; std::optional<int64_t> Off; Value *Dyn; };
      SmallVector<D, 8> Work{{C, 0, nullptr}};
      SmallPtrSet<Value *, 8> Seen{C};
      SmallVector<std::pair<Instruction *, D>, 8> Accesses;
      for (unsigned WI = 0; WI < Work.size(); ++WI) {
        D Cur = Work[WI];
        for (User *U : Cur.V->users()) {
          if (auto *G = dyn_cast<GEPOperator>(U)) {
            D N = Cur;
            N.V = cast<Value>(G);
            APInt O(DL.getIndexTypeSizeInBits(G->getType()), 0);
            if (G->accumulateConstantOffset(DL, O)) {
              if (N.Off)
                *N.Off += O.getSExtValue();
            } else if (G->getNumOperands() == 2 && !N.Dyn && !N.Off.value_or(0)) {
              N.Dyn = G->getOperand(1);
              N.Off = 0;
            } else {
              N.Off = std::nullopt;
            }
            if (Seen.insert(N.V).second)
              Work.push_back(N);
            continue;
          }
          if (isa<BitCastOperator>(U)) {
            if (Seen.insert(cast<Value>(U)).second) {
              D N = Cur;
              N.V = cast<Value>(U);
              Work.push_back(N);
            }
            continue;
          }
          auto *I = dyn_cast<Instruction>(U);
          if (!I)
            continue;
          if (isa<LoadInst>(I) && cast<LoadInst>(I)->getPointerOperand() == Cur.V)
            Accesses.push_back({I, Cur});
          else if (auto *SI = dyn_cast<StoreInst>(I);
                   SI && SI->getPointerOperand() == Cur.V)
            Accesses.push_back({I, Cur});
        }
      }
      for (auto &A : Accesses) {
        Instruction *I = A.first;
        uint64_t Sz = 1;
        if (auto *LI = dyn_cast<LoadInst>(I))
          Sz = DL.getTypeStoreSize(LI->getType()).getFixedValue();
        else
          Sz = DL.getTypeStoreSize(cast<StoreInst>(I)->getValueOperand()->getType()).getFixedValue();
        D &Dd = A.second;
        if (Dd.Off && !Dd.Dyn && *Dd.Off >= 0 &&
            (uint64_t)*Dd.Off + Sz <= cast<ConstantInt>(Len)->getZExtValue())
          continue; // proved in range: discharged, the narrow stays
        IRBuilder<> B(I);
        Value *Off;
        if (Dd.Dyn) {
          Off = B.CreateSExtOrTrunc(Dd.Dyn, I64, "fb.off");
          if (Dd.Off && *Dd.Off)
            Off = B.CreateAdd(Off, ConstantInt::get(I64, *Dd.Off));
        } else if (Dd.Off) {
          Off = ConstantInt::get(I64, *Dd.Off);
        } else {
          Value *PA = B.CreatePtrToInt(Dd.V, I64);
          Value *PC = B.CreatePtrToInt(C, I64);
          Off = B.CreateSub(PA, PC, "fb.off");
        }
        Value *End = B.CreateAdd(Off, ConstantInt::get(I64, Sz));
        Value *Neg = B.CreateICmpSLT(Off, ConstantInt::get(I64, 0));
        Value *Hi = B.CreateICmpUGT(End, Len->getType() == I64 ? Len : B.CreateZExtOrTrunc(Len, I64));
        // A negative offset wraps to a huge unsigned end, but check it explicitly.
        Value *Bad = B.CreateOr(Neg, Hi, "fb.oob");
        Instruction *Then = SplitBlockAndInsertIfThen(Bad, I, /*Unreachable=*/true);
        IRBuilder<> TB(Then);
        TB.CreateIntrinsic(Intrinsic::trap, {});
        ++Checks;
      }
    }
  }
  if (PrintFieldBoundStats)
    errs() << "cheri-field-bound: claims=" << Claims << " unwind_checks=" << Checks << "\n";
  return Checks != 0;
}

static bool materializeStructFieldClaims(Module &M) {
  if (!ClaimNarrow)
    return false;
  const DataLayout &DL = M.getDataLayout();
  LLVMContext &Ctx = M.getContext();
  Type *I64 = Type::getInt64Ty(Ctx);
  Type *I8 = Type::getInt8Ty(Ctx);
  bool Changed = false;
  auto IsClaim = [](const Value *V) { return memannot::isMemClaim(V); };

  // Build type:<StructName> -> FieldItems map from !cheri.struct.fields.
  StringMap<SmallVector<memannot::FieldItem, 4>> TypeFields;
  if (NamedMDNode *NMD = M.getNamedMetadata(memannot::StructFieldsNamedMD)) {
    for (const MDNode *Op : NMD->operands()) {
      if (!Op || Op->getNumOperands() < 2)
        continue;
      auto *K = dyn_cast<MDString>(Op->getOperand(0));
      auto *V = dyn_cast<MDString>(Op->getOperand(1));
      if (!K || !V)
        continue;
      StringRef Key = K->getString();
      if (Key.starts_with("type:"))
        Key = Key.drop_front(5);
      memannot::parseFieldItems(V->getString(), TypeFields[Key]);
    }
  }

  // Helper: find integer load type already used at Base + Off in F, else
  // default to i64 (or smaller if Off..Limit is narrower).
  auto guessFieldIntTy = [&](Function &F, Value *Base, uint64_t Off,
                             uint64_t MaxEnd) -> Type * {
    for (BasicBlock &BB : F) {
      for (Instruction &I : BB) {
        auto *LI = dyn_cast<LoadInst>(&I);
        if (!LI || !LI->getType()->isIntegerTy())
          continue;
        const Value *P = LI->getPointerOperand()->stripPointerCasts();
        if (Off == 0 && P == Base)
          return LI->getType();
        if (auto *G = dyn_cast<GEPOperator>(P)) {
          APInt GO(64, 0);
          if (G->accumulateConstantOffset(DL, GO) && !GO.isNegative() &&
              GO.getZExtValue() == Off &&
              G->getPointerOperand()->stripPointerCasts() == Base)
            return LI->getType();
        }
      }
    }
    uint64_t Avail = (MaxEnd > Off) ? (MaxEnd - Off) : 8;
    if (Avail >= 8 && (Off % 8) == 0)
      return I64;
    if (Avail >= 4 && (Off % 4) == 0)
      return Type::getInt32Ty(Ctx);
    if (Avail >= 2 && (Off % 2) == 0)
      return Type::getInt16Ty(Ctx);
    return I8;
  };

  auto loadU64At = [&](IRBuilder<> &B, Value *Base, uint64_t Off,
                       Type *IntTy) -> Value * {
    Value *Addr = Off ? B.CreateGEP(I8, Base, ConstantInt::get(I64, Off),
                                    "sf.len.ptr")
                      : Base;
    Value *V = B.CreateLoad(IntTy, Addr, "sf.len");
    return IntTy == I64 ? V : B.CreateZExt(V, I64, "sf.len64");
  };

  for (Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic() || F.empty())
      continue;

    // Collect per-argument FieldItems from mem.fields, !mem.arg_struct_fields,
    // and !mem.arg_struct_type -> !cheri.struct.fields.
    auto getArgFieldItems = [&](Argument &A,
                                SmallVectorImpl<memannot::FieldItem> &Out) {
      Attribute At = F.getAttributes().getParamAttrs(A.getArgNo()).getAttribute(
          memannot::FieldsAttr);
      if (At.isValid() && At.isStringAttribute())
        memannot::parseFieldItems(At.getValueAsString(), Out);
      if (MDNode *AM = F.getMetadata(memannot::ArgStructFieldsMD)) {
        for (unsigned I = 0; I + 1 < AM->getNumOperands(); I += 2) {
          if (auto *CM = dyn_cast<ConstantAsMetadata>(AM->getOperand(I)))
            if (auto *CI = dyn_cast<ConstantInt>(CM->getValue());
                CI && CI->getZExtValue() == A.getArgNo())
              if (auto *SN = dyn_cast<MDNode>(AM->getOperand(I + 1));
                  SN && SN->getNumOperands() >= 2)
                if (auto *MS = dyn_cast<MDString>(SN->getOperand(1)))
                  memannot::parseFieldItems(MS->getString(), Out);
        }
      }
      if (MDNode *AT = F.getMetadata(memannot::ArgStructTypeMD)) {
        for (unsigned I = 0; I + 1 < AT->getNumOperands(); I += 2) {
          if (auto *CM = dyn_cast<ConstantAsMetadata>(AT->getOperand(I)))
            if (auto *CI = dyn_cast<ConstantInt>(CM->getValue());
                CI && CI->getZExtValue() == A.getArgNo())
              if (auto *MS = dyn_cast<MDString>(AT->getOperand(I + 1))) {
                auto It = TypeFields.find(MS->getString());
                if (It != TypeFields.end())
                  Out.append(It->second.begin(), It->second.end());
              }
        }
      }
    };

    // 1. Flexible-array struct parameters (FK_TailLen / FK_TailEnd).
    for (Argument &A : F.args()) {
      if (!A.getType()->isPointerTy() || !DL.isFatPointer(A.getType()) ||
          A.use_empty() || llvm::any_of(A.users(), IsClaim))
        continue;
      SmallVector<memannot::FieldItem, 4> Items;
      getArgFieldItems(A, Items);
      const memannot::FieldItem *TailIt = nullptr;
      for (const memannot::FieldItem &It : Items) {
        if (It.K == memannot::FieldItem::FK_TailLen ||
            It.K == memannot::FieldItem::FK_TailEnd) {
          TailIt = &It;
          break;
        }
      }
      if (!TailIt)
        continue;

      SmallVector<Use *, 8> ToRep;
      for (Use &U : A.uses()) {
        auto *UI = dyn_cast<Instruction>(U.getUser());
        if (!UI)
          continue;
        if (auto *II = dyn_cast<IntrinsicInst>(UI))
          if (II->getIntrinsicID() == Intrinsic::mem_fact ||
              II->getIntrinsicID() == Intrinsic::mem_claim)
            continue;
        ToRep.push_back(&U);
      }
      if (ToRep.empty())
        continue;

      auto emitTailClaim = [&](IRBuilder<> &B) -> Value * {
        Value *TotalBytes = nullptr;
        if (TailIt->K == memannot::FieldItem::FK_TailLen) {
          Type *LenTy = guessFieldIntTy(F, &A, TailIt->Val, TailIt->PtrOff);
          Value *Len64 = loadU64At(B, &A, TailIt->Val, LenTy);
          Value *TailBytes = Len64;
          if (TailIt->ElemSizeOff) {
            Type *EszTy =
                guessFieldIntTy(F, &A, *TailIt->ElemSizeOff, TailIt->PtrOff);
            Value *Esz64 = loadU64At(B, &A, *TailIt->ElemSizeOff, EszTy);
            TailBytes = B.CreateMul(Len64, Esz64, "sf.tail.bytes");
          } else if (TailIt->ElemSize > 1) {
            TailBytes = B.CreateMul(
                Len64, ConstantInt::get(I64, TailIt->ElemSize), "sf.tail.bytes");
          }
          TotalBytes = B.CreateAdd(ConstantInt::get(I64, TailIt->PtrOff),
                                   TailBytes, "sf.fam.total");
        } else {
          Value *EndAddr =
              TailIt->Val
                  ? B.CreateGEP(I8, &A, ConstantInt::get(I64, TailIt->Val),
                                "sf.end.ptr")
                  : static_cast<Value *>(&A);
          Value *EndPtr = B.CreateLoad(A.getType(), EndAddr, "sf.end");
          Value *Diff = B.CreateIntrinsic(Intrinsic::cheri_cap_diff, {I64},
                                          {EndPtr, &A}, nullptr, "sf.diff");
          Value *InOrd = B.CreateICmpULT(&A, EndPtr, "sf.inord");
          TotalBytes = B.CreateSelect(
              InOrd, Diff, ConstantInt::get(I64, TailIt->PtrOff), "sf.fam.total");
        }
        uint64_t Flags = memannot::CK_Param | memannot::CF_Untrusted;
        return B.CreateIntrinsic(Intrinsic::mem_claim, {A.getType()},
                                 {&A, TotalBytes, ConstantInt::get(I64, Flags)},
                                 nullptr, "fam.claim");
      };

      Value *Claimed = nullptr;
      if (A.hasNonNullAttr()) {
        IRBuilder<> B(&*F.getEntryBlock().getFirstInsertionPt());
        Claimed = emitTailClaim(B);
      } else {
        BasicBlock *EntryBB = &F.getEntryBlock();
        Instruction *SplitPt = &*EntryBB->getFirstInsertionPt();
        BasicBlock *ContBB = EntryBB->splitBasicBlock(SplitPt, "fam.cont");
        BasicBlock *NarrowBB = BasicBlock::Create(Ctx, "fam.narrow", &F, ContBB);
        EntryBB->getTerminator()->eraseFromParent();
        IRBuilder<> EB(EntryBB);
        Value *IsNull = EB.CreateICmpEQ(
            &A, ConstantPointerNull::get(cast<PointerType>(A.getType())),
            "fam.isnull");
        EB.CreateCondBr(IsNull, ContBB, NarrowBB);
        IRBuilder<> NB(NarrowBB);
        Value *C = emitTailClaim(NB);
        NB.CreateBr(ContBB);
        IRBuilder<> CB(&*ContBB->getFirstInsertionPt());
        PHINode *PN = CB.CreatePHI(A.getType(), 2, "fam.ptr");
        PN->addIncoming(&A, EntryBB);
        PN->addIncoming(C, NarrowBB);
        Claimed = PN;
      }
      for (Use *U : ToRep)
        U->set(Claimed);
      Changed = true;
    }

    // 2. Loaded pointer fields with FK_LenField / FK_EndField.
    SmallVector<LoadInst *, 16> PtrLoads;
    for (BasicBlock &BB : F)
      for (Instruction &I : BB)
        if (auto *LI = dyn_cast<LoadInst>(&I))
          if (LI->getType()->isPointerTy() && DL.isFatPointer(LI->getType()) &&
              !LI->use_empty() && !llvm::any_of(LI->users(), IsClaim))
            PtrLoads.push_back(LI);

    for (LoadInst *LI : PtrLoads) {
      SmallVector<memannot::FieldItem, 4> Items;
      uint64_t PtrOff = 0;
      Value *Base = nullptr;

      if (MDNode *MD = LI->getMetadata(memannot::StructFieldMD);
          MD && MD->getNumOperands() >= 2) {
        auto *MS = dyn_cast<MDString>(MD->getOperand(0));
        auto *CM = dyn_cast<ConstantAsMetadata>(MD->getOperand(1));
        auto *CI = CM ? dyn_cast<ConstantInt>(CM->getValue()) : nullptr;
        if (MS && CI && !CI->isNegative()) {
          PtrOff = CI->getZExtValue();
          auto It = TypeFields.find(MS->getString());
          if (It != TypeFields.end())
            Items.append(It->second.begin(), It->second.end());
          Value *LP = LI->getPointerOperand()->stripPointerCasts();
          if (PtrOff == 0) {
            Base = LP;
          } else if (auto *G = dyn_cast<GEPOperator>(LP)) {
            APInt GO(64, 0);
            if (G->accumulateConstantOffset(DL, GO) && !GO.isNegative() &&
                GO.getZExtValue() == PtrOff)
              Base = G->getPointerOperand()->stripPointerCasts();
          }
        }
      }
      if (!Base || Items.empty())
        continue;

      const memannot::FieldItem *Match = nullptr;
      for (const memannot::FieldItem &It : Items) {
        if ((It.K == memannot::FieldItem::FK_LenField ||
             It.K == memannot::FieldItem::FK_EndField) &&
            It.PtrOff == PtrOff) {
          Match = &It;
          break;
        }
      }
      if (!Match)
        continue;

      SmallVector<Use *, 8> ToRep;
      for (Use &U : LI->uses()) {
        auto *UI = dyn_cast<Instruction>(U.getUser());
        if (!UI)
          continue;
        if (auto *II = dyn_cast<IntrinsicInst>(UI))
          if (II->getIntrinsicID() == Intrinsic::mem_fact ||
              II->getIntrinsicID() == Intrinsic::mem_claim)
            continue;
        ToRep.push_back(&U);
      }
      if (ToRep.empty())
        continue;

      Instruction *IP = LI->getNextNode();
      if (!IP)
        continue;
      IRBuilder<> B(IP);
      Value *Bytes = nullptr;
      if (Match->K == memannot::FieldItem::FK_LenField) {
        Type *LenTy = guessFieldIntTy(F, Base, Match->Val, Match->Val + 8);
        Value *Len64 = loadU64At(B, Base, Match->Val, LenTy);
        Bytes = Len64;
        if (Match->ElemSizeOff) {
          Type *EszTy = guessFieldIntTy(F, Base, *Match->ElemSizeOff,
                                        *Match->ElemSizeOff + 8);
          Value *Esz64 = loadU64At(B, Base, *Match->ElemSizeOff, EszTy);
          Bytes = B.CreateMul(Len64, Esz64, "sf.bytes");
        } else if (Match->ElemSize > 1) {
          Bytes = B.CreateMul(Len64, ConstantInt::get(I64, Match->ElemSize),
                              "sf.bytes");
        }
      } else {
        Value *EndAddr =
            Match->Val
                ? B.CreateGEP(I8, Base, ConstantInt::get(I64, Match->Val),
                              "sf.end.ptr")
                : Base;
        Value *EndPtr = B.CreateLoad(LI->getType(), EndAddr, "sf.end");
        Value *Diff = B.CreateIntrinsic(Intrinsic::cheri_cap_diff, {I64},
                                        {EndPtr, LI}, nullptr, "sf.diff");
        Value *InOrd = B.CreateICmpULT(LI, EndPtr, "sf.inord");
        Bytes = B.CreateSelect(InOrd, Diff, ConstantInt::get(I64, 0),
                               "sf.bytes");
      }
      uint64_t Flags = memannot::CK_Param | memannot::CF_Untrusted |
                       (Match->OrNull ? memannot::CF_Nullable : 0);
      Instruction *Claim = cast<Instruction>(B.CreateIntrinsic(
          Intrinsic::mem_claim, {LI->getType()},
          {LI, Bytes, ConstantInt::get(I64, Flags)}, nullptr, "field.claim"));
      for (Use *U : ToRep)
        U->set(Claim);
      Changed = true;
    }
  }
  return Changed;
}
// [LLM-generated] Call-site enforcement of a length passed alongside a
// pointer. When the callee's span for pointer argument i is sized by another
// argument (len=aK / n=aK, assumed or proved: the callee ABI says it accesses
// only [p, p+len)), narrow the argument at the call site to the tightest
// extent the caller knows, then to len:
//   - a struct-field extent recorded pre-InstCombine in !mem.call_field_extent
//     (the argument is the address of a struct field), else
//   - the remaining bytes of the caller's stack/global allocation.
// If len exceeds that extent, the second bounds set faults (or clears the
// tag, and the callee's first use traps before it writes). Under panic=unwind
// a software compare to a trap/panic path is emitted as well, because a
// hardware trap is not a catchable panic. The narrowed pointer is used only
// as the call argument; other uses of a field address are untouched
// (container_of stays valid).
static cl::opt<bool> PrintCallSiteNarrowStats(
    "cheri-callsite-narrow-stats", cl::init(false), cl::Hidden,
    cl::desc("Print count of call-site span narrowings materialized"));

static bool materializeCallSiteSpanClaims(Module &M) {
  if (!ClaimNarrow)
    return false;
  unsigned CallSiteNarrowed = 0;
  const DataLayout &DL = M.getDataLayout();
  LLVMContext &Ctx = M.getContext();
  Type *I64 = Type::getInt64Ty(Ctx);
  bool Changed = false;

  StringRef PanicStr = PanicOpt;
  if (PanicStr.empty())
    if (auto *MD = dyn_cast_or_null<MDString>(M.getModuleFlag("cheri.panic")))
      PanicStr = MD->getString();
  Policy Pol = readPolicy(M);
  bool SoftwareCheck = (Pol == P_Default && PanicStr == "unwind");

  auto spanOf = [](const Function *Callee, unsigned I) -> std::optional<SpanLen> {
    if (!Callee || I >= Callee->arg_size())
      return std::nullopt;
    Attribute At = Callee->getAttributes().getParamAttrs(I).getAttribute(
        memannot::SpanAttr);
    if (!At.isValid() || !At.isStringAttribute())
      return std::nullopt;
    auto L = assumedSpanLen(At.getValueAsString());
    if (!L)
      L = provedSpanLen(At.getValueAsString());
    if (!L)
      return std::nullopt;
    if (L->K != SpanLen::L_Arg && L->K != SpanLen::L_ArgAdd)
      return std::nullopt;
    return L;
  };

  auto fieldExtent = [](CallBase *CB, unsigned I) -> std::optional<uint64_t> {
    MDNode *MD = CB->getMetadata("mem.call_field_extent");
    if (!MD)
      return std::nullopt;
    for (unsigned K = 0; K + 1 < MD->getNumOperands(); K += 2) {
      auto *AM = dyn_cast<ConstantAsMetadata>(MD->getOperand(K));
      auto *BM = dyn_cast<ConstantAsMetadata>(MD->getOperand(K + 1));
      auto *AI = AM ? dyn_cast<ConstantInt>(AM->getValue()) : nullptr;
      auto *BI = BM ? dyn_cast<ConstantInt>(BM->getValue()) : nullptr;
      if (AI && BI && AI->getZExtValue() == I)
        return BI->getZExtValue();
    }
    return std::nullopt;
  };

  // Remaining bytes of a stack/global allocation from P (constant offset).
  auto allocExtent = [&](Value *P) -> std::optional<uint64_t> {
    APInt Off(DL.getIndexTypeSizeInBits(P->getType()), 0);
    const Value *Root = P->stripAndAccumulateConstantOffsets(DL, Off, true);
    uint64_t Size = 0;
    if (auto *AI = dyn_cast<AllocaInst>(Root)) {
      std::optional<TypeSize> TS = AI->getAllocationSize(DL);
      if (!TS || TS->isScalable())
        return std::nullopt;
      Size = TS->getFixedValue();
    } else if (auto *GV = dyn_cast<GlobalVariable>(Root)) {
      if (!GV->getValueType()->isSized())
        return std::nullopt;
      TypeSize TS = DL.getTypeAllocSize(GV->getValueType());
      if (TS.isScalable())
        return std::nullopt;
      Size = TS.getFixedValue();
    } else {
      return std::nullopt;
    }
    if (Off.isNegative())
      return std::nullopt;
    uint64_t O = Off.getZExtValue();
    if (O > Size)
      return std::nullopt;
    return Size - O;
  };

  SmallVector<CallBase *, 32> Calls;
  for (Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic())
      continue;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (Function *Callee = CB->getCalledFunction();
            Callee && !Callee->isIntrinsic())
          Calls.push_back(CB);
  }

  for (CallBase *CB : Calls) {
    Function *Callee = CB->getCalledFunction();
    for (unsigned I = 0, E = CB->arg_size(); I < E; ++I) {
      Value *P = CB->getArgOperand(I);
      if (!P->getType()->isPointerTy() || !DL.isFatPointer(P->getType()))
        continue;
      if (isa<ConstantPointerNull>(P) || isa<UndefValue>(P))
        continue;
      auto L = spanOf(Callee, I);
      if (!L || L->Idx >= CB->arg_size())
        continue;
      Value *LenArg = CB->getArgOperand(L->Idx);
      if (!LenArg->getType()->isIntegerTy())
        continue;
      std::optional<uint64_t> Ext = fieldExtent(CB, I);
      bool IsField = Ext.has_value();
      if (!Ext)
        Ext = allocExtent(P);
      if (!Ext || *Ext == 0)
        continue;
      // Statically known to fit: nothing to enforce at run time.
      if (auto *LC = dyn_cast<ConstantInt>(LenArg)) {
        uint64_t LV = LC->getZExtValue();
        bool Ov = false;
        uint64_t Bytes = LV * L->Mul;
        if (L->Mul && LV > UINT64_MAX / L->Mul)
          Ov = true;
        if (!Ov && L->K == SpanLen::L_ArgAdd)
          Bytes += L->C;
        if (!Ov && Bytes <= *Ext)
          continue;
      }
      IRBuilder<> B(CB);
      Value *Len = LenArg->getType() == I64 ? LenArg
                                            : B.CreateZExtOrTrunc(LenArg, I64);
      if (L->Mul != 1)
        Len = B.CreateMul(Len, ConstantInt::get(I64, L->Mul), "cs.len.bytes");
      if (L->K == SpanLen::L_ArgAdd)
        Len = B.CreateAdd(Len, ConstantInt::get(I64, L->C), "cs.len.add");
      Value *ExtV = ConstantInt::get(I64, *Ext);
      if (SoftwareCheck) {
        Value *Bad = B.CreateICmpUGT(Len, ExtV, "cs.len.lie");
        Instruction *Then =
            SplitBlockAndInsertIfThen(Bad, CB, /*Unreachable=*/true);
        IRBuilder<> TB(Then);
        bool IsRustCaller = CB->getFunction()->getName().starts_with("_R") ||
                            M.getModuleFlag("cheri.panic") != nullptr;
        Function *PanicBC = nullptr;
        if (IsRustCaller) {
          for (Function &PF : M) {
            if (PF.getName().contains("panic_bounds_check") &&
                PF.arg_size() == 3 && PF.getArg(0)->getType()->isIntegerTy() &&
                PF.getArg(1)->getType()->isIntegerTy() &&
                PF.getArg(2)->getType()->isPointerTy()) {
              PanicBC = &PF;
              break;
            }
          }
        }
        if (PanicBC) {
          Value *Loc = nullptr;
          for (User *U : PanicBC->users()) {
            if (auto *PCB = dyn_cast<CallBase>(U);
                PCB && PCB->getCalledFunction() == PanicBC &&
                PCB->arg_size() == 3 && isa<Constant>(PCB->getArgOperand(2)) &&
                !isa<PoisonValue>(PCB->getArgOperand(2)) &&
                !isa<UndefValue>(PCB->getArgOperand(2))) {
              Loc = PCB->getArgOperand(2);
              break;
            }
          }
          if (!Loc) {
            ArrayType *LocTy = ArrayType::get(Type::getInt8Ty(Ctx), 48);
            auto *GV = new GlobalVariable(
                M, LocTy, /*isConstant=*/true, GlobalValue::PrivateLinkage,
                ConstantAggregateZero::get(LocTy), ".cheri.cs.panic.loc",
                nullptr, GlobalValue::NotThreadLocal,
                PanicBC->getArg(2)->getType()->getPointerAddressSpace());
            GV->setAlignment(Align(16));
            Loc = GV;
          }
          Value *A0 = Len->getType() == PanicBC->getArg(0)->getType()
                          ? Len
                          : TB.CreateZExtOrTrunc(Len, PanicBC->getArg(0)->getType());
          Value *A1 = ExtV->getType() == PanicBC->getArg(1)->getType()
                          ? ExtV
                          : TB.CreateZExtOrTrunc(ExtV, PanicBC->getArg(1)->getType());
          CallInst *PC = TB.CreateCall(PanicBC, {A0, A1, Loc});
          PC->setDoesNotReturn();
        } else {
          TB.CreateIntrinsic(Intrinsic::trap, {});
        }
      }
      uint64_t Flags = memannot::CK_RawRef | memannot::CF_Untrusted;
      Value *Bounded = B.CreateIntrinsic(
          Intrinsic::mem_claim, {P->getType()}, {P, ExtV, ConstantInt::get(I64, Flags)},
          nullptr, IsField ? "cs.field.extent" : "cs.alloc.extent");
      Value *Narrowed = B.CreateIntrinsic(
          Intrinsic::mem_claim, {P->getType()},
          {Bounded, Len, ConstantInt::get(I64, Flags)}, nullptr, "cs.len.claim");
      CB->setArgOperand(I, Narrowed);
      ++CallSiteNarrowed;
      Changed = true;
    }
  }
  if (PrintCallSiteNarrowStats)
    errs() << "cheri-callsite-narrow: " << M.getName()
           << " narrowed=" << CallSiteNarrowed << "\n";
  return Changed;
}

} // namespace

bool memannot::runCheriBoundsLowering(Module &M) {
  // [LLM-generated] Idempotency guard: if cheri-bounds-lowering already ran in
  // opt, do not run a second time inside llc (RISCVCheriBoundsLowering).
  if (M.getNamedMetadata("cheri.bounds.lowered"))
    return false;
  // [LLM-generated] Record llvm.cheri.cap.bounds.set.exact calls that already
  // exist before bounds lowering runs (from inlined cheri_heap::bound/resize),
  // so allocation-site init zeroing never mistakes a narrow or loop-versioning
  // bounds.set.exact inserted by this pass for a fresh heap allocation.
  SmallPtrSet<const CallBase *, 32> PreExistingBoundsExact;
  for (Function &F : M)
    for (BasicBlock &BB : F)
      for (Instruction &I : BB)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact)
            PreExistingBoundsExact.insert(CB);
  // [LLM-generated] RC-58: first the run-time checks, narrows and slot proofs
  // of the recognizer's spec facts (which it emitted itself before RC-58,
  // just before this pass)
  // [LLM-generated] argument-sized / end-pointer st=assumed parameter
  // spans and st=assumed return spans become llvm.mem.claim here, so the
  // claim lowering below narrows or checks them like any other claim.
  checkFieldBoundClaims(M);
  materializeStructFieldClaims(M);
  materializeSpanClaims(M);
  materializeCallSiteSpanClaims(M);
  runCheriSpecLowering(M);
  runCensusLate(M);
  runNarrowTagCheck(M); // R6 (D46), user narrowings only (before the pass's own)
  Policy Pol = readPolicy(M);
  Lowering L(M, Pol, cheriSkipNarrowEnabled());
  L.run();
  // [LLM-generated] Record lowering completion and whether hardware-subsumed
  // bounds-check elision is permitted (only under default+abort).
  M.getOrInsertNamedMetadata("cheri.bounds.lowered");
  StringRef PanicStr = PanicOpt;
  if (PanicStr.empty())
    if (auto *MD = dyn_cast_or_null<MDString>(M.getModuleFlag("cheri.panic")))
      PanicStr = MD->getString();
  bool AllowHwSubsume = (Pol == P_Default && PanicStr != "unwind");
  if (!AllowHwSubsume)
    M.getOrInsertNamedMetadata("cheri.no_hw_subsume");
  // [LLM-generated] Record functions that had llvm.mem.claim before stripping;
  // in those functions, erase dead @llvm.assume(i1 true) hints inside
  // unreachable-terminated cold panic blocks so they do not act as fake
  // outside-loop IV uses that block LoopStrengthReduce in llc.
  SmallPtrSet<Function *, 16> ClaimFns;
  for (Function &F : M) {
    bool HasClaim = false;
    for (BasicBlock &BB : F) {
      for (Instruction &I : BB)
        if (auto *CB = dyn_cast<CallBase>(&I); CB && memannot::isMemClaim(CB)) {
          HasClaim = true;
          break;
        }
      if (HasClaim)
        break;
    }
    if (HasClaim)
      ClaimFns.insert(&F);
  }
  runCheriInvalidate(M, Pol != P_Off, &PreExistingBoundsExact); // R4 Track B (off by default), before the strip
  stripAnnotations(M);
  for (Function *F : ClaimFns) {
    for (BasicBlock &BB : *F) {
      if (!isa<UnreachableInst>(BB.getTerminator()))
        continue;
      SmallVector<Instruction *, 4> DeadAssumes;
      for (Instruction &I : BB) {
        if (auto *II = dyn_cast<IntrinsicInst>(&I);
            II && II->getIntrinsicID() == Intrinsic::assume) {
          if (auto *C = dyn_cast<ConstantInt>(II->getArgOperand(0));
              C && C->isOne())
            DeadAssumes.push_back(II);
        }
      }
      for (Instruction *I : DeadAssumes)
        I->eraseFromParent();
    }
  }
  return true;
}

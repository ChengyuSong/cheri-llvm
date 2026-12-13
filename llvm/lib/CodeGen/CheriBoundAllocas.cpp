#include "llvm/CodeGen/CheriBoundAllocas.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Analysis/CheriBounds.h"
#include "llvm/Analysis/Utils/Local.h"
#include "llvm/CodeGen/TargetLowering.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Cheri.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Transforms/Utils/CheriSetBounds.h"
#include "llvm/Transforms/Utils/Local.h"

#include <string>
#include <utility>
#include <unordered_map>

#include "llvm/IR/Verifier.h"

#define DEBUG_TYPE "cheri-bound-allocas"
using namespace llvm;
#define DBG_MESSAGE(...) LLVM_DEBUG(dbgs() << DEBUG_TYPE ": " << __VA_ARGS__)

namespace {

// Loading/storing from constant stack indices does not need to use a small
// tightly bounded capability and can use $csp instead
// TODO: remove these options once we know what the best stragegy is?
// TODO: change this to an integer threshold (more than N uses -> reuse the same one)
static cl::opt<unsigned> SingleIntrinsicThreshold(
    "cheri-stack-bounds-single-intrinsic-threshold", cl::init(5),
    cl::desc("Reuse the result of a single CHERI bounds intrinsic if there are "
             "more than N uses (default=5). A value of 0 means always."),
    cl::Hidden);

enum class StackBoundsAnalysis {
  Default,
  Simple,
  Full,
};

static cl::opt<StackBoundsAnalysis> BoundsSettingAnalysis(
    "cheri-stack-bounds-analysis",
    cl::desc("Strategy for analysing bounds for stack capabilities:"),
    cl::init(StackBoundsAnalysis::Default),
    cl::values(
        clEnumValN(StackBoundsAnalysis::Default, "default",
                   "Use the default strategy (simple for "
                   "-O0/optnone, full otherwise)"),
        clEnumValN(
            StackBoundsAnalysis::Simple, "simple",
            "Perform a simplified analysis for whether bounds are required"),
        clEnumValN(StackBoundsAnalysis::Full, "full",
                   "Fully analyse whether bounds are required")));

STATISTIC(NumProcessed,  "Number of allocas that were analyzed for CHERI bounds");
STATISTIC(NumDynamicAllocas,
          "Number of dynamic allocas that were analyzed"); // TODO: skip them
STATISTIC(NumUsesProcessed, "Total number of alloca uses that were analyzed");
STATISTIC(NumCompletelyUnboundedAllocas, "Number of allocas where CHERI bounds were completely unncessary");
STATISTIC(NumUsesWithBounds, "Number of alloca uses that had CHERI bounds added");
STATISTIC(NumUsesWithoutBounds, "Number of alloca uses that did not needed CHERI bounds");
STATISTIC(NumSingleIntrin, "Number of times that a single intrinisic was used instead of per-use");
STATISTIC(NumTagClearAllocas, "Number of allocas whose granules were tag-cleared at birth");
STATISTIC(NumTagClearGranules, "Number of 16-byte granules tag-cleared at alloca birth");
STATISTIC(NumTagClearCovered, "Number of granules not cleared: the first access is a covering store");

// [LLM-generated] RC-72 (unified ABI u0.2 6, i0.1 option E1): use before init
// on CHERI. A stack object is born with whatever the earlier frame left in its
// bytes, including tagged capabilities (the frame wipe does not touch allocas).
// With this option every alloca that may hold a capability gets one byte store
// of zero into each 16-byte granule at birth (after each lifetime.start, else
// in the entry block): a byte store clears the granule's tag, so a stale
// capability becomes an untagged value that faults at its first dereference
// (and that the allocator's free check refuses). Granules whose first access in
// the same block is a covering store are skipped (the program's store replaces
// the tag anyway; P1, body semantics). Frontend independent; off by default.
static cl::opt<bool> AllocaTagClear(
    "cheri-alloca-tag-clear", cl::init(false), cl::Hidden,
    cl::desc("Clear the capability tags of every alloca granule at birth"));
static cl::opt<bool> AllocaTagClearSkipCovered(
    "cheri-alloca-tag-clear-skip-covered", cl::init(true), cl::Hidden,
    cl::desc("With -cheri-alloca-tag-clear, skip granules whose first access "
             "is a covering store"));
static cl::opt<unsigned> AllocaTagClearMaxStores(
    "cheri-alloca-tag-clear-max-stores", cl::init(64), cl::Hidden,
    cl::desc("Above this many granules, clear an alloca with one memset"));

/// Can an object of type T hold a capability? Byte arrays and integers wider
/// than a granule are untyped storage (Rust MaybeUninit, C char buffers): yes.
static bool mayHoldCap(Type *T, const DataLayout &DL) {
  if (T->isPointerTy())
    return isCheriPointer(T, &DL);
  if (auto *AT = dyn_cast<ArrayType>(T)) {
    Type *E = AT->getElementType();
    if (E->isIntegerTy(8))
      return true;
    return mayHoldCap(E, DL);
  }
  if (auto *ST = dyn_cast<StructType>(T)) {
    for (Type *E : ST->elements())
      if (mayHoldCap(E, DL))
        return true;
    return false;
  }
  if (auto *VT = dyn_cast<VectorType>(T))
    return mayHoldCap(VT->getElementType(), DL);
  if (T->isIntegerTy())
    return T->getIntegerBitWidth() >= 128;
  return false;
}

/// Tag-clear the granules of AI right before InsertPt.
static void tagClearAt(AllocaInst *AI, uint64_t Size, Instruction *InsertPt,
                       const DataLayout &DL) {
  const uint64_t G = 16;
  uint64_t N = (Size + G - 1) / G;
  SmallVector<bool, 16> Covered(N, false);
  if (AllocaTagClearSkipCovered) {
    // Stores that come before any read, call or branch in this block and
    // write whole granules at constant offsets from AI.
    for (Instruction *I = InsertPt; I && !I->isTerminator();
         I = I->getNextNode()) {
      if (auto *SI = dyn_cast<StoreInst>(I)) {
        APInt Off(DL.getIndexTypeSizeInBits(SI->getPointerOperandType()), 0);
        const Value *Base =
            SI->getPointerOperand()->stripAndAccumulateConstantOffsets(
                DL, Off, /*AllowNonInbounds=*/true);
        uint64_t Sz = DL.getTypeStoreSize(SI->getValueOperand()->getType());
        if (Base == AI && Off.isNonNegative() && Sz >= G) {
          uint64_t O = Off.getZExtValue();
          for (uint64_t K = 0; K < N; ++K)
            if (O <= K * G && K * G + G <= O + Sz)
              Covered[K] = true;
        }
        continue;
      }
      if (isa<GetElementPtrInst, CastInst, AllocaInst>(I))
        continue;
      if (auto *II = dyn_cast<IntrinsicInst>(I))
        if (II->isLifetimeStartOrEnd() || isa<DbgInfoIntrinsic>(II))
          continue;
      if (I->mayReadOrWriteMemory() || isa<CallBase>(I))
        break;
    }
  }
  IRBuilder<> B(InsertPt);
  B.SetCurrentDebugLocation(AI->getDebugLoc());
  ++NumTagClearAllocas;
  unsigned ToClear = 0;
  for (uint64_t K = 0; K < N; ++K)
    ToClear += !Covered[K];
  NumTagClearCovered += N - ToClear;
  if (!ToClear)
    return;
  NumTagClearGranules += ToClear;
  if (ToClear > AllocaTagClearMaxStores) {
    B.CreateMemSet(AI, B.getInt8(0), Size, AI->getAlign());
    return;
  }
  for (uint64_t K = 0; K < N; ++K)
    if (!Covered[K])
      B.CreateAlignedStore(B.getInt8(0),
                           B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), AI, K * G),
                           Align(G));
}

/// E1 for one function: every static alloca of at least one granule, aligned
/// to a granule and able to hold a capability.
static void tagClearAllocas(Function &F, ArrayRef<AllocaInst *> Allocas,
                            const DataLayout &DL) {
  for (AllocaInst *AI : Allocas) {
    std::optional<TypeSize> Sz = AI->getAllocationSize(DL);
    if (!AI->isStaticAlloca() || !Sz || Sz->isScalable() ||
        Sz->getFixedValue() < 16 || AI->getAlign() < Align(16) ||
        !mayHoldCap(AI->getAllocatedType(), DL))
      continue;
    SmallVector<Instruction *, 2> Births;
    for (User *U : AI->users())
      if (auto *II = dyn_cast<IntrinsicInst>(U))
        if (II->getIntrinsicID() == Intrinsic::lifetime_start)
          Births.push_back(II->getNextNode());
    if (Births.empty())
      Births.push_back(&*F.getEntryBlock().getFirstNonPHIOrDbgOrAlloca());
    for (Instruction *At : Births)
      tagClearAt(AI, Sz->getFixedValue(), At, DL);
  }
}

class CheriBoundAllocasImpl {
public:
  StringRef getPassName() const { return "CHERI bound stack allocations"; }

  bool runOnFunction(Function &F, const TargetMachine &TM) {
    const DataLayout &DL = F.getParent()->getDataLayout();
    unsigned AllocaAS = DL.getAllocaAddrSpace();
    // Early abort if we aren't using capabilities on the stack
    if (!DL.isFatPointer(AllocaAS))
      return false;

    // always set bounds with optnone
    bool IsOptNone = F.hasFnAttribute(Attribute::OptimizeNone);
    // FIXME: should still ignore lifetime-start + lifetime-end intrinsics even at -O0
    const TargetLowering *TLI = TM.getSubtargetImpl(F)->getTargetLowering();

    LLVMContext &C = F.getContext();
    llvm::SmallVector<AllocaInst *> Allocas;
    for (auto &BB : F) {
      for (auto &I : BB) {
        if (auto *AI = dyn_cast<AllocaInst>(&I))
          Allocas.push_back(AI);
      }
    }

    // Give up if this function has no allocas
    if (Allocas.empty())
      return false;

    if (AllocaTagClear)
      tagClearAllocas(F, Allocas, DL);

    auto *SizeTy = Type::getIntNTy(C, DL.getIndexSizeInBits(AllocaAS));

    LLVM_DEBUG(dbgs() << "\nChecking function " << F.getName() << "\n");

    StackBoundsAnalysis BoundsAnalysis = BoundsSettingAnalysis;
    if (BoundsAnalysis == StackBoundsAnalysis::Default)
      BoundsAnalysis = IsOptNone ? StackBoundsAnalysis::Simple
                                 : StackBoundsAnalysis::Full;

    // This intrinsic both helps for rematerialising and acts as a marker so
    // isIntrinsicReturningPointerAliasingArgumentWithoutCapturing can safely
    // peek through it for GetUnderlyingObjects in order to not break lifetime
    // markers. Otherwise, if we have:
    //   %0 = alloca
    //   %1 = bitcast ... %0 to i8 addrspace(200)*
    //   %2 = @llvm.lifetime.start.p200i8(..., %1)
    //   ...
    //   unsafe use of %1
    // then we'll have marked the bitcast itself as unsafe and replaced its %0
    // with the bounded capability, and in general having GetUnderlyingObjects
    // return true for bounds-setting intrinsics is not safe.
    //
    // TODO: We should probably be more aggressive at sinking, which might
    // render the above no longer an issue, though likely still fragile, as
    // we'd need to stay in sync with ValueTracking.
    //
    // TODO: csetboundsexact and round up sizes
    Function *BoundedStackFn = Intrinsic::getOrInsertDeclaration(
        F.getParent(), Intrinsic::cheri_bounded_stack_cap, SizeTy);

    IRBuilder<> B(C);

    for (AllocaInst *AI : Allocas) {
      const uint64_t TotalUses = AI->getNumUses();
      NumProcessed++;
      Function *SetBoundsIntrin = BoundedStackFn;

      assert(isCheriPointer(AI->getType(), &DL));

      // For imprecise capabilities, we need to increase the alignment for
      // on-stack allocations to ensure that we can create precise bounds.
      // If not a constant then definitely a DYNAMIC_STACKALLOC; alignment
      // requirements will be added later during legalisation.
      std::optional<TypeSize> AllocaSize = AI->getAllocationSize(DL);
      Align ForcedAlignment;
      if (AllocaSize)
        ForcedAlignment = TLI->getAlignmentForPreciseBounds(*AllocaSize);
      if (ForcedAlignment > AI->getAlign())
        AI->setAlignment(ForcedAlignment);

      // Only set bounds for allocas that escape this function
      bool NeedBounds = true;
      // Always set bounds if the function has the optnone attribute
      SmallVector<Use *> UsesThatNeedBounds;
      // If one of the bounded alloca users is a PHI we must reuse the single
      // intrinsic since PHIs must be the first instruction in the basic block
      // and we can't insert anything before. Theoretically we could still
      // use separate intrinsics for the other users but if we are already
      // saving a bounded stack slot we might as well reuse it.
      CheriNeedBoundsChecker BoundsChecker(AI, DL);
      bool Simple = BoundsAnalysis == StackBoundsAnalysis::Simple;
      BoundsChecker.findUsesThatNeedBounds(&UsesThatNeedBounds, Simple);
      NeedBounds = !UsesThatNeedBounds.empty();
      NumUsesProcessed += TotalUses;

      if (!NeedBounds) {
        NumCompletelyUnboundedAllocas++;
        continue;
      }

      // Reuse the result of a single csetbounds intrinisic if we are at -O0 or
      // there are more than N users of this bounded stack capability.
      bool ReuseSingleIntrinsicCall =
          !AI->isStaticAlloca() || IsOptNone ||
          UsesThatNeedBounds.size() >= SingleIntrinsicThreshold;

      if (!AI->isStaticAlloca()) {
        NumDynamicAllocas++;
        // TODO: skip bounds on dynamic allocas (maybe add a TLI hook to check
        // whether the backend already adds bounds to the dynamic_stackalloc)
        SetBoundsIntrin = Intrinsic::getOrInsertDeclaration(
            F.getParent(), Intrinsic::cheri_bounded_stack_cap_dynamic, SizeTy);
      }

      NumUsesWithBounds += UsesThatNeedBounds.size();
      NumUsesWithoutBounds += TotalUses - UsesThatNeedBounds.size();

      // Insert immediately after the alloca, but inherit its debug loc rather
      // than the next instruction's which is entirely unrelated
      B.SetInsertPoint(AI->getNextNode());
      B.SetCurrentDebugLocation(AI->getDebugLoc());

      // Get the size of the alloca
      Value *DynamicSize;
      if (AllocaSize)
        DynamicSize = ConstantInt::get(SizeTy, *AllocaSize);
      else {
        Value *ElementSize = ConstantInt::get(
            SizeTy, DL.getTypeAllocSize(AI->getAllocatedType()));
        Value *ArraySize = B.CreateZExtOrTrunc(AI->getArraySize(), SizeTy);
        DynamicSize = B.CreateMul(ElementSize, ArraySize);
      }

      if (AllocaSize && ForcedAlignment != Align()) {
        // Pad to ensure bounds don't overlap adjacent objects
        TailPaddingAmount TailPadding =
            TLI->getTailPaddingForPreciseBounds(*AllocaSize);
        if (TailPadding != TailPaddingAmount::None) {
          Type *TypeWithPadding =
              ArrayType::get(Type::getInt8Ty(C),
                             *AllocaSize + static_cast<uint64_t>(TailPadding));
          // Instead of cloning the alloca, mutate it in-place to avoid missing
          // some important metadata (debug info/attributes/etc.).
          AI->setAllocatedType(TypeWithPadding);
          if (AI->getNumOperands() > 0)
            AI->setOperand(0, ConstantInt::get(Type::getInt32Ty(C), 1));
          DynamicSize = ConstantInt::get(
              SizeTy, *AllocaSize + static_cast<uint64_t>(TailPadding));
        }
      }

      if (cheri::ShouldCollectCSetBoundsStats) {
        cheri::addSetBoundsStats(AI->getAlign(), DynamicSize, getPassName(),
                                 cheri::SetBoundsPointerSource::Stack,
                                 "set bounds on " +
                                     cheri::inferLocalVariableName(AI),
                                 cheri::inferSourceLocation(AI));
      }

      if (ReuseSingleIntrinsicCall) {
        // If we use a single instrinsic for all uses, we can simply update
        // all uses to point at the newly inserted intrinsic.
        NumSingleIntrin++;
        Value *SingleBoundedAlloc =
            B.CreateCall(SetBoundsIntrin, {AI, DynamicSize});
        for (Use *U : UsesThatNeedBounds) {
          U->set(SingleBoundedAlloc);
        }
      } else {
        // Otherwise, we create new intrinsics for every use. This can avoid
        // stack spills but will result in additional instructions.
        // When we encounter multiple uses within the same instruction, we need
        // to ensure that we reuse the same bounded alloca intrinsic, except
        // for PHI uses with different incoming blocks where we must have
        // separate intrinsics in each block. If we don't do this, we could end
        // up creating invalid PHI nodes where the PHI node has multiple
        // entries for the same basic block and uses different incoming values,
        // or uses a value in one block for a different incoming block.
        // (for examples, see multiple-uses-in-same-instr.ll). This not only
        // avoids invalid IR, but also avoids unnecessarily creating multiple
        // intrinsic calls for non-PHIs e.g. in cases where a call instruction
        // passes the same IR variable twice.
        SmallDenseMap<std::pair<User *, BasicBlock *>, Value *> ReplacedUses;
        for (Use *U : UsesThatNeedBounds) {
          Instruction *I = cast<Instruction>(U->getUser());

          BasicBlock *MaterializingBB = nullptr;
          if (auto PHI = dyn_cast<PHINode>(I))
            MaterializingBB = PHI->getIncomingBlock(*U);

          Value *BoundedAlloca;
          auto It = ReplacedUses.find({I, MaterializingBB});
          if (It == ReplacedUses.end()) {
            auto PHI = dyn_cast<PHINode>(I);
            // First use in this instruction -> create a new intrinsic call.
            if (PHI) {
              // For PHI nodes we can't insert just before the PHI, instead we
              // must insert it just before the end of the incoming BB.
              // LLVM_DEBUG(dbgs() << "PHI use coming from"; IncomingBB->dump());
              B.SetInsertPoint(PHI->getIncomingBlock(*U)->getTerminator());
            } else {
              // Insert just before the use. This should avoid spilling
              // registers when using an alloca in a different basic block.
              B.SetInsertPoint(I);
            }
            // Bounds should have debug loc of the alloca, not the instruction
            // that happens to use them
            B.SetCurrentDebugLocation(AI->getDebugLoc());
            BoundedAlloca = B.CreateCall(SetBoundsIntrin, {AI, DynamicSize});
            ReplacedUses.insert({{I, MaterializingBB}, BoundedAlloca});
          } else {
            // Multiple uses in the same instruction -> reuse existing call.
            BoundedAlloca = It->second;
          }
          U->set(BoundedAlloca);
        }
      }
    }
    return true;
  }
};

class CheriBoundAllocasLegacy : public FunctionPass {
public:
  static char ID; // Pass identification, replacement for typeid

  CheriBoundAllocasLegacy() : FunctionPass(ID) {
    initializeCheriBoundAllocasLegacyPass(*PassRegistry::getPassRegistry());
  }

  bool runOnFunction(Function &F) override {
    auto *TPC = getAnalysisIfAvailable<TargetPassConfig>();
    if (!TPC)
      return false;
    auto &TM = TPC->getTM<TargetMachine>();
    CheriBoundAllocasImpl CBA;
    return CBA.runOnFunction(F, TM);
  }
  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<TargetPassConfig>();
    AU.setPreservesCFG();
  }
};

} // anonymous namespace

FunctionPass *llvm::createCheriBoundAllocasLegacyPass(void) {
  return new CheriBoundAllocasLegacy();
}

char CheriBoundAllocasLegacy::ID = 0;
INITIALIZE_PASS(CheriBoundAllocasLegacy, DEBUG_TYPE,
                "CHERI add bounds to alloca instructions", false, false)

PreservedAnalyses
llvm::CheriBoundAllocasPass::run(Function &F, FunctionAnalysisManager &AM) {
  CheriBoundAllocasImpl CBA;
  CBA.runOnFunction(F, *TM);
  return PreservedAnalyses::allInSet<CFGAnalyses>();
}

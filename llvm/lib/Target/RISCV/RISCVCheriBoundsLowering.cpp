//===- RISCVCheriBoundsLowering.cpp - M5r late CHERI pass (R0 stub) -------===//
// [LLM-generated] CHERI M5r R0/R1. Placed just before CheriBoundAllocas (and
// so before LoopStrengthReduce) in the RISC-V IR pipeline (at every opt
// level). R2: late census, then the per-check / per-claim CHERI decisions of
// llvm/lib/Transforms/Utils/CheriBoundsLowering.cpp, then strip annotations.
#include "RISCV.h"
#include "llvm/IR/Module.h"
#include "llvm/Pass.h"
#include "llvm/Transforms/Utils/CheriInferBoundsChecks.h"
#include "llvm/Transforms/Utils/MemAnnotCensus.h"

using namespace llvm;

#define DEBUG_TYPE "riscv-cheri-bounds-lowering"

namespace {
struct RISCVCheriBoundsLowering : public ModulePass {
  static char ID;
  RISCVCheriBoundsLowering() : ModulePass(ID) {}
  StringRef getPassName() const override {
    return "RISC-V CHERI bounds lowering (M5r)";
  }
  bool runOnModule(Module &M) override {
    return memannot::runCheriBoundsLowering(M);
  }
};
} // namespace

char RISCVCheriBoundsLowering::ID = 0;
INITIALIZE_PASS(RISCVCheriBoundsLowering, DEBUG_TYPE,
                "RISC-V CHERI bounds lowering (M5r)", false, false)

ModulePass *llvm::createRISCVCheriBoundsLoweringPass() {
  return new RISCVCheriBoundsLowering();
}

// [LLM-generated] C bounds recognizer v1 (CheriInferBoundsChecks.cpp). Added
// immediately before RISCVCheriBoundsLowering, only with
// -cheri-infer-bounds-checks.
namespace {
struct RISCVCheriInferBoundsChecks : public ModulePass {
  static char ID;
  RISCVCheriInferBoundsChecks() : ModulePass(ID) {}
  StringRef getPassName() const override {
    return "RISC-V CHERI C bounds-check recognizer";
  }
  bool runOnModule(Module &M) override {
    if (!memannot::cheriInferBoundsChecksEnabled())
      return false;
    return memannot::runCheriInferBoundsChecks(M);
  }
};
} // namespace

char RISCVCheriInferBoundsChecks::ID = 0;
INITIALIZE_PASS(RISCVCheriInferBoundsChecks, "riscv-cheri-infer-bounds-checks",
                "RISC-V CHERI C bounds-check recognizer", false, false)

ModulePass *llvm::createRISCVCheriInferBoundsChecksPass() {
  return new RISCVCheriInferBoundsChecks();
}

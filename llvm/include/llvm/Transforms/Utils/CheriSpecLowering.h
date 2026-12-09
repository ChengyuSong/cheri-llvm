//===- CheriSpecLowering.h - CHERI run-time checks of spec facts -*- C++ -*-===//
// [LLM-generated] RC-58: the CHERI lowering of the spec facts that
// CheriInferBoundsChecks / CheriContractFacts record (llvm.mem.fact
// "mem.span", !cheri.spec.span, !cheri.spec.rt): run-time checks, entry pair
// narrows and slot store proofs. See CheriSpecLowering.cpp.
//===----------------------------------------------------------------------===//
#ifndef LLVM_TRANSFORMS_UTILS_CHERISPECLOWERING_H
#define LLVM_TRANSFORMS_UTILS_CHERISPECLOWERING_H

#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {
class Module;

/// opt -passes=cheri-spec-lowering (CheriBoundsLowering runs it first).
struct CheriSpecLoweringPass : PassInfoMixin<CheriSpecLoweringPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

namespace memannot {
/// Emit the run-time checks (and narrows) of the spec facts on \p M and drop
/// the facts. False when \p M has none.
LLVM_ABI bool runCheriSpecLowering(Module &M);
} // namespace memannot
} // namespace llvm
#endif

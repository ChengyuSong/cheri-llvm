//===- CheriInferInit.h - IR-level C/C++ init inference ---------*- C++ -*-===//
// [LLM-generated] RC-85 (unified ABI u0.2 6.3): IR-level initialization
// inference for C/C++ modules.
//
// Infers strictly from LLVM IR instructions and CFG dataflow (never from
// clang attributes such as initializes/noundef/dereferenceable/!tbaa):
//   1. Must-write post-conditions ("mem.inits", st=proved,org=infer) on
//      pointer parameters and returned newly-allocated pointers.
//   2. Entry read-before-write requirements (init= on "mem.span",
//      st=assumed,org=infer) on pointer parameters without an existing span.
// Existing front-end facts (e.g. rustc org=type/org=src) are never overwritten.
//
// [LLM-generated] Order: this pass runs cheri-infer-bounds-checks first, so a
// pointer parameter already has its bounds span when init= is attached to it.
// Otherwise init inference only records a constant-prefix placeholder span and
// a reader with a dynamic length gets no init= requirement.
//===----------------------------------------------------------------------===//
#ifndef LLVM_TRANSFORMS_UTILS_CHERIINFERINIT_H
#define LLVM_TRANSFORMS_UTILS_CHERIINFERINIT_H

#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

/// Infer "mem.inits" post-conditions and "mem.span" init= entry requirements
/// from IR instructions and CFG dataflow (opt -passes=cheri-infer-init).
struct CheriInferInitPass : PassInfoMixin<CheriInferInitPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

} // namespace llvm
#endif

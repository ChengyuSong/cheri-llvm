//===- CheriInferStructTypes.h - Preserve %struct.* types pre-IC *- C++ -*-===//
//
// [LLM-generated] Per-TU pass run before InstCombine (while clang's %struct.*
// GEPs are still intact, without !tbaa) to stamp !mem.struct_field on loads/
// stores, !mem.struct_type on allocations/allocas/globals, and
// !mem.arg_struct_type on function arguments so struct identity survives -O2.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TRANSFORMS_UTILS_CHERIINFERSTRUCTTYPES_H
#define LLVM_TRANSFORMS_UTILS_CHERIINFERSTRUCTTYPES_H

#include "llvm/IR/PassManager.h"

namespace llvm {

class CheriInferStructTypesPass
    : public PassInfoMixin<CheriInferStructTypesPass> {
public:
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
};

} // namespace llvm

#endif // LLVM_TRANSFORMS_UTILS_CHERIINFERSTRUCTTYPES_H

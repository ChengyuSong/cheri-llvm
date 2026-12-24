//===- CheriInferAllocConst.h - LTO/XTU allocator & const bounds -*- C++ -*-===//
//
// [LLM-generated] Prototype pass for bottom-up custom allocator return-size
// contract inference, cross-function ABI span propagation, and standalone
// constant-size/constant-offset spatial safety proving at the LLVM IR level.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TRANSFORMS_UTILS_CHERIINFERALLOCCONST_H
#define LLVM_TRANSFORMS_UTILS_CHERIINFERALLOCCONST_H

#include "llvm/IR/PassManager.h"

namespace llvm {

class CheriInferAllocConstPass
    : public PassInfoMixin<CheriInferAllocConstPass> {
public:
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
};

} // namespace llvm

#endif // LLVM_TRANSFORMS_UTILS_CHERIINFERALLOCCONST_H

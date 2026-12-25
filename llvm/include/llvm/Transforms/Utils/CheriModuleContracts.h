//===- CheriModuleContracts.h - IR module contract records ------*- C++ -*-===//
// [LLM-generated] RC-84 (unified ABI u0.1 4, u0.2 6.6): module contract
// records and the link-time contract check, at the LLVM IR level.
//===----------------------------------------------------------------------===//
#ifndef LLVM_TRANSFORMS_UTILS_CHERIMODULECONTRACTS_H
#define LLVM_TRANSFORMS_UTILS_CHERIMODULECONTRACTS_H

#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

/// Emit this module's contract record as named metadata !cheri.contracts.abi
/// (opt -passes=cheri-emit-contracts; -cheri-contracts-out=<file> also writes
/// the record as text).
struct CheriEmitContractsPass : PassInfoMixin<CheriEmitContractsPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// Check this module's declarations and call sites against the contract
/// records of other modules (-cheri-contract-records=<file>[,<file>...], or
/// the records llvm-link merged into this module) and import the confirmed
/// facts onto the declarations as org=sum (opt -passes=cheri-link-contracts).
struct CheriLinkContractsPass : PassInfoMixin<CheriLinkContractsPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// [LLM-generated] RC-105: cross-language Rust<->C ABI check. Classifies each
/// FFI boundary site of this module against the contract records of the
/// other side (-cheri-contract-records) as PROVED, VIOLATION or UNPROVED
/// (opt -passes=cheri-check-contracts).
struct CheriCheckContractsPass : PassInfoMixin<CheriCheckContractsPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// [LLM-generated] Emit this module's !cheri.contracts.abi metadata into a
/// concatenable binary ELF section ".memabi.contracts" for rtld/dlopen
/// resolution (opt -passes=cheri-emit-elf-contracts).
struct CheriEmitElfContractsPass : PassInfoMixin<CheriEmitElfContractsPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

} // namespace llvm
#endif

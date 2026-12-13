//===- CheriInferBoundsChecks.h - C spatial bounds-check recognizer -*- C++ -*-===//
// [LLM-generated] CHERI C bounds recognizer, v1 (no elision).
//
// A module pass with a per-function analysis. At an allocation site it
// establishes "this SSA value is the size of this pointer" as a (p, n, unit)
// pair (unit: bytes or sizeof(T) elements; the requested size, not the
// CHERI-representable length) and propagates the pair through constant and
// no-wrap GEPs, PHIs/selects whose incomings agree, and a visible field store
// pair. A conditional branch on an icmp is a bounds check when all four hold:
// bounds shape, an access indexes the base with that index, the limit belongs
// to the base, and the in-range edge dominates the access. The other edge
// may be a noreturn call, an error return, a skip of the access or a loop
// exit; all are labeled and the census records which.
//
// v1 only labels: a matched check gets a "mem.check" bundle with
// CHKF_Inferred (on the existing noreturn failure call, or on an
// llvm.mem.fact in the failure block when the C fail path is ordinary
// control) and !mem.guard on the guarded GEPs. CheriBoundsLowering keeps every
// inferred check. No icmp or branch is removed or rewritten, no narrow is
// inserted, no "mem.alloc_inbounds" is emitted. Runs immediately before
// CheriBoundsLowering.
//===----------------------------------------------------------------------===//
#ifndef LLVM_TRANSFORMS_UTILS_CHERIINFERBOUNDSCHECKS_H
#define LLVM_TRANSFORMS_UTILS_CHERIINFERBOUNDSCHECKS_H

#include "llvm/ADT/StringRef.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {
class Module;

/// \p Always: run even without -cheri-infer-bounds-checks (the explicit
/// opt -passes=cheri-infer-bounds-checks form). Pipeline insertions pass
/// false, so the pass is a no-op there unless the option is given.
struct CheriInferBoundsChecksPass : PassInfoMixin<CheriInferBoundsChecksPass> {
  bool Always;
  explicit CheriInferBoundsChecksPass(bool Always = true) : Always(Always) {}
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// [LLM-generated] Round 10: prove whole-program caller / field contracts
/// and attach them as metadata for the recognizer (opt
/// -passes=cheri-contract-facts; in the pipeline via -cheri-contract-facts).
struct CheriContractFactsPass : PassInfoMixin<CheriContractFactsPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// [LLM-generated] RC-67: infer proved "mem.own" ownership facts (temporal
/// ABI t0.2 5.1) on signatures (opt -passes=cheri-temporal-own; in the
/// pipeline via -cheri-temporal-own: per file after the TU inliner, and at
/// the start of full LTO, before the LTO inliner).
struct CheriTemporalOwnPass : PassInfoMixin<CheriTemporalOwnPass> {
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

namespace memannot {
/// [LLM-generated] RC-67: -cheri-temporal-own (default off).
LLVM_ABI bool cheriTemporalOwnEnabled();
/// [LLM-generated] RC-64 item 3: \p M carries "cheri.spec v1" records (the
/// contract prover may assume or run-time check them).
LLVM_ABI bool moduleHasContractSpec(Module &M);
/// Prove contracts on \p M and attach them as metadata.
LLVM_ABI bool runCheriContractFacts(Module &M);
/// -cheri-infer-bounds-checks (default off): run the recognizer in the
/// codegen pipeline and at OptimizerLast, just before CheriBoundsLowering.
LLVM_ABI bool cheriInferBoundsChecksEnabled();
/// [LLM-generated] RC-66 step 7: -cheri-contract-inv (s0.4 object invariants)
LLVM_ABI bool cheriContractInvEnabled();
/// Run the recognizer on \p M. Returns true if the module changed.
LLVM_ABI bool runCheriInferBoundsChecks(Module &M);
/// [LLM-generated] RC-58: write one stats line where the recognizer writes
/// its own (-cheri-infer-bounds-stats: stderr, -cheri-infer-bounds-stats-out:
/// appended to the file); CheriSpecLowering's line goes there too.
LLVM_ABI void emitInferStatsLine(StringRef Line);
/// [LLM-generated] RC-34: -cheri-contract-cfi, for LowerTypeTests (RC-51: on
/// by default when the contract prover runs, or when the flag is given).
LLVM_ABI bool cheriContractCFIEnabled();
/// Record on each indirect call guarded by an enforced CFI check (a type
/// test or checked load whose failure edge traps, success edge dominating the
/// call) the members of the type id as !cheri.cfi.callees. Called by
/// LowerTypeTests before it lowers the tests. Returns the number of calls.
LLVM_ABI unsigned annotateCFIEnforcedCalls(Module &M);
} // namespace memannot
} // namespace llvm
#endif

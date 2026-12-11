//===- CheriSafetyClaims.h - Prove source SAFETY claims at call sites -----===//
//
// LLM-generated research prototype (local branch only; not for upstream).
//
// [LLM-generated] RC-64 (spatial ABI s0.3 rule 4, s6.2). A Rust `#[requires]`
// / `#[mem_contract]` pointer contract is a claim the source makes, not a
// fact. rustc writes it at every call site of the contracted function as an
// assumed "mem.span" on the argument plus
//   "mem.claim.src"="<claim> of <callee> at <file>:<line>:<col>"
// CheriSafetyClaimsPass (IR level) tries to discharge each claim from facts
// the caller has PROVED (an assumed fact never proves a claim):
//   * a proved "mem.span" or dereferenceable(N) on a caller parameter;
//   * the caller's stack or global object (constant size);
//   * a proved return fact of the call that produced the pointer;
//   * any extra source added with addFactSource;
//   * under full LTO only (cheri-safety-claims-lto, at the start of the LTO
//     pipeline): the whole-program caller contracts the C/C++ contract prover
//     (cheri-contract-facts: bounds recognizer pairs, field contracts,
//     points-to) proves for the caller's own parameters, with nonnull and
//     alignment checked at every call. Assumed facts (source contracts, spec
//     records the prover would assume) never take part.
// A proved claim's call-site span becomes st=proved and gets
// "mem.claim.proof"="<source>". An unproven claim stays assumed: the pass
// reports it (warning by default, error under -cheri-safety-claims=error)
// and passes the argument through llvm.mem.claim(p, bytes, Param|Untrusted),
// which the late CHERI lowering (cheri-bounds-lowering) always narrows. The
// pass makes no CHERI decision itself.
//
// Intended placement: PipelineStart (before inlining).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TRANSFORMS_UTILS_CHERISAFETYCLAIMS_H
#define LLVM_TRANSFORMS_UTILS_CHERISAFETYCLAIMS_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/PassManager.h"
#include <functional>
#include <optional>
#include <string>

namespace llvm {
class CallBase;
class Value;

namespace safetyclaims {
/// A proved extent of a pointer at a call: Count * ElemSize bytes when Count
/// is set, else ConstBytes; or a NUL-terminated string.
struct ProvedExtent {
  Value *Count = nullptr;
  uint64_t ElemSize = 1;
  std::optional<uint64_t> ConstBytes;
  bool CStr = false;
  bool NonNull = false;
  uint64_t Align = 1;
};
/// A source of PROVED facts about Ptr at Site. It must never return an
/// assumed fact (no circular proofs).
using FactSource = std::function<void(Value *Ptr, CallBase &Site,
                                      SmallVectorImpl<ProvedExtent> &Out)>;
} // namespace safetyclaims

class CheriSafetyClaimsPass : public PassInfoMixin<CheriSafetyClaimsPass> {
public:
  /// Where the pass runs.
  ///  * Sites: call-site claims (PipelineStart, before inlining).
  ///  * PostInline (RC-65, cheri-safety-claims-post-inline): per-TU, after
  ///    the inliner: try again to prove each claim an earlier run handed to
  ///    llvm.mem.claim, from proved facts and the module's visible callers.
  ///  * LTO: the full-LTO re-proof (cheri-safety-claims-lto): try again to
  ///    prove each claim an earlier run handed to llvm.mem.claim, now also
  ///    from the whole-program C/C++ contract facts, and drop the claim when
  ///    proved.
  ///  * LTOLate (RC-65, cheri-safety-claims-lto-late): the same after the LTO
  ///    inliner (no contract upgrades).
  enum Stage { Sites, PostInline, LTO, LTOLate };
  explicit CheriSafetyClaimsPass(bool IsLTO = false)
      : At(IsLTO ? LTO : Sites) {}
  explicit CheriSafetyClaimsPass(Stage S) : At(S) {}
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  /// Add a further source of proved facts, tried after the built-in ones.
  void addFactSource(StringRef Name, safetyclaims::FactSource S) {
    Extra.push_back({Name.str(), std::move(S)});
  }

private:
  PreservedAnalyses runLTO(Module &M);
  Stage At;
  SmallVector<std::pair<std::string, safetyclaims::FactSource>, 2> Extra;
};

} // namespace llvm

#endif

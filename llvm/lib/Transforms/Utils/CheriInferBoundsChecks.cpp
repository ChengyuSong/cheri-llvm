//===- CheriInferBoundsChecks.cpp - C spatial bounds-check recognizer -----===//
// [LLM-generated] CHERI C bounds recognizer, v1 (labels and census only).
// See CheriInferBoundsChecks.h for the contract.
//
// Pair facts (p, n, unit):
//   - allocation byte size: the size operand of malloc / realloc / operator
//     new / aligned_alloc, allocsize(...) callees, alloca, and defined
//     non-interposable globals (the requested size, not the CHERI length);
//   - element count: n of a visible `n * esz` / `n << k` size operand (only
//     when the multiply cannot wrap: nuw or SCEV-proved), calloc(n, esz),
//     [N x T] allocas and globals, and VLA `alloca T, n`;
//   - propagated through constant-offset GEPs, single-index GEPs whose offset
//     cannot wrap (nuw, or inbounds with a known non-negative index), PHIs and
//     selects whose incoming facts agree, and a field store visible through
//     MemorySSA (s->data = malloc(...), later loaded with no clobber);
//   - (ptr p, int n) parameters: a used pair, never allocation-bounded;
//   - a limit known <= the allocation size at the check: a used length.
// Nothing crosses a call that is not an allocation, and no memory analysis
// beyond the MemorySSA clobber of the two field loads is done.
//
// A conditional branch on an icmp is labeled only when all four hold:
//   1. shape: idx < lim / idx+C < lim / idx+C <= lim (unsigned or signed with
//      idx known >= 0, i+C with nuw) or gep(b, idx) < gep(b, lim);
//   2. a load / store / atomic / mem intrinsic uses gep(base, idx') with idx'
//      in range by SCEV;
//   3. the limit belongs to that base (one of the strengths above);
//   4. the access runs only on the in-range edge (edge dominance).
// The fail path is not a criterion: abort/assert, return EINVAL, goto error,
// skip-the-access and a loop header/latch exit are all labeled when the four
// tests hold; the census records which one so later work can see which
// labeled checks a capability could subsume (a loop exit never: it is the
// loop's control). Only accesses the in-range edge dominates are guarded.
//
// [LLM-generated] Round 3 shapes (-cheri-infer-bounds-range, default on). The
// same four tests, with the "in range" proof done on byte offsets by SCEV:
//   (a) a signed index with no non-negative proof at the compare is accepted
//       for an access whose own index proves it: `zext nneg` of the index, or
//       a `nuw` GEP of the index or its sext (a negative index is poison
//       there, so the access is UB);
//   (b) pointer-range compares `p < end` / `p + k <= end` with end = gep(b,
//       n): the access [p', p'+size) ends at or below the compared pointer,
//       and p' is a forward cursor of b (b plus non-negative no-wrap steps);
//   (c) a counter checked while a different pointer advances: the exit count
//       of the check's exiting block bounds the iteration, and the access
//       pointer is an affine recurrence of the same loop;
//   (d) the length test of memcpy / memmove / memset / strlcpy / snprintf /
//       memchr ... : the access is [p, p + len), len taken from the call;
//   (e) eq / ne latches after rotation and countdown `n--` / `--nleft` loops,
//       through the same exit count.
// The pair (b, n, unit) still comes from the v1 strengths (allocation, const
// array, field pair, (ptr, int) parameters, len <= cap). New strength
// check_range: a constant limit on a field-like base (constant non-zero
// offset from a pointer, e.g. tptr->weekday[i]); the accesses are proved in
// [base, base + limit * esz), the field length itself is the C type.
// Accesses guarded by a round-3 match carry !mem.guard themselves (load,
// store, atomic, mem intrinsic or library call). Nothing is removed.
// v1 fix: a mem intrinsic through gep(b, i) is only guarded when its constant
// length fits the element (v1 ignored the length).
// Round 4 [LLM-generated]:
// ptr_diff: `i < (End - Begin) / esz` (cheri.cap.diff or ptrtoint sub, then
// ashr/lshr/sdiv/udiv by esz, or the byte difference when esz == 1) with the
// access Begin[i] of that same esz, Begin the very value the difference
// subtracts. The fact (Begin, D, esz) only claims i < D, which the compare
// proves (strict compares only; access size + constant offset <= esz; the
// GEP offset may not wrap). Nothing about End is needed for the fact: if End
// were below Begin, D is huge and the claim still holds. The pairing of End
// with Begin (that D * esz is the live range [Begin, End)) is either proved
// (End is Begin plus non-negative no-wrap steps) or the container convention
// that begin/end are two fields of one object (option
// -cheri-infer-bounds-ptr-diff-fields; that one is a naming assumption, not
// used by the fact or by the clamped narrowing). End loaded from another
// object, a different divisor, a non-strict compare, or a limit that is not
// the plain quotient are refused.
// deref_param: a constant limit L on a parameter at offset 0 with
// dereferenceable(N), L * esz <= N (std::array<T, L> by reference).
// Round 5 [LLM-generated]:
// loaded_pair: `i < n` guarding d[i] where n (through zext / trunc / lshr /
// and by constants) and d are both rooted in one object S: loaded from S at
// a constant offset, or (d only) a constant inbounds offset of S itself (an
// in-object buffer); a select is followed when both arms have the same root,
// and a select base needs a select limit on the same condition (the SSO
// long/short arms of std::string). The fact i < n is proved by the compare;
// that n counts d's elements is the class invariant of span / string_view /
// string (assumed; -cheri-infer-bounds-loaded-pair, default on). Strict
// compares only: string::operator[] allows i == size (the terminator) and
// stays unlabeled, since size + 1 is not proved not to wrap. A function that
// stores to either field itself is left to field_pair (refused here).
// SCEV: two recurrences of loops with no dominance between them are never
// subtracted (the v1 crash in getMinusSCEV).
//===----------------------------------------------------------------------===//
#include "llvm/Transforms/Utils/CheriInferBoundsChecks.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/BasicAliasAnalysis.h"
#include "llvm/Analysis/CFG.h"
#include "llvm/Analysis/CaptureTracking.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/MemoryBuiltins.h"
#include "llvm/Analysis/MemoryLocation.h"
#include "llvm/Analysis/MemorySSA.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/TypeBasedAliasAnalysis.h"
#include "llvm/Analysis/TypeMetadataUtils.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"
#include "llvm/IR/GetElementPtrTypeIterator.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/LoopUtils.h"
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <tuple>

using namespace llvm;
using namespace llvm::PatternMatch;

#define DEBUG_TYPE "cheri-infer-bounds-checks"

static cl::opt<bool> InferEnable(
    "cheri-infer-bounds-checks", cl::init(false), cl::Hidden,
    cl::desc("Run the C bounds-check recognizer (v1: labels inferred "
             "mem.check markers that CheriBoundsLowering always keeps) just "
             "before the late CHERI pass"));
static cl::opt<bool> InferLabel(
    "cheri-infer-bounds-label", cl::init(true), cl::Hidden,
    cl::desc("Plant inferred mem.check markers; false: census only"));
static cl::opt<bool> InferStats(
    "cheri-infer-bounds-stats", cl::init(false), cl::Hidden,
    cl::desc("Print the C bounds recognizer census to stderr"));
static cl::opt<std::string> InferStatsOut(
    "cheri-infer-bounds-stats-out", cl::init(""), cl::Hidden,
    cl::desc("Append one line of C bounds recognizer census to this file"));

static cl::opt<bool> InferRange(
    "cheri-infer-bounds-range", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 3 shapes: signed index with an access-side "
             "non-negative proof, pointer ranges, loop exit counts (co-induction, "
             "eq/ne latches, countdowns) and length-taking calls"));
static cl::opt<bool> InferCheckRange(
    "cheri-infer-bounds-check-range", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 3: label a constant limit on a field-like "
             "base (strength check_range). Round 8: off by default; the label "
             "claims the field has that length (the C type), an assumption. "
             "Proven-only, the same check is labeled unpaired."));

static cl::opt<bool> InferPtrDiff(
    "cheri-infer-bounds-ptr-diff", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 4: label i < (End - Begin) / esz on "
             "Begin[i] (strength ptr_diff)"));
static cl::opt<bool> InferPtrDiffFields(
    "cheri-infer-bounds-ptr-diff-fields", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 4: also pair End with Begin when both are "
             "loaded from the same object (container begin/end fields); the "
             "fact does not depend on it. Round 8: off by default (the pairing "
             "is the container invariant, an assumption)"));
static cl::opt<bool> InferDerefParam(
    "cheri-infer-bounds-deref-param", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 4: label a constant limit on a "
             "dereferenceable(N) parameter at offset 0 (strength deref_param). "
             "Round 8: off by default; dereferenceable(N) is the language rule "
             "that a reference names a whole object, an assumption"));
static cl::opt<bool> InferUsedParam(
    "cheri-infer-bounds-used-param", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 8: label i < n on p[i] for (ptr p, int n) "
             "parameters as a used pair (strength used_param). Off by default: "
             "that n counts p's elements is the caller's contract, an "
             "assumption. Proven-only, the check is labeled unpaired when the "
             "unpaired proof holds."));

static cl::opt<bool> InferLoadedPair(
    "cheri-infer-bounds-loaded-pair", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 5: label i < n on d[i] when d and n are "
             "both loaded from one object (strength loaded_pair; assumes the "
             "class invariant that n counts d's elements; the fact itself "
             "is proved by the compare). Round 8: off by default"));

static cl::opt<bool> InferOkCarrier(
    "cheri-infer-bounds-ok-carrier", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 5: when the base or limit is computed "
             "only after the check, put the marker (llvm.mem.fact) at the "
             "first guard in the in-range region"));

static cl::opt<bool> InferUnpaired(
    "cheri-infer-bounds-unpaired", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 6: label a proved check whose limit is "
             "not paired with the object (strength unpaired; detection only, "
             "nothing assumed)"));

static cl::opt<bool> InferShapes13(
    "cheri-infer-shapes-r13", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 13: two loop shapes proven from the IR: "
             "(1) a p != end loop whose end is gep inbounds/nuw start, off with "
             "off != 0 on entry (start <u end, whole steps); (2) a p <u end "
             "loop whose start is rebased by llvm.cheri.cap.diff onto end - c"));
static cl::opt<bool> InferRangeOrder(
    "cheri-infer-bounds-range-order", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 7: in a p != end loop with another exit "
             "(or a call that may not return), assume the iterator range is "
             "valid: the start reaches end by whole steps (first <= last). "
             "Round 8: off by default, and it also gates the single-exit "
             "argument (start past end only ends in UB: forward progress and "
             "inbounds poison are language rules). Proved without it only "
             "when entry guards put the start at or before end and the step "
             "divides the gap."));
static cl::opt<bool> InferNonEmpty(
    "cheri-infer-bounds-non-empty", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 7: label n != 0 before an access at d "
             "(d[0], proved; labeled unpaired unless a pairing is proved) and "
             "b != e before *b or e[-1] (front/back; needs "
             "-cheri-infer-bounds-range-order, off by default)"));
static cl::opt<bool> InferInclusive(
    "cheri-infer-bounds-inclusive", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 6: i <= n guarding p[i] is labeled with "
             "limit n + 1. Proved when n + 1 cannot wrap; for a loaded (data, "
             "size) pair (string's terminator) this ASSUMES element n exists "
             "(size < capacity), so n + 1 does not wrap. Round 8: that case "
             "needs -cheri-infer-bounds-loaded-pair (off by default); the "
             "default is the proved form only"));

bool memannot::cheriInferBoundsChecksEnabled() { return InferEnable; }

// [LLM-generated] Round 12: demand-driven contract proofs (per read).
static cl::opt<bool> ContractDemand(
    "cheri-contract-demand", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 12: with -cheri-contract-facts, prove "
             "each (begin, len/end) pair at the read that feeds a check by "
             "walking the reaching writes backward over the whole program"));
static cl::opt<std::string> ContractDemandLog(
    "cheri-contract-demand-log", cl::init(""), cl::Hidden,
    cl::desc("[LLM-generated] Round 12: print the full search log of refused "
             "reads whose location contains this string"));
// [LLM-generated] Round 13: resolve indirect calls from a field-sensitive
// whole-module points-to and use it for "may unseen code write this object".
static cl::opt<bool> ContractDevirt(
    "cheri-contract-devirt", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] Round 13: with -cheri-contract-facts, resolve "
             "indirect calls whose targets are all provable from the module "
             "(field-sensitive points-to) and feed them to the summaries. On "
             "by default (RC-51; =false: off)"));
// [LLM-generated] RC-37: field-sensitive points-to precision/cost knobs.
static cl::opt<bool> ContractHeapContext(
    "cheri-contract-heap-context", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] RC-37: with -cheri-contract-devirt, give each "
             "call site of an allocator wrapper (a function that returns one "
             "fresh allocation and does not leak it otherwise) its own heap "
             "object in the field-sensitive points-to"));
// RC-38: on by default (128) whenever -cheri-contract-devirt runs the
// field-sensitive points-to; no proof, match or resolved call changed on the
// rc38 wider corpus (14 LTO modules, 944 single modules).
static cl::opt<unsigned> ContractFSCap(
    "cheri-contract-fs-cap", cl::init(128), cl::Hidden,
    cl::desc("[LLM-generated] RC-37: with -cheri-contract-devirt, a "
             "field-sensitive points-to set with more than this many "
             "locations falls back to unknown: its objects escape, exactly "
             "as if unseen code could reach them (default 128; 0: off)"));
// RC-38: on by default whenever -cheri-contract-devirt runs the
// field-sensitive points-to; no proof or match changed and no resolved call was
// lost on the rc38 wider corpus (14 LTO modules, 947 single modules).
static cl::opt<bool> ContractFSUSubsumes(
    "cheri-contract-fs-u-subsumes", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-38: with -cheri-contract-devirt, a "
             "field-sensitive points-to set that holds the unknown location "
             "drops the escaped functions and constants in it (unknown "
             "already stands for every escaped object) (default on; "
             "=false: off)"));
// [LLM-generated] RC-40: only a function entry can be called.
static cl::opt<bool> ContractCalleeEntry(
    "cheri-contract-callee-entry", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-40: with -cheri-contract-devirt, read the "
             "callee value of an indirect call as the function entries it may "
             "hold: a data object in its points-to set is dropped (calling a "
             "capability without execute permission traps, and is undefined "
             "in C) and a function at an unknown offset counts as the function "
             "(a sentry cannot be offset; any other offset traps). On by default "
             "(RC-51; =false: off)"));
// [LLM-generated] RC-40: virtual calls narrowed to the vtable slot.
static cl::opt<bool> ContractVCallSlots(
    "cheri-contract-vcall-slots", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-40: with -cheri-contract-devirt, a virtual "
             "call (callee loaded at constant offset K from a value loaded "
             "with the 'vtable pointer' TBAA tag) whose callee value is not "
             "only functions may call only a function at address point + K of "
             "a vtable whose address point the module stores as a vtable "
             "pointer (or lists in a VTT), with the call's arity. Assumes the "
             "Itanium C++ ABI and that every vtable is in the module (whole "
             "program; enforced at run time by CFI where it checks the call); "
             "applies only when main is the one function defined for outside "
             "callers, every function and global the module declares is C "
             "runtime (or -cheri-contract-whole-program is given), and module "
             "asm is only symbol directives (RC-51). On by default (RC-51; "
             "=false: off)"));
// [LLM-generated] RC-51: what unseen code is (the closure of -cheri-contract-
// vcall-slots, the unlowered CFI tests).
static cl::opt<bool> ContractWholeProgram(
    "cheri-contract-whole-program", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] RC-51: assert that no code outside the module "
             "creates C++ objects or writes vtable pointers, whatever the "
             "module declares (like -whole-program-visibility; e.g. a static "
             "link of everything but a C runtime). Without it "
             "-cheri-contract-vcall-slots closes the address points only when "
             "every function and global the module declares is a C runtime "
             "symbol (the C library, POSIX threads, system calls, the "
             "unwinder) and its module-level asm only names symbols (.weak, "
             ".equ, .symver, link warnings)"));
static cl::opt<bool> ContractCFIUnlowered(
    "cheri-contract-cfi-unlowered", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] RC-51: with -cheri-contract-cfi, also trust an "
             "unlowered llvm.type.test / llvm.type.checked.load guard, with "
             "the type id's members in this module as its set. Only for a "
             "full-LTO module that LowerTypeTests will lower as it is (opt "
             "tests); before an LTO link (a pre-link optimizer run) the "
             "members are incomplete and code generation rejects unlowered "
             "tests. Off: only the sets LowerTypeTests recorded "
             "(!cheri.cfi.callees) when it lowered the tests"));
static cl::opt<bool> ContractParamPairs(
    "cheri-contract-param-pairs", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-42: (1) an extent contract (F, p, K): at "
             "every call of F (all callers known) [p, p + K) lies in p's "
             "object, K from a constant compared with an index of p or a "
             "constant offset from p; it pairs p with a limit known <= K / "
             "esz. (2) a return contract (F, q, esz): F's result and its "
             "argument q are an end pair at every return. (3) more end and "
             "count pairs: a phi or select against one common end or count, "
             "a loop phi assumed for its earlier values (inductive), p + esz "
             "after p < e, a call result with a return contract. (4) a check "
             "whose (base, limit) is so proven is upgraded from unpaired to "
             "paired. On by default (RC-50; =false: off)"));
// [LLM-generated] RC-66: ABI-SPATIAL s0.4 draft, object (type) invariants.
static cl::opt<bool> ContractInv(
    "cheri-contract-inv", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] RC-66: with -cheri-contract-facts, prove the "
             "field pairs of each struct type (TBAA base type) over the whole "
             "program (also with -cheri-contract-demand), write a type's pairs "
             "proved for every object of the type as an ABI !cheri.inv record "
             "(st=proved,org=infer; s0.4 draft) instead of per-load facts, and "
             "let the recognizer pair two loads of one object in one state from "
             "the proved records (assumed records, e.g. !cheri.layout, never "
             "pair)"));
static cl::opt<bool> ContractModRef(
    "cheri-contract-modref", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-42 mod/ref: with -cheri-contract-param-pairs "
             "and -cheri-contract-devirt, a write (store, memory intrinsic, "
             "call) is shown not to change a location when the field-"
             "sensitive points-to sets do not overlap (an escaped object may "
             "be written by unseen code; a call writes what its callees' "
             "summaries write, an open indirect call or a bodyless one every "
             "escaped object, its arguments and what escaped functions write), "
             "or when LLVM alias analysis says no alias in one function. Used "
             "by the demand walk, call-site forwarding and out-parameter slot "
             "contracts. On by default (RC-50; =false: off)"));
static cl::opt<bool> ContractEscNarrow(
    "cheri-contract-escape-narrow", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-43: with -cheri-contract-devirt, the field-"
             "sensitive points-to solve drops writes into constant globals "
             "after their initializers (a store to a constant is undefined), "
             "and resolves a virtual call that lost its CFI callee metadata "
             "when every value of its vtable pointer is fixed by a dominating "
             "CFI guard to one constant address point. On by default (RC-51; "
             "=false: off)"));
// [LLM-generated] RC-44: spec annotations.
static cl::opt<bool> ContractSpec(
    "cheri-contract-spec", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-44: read the module's \"cheri.spec v1\" "
             "records (constant strings in section llvm.metadata, e.g. from "
             "libc++) and use them as stated invariants: (1) fn/pair: an end "
             "pair of two arguments at entry, (2) fn/slot: every pointer the "
             "function stores to an out-parameter slot is end-paired with an "
             "argument, (3) sso: the std::string short/long (pointer, size) "
             "pairs read under the long flag by code from the named header. "
             "Function contracts are assumed at entry and checked at every "
             "visible call (slots: in the body); string pairs are assumed at "
             "the reads and checked at the setter stores seen. A failing or "
             "unseen use is reported and the annotation stays assumed (see "
             "-cheri-contract-spec-unchecked). With -cheri-contract-facts and "
             "-cheri-contract-param-pairs (slots: -cheri-contract-modref). Also "
             "enables two end-pair rules the UTF converters need: an advance "
             "by a variable non-negative index, and a phi of advances, each "
             "checked against the end where the result is used. On by default (RC-50; "
             "=false: off)"));
static cl::opt<bool> ContractSpecUnchecked(
    "cheri-contract-spec-unchecked", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] RC-44: with -cheri-contract-spec, keep assuming "
             "an annotation that a visible use fails or whose callers are not "
             "all visible (the default before RC-50). false (the default): use only "
             "the annotations checked "
             "everywhere (a function contract becomes an ordinary candidate "
             "of a function whose every caller is known; the string pairs "
             "need every setter store seen to be checked)"));
static cl::opt<bool> ContractSpecChecks(
    "cheri-contract-spec-checks", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-45: with -cheri-contract-spec, check at run "
             "time each annotation the prover does not check everywhere, so "
             "it is used as checked: an entry check of an unproven pair "
             "(begin tagged, base <= begin <= end <= top, whole elements), a "
             "store check of each unproven slot store, and a (pointer, size) "
             "check where the string invariant pairs a use; a failed check "
             "traps (llvm.trap). A slot another write (a call) may change "
             "before a return or a reload is dropped. On by default (RC-50; =false: off)"));
static cl::opt<bool> ContractSpecSSOChecks(
    "cheri-contract-spec-sso-checks", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-45: with -cheri-contract-spec-checks, check "
             "a string invariant pair where the recognizer uses it (pointer "
             "tagged and in bounds, size within its capability) when the "
             "setter stores are not all checked (default; the prover does "
             "not use the invariant then). false: use the string pairs only "
             "when every setter store checks"));
// [LLM-generated] RC-56
static cl::opt<bool> ContractSpecVec(
    "cheri-contract-spec-vec", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] RC-56: with -cheri-contract-spec-checks, use a "
             "spec \"vec\" record (libc++ std::vector's pointer layout): the "
             "recognizer pairs a limit (end - begin) / esz with begin when "
             "both are loaded in one state from the begin and end fields "
             "of one vector (struct-path TBAA), or flow from such loads "
             "through phis of one block, and checks each such (begin, end) "
             "read at run time just after it (begin tagged, base <= begin "
             "<= end <= top, whole elements; a failure traps), so the pair "
             "is sound. Off by default: the pairs only pay once their checks "
             "can be removed (an exact narrow of a dynamic length); a check "
             "per loop entry for nothing until then"));
// [LLM-generated] RC-58: -cheri-contract-spec-narrow, -spec-narrow-slots and
// -spec-slot-proofs (RC-47..RC-49) are the CHERI lowering's
// (CheriSpecLowering.cpp): the narrows and slot store proofs are its
// decisions on the spec facts recorded here.
// [LLM-generated] RC-45: an annotation is used whether or not it is checked
// everywhere (assumed, or checked at run time where it is not)
static bool specAssume() { return ContractSpecUnchecked || ContractSpecChecks; }
static cl::opt<bool> ContractExactBodies(
    "cheri-contract-exact-bodies", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-52: with -cheri-contract-facts, a callee's "
             "body is used at a call only as one of the codes the call may "
             "run unless its definition is exact: a linkonce_odr, weak or "
             "available_externally body may be replaced at link time by "
             "another copy (same source, differently refined), so the call "
             "may also run unseen code (its effects are the declaration's, "
             "as for a bodyless callee) and the callee's return and slot "
             "contracts are not used at it. On by default (=false: the RC-51 "
             "behaviour, which reads such a body as the code that runs)"));
// [LLM-generated] RC-52: F's body is the code a call of F runs (see
// -cheri-contract-exact-bodies; LLVM's hasExactDefinition, as FunctionAttrs).
static bool xbody(const Function *F) {
  return F && !F->isDeclaration() &&
         (!ContractExactBodies || F->hasExactDefinition());
}
// [LLM-generated] RC-52: no body, or a body another copy may replace: the
// call may run code that is not in the module (a declaration's effects).
static bool xunseen(const Function *F) { return !F || !xbody(F); }
// [LLM-generated] RC-55
static cl::opt<bool> ContractFoldCapDiff(
    "cheri-contract-fold-capdiff", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-55: in the pair rules, read cap.diff(gep P, k, P) "
             "(a byte GEP of P itself, or a constant offset) as k: the intrinsic "
             "is the address difference and the GEP adds k to P's address, both "
             "modulo 2^64, so the value is k exactly whatever the GEP's flags or "
             "P's tag and seal. On by default (=false: no fold)"));
// [LLM-generated] RC-55
static cl::opt<bool> ContractDiffMultiple(
    "cheri-contract-diff-multiple", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-55: in the pair rules, a byte count "
             "cap.diff(X, Y) is a multiple of the element size when (Y, X) is "
             "itself a proven begin/end pair of that element size (a vector "
             "copy's length inherits the source's divisibility; the source pair "
             "is proven by the same rules: a field fact, a demand proof, a "
             "contract), not only when SCEV shows the low bits clear. On by "
             "default (=false: SCEV only)"));
// [LLM-generated] RC-55
static cl::opt<bool> ContractEndAfterBegin(
    "cheri-contract-end-after-begin", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-55: with -cheri-contract-facts, an end field "
             "stored alone keeps the (begin, end) fact when its value is a "
             "proven end of the begin field's current value, read from the "
             "latest store or load of the begin field on the path (only writes "
             "to other fields of the same object, or to memory outside the "
             "object's class, in between), e.g. a vector copy that stores "
             "begin = end = new(n), copies, then end = begin + n. On by default "
             "(=false: only end reset to begin, or moved by one element)"));
// [LLM-generated] RC-46: the strengths whose pair is not an assumption. A used
// parameter or a length under an extent contract may rest on a spec pair
// (RC-42 pair upgrade); that is sound only when the spec is not used
// unchecked.
// [LLM-generated] RC-58: the origin of the pair (CHKF_OriginMask), a fact;
// what may be done with it (-cheri-infer-elide-paired, RC-46) is
// CheriBoundsLowering's decision.
static uint64_t pairOrigin(uint64_t Str) {
  switch (Str) {
  case memannot::IS_AllocBytes:
  case memannot::IS_ElemCount:
  case memannot::IS_ConstN:
    return memannot::CHKO_Alloc;
  case memannot::IS_DerefParam:
    return memannot::CHKO_Proved;
  case memannot::IS_UsedParam:
    if (InferUsedParam) // the (ptr p, int n) convention: an assumption
      return memannot::CHKO_None;
    [[fallthrough]];
  case memannot::IS_LenLeCap:
    return !ContractSpec || !ContractSpecUnchecked || ContractSpecChecks
               ? memannot::CHKO_Proved
               : memannot::CHKO_None;
  default:
    return memannot::CHKO_None;
  }
}
static cl::opt<std::string> ContractDevirtWatch(
    "cheri-contract-devirt-watch", cl::init(""), cl::Hidden,
    cl::desc("[LLM-generated] trace only: explain how the named global flows instead of FU"));
static cl::opt<bool> ContractTBAA(
    "cheri-contract-tbaa", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 12: let TBAA separate accesses in the "
             "demand-driven contract proofs"));
static cl::opt<bool> ContractFacts(
    "cheri-contract-facts", cl::init(false), cl::Hidden,
    cl::desc("[LLM-generated] Round 10: before the recognizer, prove "
             "whole-program contracts (every caller of an internal function "
             "passes a proven (p, n) / (p, end) pair or a non-negative "
             "count; every store to two sibling fields keeps (buffer, count) "
             "/ (begin, end) consistent) and enable the used_param / "
             "loaded_pair / ptr_diff_fields / range-order labels for exactly "
             "those parameters and fields. Off by default; meant for full LTO"));
// [LLM-generated] Round 11: proof trace of the whole-program contracts.
static cl::opt<bool> ContractTrace(
    "cheri-contract-facts-trace", cl::init(false), cl::Hidden,
    cl::desc("Print, for each proven contract, its establishing sites and "
             "preservation argument, and for each refused candidate the "
             "first blocker"));

// [LLM-generated] RC-34: enforced CFI target sets as devirtualisation facts.
static cl::opt<bool> ContractCFI(
    "cheri-contract-cfi", cl::init(true), cl::Hidden,
    cl::desc("[LLM-generated] RC-34: with -cheri-contract-facts, an indirect "
             "call guarded by an enforced CFI check (llvm.type.test or "
             "llvm.type.checked.load whose failure edge reaches llvm.trap / "
             "llvm.ubsantrap, with the success edge dominating the call) may "
             "only reach the members of the type id: use that set as the "
             "call's targets. In LowerTypeTests the same switch records the "
             "set on the call as !cheri.cfi.callees before the tests are "
             "lowered. llvm.assume(type.test) is an assumption, never used; "
             "an unlowered test only with -cheri-contract-cfi-unlowered. "
             "On by default (RC-51; =false: off); sets come from full LTO"));

static cl::opt<unsigned> ContractCFIMaxTargets(
    "cheri-contract-cfi-max-targets", cl::init(10), cl::Hidden,
    cl::desc("[LLM-generated] RC-34: with -cheri-contract-cfi, a call whose "
             "enforced CFI set has more targets than this stays open (0: no "
             "limit). Binding a large set in the field-sensitive points-to "
             "makes its sets grow. Default 10, or 0 with "
             "-cheri-contract-vcall-slots (its narrowed virtual calls bind "
             "sets as large anyway)"));

// RC-51: LowerTypeTests records the CFI sets (and marks its compares) when
// -cheri-contract-cfi is given, or when it is on by default and the contract
// prover runs (-cheri-infer-bounds-checks with -cheri-contract-facts): a build
// without the prover keeps LowerTypeTests' output as it was.
bool memannot::cheriContractCFIEnabled() {
  return ContractCFI &&
         (ContractCFI.getNumOccurrences() || (InferEnable && ContractFacts));
}

namespace {
using CFIMap = DenseMap<CallBase *, SmallVector<Function *, 2>>;

// The failure edge of a CFI guard: a block that only traps.
bool cfiTrapBlock(const BasicBlock *BB) {
  if (!isa<UnreachableInst>(BB->getTerminator()))
    return false;
  bool Trap = false;
  for (const Instruction &I : *BB) {
    if (I.isTerminator() || isa<DbgInfoIntrinsic>(I) || isa<PHINode>(I))
      continue;
    auto *II = dyn_cast<IntrinsicInst>(&I);
    if (II && (II->getIntrinsicID() == Intrinsic::trap ||
               II->getIntrinsicID() == Intrinsic::ubsantrap)) {
      Trap = true;
      continue;
    }
    return false; // anything else (a diagnostic handler, ...): not a pure trap
  }
  return Trap;
}

// Every possible value of a pointer that passed "type id T": a member global
// G with !type {Off, T} at G + Off (the members LowerTypeTests lowers the
// test against; vtable declarations are skipped there too, so their test
// fails).
using CFIMembers = SmallVector<std::pair<GlobalObject *, uint64_t>, 4>;
const CFIMembers &cfiMembers(Module &M, Metadata *TypeId,
                             DenseMap<Metadata *, CFIMembers> &Cache) {
  if (Cache.empty()) {
    SmallVector<MDNode *, 2> Types;
    for (GlobalObject &GO : M.global_objects()) {
      if (isa<GlobalVariable>(GO) && GO.isDeclarationForLinker())
        continue;
      Types.clear();
      GO.getMetadata(LLVMContext::MD_type, Types);
      for (MDNode *Ty : Types)
        if (Ty->getNumOperands() == 2)
          if (auto *Off = mdconst::dyn_extract<ConstantInt>(Ty->getOperand(0)))
            Cache[Ty->getOperand(1)].push_back({&GO, Off->getZExtValue()});
    }
    Cache[nullptr]; // mark built
  }
  static const CFIMembers Empty;
  auto It = Cache.find(TypeId);
  return It == Cache.end() ? Empty : It->second;
}

// Targets of a call through Ptr (Slot < 0) or through the pointer loaded at
// Ptr + Slot (a vtable slot), given that Ptr is a member of TypeId. False if
// some member does not give a function.
bool cfiTargets(Module &M, Metadata *TypeId, int64_t Slot,
                DenseMap<Metadata *, CFIMembers> &Cache,
                SmallVectorImpl<Function *> &Out) {
  for (auto &[GO, Off] : cfiMembers(M, TypeId, Cache)) {
    Function *F = nullptr;
    if (Slot < 0) {
      F = Off == 0 ? dyn_cast<Function>(GO) : nullptr;
    } else if (auto *GV = dyn_cast<GlobalVariable>(GO)) {
      if (GV->isConstant() && GV->hasDefinitiveInitializer())
        if (Constant *C = getPointerAtOffset(GV->getInitializer(), Off + Slot, M))
          if (C->getType()->isPointerTy())
            F = dyn_cast<Function>(C->stripPointerCasts());
    }
    if (!F)
      return false;
    if (!is_contained(Out, F))
      Out.push_back(F);
  }
  return true;
}

// Is the call's callee the pointer loaded from Base + constant? Returns the
// constant, or -1.
int64_t cfiSlotOf(const Value *Callee, const Value *Base, const DataLayout &DL) {
  auto *LI = dyn_cast<LoadInst>(Callee->stripPointerCasts());
  if (!LI || !LI->getType()->isPointerTy() || LI->isVolatile())
    return -1;
  APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperandType()), 0);
  const Value *B =
      LI->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, Off, true);
  if (B->stripPointerCasts() != Base->stripPointerCasts() || Off.isNegative())
    return -1;
  return Off.getSExtValue();
}

// Indirect calls guarded by an enforced CFI check, with the type id's
// targets. capability (addrspace(200)) and addrspace(0) overloads alike.
void collectCFIEnforcedCalls(Module &M, CFIMap &Out) {
  DenseMap<Metadata *, CFIMembers> Cache;
  DenseMap<Function *, std::unique_ptr<DominatorTree>> DTs;
  const DataLayout &DL = M.getDataLayout();
  auto DTOf = [&](Function *F) -> DominatorTree & {
    auto &P = DTs[F];
    if (!P)
      P = std::make_unique<DominatorTree>(*F);
    return *P;
  };
  // Cond guards: the success edges of branches on Cond whose other edge traps.
  auto Guards = [&](Value *Cond, SmallVectorImpl<BasicBlockEdge> &Edges) {
    auto Visit = [&](User *B, Value *C, bool Neg) {
      auto *Br = dyn_cast<CondBrInst>(B);
      if (!Br || Br->getCondition() != C)
        return;
      BasicBlock *Ok = Br->getSuccessor(Neg ? 1 : 0);
      BasicBlock *Bad = Br->getSuccessor(Neg ? 0 : 1);
      if (Ok != Bad && cfiTrapBlock(Bad))
        Edges.push_back(BasicBlockEdge(Br->getParent(), Ok));
    };
    for (User *U : Cond->users()) {
      if (match(U, m_Not(m_Specific(Cond))))
        for (User *U2 : U->users())
          Visit(U2, U, true);
      else
        Visit(U, Cond, false);
    }
  };
  auto Add = [&](CallBase *CB, SmallVector<Function *, 2> Ts) {
    auto [It, New] = Out.try_emplace(CB, std::move(Ts));
    if (!New) // guarded twice: both hold
      llvm::erase_if(It->second, [&](Function *F) { return !is_contained(Ts, F); });
  };
  auto Dominated = [&](ArrayRef<BasicBlockEdge> Edges, CallBase *CB) {
    DominatorTree &DT = DTOf(CB->getFunction());
    return any_of(Edges, [&](const BasicBlockEdge &E) {
      return E.getStart()->getParent() == CB->getFunction() &&
             DT.dominates(E, CB->getParent());
    });
  };
  // Indirect calls whose callee is V itself or is loaded from V + constant.
  auto CallsThrough = [&](Value *V, SmallVectorImpl<std::pair<CallBase *, int64_t>> &R) {
    SmallVector<Value *, 8> Work{V};
    SmallPtrSet<Value *, 8> Seen;
    while (!Work.empty()) {
      Value *X = Work.pop_back_val();
      if (!Seen.insert(X).second)
        continue;
      for (User *U : X->users()) {
        if (isa<BitCastInst, AddrSpaceCastInst>(U) ||
            (isa<GetElementPtrInst>(U) && cast<GetElementPtrInst>(U)->hasAllConstantIndices())) {
          Work.push_back(U);
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(U)) {
          if (!CB->isIndirectCall() || CB->getCalledOperand() != X)
            continue;
          if (X->stripPointerCasts() == V->stripPointerCasts())
            R.push_back({CB, -1});
          continue;
        }
        if (auto *LI = dyn_cast<LoadInst>(U)) {
          int64_t S = cfiSlotOf(LI, V, DL);
          if (S < 0)
            continue;
          SmallVector<Value *, 4> LW{LI};
          SmallPtrSet<Value *, 4> LSeen;
          while (!LW.empty()) {
            Value *Y = LW.pop_back_val();
            if (!LSeen.insert(Y).second)
              continue;
            for (User *U2 : Y->users()) {
              if (isa<BitCastInst, AddrSpaceCastInst>(U2))
                LW.push_back(U2);
              else if (auto *CB = dyn_cast<CallBase>(U2))
                if (CB->isIndirectCall() && CB->getCalledOperand() == Y)
                  R.push_back({CB, S});
            }
          }
        }
      }
    }
  };
  for (Function *TT : Intrinsic::getDeclarationsIfExist(&M, Intrinsic::type_test))
    for (User *U : TT->users()) {
      auto *CI = dyn_cast<CallInst>(U);
      if (!CI || CI->getCalledFunction() != TT)
        continue;
      auto *TypeIdMD = dyn_cast<MetadataAsValue>(CI->getArgOperand(1));
      if (!TypeIdMD)
        continue;
      Metadata *TypeId = TypeIdMD->getMetadata();
      SmallVector<BasicBlockEdge, 2> Edges;
      Guards(CI, Edges); // llvm.assume users are never guards
      if (Edges.empty())
        continue;
      SmallVector<std::pair<CallBase *, int64_t>, 4> Calls;
      CallsThrough(CI->getArgOperand(0), Calls);
      for (auto &[CB, Slot] : Calls) {
        if (!Dominated(Edges, CB))
          continue;
        SmallVector<Function *, 2> Ts;
        if (cfiTargets(M, TypeId, Slot, Cache, Ts))
          Add(CB, std::move(Ts));
      }
    }
  for (Function *CL :
       Intrinsic::getDeclarationsIfExist(&M, Intrinsic::type_checked_load))
    for (User *U : CL->users()) {
      auto *CI = dyn_cast<CallInst>(U);
      auto *Off = CI ? dyn_cast<ConstantInt>(CI->getArgOperand(1)) : nullptr;
      auto *TypeIdMD = CI ? dyn_cast<MetadataAsValue>(CI->getArgOperand(2)) : nullptr;
      if (!CI || CI->getCalledFunction() != CL || !Off || !TypeIdMD || Off->isNegative())
        continue;
      SmallVector<BasicBlockEdge, 2> Edges;
      SmallVector<Value *, 2> Fns;
      for (User *EU : CI->users())
        if (auto *EV = dyn_cast<ExtractValueInst>(EU); EV && EV->getNumIndices() == 1) {
          if (EV->getIndices()[0] == 1)
            Guards(EV, Edges);
          else
            Fns.push_back(EV);
        }
      if (Edges.empty())
        continue;
      for (Value *FnV : Fns)
        for (User *CU : FnV->users()) {
          SmallVector<CallBase *, 2> CBs;
          if (auto *CB = dyn_cast<CallBase>(CU))
            CBs.push_back(CB);
          else if (isa<BitCastInst, AddrSpaceCastInst>(CU))
            for (User *CU2 : CU->users())
              if (auto *CB = dyn_cast<CallBase>(CU2))
                CBs.push_back(CB);
          for (CallBase *CB : CBs) {
            if (!CB->isIndirectCall() ||
                CB->getCalledOperand()->stripPointerCasts() != FnV || !Dominated(Edges, CB))
              continue;
            SmallVector<Function *, 2> Ts;
            if (cfiTargets(M, TypeIdMD->getMetadata(), Off->getSExtValue(), Cache, Ts))
              Add(CB, std::move(Ts));
          }
        }
    }
}

// Sets recorded by LowerTypeTests (!cheri.cfi.callees), plus unlowered tests.
void readCFIEnforcedCalls(Module &M, CFIMap &Out) {
  // RC-51: an unlowered test is enforced only once LowerTypeTests lowers it
  // against the same members; trusted only on request
  if (ContractCFIUnlowered)
    collectCFIEnforcedCalls(M, Out);
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (MDNode *MD = I.getMetadata("cheri.cfi.callees"))
        if (auto *CB = dyn_cast<CallBase>(&I); CB && CB->isIndirectCall()) {
          SmallVector<Function *, 2> Ts;
          bool Ok = true;
          for (const MDOperand &Op : MD->operands()) {
            // a member deleted since (no reference left) cannot be called
            auto *VM = dyn_cast_or_null<ValueAsMetadata>(Op.get());
            if (!VM)
              continue;
            Value *V = VM->getValue()->stripPointerCasts();
            if (auto *GA = dyn_cast<GlobalAlias>(V))
              V = const_cast<GlobalObject *>(GA->getAliaseeObject());
            if (auto *T = dyn_cast_or_null<Function>(V))
              Ts.push_back(T);
            else
              Ok = false; // replaced by something we cannot name: unknown
          }
          if (!Ok)
            continue;
          auto [It, New] = Out.try_emplace(CB, Ts);
          if (!New)
            llvm::erase_if(It->second, [&](Function *T) { return !is_contained(Ts, T); });
        }
}
} // namespace

unsigned memannot::annotateCFIEnforcedCalls(Module &M) {
  CFIMap Calls;
  collectCFIEnforcedCalls(M, Calls);
  for (auto &[CB, Ts] : Calls) {
    SmallVector<Metadata *, 4> Ops;
    for (Function *T : Ts)
      Ops.push_back(ValueAsMetadata::get(T));
    CB->setMetadata("cheri.cfi.callees", MDNode::get(M.getContext(), Ops));
  }
  return Calls.size();
}

namespace {
enum Reason {
  R_NoAccess,     // no access through a GEP indexed by the checked value
  R_NotGuarded,   // such an access exists, but not only on the in-range edge
  R_NotOnBase,    // limit is some other pointer's size, not the access base's
  R_LimitUnbound, // limit not bound to the access base
  R_Signed,       // signed compare without idx >= 0
  R_Overflow,     // i+C without nuw, n*esz that may wrap, wrapping GEP offset
  R_Num
};
const char *ReasonName[R_Num] = {"no_access",      "not_guarded",
                                 "not_on_base",    "limit_unbound",
                                 "signed_no_nonneg", "overflow"};
// The other (out-of-range) edge of a labeled check.
enum FailKind { FK_Abort, FK_Return, FK_Skip, FK_LoopExit, FK_Num };
const char *FailName[FK_Num] = {"abort", "return", "skip", "loop_exit"};
const char *StrengthName[] = {"none",       "alloc_bytes", "elem_count",
                              "const_n",    "field_pair",  "used_param",
                              "len_le_cap", "check_range", "ptr_diff",
                              "deref_param", "loaded_pair", "unpaired"};
constexpr unsigned NumStrength = memannot::IS_Unpaired + 1;

enum RootKind { RK_Heap, RK_Alloca, RK_Global, RK_Param };

struct Stats {
  unsigned Candidates = 0, Rustc = 0, Matched = 0;
  unsigned Rej[R_Num] = {};
  unsigned Match[NumStrength] = {};
  unsigned Fail[FK_Num] = {};
  unsigned LabeledCall = 0, LabeledFact = 0, SplitEdges = 0, NoCarrier = 0;
  unsigned LabeledOk = 0; // [LLM-generated] round 5: fact in the in-range region
  unsigned CensusOnly = 0;
  unsigned AllocConst = 0, AllocDynamic = 0; // RC-58: constant or not
  unsigned MulVisible = 0, MulMayWrap = 0;
  // [LLM-generated] Round 3.
  unsigned CandEq = 0;        // eq/ne compares tried as loop exits
  unsigned CandPtr = 0;       // pointer compares v1 had no reading for
  unsigned ShapeSignedNN = 0; // v1 shape, non-negative from the access
  unsigned ShapePtrRange = 0, ShapeCall = 0, ShapeLoopEC = 0, ShapeCoind = 0,
           ShapeCountdown = 0, ShapeEqLatch = 0, ShapeCheckRange = 0;
  // [LLM-generated] Round 4.
  unsigned PtrDiffDerived = 0, PtrDiffFields = 0; // how End pairs with Begin
  unsigned PtrDiffSpecVec = 0; // [LLM-generated] RC-56: by a spec "vec" record
  unsigned PtrDiffRej = 0;  // a (End - Begin) / k limit refused
  unsigned DerefSmall = 0;  // dereferenceable(N) below limit * esz
  unsigned LoadedSelect = 0; // round 5: loaded_pair through an SSO select
  unsigned LoadedWritten = 0; // round 5: loaded_pair refused, fields stored here
  unsigned Rebased = 0; // round 6: loop accesses proved from Root + const start
  unsigned InclProved = 0, InclAssumed = 0; // round 6: i <= n, limit n + 1
  unsigned EndLoop = 0; // round 6: p != end loops, limit end - base
  unsigned LoopPtrLt = 0, LowerPtr = 0, Clamp = 0, PhiFwd = 0; // round 9
  unsigned WidthRej = 0; // round 7: access wider than its element
  unsigned AlignedOff = 0;
  unsigned OrderProved = 0, OrderAssumed = 0, OrderRej = 0; // round 7
  unsigned OrderContract = 0, ContractUsed = 0; // round 10
  unsigned InvUsed = 0; // [LLM-generated] RC-66
  unsigned PairUpgrade = 0; // [LLM-generated] RC-42
  unsigned NonEmptyInt = 0, NonEmptyPtr = 0; // round 7
  unsigned DiffLen = 0, CountCopy = 0, RestCopy = 0, PtrPlusK = 0; // round 7 // round 7: byte offset multiple of 2^tz below K
  unsigned NoMaterialize = 0; // round 6: no place for infer.base/infer.len
  unsigned KDiff = 0, PtrLt = 0; // round 6: K <= end - p; p < end (param end)
  unsigned ScevGuard = 0;     // SCEV subtractions refused (no loop dominance)
  unsigned MemLenRej = 0;     // v1 fix: mem intrinsic longer than the element
  // [LLM-generated] Audit fix: path-only facts and implied-by-width, not matches.
  unsigned PathFact = 0, ImpliedWidth = 0;
  unsigned CFIGuard = 0; // [LLM-generated] RC-36: lowered CFI checks skipped
};

// [LLM-generated] RC-58: no copy of the CHERI exactness rule here any more
// (it was a census-only copy of CheriBoundsLowering's); the lowering counts
// the exact and inexact constant alloc-strength pairs it is given
// (inferred_alloc_exact / inferred_alloc_inexact).

/// Size of a pointer value, relative to the pointer (remaining size).
struct Fact {
  const SCEV *Bytes = nullptr; // requested bytes left from this pointer
  const SCEV *Count = nullptr; // elements of CountEsz left from this pointer
  uint64_t CountEsz = 0;
  bool CountMayWrap = false;   // Count from n * esz with no no-wrap proof
  RootKind Root = RK_Heap;
  bool ViaField = false;       // the pointer was reloaded from a field
  Value *SizeV = nullptr;      // root size operand (the count n when Count)
  bool Offset0 = true;         // the pointer is the allocation start
  Argument *Arg = nullptr;     // [LLM-generated] round 10: RK_Param root
  bool same(const Fact &O) const {
    return Bytes == O.Bytes && Count == O.Count && CountEsz == O.CountEsz &&
           CountMayWrap == O.CountMayWrap && Root == O.Root &&
           Offset0 == O.Offset0;
  }
};
enum NoFact { NF_Unknown, NF_Wrap, NF_Disagree };

struct MatchR {
  uint64_t Str = memannot::IS_None;
  bool Wrap = false;
};

struct Orient {
  Value *V = nullptr, *Lim = nullptr; // in range: V < Lim (Strict) / V <= Lim
  bool Strict = true, Signed = false, NeedNonNeg = false;
  Value *PtrBase = nullptr;           // gep(b, i) < gep(b, n): the base b
  BasicBlock *Ok = nullptr, *Fail = nullptr;
  // The other leaf of `and`/`or` and its value on the Ok edge
  // (`i >= 0 && i < n`, `len <= cap && i < len`).
  Value *Sibling = nullptr;
  bool SiblingTrue = true;
};

struct Plan {
  BasicBlock *Pred, *Fail;
  CallBase *Carrier; // existing noreturn call in Fail, or null: llvm.mem.fact
  Value *Base, *Len;
  uint64_t Esz, Kind;
  SmallVector<Instruction *, 2> Guards; // GEPs (v1) or accesses (round 3)
  Instruction *OkAt = nullptr; // [LLM-generated] round 5: fact in the in-range region
  int64_t BaseOff = 0;         // [LLM-generated] round 6: base = Base + BaseOff
  bool LenPlus1 = false;       // [LLM-generated] round 6: limit is Len + 1
  bool LenEnd = false;         // [LLM-generated] round 6: limit is Len - Base
  // [LLM-generated] RC-58: labeled by a spec vector candidate: the kind
  // without it (0: no label), recorded in !cheri.spec.vec for the lowering
  uint64_t VecCand = 0, FKind = 0;
};

Value *stripIntCasts(Value *V) {
  while (V) {
    if (isa<ZExtInst>(V) || isa<SExtInst>(V) || isa<PtrToIntInst>(V)) {
      V = cast<CastInst>(V)->getOperand(0);
      continue;
    }
    if (auto *II = dyn_cast<IntrinsicInst>(V);
        II && II->getIntrinsicID() == Intrinsic::cheri_cap_address_get) {
      V = II->getArgOperand(0);
      continue;
    }
    break;
  }
  return V;
}

// [LLM-generated] Round 10: whole-program contracts (see CheriContractFacts
// below). Param: (F, p, n, esz): at every call [p, p + zext(n) * esz) lies in
// p's object. End: (F, p, e, esz): p <= e, e - p a multiple of esz, [p, e)
// in p's object. NonNeg: (F, n) n >= 0 at every call. FCount / FEnd: the
// same for two fields (TBAA base type T, offsets) of every T object.
struct ContractSet {
  std::set<std::tuple<const Function *, unsigned, unsigned, uint64_t>> Count,
      End;
  std::set<std::pair<const Function *, unsigned>> NonNeg;
  // [LLM-generated] RC-42: (F, p, K): at every call [p, p + K) lies in p's
  // object.
  std::set<std::tuple<const Function *, unsigned, uint64_t>> Ext;
  // [LLM-generated] RC-42: (F, q, esz): F's result r and its argument q are
  // an end pair (r <= q, ..., [r, q) in r's object) at every return.
  std::set<std::tuple<const Function *, unsigned, uint64_t>> RetEnd;
  // [LLM-generated] RC-42 mod/ref: (F, s, q, esz): at every return of F the
  // pointer in F's out-parameter slot *s and F's argument q are an end pair.
  std::set<std::tuple<const Function *, unsigned, unsigned, uint64_t>> SlotEnd;
  std::set<std::tuple<const MDNode *, int64_t, int64_t, uint64_t>> FCount,
      FEnd;
  // [LLM-generated] Round 11: field facts per load. (L, End, T, Bo, Lo, esz):
  // L reads field Bo of a T object whose class carries the fact.
  std::set<std::tuple<const Instruction *, bool, const MDNode *, int64_t,
                      int64_t, uint64_t>>
      LFact;
  // [LLM-generated] Round 12: pairs proven at a read: (begin load, End,
  // offset of the len/end field from the begin field, esz).
  std::set<std::tuple<const Instruction *, bool, int64_t, uint64_t>> DFact;
  // [LLM-generated] RC-66: proved !cheri.inv items (TBAA base type, End,
  // data field offset, count/end field offset, esz); assumed records read.
  std::set<std::tuple<const MDNode *, bool, int64_t, int64_t, uint64_t>> Inv;
  unsigned InvAssumed = 0;
  bool empty() const {
    return Inv.empty() && Count.empty() && End.empty() && NonNeg.empty() && Ext.empty() &&
           RetEnd.empty() && SlotEnd.empty() &&
           FCount.empty() &&
           FEnd.empty() && LFact.empty() && DFact.empty();
  }
  bool loadFact(const Instruction *L, bool End, const MDNode *T, int64_t Bo,
                int64_t Lo, uint64_t Unit, bool Exact) const {
    auto It = LFact.lower_bound({L, End, nullptr, INT64_MIN, INT64_MIN, 0});
    for (; It != LFact.end() && std::get<0>(*It) == L && std::get<1>(*It) == End;
         ++It)
      if (std::get<2>(*It) == T && std::get<3>(*It) == Bo &&
          std::get<4>(*It) == Lo &&
          (Exact ? std::get<5>(*It) == Unit : std::get<5>(*It) % Unit == 0))
        return true;
    return false;
  }
};
const ContractSet *CurContracts = nullptr;
bool ProvingContracts = false; // assumption switches never feed a proof
// [LLM-generated] Round 11: while proving, a whole-program oracle: true when
// the memory write I provably does not change what L reads (points-to class
// and function summaries). Null outside the prover.
std::function<bool(Instruction *, LoadInst *)> *ClobberSkip = nullptr;
// Proof notes for the trace (null unless tracing).
std::vector<std::string> *PNotes = nullptr;
// [LLM-generated] Round 12: the live demand prover (while proving only).
std::function<bool(LoadInst *, LoadInst *, bool, uint64_t)> *DemandHook = nullptr;
std::function<StoreInst *(LoadInst *)> *DemandForward = nullptr;
// [LLM-generated] RC-42: loop phis assumed to pair with an end while their
// incoming values are checked (an inductive proof); the live demand prover
// (which memoizes) is not consulted meanwhile.
std::set<std::pair<const Value *, const Value *>> PhiAssumed;
// [LLM-generated] RC-42 mod/ref: while proving with -cheri-contract-modref,
// true when the write W provably does not change [Ptr, + Size) (points-to
// sets and callee summaries). Null otherwise.
std::function<bool(Instruction *, const Value *, uint64_t)> *ModSkip = nullptr;

// ---- [LLM-generated] RC-44: spec annotations (-cheri-contract-spec) -------
// A record is a constant string "cheri.spec v1\n..." in section
// llvm.metadata (kept by llvm.compiler.used, never emitted). Lines:
//   fn <demangled signature, "..." any text> args=<IR argument count>
//   pair <p> <e> <esz>   (IR argument numbers) [p, e) a valid range at entry
//   slot <s> <e> <esz>   every pointer stored to *s is end-paired with e
//   sso file=<header> esz=<n> flag=<off> lsize=<off> lptr=<off>
//       sdata=<off> smax=<n>
// (the "sso" line: std::string's layout and its short/long invariant).
//   vec tbaa=<type name prefix> begin=<off> end=<off> cap=<off>
// ([LLM-generated] RC-56, the "vec" line: std::vector's pointer layout, a
// struct-path TBAA base type whose name starts with the prefix (and names no
// unnamed type, "Ut" [n] "_") and the begin, end and capacity offsets in
// it: begin <= end <= cap, whole elements, [begin, cap) in begin's
// capability. Only (begin, end) is used, checked where it is read.)
struct VecSpec {
  std::string Tbaa;
  int64_t Begin = 0, End = 0, Cap = 0;
  // [LLM-generated] RC-66 step 7: from an assumed !cheri.inv end item
  // (-cheri-contract-inv); Tbaa is then the exact type name
  bool Inv = false;
};
struct SSOSpec {
  std::string File;
  uint64_t Esz = 0, SMax = 0;
  int64_t Flag = 0, LSize = 0, LPtr = 0, SData = 0;
};
struct SpecDB {
  std::vector<SSOSpec> SSO;
  std::vector<VecSpec> Vec; // [LLM-generated] RC-56
  bool InvVec = false;      // [LLM-generated] RC-66 step 7: Vec has Inv items
  std::set<std::tuple<const Function *, unsigned, unsigned, uint64_t>> Pair,
      Slot;
  unsigned Records = 0, FnLines = 0, FnMatched = 0, FnBadArgs = 0,
           BadLines = 0;
  // the string pairs may be used (checked-only mode: every store checked)
  bool SSOOn = true;
  // a slot annotation being checked (its own shortcut is off meanwhile)
  const Argument *Checking = nullptr;
  bool slotAssumed(const Function *F, unsigned Si, unsigned Qi,
                   uint64_t Esz) const {
    if (!specAssume() || !Esz)
      return false;
    for (auto It = Slot.lower_bound({F, Si, Qi, 0});
         It != Slot.end() && std::get<0>(*It) == F && std::get<1>(*It) == Si &&
         std::get<2>(*It) == Qi;
         ++It)
      if (std::get<3>(*It) % Esz == 0)
        return true;
    return false;
  }
};
SpecDB *CurSpec = nullptr;
// (select / load pairs) the string invariant was used for, after proving
std::set<std::pair<const Value *, const Value *>> SpecSSOUsed;
// [LLM-generated] RC-45 (-cheri-contract-spec-checks): the run-time checks
// to emit once the recognizer has run (so it does not see them; RC-58: as
// facts for the CHERI lowering, CheriSpecLowering, which emits them). Kind 'e':
// an entry check of the pair (B, E) (At is the entry block's first
// instruction; one check per function); 's': an end pair (B, E) before the
// store At; 'c': a count pair (B, N = E) before At.
// [LLM-generated] RC-56 'v': an end pair (B, E) read from one vector (spec
// "vec"), before At (just after the later of the two loads).
// 'a': an end pair (B, E) before the store At through X when X's address
// is S's (a store that may write the slot S).
struct SpecRt {
  char Kind;
  Instruction *At;
  Value *B, *E;
  uint64_t Esz;
  Value *X = nullptr, *S = nullptr;
  // [LLM-generated] RC-49: the prover proved the end of the stored value
  // begin + (X - begin) (a reload of a callee's slot of the same end) pair
  // with E: only "X >= begin" is left (see specSlotStoreProved)
  bool EndOk = false;
  // [LLM-generated] RC-58: Cand: the spec vector candidate (specVec) a 'v'
  // check belongs to; IfFail: a check recorded while reading the use without
  // that candidate, needed only when the lowering does not verify it
  uint64_t Cand = 0;
  bool IfFail = false;
};
std::vector<SpecRt> SpecRtChecks;
std::set<std::tuple<char, const Instruction *, const Value *, const Value *,
                    uint64_t>>
    SpecRtSeen;
// set while a use of the string invariant must not record a check (and so
// is refused); SpecSSOStatic: every setter store checks (no check needed)
bool SpecRtNoRecord = false, SpecSSOStatic = false;
// [LLM-generated] RC-58: the last spec vector candidate (0: none yet), and
// while reading a use without the candidate SpecRtIfFail (its checks are
// recorded as IfFail and do not count as seen: an unconditional record of
// the same check still follows; the lowering keeps the first one it emits)
uint64_t SpecVecCands = 0, SpecRtIfFail = 0;
static void specRt(char K, Instruction *At, Value *B, Value *E, uint64_t Esz,
                   Value *X = nullptr, Value *S = nullptr, bool EndOk = false,
                   uint64_t Cand = 0) {
  if (SpecRtIfFail) {
    if (K == 'a' || !SpecRtSeen.count({K, At, B, E, Esz}))
      SpecRtChecks.push_back(
          {K, At, B, E, Esz, X, S, EndOk, SpecRtIfFail, /*IfFail=*/true});
    return;
  }
  // a 'v' check per candidate: the lowering verifies some candidates only
  if (K == 'a' || K == 'v' || SpecRtSeen.insert({K, At, B, E, Esz}).second)
    SpecRtChecks.push_back({K, At, B, E, Esz, X, S, EndOk, Cand});
}
static bool specRtPtr(const Value *V, const DataLayout &DL) {
  return V->getType()->isPointerTy() && DL.isFatPointer(V->getType());
}

// "..." matches any text; everything else literally.
static bool specMatch(StringRef Pat, StringRef S) {
  SmallVector<StringRef, 8> Parts;
  Pat.split(Parts, "...");
  if (Parts.size() == 1)
    return Pat == S;
  if (!S.consume_front(Parts.front()))
    return false;
  for (unsigned I = 1; I + 1 < Parts.size(); ++I) {
    size_t At = S.find(Parts[I]);
    if (At == StringRef::npos)
      return false;
    S = S.drop_front(At + Parts[I].size());
  }
  return S.ends_with(Parts.back());
}

static std::unique_ptr<SpecDB> loadSpec(Module &M) {
  auto DB = std::make_unique<SpecDB>();
  std::set<std::string> Texts;
  for (GlobalVariable &GV : M.globals()) {
    if (GV.getSection() != "llvm.metadata" || !GV.hasInitializer())
      continue;
    auto *CD = dyn_cast<ConstantDataSequential>(GV.getInitializer());
    if (!CD || !CD->isCString())
      continue;
    StringRef T = CD->getAsCString();
    if (T.starts_with("cheri.spec v1\n"))
      Texts.insert(T.str());
  }
  DB->Records = Texts.size();
  std::vector<std::pair<Function *, std::string>> Fns;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    StringRef N = F.getName();
    if (N.starts_with("_Z"))
      N = N.take_until([](char C) { return C == '.'; });
    Fns.push_back({&F, demangle(N)});
  }
  for (const std::string &T : Texts) {
    SmallVector<StringRef, 64> Lines;
    StringRef(T).split(Lines, '\n', -1, false);
    std::vector<Function *> Cur;
    for (StringRef L : ArrayRef(Lines).drop_front()) {
      L = L.trim();
      SmallVector<StringRef, 8> W;
      L.split(W, ' ', -1, false);
      if (W.empty())
        continue;
      if (W[0] == "fn") {
        ++DB->FnLines;
        Cur.clear();
        auto [Sig, A] = L.drop_front(3).rsplit(" args=");
        unsigned NA;
        if (A.getAsInteger(10, NA)) {
          ++DB->BadLines;
          continue;
        }
        for (auto &[F, D] : Fns)
          if (specMatch(Sig, D)) {
            if (F->arg_size() != NA) {
              ++DB->FnBadArgs;
              continue;
            }
            Cur.push_back(F);
          }
        DB->FnMatched += Cur.size();
      } else if ((W[0] == "pair" || W[0] == "slot") && W.size() == 4) {
        unsigned A, B;
        uint64_t E;
        if (W[1].getAsInteger(10, A) || W[2].getAsInteger(10, B) ||
            W[3].getAsInteger(10, E) || !E) {
          ++DB->BadLines;
          continue;
        }
        for (Function *F : Cur) {
          if (A >= F->arg_size() || B >= F->arg_size() ||
              !F->getArg(A)->getType()->isPointerTy() ||
              F->getArg(A)->getType() != F->getArg(B)->getType())
            continue;
          (W[0] == "pair" ? DB->Pair : DB->Slot).insert({F, A, B, E});
        }
      } else if (W[0] == "sso") {
        SSOSpec S;
        bool Ok = true;
        for (StringRef KV : ArrayRef(W).drop_front()) {
          auto [K, V] = KV.split('=');
          int64_t X = 0;
          if (K == "file") {
            S.File = V.str();
            continue;
          }
          if (V.getAsInteger(10, X) || X < 0) {
            Ok = false;
            break;
          }
          if (K == "esz")
            S.Esz = X;
          else if (K == "flag")
            S.Flag = X;
          else if (K == "lsize")
            S.LSize = X;
          else if (K == "lptr")
            S.LPtr = X;
          else if (K == "sdata")
            S.SData = X;
          else if (K == "smax")
            S.SMax = X;
          else
            Ok = false;
        }
        if (Ok && S.Esz && !S.File.empty())
          DB->SSO.push_back(S);
        else
          ++DB->BadLines;
      } else if (W[0] == "vec") { // [LLM-generated] RC-56
        VecSpec S;
        unsigned Seen = 0;
        bool Ok = true;
        for (StringRef KV : ArrayRef(W).drop_front()) {
          auto [K, V] = KV.split('=');
          int64_t X = 0;
          if (K == "tbaa") {
            S.Tbaa = V.str();
            Seen |= 1;
            continue;
          }
          if (V.getAsInteger(10, X) || X < 0) {
            Ok = false;
            break;
          }
          if (K == "begin")
            S.Begin = X, Seen |= 2;
          else if (K == "end")
            S.End = X, Seen |= 4;
          else if (K == "cap")
            S.Cap = X, Seen |= 8;
          else
            Ok = false;
        }
        if (Ok && Seen == 15 && !S.Tbaa.empty() && S.Begin != S.End &&
            S.End != S.Cap && S.Begin != S.Cap)
          DB->Vec.push_back(S);
        else
          ++DB->BadLines;
      } else
        ++DB->BadLines;
    }
  }
  // [LLM-generated] RC-66 step 7 (-cheri-contract-inv): the end items
  // (p=B,e=@E) of assumed !cheri.inv records (s0.4) become the same per-read
  // pairs as a "vec" record, keyed by the record's struct-path TBAA type: an
  // assumed item is only ever used through a run-time check of the pair it
  // reads (the 'v' check), never trusted. Proved records are not read here
  // (the prover's facts cover them); guarded (if=) and relation items are
  // not used.
  if (ContractInv)
    if (NamedMDNode *NM = M.getNamedMetadata("cheri.inv"))
      for (MDNode *R : NM->operands()) {
        if (R->getNumOperands() != 6)
          continue;
        auto *T = dyn_cast_or_null<MDNode>(R->getOperand(3).get());
        auto *Its = dyn_cast<MDString>(R->getOperand(4));
        auto *St = dyn_cast<MDString>(R->getOperand(5));
        if (!T || !Its || !St || !T->getNumOperands() ||
            !St->getString().contains("st=assumed"))
          continue;
        auto *TN = dyn_cast_or_null<MDString>(T->getOperand(0).get());
        if (!TN || TN->getString().empty())
          continue;
        SmallVector<StringRef, 4> Is;
        Its->getString().split(Is, ';');
        for (StringRef I : Is) {
          int64_t Bo = -1, Lo = -1;
          bool End = false, Skip = false;
          SmallVector<StringRef, 8> Ks;
          I.split(Ks, ',');
          for (StringRef K : Ks) {
            K = K.trim();
            if (K.consume_front("p="))
              Skip |= K.getAsInteger(10, Bo);
            else if (K.consume_front("e=@"))
              Skip |= K.getAsInteger(10, Lo), End = true;
            else if (K.starts_with("r=") || K.starts_with("if=") ||
                     K.starts_with("n=") || K.starts_with("b="))
              Skip = true;
          }
          if (Skip || !End || Bo < 0 || Lo < 0 || Bo == Lo)
            continue;
          VecSpec S;
          S.Tbaa = TN->getString().str();
          S.Begin = Bo;
          S.End = Lo;
          S.Cap = -1;
          S.Inv = true;
          DB->Vec.push_back(S);
          DB->InvVec = true;
        }
      }
  return DB;
}
// The file of I's location or of a function it was inlined from is File.
static bool fromFile(const Instruction *I, StringRef File) {
  for (const DILocation *L = I->getDebugLoc(); L; L = L->getInlinedAt()) {
    if (sys::path::filename(L->getFilename()) == File)
      return true;
    if (const DISubprogram *SP = L->getScope()->getSubprogram())
      if (sys::path::filename(SP->getFilename()) == File)
        return true;
  }
  return false;
}
// The innermost function I's location is in (inlined or not).
static StringRef innerFn(const Instruction *I, StringRef &File) {
  const DILocation *L = I->getDebugLoc();
  if (!L)
    return "";
  const DISubprogram *SP = L->getScope()->getSubprogram();
  if (!SP)
    return "";
  File = sys::path::filename(SP->getFilename());
  return SP->getName();
}
static void pnote(const std::string &S) {
  if (PNotes && PNotes->size() < 64)
    PNotes->push_back(S);
}

// Struct-path TBAA tag of an access: base type T, offset in T, access type.
bool fieldTag(const Instruction *I, const MDNode *&T, int64_t &Off,
              const MDNode *&Acc) {
  MDNode *Tag = I->getMetadata(LLVMContext::MD_tbaa);
  if (!Tag || Tag->getNumOperands() < 3)
    return false;
  auto *B = dyn_cast<MDNode>(Tag->getOperand(0));
  auto *A = dyn_cast<MDNode>(Tag->getOperand(1));
  auto *O = mdconst::dyn_extract<ConstantInt>(Tag->getOperand(2));
  if (!B || !A || !O || B == A)
    return false;
  T = B;
  Off = O->getSExtValue();
  Acc = A;
  return true;
}

static std::string locOf(const Instruction *I);
struct FnInfer {
  Function &F;
  const DataLayout &DL;
  TargetLibraryInfo &TLI;
  DominatorTree &DT;
  LoopInfo &LI;
  ScalarEvolution &SE;
  AAResults &AA;
  Stats &S;
  uint64_t &NextSite;
  std::unique_ptr<MemorySSA> MSSA;
  DenseMap<const Value *, std::optional<Fact>> Memo;
  DenseMap<const Value *, NoFact> Why;
  SmallVector<Plan, 8> Plans;
  SmallPtrSet<Instruction *, 8> Guarded;
  // [LLM-generated] Round 9: accesses proved only on the path from one check
  // (through a phi); labeled, never tagged as guarded.
  // [LLM-generated] Audit fix: a check whose every hit is in this set is
  // reported as path_fact, not counted as a match.
  SmallPtrSet<Instruction *, 8> PathOnly;

  FnInfer(Function &F, TargetLibraryInfo &TLI, DominatorTree &DT, LoopInfo &LI,
          ScalarEvolution &SE, AAResults &AA, Stats &S, uint64_t &NextSite)
      : F(F), DL(F.getDataLayout()), TLI(TLI), DT(DT), LI(LI), SE(SE), AA(AA),
        S(S), NextSite(NextSite) {}

  MemorySSA &mssa() {
    if (!MSSA)
      MSSA = std::make_unique<MemorySSA>(F, &AA, &DT);
    return *MSSA;
  }

  // ---- allocation sites ---------------------------------------------------
  // Size operand (Size), or count and element size (N, ESz). Calloc is the
  // only two-operand form whose count is proved (it fails on overflow).
  bool allocArgs(CallBase *CB, Value *&Size, Value *&N, Value *&ESz,
                 bool &CountProved) {
    Size = N = ESz = nullptr;
    CountProved = false;
    Function *Callee = CB->getCalledFunction();
    LibFunc LF;
    bool Lib = Callee && TLI.getLibFunc(*Callee, LF) && TLI.has(LF);
    Attribute A = CB->getFnAttr(Attribute::AllocSize);
    if (A.isValid()) {
      auto [E, NOpt] = A.getAllocSizeArgs();
      if (NOpt) {
        ESz = CB->getArgOperand(E);
        N = CB->getArgOperand(*NOpt);
        CountProved = Lib && LF == LibFunc_calloc;
      } else
        Size = CB->getArgOperand(E);
      return true;
    }
    if (!Lib)
      return false;
    switch (LF) {
    case LibFunc_malloc:
    case LibFunc_valloc:
    case LibFunc_Znwm:
    case LibFunc_Znam:
    case LibFunc_ZnwmRKSt9nothrow_t:
    case LibFunc_ZnamRKSt9nothrow_t:
    case LibFunc_ZnwmSt11align_val_t:
    case LibFunc_ZnamSt11align_val_t:
    case LibFunc_ZnwmSt11align_val_tRKSt9nothrow_t:
    case LibFunc_ZnamSt11align_val_tRKSt9nothrow_t:
      Size = CB->getArgOperand(0);
      return true;
    case LibFunc_calloc:
      N = CB->getArgOperand(0);
      ESz = CB->getArgOperand(1);
      CountProved = true;
      return true;
    case LibFunc_realloc:
    case LibFunc_reallocf:
    case LibFunc_aligned_alloc:
    case LibFunc_memalign:
      Size = CB->getArgOperand(1);
      return true;
    default:
      return false;
    }
  }

  const SCEV *ext(Value *X, Type *IT) {
    const SCEV *S0 = SE.getSCEV(X);
    if (S0->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
      return nullptr;
    return SE.getNoopOrZeroExtend(S0, IT);
  }

  // [LLM-generated] Round 3: getMinusSCEV/getAddExpr assert when two
  // recurrences of loops with no dominance between them meet in one
  // expression (the v1 crash in checkLeaf). Refuse such pairs.
  struct LoopCollector {
    SmallPtrSet<const Loop *, 4> Ls;
    bool follow(const SCEV *X) {
      if (auto *AR = dyn_cast<SCEVAddRecExpr>(X))
        Ls.insert(AR->getLoop());
      return true;
    }
    bool isDone() const { return false; }
  };
  bool compatible(const SCEV *A, const SCEV *B) {
    LoopCollector CA, CB;
    visitAll(A, CA);
    visitAll(B, CB);
    for (const Loop *X : CA.Ls)
      for (const Loop *Y : CB.Ls)
        if (X != Y && !DT.dominates(X->getHeader(), Y->getHeader()) &&
            !DT.dominates(Y->getHeader(), X->getHeader())) {
          ++S.ScevGuard;
          return false;
        }
    return true;
  }
  const SCEV *minus(const SCEV *A, const SCEV *B) {
    if (!A || !B || isa<SCEVCouldNotCompute>(A) || isa<SCEVCouldNotCompute>(B))
      return nullptr;
    if (A->getType()->isPointerTy() != B->getType()->isPointerTy())
      return nullptr;
    if (!A->getType()->isPointerTy() && A->getType() != B->getType())
      return nullptr;
    if (!compatible(A, B))
      return nullptr;
    const SCEV *R = SE.getMinusSCEV(A, B);
    return isa<SCEVCouldNotCompute>(R) ? nullptr : R;
  }
  const SCEV *plus(const SCEV *A, const SCEV *B) {
    if (!A || !B || !compatible(A, B))
      return nullptr;
    return SE.getAddExpr(A, B);
  }

  // Fixed-size object: [N x T] gives a count too.
  void objectFact(Fact &Fc, Type *T, uint64_t N, Type *IT) {
    uint64_t TS = DL.getTypeAllocSize(T).getFixedValue();
    Fc.Bytes = SE.getConstant(IT, TS * N);
    if (N != 1) {
      Fc.Count = SE.getConstant(IT, N);
      Fc.CountEsz = TS;
    } else if (auto *AT = dyn_cast<ArrayType>(T)) {
      Fc.Count = SE.getConstant(IT, AT->getNumElements());
      Fc.CountEsz = DL.getTypeAllocSize(AT->getElementType()).getFixedValue();
    }
  }

  std::optional<Fact> factOf(Value *V, unsigned D = 0) {
    V = V->stripPointerCasts();
    auto It = Memo.find(V);
    if (It != Memo.end())
      return It->second;
    Memo[V] = std::nullopt; // cycle guard (a loop PHI gets no fact)
    std::optional<Fact> R = compute(V, D);
    Memo[V] = R;
    return R;
  }
  NoFact whyNot(Value *V) {
    auto It = Why.find(V->stripPointerCasts());
    return It == Why.end() ? NF_Unknown : It->second;
  }

  std::optional<Fact> compute(Value *V, unsigned D) {
    if (D > 8 || !V->getType()->isPointerTy())
      return std::nullopt;
    Type *IT = DL.getIndexType(V->getType());
    Fact Fc;
    if (auto *AI = dyn_cast<AllocaInst>(V)) {
      Type *T = AI->getAllocatedType();
      if (!T->isSized() || DL.getTypeAllocSize(T).isScalable())
        return std::nullopt;
      Fc.Root = RK_Alloca;
      if (auto *N = dyn_cast<ConstantInt>(AI->getArraySize())) {
        objectFact(Fc, T, N->getZExtValue(), IT);
        return Fc;
      }
      // VLA: alloca T, n.
      Fc.Count = ext(AI->getArraySize(), IT);
      Fc.CountEsz = DL.getTypeAllocSize(T).getFixedValue();
      Fc.SizeV = AI->getArraySize();
      if (!Fc.Count)
        return std::nullopt;
      if (Fc.CountEsz == 1)
        Fc.Bytes = Fc.Count;
      return Fc;
    }
    if (auto *GV = dyn_cast<GlobalVariable>(V)) {
      Type *T = GV->getValueType();
      if (GV->isDeclaration() || GV->isInterposable() || !T->isSized() ||
          DL.getTypeAllocSize(T).isScalable())
        return std::nullopt;
      Fc.Root = RK_Global;
      objectFact(Fc, T, 1, IT);
      return Fc;
    }
    if (auto *A = dyn_cast<Argument>(V)) {
      Fc.Root = RK_Param; // used pair only; no size unless proved mem.span
      Fc.Arg = A;
      Attribute At = F.getAttributes().getParamAttrs(A->getArgNo())
                         .getAttribute(memannot::SpanAttr);
      if (At.isValid() && At.isStringAttribute()) {
        if (auto SF = memannot::parseSpan(At.getValueAsString());
            SF && SF->Status == memannot::FS_Proved) {
          if (SF->Extent == memannot::SpanFact::EK_Const) {
            Fc.Bytes = SE.getConstant(IT, SF->N * SF->ElemSize);
          } else if (SF->Extent == memannot::SpanFact::EK_Bytes &&
                     SF->N < F.arg_size()) {
            Fc.Bytes = ext(F.getArg(SF->N), IT);
            Fc.SizeV = F.getArg(SF->N);
          } else if (SF->Extent == memannot::SpanFact::EK_Arg &&
                     SF->N < F.arg_size() && SF->ElemSize > 0) {
            Fc.Count = ext(F.getArg(SF->N), IT);
            Fc.CountEsz = SF->ElemSize;
            Fc.SizeV = F.getArg(SF->N);
            if (SF->ElemSize == 1)
              Fc.Bytes = Fc.Count;
          }
        }
      }
      return Fc;
    }
    if (auto *CB = dyn_cast<CallBase>(V)) {
      Value *Size, *N, *ESz;
      bool CountProved;
      if (!allocArgs(CB, Size, N, ESz, CountProved)) {
        // Consume proved return "mem.span" contracts (e.g. from inferred
        // custom allocators or cross-TU contracts).
        Attribute At;
        if (Function *Callee = CB->getCalledFunction())
          At = Callee->getAttributes().getRetAttrs().getAttribute(
              memannot::SpanAttr);
        if (!At.isValid())
          At = CB->getAttributes().getRetAttrs().getAttribute(
              memannot::SpanAttr);
        if (!At.isValid() || !At.isStringAttribute())
          return std::nullopt; // an unseen callee: no pair (D4)
        StringRef SV = At.getValueAsString();
        if (auto SF = memannot::parseSpan(SV);
            SF && SF->Status == memannot::FS_Proved) {
          Fc.Root = RK_Heap;
          if (SF->Extent == memannot::SpanFact::EK_Const) {
            Fc.Bytes = SE.getConstant(IT, SF->N * SF->ElemSize);
            return Fc;
          }
          if (SF->Extent == memannot::SpanFact::EK_Bytes &&
              SF->N < CB->arg_size()) {
            Size = CB->getArgOperand(SF->N);
          } else if (SF->Extent == memannot::SpanFact::EK_Arg &&
                     SF->N < CB->arg_size() && SF->ElemSize > 0) {
            Fc.Count = ext(CB->getArgOperand(SF->N), IT);
            Fc.CountEsz = SF->ElemSize;
            Fc.SizeV = CB->getArgOperand(SF->N);
            if (SF->ElemSize == 1)
              Fc.Bytes = Fc.Count;
            else if (auto *NC = dyn_cast<ConstantInt>(CB->getArgOperand(SF->N)))
              Fc.Bytes = SE.getConstant(IT, NC->getZExtValue() * SF->ElemSize);
            return Fc.Count ? std::optional<Fact>(Fc) : std::nullopt;
          } else {
            return std::nullopt;
          }
        } else if (auto Rs = memannot::parseSpanRels(SV)) {
          bool Matched = false;
          for (const auto &R : *Rs) {
            if (R.Status != memannot::FS_Proved ||
                R.F != memannot::SpanRel::RF_Len || !R.Bytes)
              continue;
            const auto &E = R.Len;
            if (E.O == memannot::SpanExpr::E_Mul && E.Kids.size() == 2 &&
                E.Kids[0].O == memannot::SpanExpr::E_Arg &&
                E.Kids[1].O == memannot::SpanExpr::E_Arg &&
                E.Kids[0].K < CB->arg_size() && E.Kids[1].K < CB->arg_size()) {
              N = CB->getArgOperand(E.Kids[0].K);
              ESz = CB->getArgOperand(E.Kids[1].K);
              CountProved = true;
              Matched = true;
              break;
            }
            if (E.O == memannot::SpanExpr::E_Add && E.Kids.size() == 2 &&
                E.Kids[0].O == memannot::SpanExpr::E_Arg &&
                E.Kids[1].O == memannot::SpanExpr::E_Const &&
                E.Kids[0].K < CB->arg_size()) {
              if (const SCEV *AS = ext(CB->getArgOperand(E.Kids[0].K), IT)) {
                Fc.Root = RK_Heap;
                Fc.Bytes = plus(AS, SE.getConstant(IT, E.Kids[1].K));
                return Fc.Bytes ? std::optional<Fact>(Fc) : std::nullopt;
              }
            }
          }
          if (!Matched)
            return std::nullopt;
        } else {
          return std::nullopt;
        }
      }
      Fc.Root = RK_Heap;
      if (Size) {
        Fc.Bytes = ext(Size, IT);
        Fc.SizeV = Size;
        Value *X;
        const APInt *C;
        uint64_t Mul = 0;
        if (match(Size, m_c_Mul(m_Value(X), m_APInt(C))) && C->getActiveBits() <= 32)
          Mul = C->getZExtValue();
        else if (match(Size, m_Shl(m_Value(X), m_APInt(C))) && C->ult(32))
          Mul = uint64_t(1) << C->getZExtValue();
        if (Mul > 1) {
          ++S.MulVisible;
          Fc.Count = ext(X, IT);
          Fc.CountEsz = Mul;
          Fc.SizeV = X;
          auto *OBO = cast<OverflowingBinaryOperator>(Size);
          bool NoWrap =
              OBO->hasNoUnsignedWrap() ||
              SE.willNotOverflow(Instruction::Mul, /*Signed=*/false,
                                 SE.getSCEV(X),
                                 SE.getConstant(X->getType(), Mul));
          if (!NoWrap) {
            Fc.CountMayWrap = true;
            ++S.MulMayWrap;
          }
        }
        if (!Fc.Bytes)
          return std::nullopt;
        return Fc;
      }
      // allocsize(a, b) is a product: calloc is allocsize(0, 1), so the
      // constant element size may be either operand.
      if (!isa<ConstantInt>(ESz) && isa<ConstantInt>(N))
        std::swap(N, ESz);
      auto *EC = dyn_cast<ConstantInt>(ESz);
      if (!EC || EC->isZero())
        return std::nullopt;
      Fc.Count = ext(N, IT);
      if (!Fc.Count)
        return std::nullopt;
      Fc.CountEsz = EC->getZExtValue();
      Fc.CountMayWrap = !CountProved;
      Fc.SizeV = N;
      if (Fc.CountEsz == 1)
        Fc.Bytes = Fc.Count;
      else if (auto *NC = dyn_cast<ConstantInt>(N))
        Fc.Bytes = SE.getConstant(IT, NC->getZExtValue() * Fc.CountEsz);
      return Fc;
    }
    if (auto *G = dyn_cast<GEPOperator>(V)) {
      Value *P = G->getPointerOperand();
      std::optional<Fact> BF = factOf(P, D + 1);
      if (!BF) {
        Why[V] = whyNot(P);
        return std::nullopt;
      }
      Fc = *BF;
      APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
      if (G->accumulateConstantOffset(DL, Off)) {
        if (Off.isNegative()) {
          Why[V] = NF_Wrap;
          return std::nullopt;
        }
        if (Off.isZero())
          return Fc;
        uint64_t O = Off.getZExtValue();
        Fc.Offset0 = false;
        if (Fc.Bytes)
          Fc.Bytes = SE.getMinusSCEV(Fc.Bytes, SE.getConstant(IT, O));
        if (Fc.Count) {
          if (O % Fc.CountEsz == 0)
            Fc.Count = SE.getMinusSCEV(Fc.Count,
                                       SE.getConstant(IT, O / Fc.CountEsz));
          else
            Fc.Count = nullptr;
        }
        return Fc;
      }
      if (G->getNumIndices() != 1)
        return std::nullopt;
      const SCEV *K =
          SE.getTruncateOrSignExtend(SE.getSCEV(G->getOperand(1)), IT);
      // q = p + k leaves n - k only if k did not wrap.
      bool NoWrap = G->hasNoUnsignedWrap() ||
                    (G->isInBounds() && SE.isKnownNonNegative(K));
      if (!NoWrap) {
        Why[V] = NF_Wrap;
        return std::nullopt;
      }
      uint64_t Str =
          DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
      Fc.Offset0 = false;
      if (Fc.Bytes)
        Fc.Bytes =
            minus(Fc.Bytes, SE.getMulExpr(K, SE.getConstant(IT, Str)));
      if (Fc.Count) {
        if (Str == Fc.CountEsz)
          Fc.Count = minus(Fc.Count, K);
        else
          Fc.Count = nullptr;
      }
      return Fc;
    }
    if (isa<PHINode>(V) || isa<SelectInst>(V)) {
      SmallVector<Value *, 4> Ins;
      if (auto *PN = dyn_cast<PHINode>(V))
        Ins.append(PN->value_op_begin(), PN->value_op_end());
      else {
        Ins.push_back(cast<SelectInst>(V)->getTrueValue());
        Ins.push_back(cast<SelectInst>(V)->getFalseValue());
      }
      std::optional<Fact> First;
      for (Value *In : Ins) {
        std::optional<Fact> Fi = factOf(In, D + 1);
        if (!Fi || (First && !First->same(*Fi))) {
          Why[V] = NF_Disagree;
          return std::nullopt;
        }
        if (!First)
          First = Fi;
      }
      return First;
    }
    if (auto *L = dyn_cast<LoadInst>(V)) {
      // Field pair: the pointer is the value of a visible store to the same
      // field with no possibly-aliasing store or call in between.
      if (StoreInst *St = forwardingStore(L)) {
        if (std::optional<Fact> Fi = factOf(St->getValueOperand(), D + 1)) {
          Fi->ViaField = true;
          return Fi;
        }
      }
      // [LLM-generated] Consume proved "mem.fields" constant-bound contracts
      // on Argument or CallBase struct pointers.
      unsigned W = DL.getIndexTypeSizeInBits(L->getPointerOperandType());
      APInt Off(W, 0);
      Value *Base = L->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, /*AllowNonInbounds=*/true);
      if (!Off.isNegative()) {
        Attribute At;
        bool IsHeap = false;
        if (auto *A = dyn_cast<Argument>(Base); A && A->getParent() == &F) {
          At = F.getAttributes().getParamAttrs(A->getArgNo())
                   .getAttribute(memannot::FieldsAttr);
        } else if (auto *CB = dyn_cast<CallBase>(Base)) {
          IsHeap = true;
          if (Function *Callee = CB->getCalledFunction())
            At = Callee->getAttributes().getRetAttrs().getAttribute(
                memannot::FieldsAttr);
          if (!At.isValid())
            At = CB->getAttributes().getRetAttrs().getAttribute(
                memannot::FieldsAttr);
        }
        if (At.isValid() && At.isStringAttribute()) {
          SmallVector<memannot::FieldItem, 4> Items;
          if (memannot::parseFieldItems(At.getValueAsString(), Items)) {
            uint64_t POff = Off.getZExtValue();
            for (const auto &Item : Items) {
              if (Item.Status == memannot::FS_Proved &&
                  Item.K == memannot::FieldItem::FK_Const &&
                  Item.PtrOff == POff) {
                Fact Fi;
                Fi.Root = IsHeap ? RK_Heap : RK_Param;
                Fi.Bytes = SE.getConstant(IT, Item.Val * Item.ElemSize);
                Fi.ViaField = true;
                return Fi;
              }
            }
          }
        }
      }
      return std::nullopt;
    }
    return std::nullopt;
  }

  StoreInst *forwardingStore(LoadInst *L) {
    if (!L->isSimple())
      return nullptr;
    if (ProvingContracts && DemandForward)
      return (*DemandForward)(L);
    MemoryAccess *C = mssa().getWalker()->getClobberingMemoryAccess(L);
    // [LLM-generated] Round 10 (call-site proofs only): a call cannot write
    // a local object that is not captured before it and not passed to it.
    for (unsigned K = 0; ProvingContracts && K < 32; ++K) {
      auto *MD = dyn_cast_or_null<MemoryDef>(C);
      // [LLM-generated] Round 11: a write the whole-program oracle shows
      // cannot change L's location (other points-to class, or a call whose
      // bottom-up summary does not write L's class).
      if (MD && MD->getMemoryInst() && ClobberSkip &&
          (*ClobberSkip)(MD->getMemoryInst(), L)) {
        C = mssa().getWalker()->getClobberingMemoryAccess(
            MD->getDefiningAccess(), MemoryLocation::get(L));
        continue;
      }
      auto *CB = MD ? dyn_cast_or_null<CallBase>(MD->getMemoryInst()) : nullptr;
      if (!CB)
        break;
      const Value *Obj = getUnderlyingObject(L->getPointerOperand());
      if (!isa<AllocaInst>(Obj) ||
          PointerMayBeCapturedBefore(Obj, /*ReturnCaptures=*/true, CB, &DT,
                                     /*IncludeI=*/true))
        break;
      if (any_of(CB->args(), [&](Value *A) {
            return A->getType()->isPointerTy() && getUnderlyingObject(A) == Obj;
          }))
        break;
      C = mssa().getWalker()->getClobberingMemoryAccess(
          MD->getDefiningAccess(), MemoryLocation::get(L));
    }
    auto *MD = dyn_cast_or_null<MemoryDef>(C);
    if (!MD || !MD->getMemoryInst())
      return nullptr;
    auto *St = dyn_cast<StoreInst>(MD->getMemoryInst());
    if (!St || !St->isSimple() ||
        St->getValueOperand()->getType() != L->getType())
      return nullptr;
    if (AA.alias(MemoryLocation::get(L), MemoryLocation::get(St)) !=
        AliasResult::MustAlias)
      return nullptr;
    return St;
  }

  // Two loads of the same field that read the same memory state.
  bool sameFieldValue(LoadInst *A, LoadInst *B) {
    if (!A->isSimple() || !B->isSimple() || A->getType() != B->getType())
      return false;
    if (AA.alias(MemoryLocation::get(A), MemoryLocation::get(B)) !=
        AliasResult::MustAlias)
      return false;
    MemorySSAWalker *W = mssa().getWalker();
    return W->getClobberingMemoryAccess(A) == W->getClobberingMemoryAccess(B);
  }

  // ---- limit vs base ------------------------------------------------------
  MatchR matchFact(const Fact &Fc, Value *Lim, uint64_t Esz, bool Signed,
               Instruction *Ctx) {
    MatchR R;
    if (Fc.Root == RK_Param) {
      // (ptr p, int n) parameters: a used pair (not allocation-bounded).
      if (InferUsedParam && !ProvingContracts && Fc.Offset0 &&
          isa<Argument>(stripIntCasts(Lim)))
        R.Str = memannot::IS_UsedParam;
      // [LLM-generated] Round 10: proven at every call (caller contract).
      if (!R.Str && Fc.Offset0 && Fc.Arg && contractCountArg(Fc.Arg, Lim, Esz, Ctx))
        R.Str = memannot::IS_UsedParam;
      // [LLM-generated] RC-42: a limit known <= K / esz, (p, K) an extent
      // contract.
      if (!R.Str && Fc.Offset0 && Fc.Arg && contractExtArg(Fc.Arg, Lim, Esz, Ctx))
        R.Str = memannot::IS_LenLeCap;
      if (R.Str || (!Fc.Bytes && !Fc.Count))
        return R;
    }
    const SCEV *Ref = Fc.Bytes ? Fc.Bytes : Fc.Count;
    if (!Ref)
      return R;
    Type *IT = Ref->getType();
    SmallVector<std::pair<const SCEV *, bool>, 6> Ls; // (limit, via a load)
    auto Add = [&](Value *X, bool ViaLoad) {
      const SCEV *S0 = SE.getSCEV(X);
      if (!S0->getType()->isIntegerTy() ||
          S0->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
        return;
      Ls.push_back({SE.getNoopOrZeroExtend(S0, IT), ViaLoad});
      if (Signed)
        Ls.push_back({SE.getNoopOrSignExtend(S0, IT), ViaLoad});
    };
    Add(Lim, false);
    // Field pair: the limit is a reload of the field the size was stored to,
    // or reads the same memory state as the load the size came from.
    if (auto *L1 = dyn_cast<LoadInst>(stripIntCasts(Lim))) {
      if (StoreInst *St = forwardingStore(L1))
        Add(St->getValueOperand(), true);
      if (Fc.SizeV)
        if (auto *L0 = dyn_cast<LoadInst>(stripIntCasts(Fc.SizeV)))
          if (L0 != L1 && sameFieldValue(L0, L1))
            Add(L0, true);
    }
    for (auto [LS, ViaLoad] : Ls) {
      bool Field = Fc.ViaField || ViaLoad;
      auto Str = [&](uint64_t Base) {
        return Field ? uint64_t(memannot::IS_FieldPair) : Base;
      };
      uint64_t ObjStr = Fc.Root == RK_Heap ? memannot::IS_AllocBytes
                                           : memannot::IS_ConstN;
      if (Fc.Count && Fc.CountEsz == Esz && LS == Fc.Count) {
        if (Fc.CountMayWrap) {
          R.Wrap = true;
          continue;
        }
        bool Const = isa<SCEVConstant>(Fc.Count) && Fc.Root != RK_Heap;
        R.Str = Str(Const ? memannot::IS_ConstN : memannot::IS_ElemCount);
        return R;
      }
      if (Fc.Bytes) {
        if (Esz == 1 && LS == Fc.Bytes) {
          R.Str = Str(ObjStr);
          return R;
        }
        auto *BC = dyn_cast<SCEVConstant>(Fc.Bytes);
        auto *LC = dyn_cast<SCEVConstant>(LS);
        if (BC && LC && Esz && BC->getAPInt().getZExtValue() % Esz == 0 &&
            LC->getAPInt().getZExtValue() ==
                BC->getAPInt().getZExtValue() / Esz) {
          R.Str = Str(ObjStr);
          return R;
        }
        // n * esz with no no-wrap proof: bytes match, the count is unproven.
        if (Esz > 1 && compatible(LS, Fc.Bytes) &&
            SE.getMulExpr(LS, SE.getConstant(IT, Esz)) == Fc.Bytes) {
          R.Wrap = true;
          continue;
        }
      }
    }
    // len <= cap: a used length bounded by the allocation. The bound may be
    // the other leaf of the branch condition (`len <= cap && i < len`).
    if (CurO && Fc.SizeV && Fc.Offset0 && !Fc.CountMayWrap &&
        ((Fc.Count && Fc.CountEsz == Esz) || (Esz == 1 && Fc.Bytes)) &&
        siblingImplies(*CurO, ICmpInst::ICMP_ULE, Lim, Fc.SizeV)) {
      R.Str = memannot::IS_LenLeCap;
      return R;
    }
    for (auto [LS, ViaLoad] : Ls) {
      (void)ViaLoad;
      if (Fc.Count && Fc.CountEsz == Esz && !Fc.CountMayWrap &&
          compatible(LS, Fc.Count) &&
          SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, LS, Fc.Count, Ctx)) {
        R.Str = memannot::IS_LenLeCap;
        return R;
      }
      if (Fc.Bytes && Esz == 1 && compatible(LS, Fc.Bytes) &&
          SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, LS, Fc.Bytes, Ctx)) {
        R.Str = memannot::IS_LenLeCap;
        return R;
      }
      if (auto *BC = dyn_cast_or_null<SCEVConstant>(Fc.Bytes))
        if (Esz > 1 && BC->getAPInt().getZExtValue() % Esz == 0 &&
            SE.isKnownPredicateAt(
                ICmpInst::ICMP_ULE, LS,
                SE.getConstant(IT, BC->getAPInt().getZExtValue() / Esz),
                Ctx)) {
          R.Str = memannot::IS_LenLeCap;
          return R;
        }
    }
    return R;
  }

  // [LLM-generated] Read !mem.struct_field !{!"struct.<Name>", i64 <Off>} from
  // a LoadInst and look up proved contracts for "type:struct.<Name>" in
  // !cheri.struct.fields (module-level, zero nested parameter annotations).
  bool lookupTypeStructFieldMD(
      const LoadInst *LI, StringRef &StructName, uint64_t &FieldOff,
      SmallVectorImpl<memannot::FieldItem> &Out) const {
    if (!LI)
      return false;
    MDNode *MD = LI->getMetadata(memannot::StructFieldMD);
    if (!MD || MD->getNumOperands() < 2)
      return false;
    auto *MS = dyn_cast<MDString>(MD->getOperand(0));
    auto *CM = dyn_cast<ConstantAsMetadata>(MD->getOperand(1));
    auto *CI = CM ? dyn_cast<ConstantInt>(CM->getValue()) : nullptr;
    if (!MS || !CI || CI->isNegative())
      return false;
    StructName = MS->getString();
    FieldOff = CI->getZExtValue();
    NamedMDNode *NMD = F.getParent()->getNamedMetadata(memannot::StructFieldsNamedMD);
    if (!NMD)
      return false;
    std::string WantKey = ("type:" + StructName).str();
    bool Any = false;
    for (const MDNode *Entry : NMD->operands()) {
      if (!Entry || Entry->getNumOperands() < 2)
        continue;
      auto *K = dyn_cast<MDString>(Entry->getOperand(0));
      auto *V = dyn_cast<MDString>(Entry->getOperand(1));
      if (K && V && K->getString() == WantKey)
        Any |= memannot::parseFieldItems(V->getString(), Out);
    }
    return Any;
  }

  // [LLM-generated] Collect FieldItems for Base from "mem.fields" (param/ret
  // attrs), !mem.struct_fields (instruction/global MD), or !mem.arg_struct_fields
  // (function MD for arguments without nested parameter annotations).
  bool lookupStructFieldItems(const Value *Base,
                              SmallVectorImpl<memannot::FieldItem> &Out) const {
    if (!Base)
      return false;
    Base = Base->stripPointerCasts();
    auto parseMDNode = [&](const MDNode *N) {
      if (!N || N->getNumOperands() < 2)
        return;
      if (auto *MS = dyn_cast<MDString>(N->getOperand(1)))
        memannot::parseFieldItems(MS->getString(), Out);
    };
    if (auto *A = dyn_cast<Argument>(Base); A && A->getParent() == &F) {
      Attribute At = F.getAttributes().getParamAttrs(A->getArgNo())
                         .getAttribute(memannot::FieldsAttr);
      if (At.isValid() && At.isStringAttribute())
        memannot::parseFieldItems(At.getValueAsString(), Out);
      if (MDNode *AM = F.getMetadata(memannot::ArgStructFieldsMD)) {
        for (unsigned I = 0; I + 1 < AM->getNumOperands(); I += 2) {
          if (auto *CM = dyn_cast<ConstantAsMetadata>(AM->getOperand(I)))
            if (auto *CI = dyn_cast<ConstantInt>(CM->getValue());
                CI && CI->getZExtValue() == A->getArgNo())
              parseMDNode(dyn_cast<MDNode>(AM->getOperand(I + 1)));
        }
      }
    } else if (auto *I = dyn_cast<Instruction>(Base)) {
      if (MDNode *MD = I->getMetadata(memannot::StructFieldsInstMD))
        parseMDNode(MD);
      if (auto *CB = dyn_cast<CallBase>(I)) {
        Attribute At;
        if (const Function *Callee = CB->getCalledFunction())
          At = Callee->getAttributes().getRetAttrs().getAttribute(
              memannot::FieldsAttr);
        if (!At.isValid())
          At = CB->getAttributes().getRetAttrs().getAttribute(
              memannot::FieldsAttr);
        if (At.isValid() && At.isStringAttribute())
          memannot::parseFieldItems(At.getValueAsString(), Out);
      }
    } else if (auto *GV = dyn_cast<GlobalVariable>(Base)) {
      if (MDNode *MD = GV->getMetadata(memannot::StructFieldsInstMD))
        parseMDNode(MD);
    }
    return !Out.empty();
  }

  // [LLM-generated] Match (B, EndVal) against proved FK_EndField or FK_TailEnd
  // struct-level contracts.
  bool matchEndFieldPair(Value *B, Value *EndVal) {
    if (!B || !EndVal || !B->getType()->isPointerTy() ||
        !EndVal->getType()->isPointerTy())
      return false;
    auto *LE = dyn_cast<LoadInst>(EndVal->stripPointerCasts());
    if (!LE)
      return false;
    unsigned WE = DL.getIndexTypeSizeInBits(LE->getPointerOperandType());
    APInt OffE(WE, 0);
    Value *BaseE = LE->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, OffE, /*AllowNonInbounds=*/true);
    if (OffE.isNegative())
      return false;
    uint64_t PE = OffE.getZExtValue();
    SmallVector<memannot::FieldItem, 4> Items;
    bool HaveItems = lookupStructFieldItems(BaseE, Items);
    StringRef EndTypeName;
    uint64_t EndTypeOff = 0;
    bool HaveTypeItems = lookupTypeStructFieldMD(LE, EndTypeName, EndTypeOff, Items);
    if (!HaveItems && !HaveTypeItems)
      return false;
    if (HaveTypeItems && EndTypeOff == PE)
      PE = EndTypeOff;

    // Case 2 (FK_EndField): B = load(BaseE + PB)
    if (auto *LB = dyn_cast<LoadInst>(B->stripPointerCasts())) {
      unsigned WB = DL.getIndexTypeSizeInBits(LB->getPointerOperandType());
      APInt OffB(WB, 0);
      Value *BaseB = LB->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, OffB, /*AllowNonInbounds=*/true);
      if (BaseB == BaseE && !OffB.isNegative() && OffB.getZExtValue() != PE &&
          mssa().getWalker()->getClobberingMemoryAccess(LB) ==
              mssa().getWalker()->getClobberingMemoryAccess(LE)) {
        uint64_t PB = OffB.getZExtValue();
        for (const auto &Item : Items)
          if (Item.Status == memannot::FS_Proved &&
              Item.K == memannot::FieldItem::FK_EndField &&
              Item.PtrOff == PB && Item.Val == PE)
            return true;
      }
    }
    // Case 1 (FK_TailEnd): B = BaseE + HdrOff (HdrOff > 0)
    unsigned WB = DL.getIndexTypeSizeInBits(B->getType());
    APInt OffB(WB, 0);
    Value *BaseB =
        B->stripAndAccumulateConstantOffsets(DL, OffB, /*AllowNonInbounds=*/true);
    if (BaseB == BaseE && !OffB.isNegative() && !OffB.isZero()) {
      uint64_t Hdr = OffB.getZExtValue();
      for (const auto &Item : Items)
        if (Item.Status == memannot::FS_Proved &&
            Item.K == memannot::FieldItem::FK_TailEnd &&
            Item.PtrOff == Hdr && Item.Val == PE)
          return true;
    }
    return false;
  }

  // [LLM-generated] Match B = load(Base + PtrOff), Lim = load(Base + LenOff),
  // DynSz = load(Base + ElemSizeOff) against a proved FK_LenField contract with
  // runtime element-size field esz=@<ElemSizeOff>.
  bool matchRuntimeElemSizeFieldPair(Value *B, Value *Lim, Value *DynSz) {
    if (!B || !Lim || !DynSz)
      return false;
    auto *LB = dyn_cast<LoadInst>(B->stripPointerCasts());
    auto *LL = dyn_cast<LoadInst>(stripIntCasts(Lim));
    auto *LE = dyn_cast<LoadInst>(stripIntCasts(DynSz));
    if (!LB || !LL || !LE)
      return false;
    unsigned WB = DL.getIndexTypeSizeInBits(LB->getPointerOperandType());
    unsigned WL = DL.getIndexTypeSizeInBits(LL->getPointerOperandType());
    unsigned WE = DL.getIndexTypeSizeInBits(LE->getPointerOperandType());
    APInt OffB(WB, 0), OffL(WL, 0), OffE(WE, 0);
    Value *BaseB = LB->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, OffB, /*AllowNonInbounds=*/true);
    Value *BaseL = LL->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, OffL, /*AllowNonInbounds=*/true);
    Value *BaseE = LE->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, OffE, /*AllowNonInbounds=*/true);
    if (BaseB != BaseL || BaseE != BaseL || OffB.isNegative() ||
        OffL.isNegative() || OffE.isNegative())
      return false;
    MemoryAccess *Clob = mssa().getWalker()->getClobberingMemoryAccess(LB);
    if (mssa().getWalker()->getClobberingMemoryAccess(LL) != Clob ||
        mssa().getWalker()->getClobberingMemoryAccess(LE) != Clob)
      return false;
    uint64_t PB = OffB.getZExtValue(), PL = OffL.getZExtValue(),
             PE = OffE.getZExtValue();
    SmallVector<memannot::FieldItem, 4> Items;
    bool Have = lookupStructFieldItems(BaseL, Items);
    StringRef TN;
    uint64_t TOff = 0;
    Have |= lookupTypeStructFieldMD(LL, TN, TOff, Items);
    if (!Have)
      return false;
    for (const auto &Item : Items) {
      if (Item.Status == memannot::FS_Proved &&
          Item.K == memannot::FieldItem::FK_LenField &&
          Item.ElemSizeOff && *Item.ElemSizeOff == PE &&
          Item.PtrOff == PB && Item.Val == PL)
        return true;
    }
    return false;
  }

  // [LLM-generated] Match (B + ExtraOff, Lim, Esz) against a proved FK_TailLen
  // struct-level contract.
  bool matchTailLenPair(Value *B, uint64_t ExtraOff, Value *Lim, uint64_t Esz) {
    if (!B || !Lim || !B->getType()->isPointerTy() || !Esz)
      return false;
    Value *LimCore = stripIntCasts(Lim);
    if (auto *II = dyn_cast<IntrinsicInst>(LimCore);
        II && II->getIntrinsicID() == Intrinsic::cheri_cap_address_get)
      LimCore = II->getArgOperand(0);
    auto *LL = dyn_cast<LoadInst>(LimCore);
    if (!LL)
      return false;
    unsigned WL = DL.getIndexTypeSizeInBits(LL->getPointerOperandType());
    APInt OffL(WL, 0);
    Value *BaseL = LL->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, OffL, /*AllowNonInbounds=*/true);
    if (OffL.isNegative())
      return false;
    uint64_t PL = OffL.getZExtValue();
    SmallVector<memannot::FieldItem, 4> Items;
    bool HaveItems = lookupStructFieldItems(BaseL, Items);
    StringRef LenTypeName;
    uint64_t LenTypeOff = 0;
    bool HaveTypeItems =
        lookupTypeStructFieldMD(LL, LenTypeName, LenTypeOff, Items);
    if (!HaveItems && !HaveTypeItems)
      return false;
    unsigned WB = DL.getIndexTypeSizeInBits(B->getType());
    APInt OffB(WB, 0);
    Value *BaseB = B->stripAndAccumulateConstantOffsets(
        DL, OffB, /*AllowNonInbounds=*/true);
    if (BaseB != BaseL || OffB.isNegative())
      return false;
    uint64_t Hdr = OffB.getZExtValue() + ExtraOff;
    if (!Hdr)
      return false;
    for (const auto &Item : Items)
      if (Item.Status == memannot::FS_Proved &&
          Item.K == memannot::FieldItem::FK_TailLen &&
          Item.PtrOff == Hdr && Item.Val == PL && Item.ElemSize == Esz)
        return true;
    return false;
  }

  MatchR matchBase(Value *B, Value *Lim, uint64_t Esz, bool Signed,
                   Instruction *Ctx, unsigned D = 0) {
    MatchR R;
    if (std::optional<Fact> Fc = factOf(B)) {
      R = matchFact(*Fc, Lim, Esz, Signed, Ctx);
      if (R.Str)
        return R;
    }
    // PHI the sizes: p = phi [a, A], [b, B] with n = phi [na, A], [nb, B].
    auto *PB = dyn_cast<PHINode>(B->stripPointerCasts());
    auto *PL = dyn_cast<PHINode>(Lim);
    if (PB && PL && PB->getParent() == PL->getParent() && D < 2) {
      for (BasicBlock *In : PB->blocks()) {
        MatchR Ri =
            matchBase(PB->getIncomingValueForBlock(In),
                      PL->getIncomingValueForBlock(In), Esz, Signed,
                      In->getTerminator(), D + 1);
        if (!Ri.Str)
          return MatchR{memannot::IS_None, Ri.Wrap};
        if (!R.Str)
          R.Str = Ri.Str;
      }
      return R;
    }
    // [LLM-generated] Consume proved struct-level field contracts ("mem.fields",
    // !mem.struct_fields, !mem.arg_struct_fields) for both:
    //  - Case 2 (FK_LenField): B = load(Base + PtrOff), Lim = load(Base + LenOff)
    //  - Case 1 (FK_TailLen):  B = Base + HdrOff,       Lim = load(Base + LenOff)
    {
      Value *LimCore = stripIntCasts(Lim);
      if (auto *II = dyn_cast<IntrinsicInst>(LimCore);
          II && II->getIntrinsicID() == Intrinsic::cheri_cap_address_get)
        LimCore = II->getArgOperand(0);
      if (auto *LL = dyn_cast<LoadInst>(LimCore)) {
        unsigned WL = DL.getIndexTypeSizeInBits(LL->getPointerOperandType());
        APInt OffL(WL, 0);
        Value *BaseL =
            LL->getPointerOperand()->stripAndAccumulateConstantOffsets(
                DL, OffL, /*AllowNonInbounds=*/true);
        if (!OffL.isNegative()) {
          uint64_t PL = OffL.getZExtValue();
          SmallVector<memannot::FieldItem, 4> Items;
          bool HaveItems = lookupStructFieldItems(BaseL, Items);
          StringRef LenTypeName;
          uint64_t LenTypeOff = 0;
          bool HaveTypeItems =
              lookupTypeStructFieldMD(LL, LenTypeName, LenTypeOff, Items);
          if (HaveItems || HaveTypeItems) {
            if (auto *LB = dyn_cast<LoadInst>(B->stripPointerCasts())) {
              unsigned WB =
                  DL.getIndexTypeSizeInBits(LB->getPointerOperandType());
              APInt OffB(WB, 0);
              Value *BaseB =
                  LB->getPointerOperand()->stripAndAccumulateConstantOffsets(
                      DL, OffB, /*AllowNonInbounds=*/true);
              if (BaseB == BaseL && !OffB.isNegative() &&
                  OffB.getZExtValue() != PL &&
                  mssa().getWalker()->getClobberingMemoryAccess(LB) ==
                      mssa().getWalker()->getClobberingMemoryAccess(LL)) {
                uint64_t PB = OffB.getZExtValue();
                for (const auto &Item : Items) {
                  if (Item.Status == memannot::FS_Proved &&
                      Item.K == memannot::FieldItem::FK_LenField &&
                      !Item.ElemSizeOff &&
                      Item.PtrOff == PB && Item.Val == PL &&
                      Item.ElemSize == Esz) {
                    R.Str = memannot::IS_FieldPair;
                    return R;
                  }
                }
              }
            }
            // Case 1 (FK_TailLen): B = BaseL + HdrOff (HdrOff > 0)
            unsigned WB = DL.getIndexTypeSizeInBits(B->getType());
            APInt OffB(WB, 0);
            Value *BaseB = B->stripAndAccumulateConstantOffsets(
                DL, OffB, /*AllowNonInbounds=*/true);
            if (BaseB == BaseL && !OffB.isNegative() && !OffB.isZero()) {
              uint64_t Hdr = OffB.getZExtValue();
              for (const auto &Item : Items) {
                if (Item.Status == memannot::FS_Proved &&
                    Item.K == memannot::FieldItem::FK_TailLen &&
                    Item.PtrOff == Hdr && Item.Val == PL &&
                    Item.ElemSize == Esz) {
                  R.Str = memannot::IS_FieldPair;
                  return R;
                }
              }
            }
          }
        }
      }
    }
    // [LLM-generated] Round 10: two fields of one object under a proven
    // field contract, read in one state.
    if (contractLoaded(B, Lim, Esz)) {
      R.Str = memannot::IS_LoadedPair;
      return R;
    }
    R.Wrap |= whyNot(B) == NF_Wrap;
    return R;
  }

  // ---- [LLM-generated] Round 10: whole-program contracts -----------------
  struct FieldRef {
    Value *Root = nullptr;
    const MDNode *T = nullptr, *Acc = nullptr;
    int64_t Off = 0, GOff = 0;
  };
  bool fieldOf(Instruction *I, FieldRef &R) {
    Value *Ptr;
    if (auto *L = dyn_cast<LoadInst>(I)) {
      if (!L->isSimple())
        return false;
      Ptr = L->getPointerOperand();
    } else if (auto *St = dyn_cast<StoreInst>(I)) {
      if (!St->isSimple())
        return false;
      Ptr = St->getPointerOperand();
    } else
      return false;
    if (!fieldTag(I, R.T, R.Off, R.Acc))
      return false;
    APInt O(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
    R.Root = Ptr->stripAndAccumulateConstantOffsets(DL, O, false);
    R.GOff = O.getSExtValue();
    return true;
  }
  static bool sameObject(const FieldRef &A, const FieldRef &B) {
    return A.Root == B.Root && A.T == B.T && A.Off != B.Off &&
           A.Off - B.Off == A.GOff - B.GOff;
  }
  // Both loads read one memory state: one block, no write between them.
  static bool sameState(Instruction *A, Instruction *B) {
    if (A->getParent() != B->getParent())
      return false;
    if (B->comesBefore(A))
      std::swap(A, B);
    for (Instruction *I = A->getNextNode(); I && I != B; I = I->getNextNode())
      if (I->mayWriteToMemory())
        return false;
    return true;
  }
  static Value *stripLen(Value *V) {
    // zext / trunc of a count never exceed it; sext of a count proven to
    // fit esz * n <= object size (< 2^63) equals its zext.
    while (isa<ZExtInst>(V) || isa<TruncInst>(V) || isa<SExtInst>(V))
      V = cast<CastInst>(V)->getOperand(0);
    return V;
  }
  bool contractCountArg(Argument *A, Value *Lim, uint64_t Esz,
                        Instruction *Ctx) {
    if (!CurContracts || CurContracts->Count.empty())
      return false;
    Value *L = stripLen(Lim);
    for (Argument &N : F.args()) {
      if (!N.getType()->isIntegerTy() ||
          !CurContracts->Count.count({&F, A->getArgNo(), N.getArgNo(), Esz}))
        continue;
      if (L == &N)
        return true;
      // a limit known <= n at the check (unsigned)
      if (Ctx && Lim->getType()->isIntegerTy() &&
          Lim->getType()->getIntegerBitWidth() <= 64) {
        Type *IT = Type::getInt64Ty(F.getContext());
        const SCEV *LS = SE.getNoopOrZeroExtend(SE.getSCEV(Lim), IT);
        const SCEV *NS = SE.getNoopOrZeroExtend(SE.getSCEV(&N), IT);
        if (SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, LS, NS, Ctx))
          return true;
      }
    }
    return false;
  }
  // [LLM-generated] RC-42: Lim <= K / Esz (unsigned) at Ctx, (A, K) an
  // extent contract of this function.
  bool contractExtArg(Argument *A, Value *Lim, uint64_t Esz, Instruction *Ctx) {
    if (!ContractParamPairs || !CurContracts || CurContracts->Ext.empty() ||
        !Esz || !Lim->getType()->isIntegerTy() ||
        Lim->getType()->getIntegerBitWidth() > 64)
      return false;
    Type *IT = Type::getInt64Ty(F.getContext());
    const SCEV *LS = SE.getNoopOrZeroExtend(SE.getSCEV(Lim), IT);
    auto It = CurContracts->Ext.lower_bound({&F, A->getArgNo(), 0});
    for (; It != CurContracts->Ext.end() && std::get<0>(*It) == &F &&
           std::get<1>(*It) == A->getArgNo();
         ++It) {
      uint64_t Max = std::get<2>(*It) / Esz;
      if (!Max)
        continue;
      const SCEV *MS = SE.getConstant(IT, Max);
      if (auto *C = dyn_cast<SCEVConstant>(LS)) {
        if (C->getAPInt().ule(Max))
          return true;
      } else if (Ctx ? SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, LS, MS, Ctx)
                     : SE.isKnownPredicate(ICmpInst::ICMP_ULE, LS, MS))
        return true;
    }
    return false;
  }
  // [LLM-generated] Round 12: (LB, LL) one object's begin and len/end read
  // in one state, proven at this read (live prover, or emitted facts).
  bool demandPair(Value *B, Value *Lim, bool End, uint64_t Esz) {
    auto *LB = dyn_cast<LoadInst>(B->stripPointerCasts());
    Value *LV = Lim->stripPointerCasts();
    while (isa<ZExtInst>(LV) || isa<TruncInst>(LV))
      LV = cast<CastInst>(LV)->getOperand(0);
    auto *LL = dyn_cast<LoadInst>(LV);
    if (!LB || !LL || !LB->isSimple() || !LL->isSimple() || !Esz)
      return false;
    APInt OB(DL.getIndexTypeSizeInBits(LB->getPointerOperand()->getType()), 0),
        OL(DL.getIndexTypeSizeInBits(LL->getPointerOperand()->getType()), 0);
    if (LB->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OB, true) !=
            LL->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OL, true) ||
        OB == OL || !sameState(LB, LL))
      return false;
    bool Ok = false;
    if (DemandHook)
      Ok = PhiAssumed.empty() && (*DemandHook)(LB, LL, End, Esz);
    else {
      int64_t D = OL.getSExtValue() - OB.getSExtValue();
      for (auto It = CurContracts->DFact.lower_bound({LB, End, D, 0});
           !Ok && It != CurContracts->DFact.end() && std::get<0>(*It) == LB &&
           std::get<1>(*It) == End && std::get<2>(*It) == D;
           ++It)
        Ok = End ? std::get<3>(*It) % Esz == 0 : std::get<3>(*It) == Esz;
    }
    if (Ok) {
      ++S.ContractUsed;
      pnote(End ? "demand-end-pair" : "demand-count-pair");
    }
    return Ok;
  }
  // [LLM-generated] RC-66: (B, L) two loads of one object of a struct type in
  // one state, an item of the type's proved !cheri.inv record. The producer's
  // proof covers every read of the type (a read in a torn window refuses
  // it), so only the two loads' own state is checked here.
  bool invPair(Value *B, Value *Lim, bool End, uint64_t Esz) {
    if (!ContractInv || !CurContracts || CurContracts->Inv.empty() || !Esz)
      return false;
    auto *LB = dyn_cast<LoadInst>(B->stripPointerCasts());
    Value *LV = Lim->stripPointerCasts();
    while (isa<ZExtInst>(LV) || isa<TruncInst>(LV))
      LV = cast<CastInst>(LV)->getOperand(0);
    auto *LL = dyn_cast<LoadInst>(LV);
    FieldRef FB, FL;
    if (!LB || !LL || !fieldOf(LB, FB) || !fieldOf(LL, FL) ||
        !sameObject(FB, FL) || FB.T != FL.T || !sameState(LB, LL))
      return false;
    auto It = CurContracts->Inv.lower_bound({FB.T, End, FB.Off, FL.Off, 0});
    for (; It != CurContracts->Inv.end() && std::get<0>(*It) == FB.T &&
           std::get<1>(*It) == End && std::get<2>(*It) == FB.Off &&
           std::get<3>(*It) == FL.Off;
         ++It)
      if (End ? std::get<4>(*It) % Esz == 0 : std::get<4>(*It) == Esz) {
        ++S.ContractUsed;
        ++S.InvUsed;
        pnote(End ? "inv-end" : "inv-count");
        return true;
      }
    return false;
  }
  bool contractLoaded(Value *B, Value *Lim, uint64_t Esz) {
    if (invPair(B, Lim, false, Esz))
      return true;
    if (ContractDemand && CurContracts && Lim->getType()->isIntegerTy())
      return demandPair(B, Lim, false, Esz);
    if (!CurContracts || CurContracts->LFact.empty() ||
        !Lim->getType()->isIntegerTy())
      return false;
    auto *LB = dyn_cast<LoadInst>(B->stripPointerCasts());
    Value *LV = Lim;
    while (isa<ZExtInst>(LV) || isa<TruncInst>(LV))
      LV = cast<CastInst>(LV)->getOperand(0);
    auto *LL = dyn_cast<LoadInst>(LV);
    FieldRef FB, FL;
    if (!LB || !LL || !fieldOf(LB, FB) || !fieldOf(LL, FL) ||
        !sameObject(FB, FL) || !sameState(LB, LL))
      return false;
    if (!CurContracts->loadFact(LB, false, FB.T, FB.Off, FL.Off, Esz, true))
      return false;
    ++S.ContractUsed;
    pnote("field-count-fact");
    return true;
  }
  // (P, Q) is a proven begin/end pair whose element size is a multiple of
  // Unit: two parameters, or two fields of one object read in one state.
  bool endContract(Value *P, Value *Q, uint64_t Unit) {
    if (!CurContracts || !Unit)
      return false;
    P = P->stripPointerCasts();
    Q = Q->stripPointerCasts();
    auto *AP = dyn_cast<Argument>(P), *AQ = dyn_cast<Argument>(Q);
    if (AP && AQ) {
      for (auto &[Fn, I, J, E] : CurContracts->End)
        if (Fn == &F && I == AP->getArgNo() && J == AQ->getArgNo() &&
            E % Unit == 0) {
          ++S.ContractUsed;
          pnote("arg-end-contract");
          return true;
        }
      return false;
    }
    if (invPair(P, Q, true, Unit))
      return true;
    if (ContractDemand)
      return demandPair(P, Q, true, Unit);
    auto *LP = dyn_cast<LoadInst>(P), *LQ = dyn_cast<LoadInst>(Q);
    FieldRef FP, FQ;
    if (!LP || !LQ || !fieldOf(LP, FP) || !fieldOf(LQ, FQ) ||
        !sameObject(FP, FQ) || !sameState(LP, LQ))
      return false;
    if (CurContracts->loadFact(LP, true, FP.T, FP.Off, FQ.Off, Unit, false)) {
      ++S.ContractUsed;
      pnote("field-end-fact");
      return true;
    }
    return false;
  }
  static bool provenPairStr(uint64_t Str) {
    switch (Str) {
    case memannot::IS_AllocBytes:
    case memannot::IS_ElemCount:
    case memannot::IS_ConstN:
    case memannot::IS_FieldPair:
    case memannot::IS_LenLeCap:
    case memannot::IS_UsedParam:
    case memannot::IS_LoadedPair:
      return true;
    default:
      return false;
    }
  }
  // [LLM-generated] RC-42: nesting of the phi/select pair rules (they can
  // re-enter through endPairAt -> countPairAt, which restarts D).
  unsigned PairNest = 0;
  struct NestGuard {
    unsigned &N;
    NestGuard(unsigned &N) : N(N) { ++N; }
    ~NestGuard() { --N; }
  };
  // ---- [LLM-generated] RC-44: the std::string invariant (an "sso" spec) --
  // V a simple load of B + Off: B and Off.
  bool loadAt(Value *V, Value *&B, int64_t &Off, LoadInst *&L) {
    L = dyn_cast<LoadInst>(V);
    if (!L || !L->isSimple())
      return false;
    APInt O(DL.getIndexTypeSizeInBits(L->getPointerOperand()->getType()), 0);
    B = L->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, O, true);
    Off = O.getSExtValue();
    return true;
  }
  // C tests bit 0 of the byte at B + Flag (the long flag), read by FL:
  // Long is C's value when the string is long.
  bool ssoFlag(Value *C, const SSOSpec &Sp, Value *&B, LoadInst *&FL,
               bool &Long) {
    Value *X;
    CmpPredicate Pr;
    if (match(C, m_Trunc(m_Value(X))) && C->getType()->isIntegerTy(1))
      Long = true;
    else if (match(C, m_ICmp(Pr, m_And(m_Value(X), m_One()), m_Zero())) &&
             ICmpInst::isEquality(Pr))
      Long = Pr == ICmpInst::ICMP_NE;
    else
      return false;
    int64_t Off;
    return loadAt(X, B, Off, FL) && Off == Sp.Flag;
  }
  static Value *stripZT(Value *V) {
    while (isa<ZExtInst>(V) || isa<TruncInst>(V))
      V = cast<CastInst>(V)->getOperand(0);
    return V;
  }
  // The loads read one state of the representation [B, B + Rep): no write
  // to it on any path between (MemorySSA clobber of that location).
  bool ssoSameState(Value *B, ArrayRef<LoadInst *> Ls, uint64_t Rep) {
    MemoryAccess *C0 = nullptr;
    MemoryLocation Loc(B, LocationSize::precise(Rep));
    for (LoadInst *L : Ls) {
      auto *MU = dyn_cast_or_null<MemoryUse>(mssa().getMemoryAccess(L));
      if (!MU)
        return false;
      MemoryAccess *C =
          mssa().getWalker()->getClobberingMemoryAccess(MU->getDefiningAccess(), Loc);
      if (C0 && C != C0)
        return false;
      C0 = C;
    }
    return true;
  }
  // (P, N) one arm: the long pointer and size, or the short data and size,
  // of the string at B; Ls collects the loads.
  bool ssoArm(Value *P, Value *N, bool Long, const SSOSpec &Sp, Value *B,
              SmallVectorImpl<LoadInst *> &Ls) {
    Value *B2;
    int64_t Off;
    LoadInst *L;
    N = stripZT(N);
    if (Long) {
      LoadInst *LP;
      if (!loadAt(P->stripPointerCasts(), B2, Off, LP) || B2 != B ||
          Off != Sp.LPtr || !LP->getType()->isPointerTy())
        return false;
      if (!loadAt(N, B2, Off, L) || B2 != B || Off != Sp.LSize ||
          !L->getType()->isIntegerTy(64))
        return false;
      Ls.push_back(LP);
      Ls.push_back(L);
      return true;
    }
    APInt O(DL.getIndexTypeSizeInBits(P->getType()), 0);
    if (P->stripAndAccumulateConstantOffsets(DL, O, true) != B ||
        O.getSExtValue() != Sp.SData)
      return false;
    Value *X;
    if (!match(N, m_LShr(m_Value(X), m_SpecificInt(1))) ||
        !loadAt(stripZT(X), B2, Off, L) || B2 != B || Off != Sp.Flag ||
        !L->getType()->isIntegerTy(8))
      return false;
    Ls.push_back(L);
    return true;
  }
  bool ssoFile(ArrayRef<LoadInst *> Ls, const SSOSpec &Sp) {
    return all_of(Ls, [&](LoadInst *L) { return fromFile(L, Sp.File); });
  }
  // [LLM-generated] RC-45: where a run-time check of (P, N) runs before the
  // use Ctx with both defined: Ctx, or just after the later definition when
  // Ctx dominates it. Null if neither.
  Instruction *rtPoint(Value *P, Value *N, Instruction *Ctx) {
    if (!Ctx || Ctx->getFunction() != &F || !specRtPtr(P, DL) ||
        !N->getType()->isIntegerTy())
      return nullptr;
    Instruction *At = Ctx;
    for (int R = 0; R < 2; ++R)
      for (Value *V : {P, N}) {
        auto *I = dyn_cast<Instruction>(V);
        if (!I || I == At || DT.dominates(I, At))
          continue;
        if (I->getFunction() != &F || !DT.dominates(At, I) || I->isTerminator())
          return nullptr;
        At = isa<PHINode>(I) ? &*I->getParent()->getFirstInsertionPt()
                             : I->getNextNode();
      }
    for (Value *V : {P, N})
      if (auto *I = dyn_cast<Instruction>(V); I && !DT.dominates(I, At))
        return nullptr;
    return At;
  }
  // a check of the count pair (P, N) recorded (false: none can be placed,
  // or none is worth it). Only the recognizer's uses are checked: there a
  // check pairs the one bounds check at its use (one check for one pair);
  // the prover's uses (a call site's count, a hypothesis that may later
  // fail) cost several checks per pair gained (cfi3: 24 checks for 4).
  bool specRtAt(Value *P, Value *N, uint64_t Esz, Instruction *Ctx) {
    if (SpecSSOStatic)
      return true;
    Instruction *At = SpecRtNoRecord || !ContractSpecSSOChecks || ProvingContracts
                          ? nullptr
                          : rtPoint(P, N, Ctx);
    if (!At)
      return false;
    specRt('c', At, P, N, Esz);
    return true;
  }
  // [P, P + N * Esz) by the string invariant: the long or short arm of one
  // string read in one state, selected by its long flag (a select on the
  // flag, or a branch on it whose edge dominates Ctx). The element size is
  // known from the short arm (its data offset); a long arm alone pairs only
  // for esz 1 (any string's elements are whole bytes).
  bool specSSO(Value *P, Value *N, uint64_t Esz, Instruction *Ctx) {
    P = P->stripPointerCasts();
    Value *NS = stripZT(N);
    for (const SSOSpec &Sp : CurSpec->SSO) {
      if (Sp.Esz % Esz)
        continue;
      uint64_t Rep = std::max(Sp.LPtr + DL.getPointerSize(200), Sp.LSize + 8);
      auto *SP = dyn_cast<SelectInst>(P), *SN = dyn_cast<SelectInst>(NS);
      if (SP && SN) {
        Value *B, *B2;
        LoadInst *FL, *FL2;
        bool Long, Long2;
        if (!ssoFlag(SP->getCondition(), Sp, B, FL, Long) ||
            !ssoFlag(SN->getCondition(), Sp, B2, FL2, Long2) || B2 != B ||
            Long2 != Long)
          continue;
        SmallVector<LoadInst *, 6> Ls{FL, FL2};
        if (!ssoArm(SP->getTrueValue(), SN->getTrueValue(), Long, Sp, B, Ls) ||
            !ssoArm(SP->getFalseValue(), SN->getFalseValue(), !Long, Sp, B, Ls) ||
            !ssoFile(Ls, Sp) || !ssoSameState(B, Ls, Rep))
          continue;
        // [LLM-generated] RC-45: checked before the use (a select may be
        // speculated above it, reading a string not live there)
        if (ContractSpecChecks && !specRtAt(SP, N, Esz, Ctx))
          continue;
        if (!ProvingContracts)
          SpecSSOUsed.insert({SP, SN});
        pnote("spec-sso-select");
        return true;
      }
      // a branch on the flag above Ctx
      if (!Ctx || SP || SN)
        continue;
      for (bool Long : {true, false}) {
        if (Long && Esz != 1)
          continue;
        Value *B = nullptr;
        if (Long) {
          int64_t Off;
          LoadInst *LP;
          if (!loadAt(P, B, Off, LP))
            continue;
        } else {
          APInt O(DL.getIndexTypeSizeInBits(P->getType()), 0);
          B = P->stripAndAccumulateConstantOffsets(DL, O, true);
        }
        SmallVector<LoadInst *, 4> Ls;
        if (!ssoArm(P, NS, Long, Sp, B, Ls))
          continue;
        BasicBlock *At = Ctx->getParent();
        for (DomTreeNode *Nd = DT.getNode(At); Nd && Nd->getIDom();
             Nd = Nd->getIDom()) {
          BasicBlock *Up = Nd->getIDom()->getBlock();
          auto *Br = dyn_cast<CondBrInst>(Up->getTerminator());
          Value *B2;
          LoadInst *FL;
          bool L2;
          if (!Br || !ssoFlag(Br->getCondition(), Sp, B2, FL, L2) || B2 != B)
            continue;
          BasicBlock *Succ = Br->getSuccessor(L2 == Long ? 0 : 1);
          if (!DT.dominates(BasicBlockEdge(Up, Succ), At))
            continue;
          SmallVector<LoadInst *, 4> Ls2(Ls.begin(), Ls.end());
          Ls2.push_back(FL);
          if (!ssoFile(Ls2, Sp) || !ssoSameState(B, Ls2, Rep))
            continue;
          if (ContractSpecChecks && !specRtAt(P, N, Esz, Ctx))
            continue;
          if (!ProvingContracts)
            SpecSSOUsed.insert({P, N});
          pnote("spec-sso-branch");
          return true;
        }
      }
    }
    return false;
  }
  // [P, P + zext(N) * Esz) lies in P's object, proven at Ctx.
  bool countPairAt(Value *P, Value *N, uint64_t Esz, Instruction *Ctx,
                   unsigned D = 0) {
    if (auto *C = dyn_cast<ConstantInt>(N); C && C->isZero()) {
      pnote("zero-count");
      return true;
    }
    if (!P->getType()->isPointerTy() || !N->getType()->isIntegerTy())
      return false;
    if (uint64_t Str = matchBase(P, N, Esz, false, Ctx).Str;
        provenPairStr(Str)) {
      pnote(std::string("count-pair:") + (Str < NumStrength ? StrengthName[Str] : "?"));
      return true;
    }
    if (CurSpec && CurSpec->SSOOn && !CurSpec->SSO.empty() &&
        specSSO(P, N, Esz, Ctx))
      return true;
    // bytes n << k / n * c (no unsigned wrap): n elements of c * esz.
    {
      Value *X;
      const APInt *C;
      auto *OBO = dyn_cast<OverflowingBinaryOperator>(N);
      uint64_t Mul = 0;
      if (OBO && OBO->hasNoUnsignedWrap()) {
        if (match(N, m_Shl(m_Value(X), m_APInt(C))) && C->ult(20))
          Mul = uint64_t(1) << C->getZExtValue();
        else if (match(N, m_c_Mul(m_Value(X), m_APInt(C))) &&
                 C->getActiveBits() <= 20 && !C->isZero())
          Mul = C->getZExtValue();
      }
      if (Mul > 1 && D < 2 && countPairAt(P, X, Mul * Esz, Ctx, D + 1))
        return true;
    }
    // n = (e - p) / esz (exact): the end pair (p, e).
    Value *E, *P2;
    uint64_t Div;
    if (D < 2 && ptrDiffParts(N, E, P2, Div) && Div == Esz &&
        P2->stripPointerCasts() == P->stripPointerCasts() &&
        (Div == 1 || isa<PossiblyExactOperator>(stripIntCasts(N))))
      return endPairAt(P, E, Esz, Ctx, D + 1);
    // [LLM-generated] RC-42: a phi (or select) base with a count available
    // on every edge (or the same block's phi): the pair on each edge.
    if (ContractParamPairs && D < 3 && PairNest < 6) {
      NestGuard NG(PairNest);
      P = P->stripPointerCasts();
      if (auto *PP = dyn_cast<PHINode>(P)) {
        auto *PN = dyn_cast<PHINode>(N);
        bool Pairwise = PN && PN->getParent() == PP->getParent();
        auto *NI = dyn_cast<Instruction>(N);
        if (!Pairwise && NI && !DT.dominates(NI, PP->getParent()))
          return false;
        for (BasicBlock *In : PP->blocks())
          if (!countPairAt(PP->getIncomingValueForBlock(In),
                           Pairwise ? PN->getIncomingValueForBlock(In) : N,
                           Esz, In->getTerminator(), D + 1))
            return false;
        pnote("phi-count-pair");
        return true;
      }
      if (auto *SP = dyn_cast<SelectInst>(P)) {
        auto *SN = dyn_cast<SelectInst>(N);
        bool Same = SN && SN->getCondition() == SP->getCondition();
        return countPairAt(SP->getTrueValue(), Same ? SN->getTrueValue() : N,
                           Esz, Ctx, D + 1) &&
               countPairAt(SP->getFalseValue(), Same ? SN->getFalseValue() : N,
                           Esz, Ctx, D + 1);
      }
    }
    return false;
  }
  // [LLM-generated] RC-42: P <u E (Le: P <=u E) by a branch whose edge
  // dominates Ctx, or by the edge CtxEdge when Ctx is its branch (a phi's
  // incoming value). p < e, e > p, p <= e (Le) true; p >= e, p > e (Le)
  // false; p != e true, p == e false (not Le: needs p <= e, which the
  // caller proves).
  std::pair<const Instruction *, const BasicBlock *> CtxEdge{nullptr, nullptr};
  // Cond == Taken implies P <u E (P <=u E when Le); and / or (as selects
  // too) split on the edge where every leaf holds.
  bool condLt(Value *Cond, bool Taken, Value *P, Value *E, bool Le,
              unsigned D = 0) {
    Value *X, *Y;
    if (D < 3 && Taken && match(Cond, m_LogicalAnd(m_Value(X), m_Value(Y))))
      return condLt(X, true, P, E, Le, D + 1) || condLt(Y, true, P, E, Le, D + 1);
    if (D < 3 && !Taken && match(Cond, m_LogicalOr(m_Value(X), m_Value(Y))))
      return condLt(X, false, P, E, Le, D + 1) ||
             condLt(Y, false, P, E, Le, D + 1);
    auto *IC = dyn_cast<ICmpInst>(Cond);
    if (!IC)
      return false;
    if (ContractModRef && diffLt(IC, Taken, P, E, Le))
      return true;
    Value *A = IC->getOperand(0)->stripPointerCasts(),
          *B = IC->getOperand(1)->stripPointerCasts();
    CmpPredicate Pr = IC->getPredicate();
    // p is compared as itself or as base + the same constant offset
    auto Same = [&](Value *V) {
      if (V == P)
        return true;
      if (ContractModRef && V->getType()->isPointerTy() && V->getType() == P->getType()) {
        auto RV = baseOff(V), RP = baseOff(P);
        if (RV.first == RP.first && RV.second == RP.second)
          return true;
      }
      if (!V->getType()->isPointerTy() || V->getType() != P->getType())
        return false;
      unsigned W = DL.getIndexTypeSizeInBits(V->getType());
      APInt OX(W, 0), OP(W, 0);
      return V->stripAndAccumulateConstantOffsets(DL, OX, true) ==
                 P->stripAndAccumulateConstantOffsets(DL, OP, true) &&
             OX == OP;
    };
    if (A == E && Same(B)) {
      std::swap(A, B);
      Pr = ICmpInst::getSwappedPredicate(Pr);
    }
    if (B != E || !Same(A))
      return false;
    if (!Taken)
      Pr = ICmpInst::getInversePredicate(Pr);
    return Pr == ICmpInst::ICMP_ULT || (!Le && Pr == ICmpInst::ICMP_NE) ||
           (Le && Pr == ICmpInst::ICMP_ULE);
  }
  // [LLM-generated] RC-42 mod/ref: a load of a slot whose reaching write is
  // a store of V to the same pointer earlier in the same block (alias
  // analysis; while proving, the points-to sets skip the writes in between
  // that cannot change the slot). In one block the loaded value is V's
  // current instance (no loop can re-define V in between).
  Value *localForward(LoadInst *L) {
    if (!L->isSimple())
      return nullptr;
    Value *Ptr = L->getPointerOperand()->stripPointerCasts();
    uint64_t Sz = DL.getTypeStoreSize(L->getType()).getFixedValue();
    MemoryAccess *C = mssa().getWalker()->getClobberingMemoryAccess(L);
    for (unsigned K = 0; K < 16; ++K) {
      auto *MD = dyn_cast_or_null<MemoryDef>(C);
      Instruction *I = MD ? MD->getMemoryInst() : nullptr;
      if (!I)
        return nullptr;
      if (I->getParent() != L->getParent())
        return nullptr;
      if (auto *St = dyn_cast<StoreInst>(I);
          St && St->isSimple() && St->getPointerOperand()->stripPointerCasts() == Ptr)
        return St->getValueOperand()->getType() == L->getType() ? St->getValueOperand()
                                                                : nullptr;
      if (!(ProvingContracts && ModSkip && (*ModSkip)(I, Ptr, Sz)))
        return nullptr;
      C = mssa().getWalker()->getClobberingMemoryAccess(MD->getDefiningAccess(),
                                                        MemoryLocation::get(L));
    }
    return nullptr;
  }
  // V as base + constant byte offset, through forwarded slot loads
  std::pair<const Value *, int64_t> baseOff(Value *V) {
    int64_t Off = 0;
    for (unsigned K = 0; K < 4; ++K) {
      APInt O(DL.getIndexTypeSizeInBits(V->getType()), 0);
      V = const_cast<Value *>(V->stripAndAccumulateConstantOffsets(DL, O, true));
      if (O.getSignificantBits() > 32)
        return {nullptr, 0};
      Off += O.getSExtValue();
      auto *L = dyn_cast<LoadInst>(V);
      Value *F = L ? localForward(L) : nullptr;
      if (!F)
        break;
      V = F;
    }
    return {V, Off};
  }
  // [LLM-generated] RC-42 mod/ref: pointer differences. cap.diff(E, X) >= c
  // (as the compare of the address difference with a constant, taken or
  // not) and P = X + d (byte offsets, through forwarded slot loads): E - P
  // >= c - d, so P < E when c - d >= 1 and P <= E when c - d >= 0. The
  // difference of addresses is taken as their distance (user addresses are
  // below 2^63; in a pair proof P <= E is also proven, in E's object).
  bool diffLt(ICmpInst *IC, bool Taken, Value *P, Value *E, bool Le) {
    Value *A = IC->getOperand(0), *B = IC->getOperand(1);
    CmpPredicate Pr = IC->getPredicate();
    auto IsDiff = [&](Value *V) {
      auto *II = dyn_cast<IntrinsicInst>(V);
      return II && II->getIntrinsicID() == Intrinsic::cheri_cap_diff &&
             II->getArgOperand(0)->stripPointerCasts() == E;
    };
    if (!IsDiff(A) && IsDiff(B)) {
      std::swap(A, B);
      Pr = ICmpInst::getSwappedPredicate(Pr);
    }
    auto *C = dyn_cast<ConstantInt>(B);
    if (!IsDiff(A) || !C || C->getValue().getSignificantBits() > 32)
      return false;
    if (!Taken)
      Pr = ICmpInst::getInversePredicate(Pr);
    int64_t Lo;
    if (Pr == ICmpInst::ICMP_SGE)
      Lo = C->getSExtValue();
    else if (Pr == ICmpInst::ICMP_SGT)
      Lo = C->getSExtValue() + 1;
    else
      return false;
    Value *X = cast<IntrinsicInst>(A)->getArgOperand(1);
    if (X->getType() != P->getType())
      return false;
    auto RX = baseOff(X), RP = baseOff(P);
    if (!RX.first || RX.first != RP.first)
      return false;
    return Lo - (RP.second - RX.second) >= (Le ? 0 : 1);
  }
  bool edgeLt(BasicBlock *Dom, BasicBlock *To, Value *P, Value *E, bool Le,
              bool Exact) {
    auto *Br = dyn_cast<CondBrInst>(Dom->getTerminator());
    if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
      return false;
    for (bool T : {true, false}) {
      BasicBlock *S = Br->getSuccessor(T ? 0 : 1);
      if ((Exact ? S == To : DT.dominates(BasicBlockEdge(Dom, S), To)) &&
          condLt(Br->getCondition(), T, P, E, Le))
        return true;
    }
    return false;
  }
  // A phi P (not Le-only: every incoming value <u E on its edge, D < 2):
  // every value P takes is < E.
  bool ltAt(Value *P, Value *E, Instruction *Ctx, bool Le = false,
            unsigned D = 0) {
    if (!Ctx)
      return false;
    if (CtxEdge.first == Ctx &&
        edgeLt(Ctx->getParent(), const_cast<BasicBlock *>(CtxEdge.second), P,
               E, Le, true))
      return true;
    BasicBlock *To = Ctx->getParent();
    DomTreeNode *N = DT.getNode(To);
    for (unsigned K = 0; N && N->getIDom() && K < 32; ++K, N = N->getIDom())
      if (edgeLt(N->getIDom()->getBlock(), To, P, E, Le, false))
        return true;
    auto *PN = dyn_cast<PHINode>(P);
    auto *EI = dyn_cast<Instruction>(E);
    if (!PN || D >= 2 || (EI && !DT.dominates(EI, PN->getParent())))
      return false;
    return all_of(PN->blocks(), [&](BasicBlock *In) {
      Value *V = PN->getIncomingValueForBlock(In)->stripPointerCasts();
      if (V == PN)
        return true;
      auto Saved = CtxEdge;
      CtxEdge = {In->getTerminator(), PN->getParent()};
      bool R = ltAt(V, E, In->getTerminator(), Le, D + 1);
      CtxEdge = Saved;
      return R;
    });
  }
  // [LLM-generated] RC-42: more end pairs (true only when proven; a false
  // leaves the other rules to try):
  // - one side a phi, the other one value available on every edge: the
  //   pair on each edge; a loop phi is assumed for the values it took
  //   before (an inductive proof: an incoming value may use it);
  // - one side a select, the other one value: the pair on both arms;
  // - p + esz where p < e (or p + esz <= e) at Ctx: (p, e) a pair leaves
  //   (p + esz, e);
  // - the result of a direct call of F with e passed as F's argument q,
  //   (F, q, esz') a return contract with esz' a multiple of esz.
  // These recurse without spending D (each step strips a phi, a select or
  // a gep; phis are entered once per chain); a step budget per query.
  // [LLM-generated] RC-44: V = b + k with k >= 0 and no address wrap (nuw,
  // or inbounds/nusw with a known non-negative index; Const: a constant k
  // too) and k a multiple of Esz bytes: b, else null.
  Value *advBase(Value *V, uint64_t Esz, bool Const) {
    auto *GP = dyn_cast<GEPOperator>(V);
    if (!GP || GP->getNumIndices() != 1)
      return nullptr;
    Value *Idx = GP->getOperand(1);
    TypeSize TS = DL.getTypeAllocSize(GP->getSourceElementType());
    uint64_t Sz = TS.isScalable() ? 0 : TS.getFixedValue();
    if (!Sz || Sz >= (1u << 20) || (!Const && isa<Constant>(Idx)))
      return nullptr;
    KnownBits KB = computeKnownBits(Idx, DL);
    if (!(GP->hasNoUnsignedWrap() ||
          (GP->hasNoUnsignedSignedWrap() && KB.isNonNegative())) ||
        (Sz << std::min(KB.countMinTrailingZeros(), 20u)) % Esz)
      return nullptr;
    return GP->getPointerOperand()->stripPointerCasts();
  }
  unsigned PairSteps = 0;
  bool endPairRules(Value *P, Value *E, uint64_t Esz, Instruction *Ctx,
                    unsigned D) {
    if (PairNest >= 24)
      return false;
    if (!PairNest)
      PairSteps = 0;
    if (++PairSteps > 4000)
      return false;
    NestGuard NG(PairNest);
    auto Avail = [&](Value *V, BasicBlock *BB) {
      auto *I = dyn_cast<Instruction>(V);
      return !I || DT.dominates(I, BB);
    };
    auto *PP = dyn_cast<PHINode>(P), *PE = dyn_cast<PHINode>(E);
    if (PP && !PE && Avail(E, PP->getParent())) {
      if (PhiAssumed.count({PP, E})) {
        pnote("phi-end-pair-assumed");
        return true;
      }
      PhiAssumed.insert({PP, E});
      bool Ok = all_of(PP->blocks(), [&](BasicBlock *In) {
        auto Saved = CtxEdge;
        CtxEdge = {In->getTerminator(), PP->getParent()};
        bool R = endPairAt(PP->getIncomingValueForBlock(In), E, Esz,
                         In->getTerminator(), D);
        CtxEdge = Saved;
        return R;
      });
      PhiAssumed.erase({PP, E});
      if (Ok) {
        pnote("phi-end-pair");
        return true;
      }
    }
    if (PE && !PP && Avail(P, PE->getParent()) &&
        all_of(PE->blocks(), [&](BasicBlock *In) {
          return endPairAt(P, PE->getIncomingValueForBlock(In), Esz,
                           In->getTerminator(), D);
        })) {
      pnote("phi-end-pair");
      return true;
    }
    auto *SP = dyn_cast<SelectInst>(P), *SE2 = dyn_cast<SelectInst>(E);
    if (SP && !SE2 && endPairAt(SP->getTrueValue(), E, Esz, Ctx, D) &&
        endPairAt(SP->getFalseValue(), E, Esz, Ctx, D))
      return true;
    if (SE2 && !SP && endPairAt(P, SE2->getTrueValue(), Esz, Ctx, D) &&
        endPairAt(P, SE2->getFalseValue(), Esz, Ctx, D))
      return true;
    if (auto *GP = dyn_cast<GEPOperator>(P)) {
      APInt Off(DL.getIndexTypeSizeInBits(GP->getType()), 0);
      Value *B = GP->getPointerOperand()->stripPointerCasts();
      // (or p + esz <= e itself); p + k: p + k - esz < e or p + k <= e
      bool Lt = false;
      if (GP->accumulateConstantOffset(DL, Off) && Off.isStrictlyPositive() &&
          Off.ule(1u << 20) && Off.getZExtValue() % Esz == 0) {
        if (ltAt(P, E, Ctx, true))
          Lt = true;
        else if (Off == Esz)
          Lt = ltAt(B, E, Ctx);
        else {
          // base + (k - esz), compared as a gep of the same base
          for (User *U : B->users())
            if (auto *G2 = dyn_cast<GEPOperator>(U); G2 && !Lt &&
                G2->getType() == P->getType()) {
              APInt O2(Off.getBitWidth(), 0);
              if (G2->getPointerOperand()->stripPointerCasts() == B &&
                  G2->accumulateConstantOffset(DL, O2) && O2 == Off - Esz)
                Lt = ltAt(G2, E, Ctx);
            }
        }
      }
      if (Lt && endPairAt(B, E, Esz, Ctx, D)) {
        pnote("advanced-end-pair");
        return true;
      }
    }
    // [LLM-generated] RC-44 (-cheri-contract-spec): advances checked at
    // the end. (a) p = b + k, k >= 0 not constant (the converters' frm_nxt
    // += phi(1, 2, 3, 4)); (b) p a phi of such advances (or of values
    // paired themselves), e.g. a loop's next cursor; with p <= e at Ctx and
    // each b end-paired with e: b <= p <= e, p - b a multiple of esz.
    if (CurSpec) {
      if (Value *B = advBase(P, Esz, false);
          B && ltAt(P, E, Ctx, true) && endPairAt(B, E, Esz, Ctx, D)) {
        pnote("advanced-end-pair-var");
        return true;
      }
      if (PP && !PE && Avail(E, PP->getParent()) && !PhiAssumed.count({PP, E}) &&
          ltAt(PP, E, Ctx, true)) {
        PhiAssumed.insert({PP, E});
        bool Ok = all_of(PP->blocks(), [&](BasicBlock *In) {
          Value *V = PP->getIncomingValueForBlock(In)->stripPointerCasts();
          Instruction *T = In->getTerminator();
          auto Saved = CtxEdge;
          CtxEdge = {T, PP->getParent()};
          Value *B = advBase(V, Esz, true);
          bool R = (B && endPairAt(B, E, Esz, T, D)) || endPairAt(V, E, Esz, T, D);
          CtxEdge = Saved;
          return R;
        });
        PhiAssumed.erase({PP, E});
        if (Ok) {
          pnote("phi-advanced-end-pair");
          return true;
        }
      }
    }
    if (auto *L = dyn_cast<LoadInst>(P); L && ContractModRef && L->isSimple() &&
                                         slotLoadPair(L, E, Esz, D))
      return true;
    if (auto *CB = dyn_cast<CallBase>(P); CB && CurContracts) {
      Function *Cal = CB->getCalledFunction();
      // RC-52: another copy of Cal need not keep the contract
      if (Cal && xbody(Cal) && !CurContracts->RetEnd.empty())
        for (unsigned Q = 0; Q < CB->arg_size(); ++Q)
          if (CB->getArgOperand(Q)->stripPointerCasts() == E)
            for (auto It = CurContracts->RetEnd.lower_bound({Cal, Q, 0});
                 It != CurContracts->RetEnd.end() &&
                 std::get<0>(*It) == Cal && std::get<1>(*It) == Q;
                 ++It)
              if (std::get<2>(*It) % Esz == 0) {
                pnote("ret-end-pair");
                return true;
              }
    }
    return false;
  }
  // [LLM-generated] RC-42 mod/ref (-cheri-contract-modref): a pointer kept
  // in a memory slot S (an out-parameter or a local) as an end pair with E:
  // - after a direct call of F with S passed as F's out-parameter s and E as
  //   F's argument q, no write in between (alias analysis; while proving,
  //   the points-to sets too), (F, s, q, esz') a slot contract;
  // - in F: E is one value per activation (an argument, a constant or an
  //   entry-block value), the load cannot read the slot's value at entry,
  //   and every write in F that may change the slot is a store to S of a
  //   value paired with E, where loads of the slot are assumed paired while
  //   the stores are checked (an induction over the stores; the slot is
  //   written by nothing else: callees are writes in F). The slot contract
  //   (F, s, q, esz) records that last part (and no return reading the
  //   entry value) once proven, for use after proving.
  MemoryAccess *accessBefore(Instruction *I) {
    MemorySSA &MS = mssa();
    BasicBlock *BB = I->getParent();
    for (auto It = I->getIterator(); It != BB->begin();) {
      --It;
      if (auto *A = MS.getMemoryAccess(&*It))
        return isa<MemoryUse>(A) ? cast<MemoryUse>(A)->getDefiningAccess() : A;
    }
    for (;;) {
      if (auto *Ph = MS.getMemoryAccess(BB))
        return Ph;
      auto *N = DT.getNode(BB) ? DT.getNode(BB)->getIDom() : nullptr;
      if (!N)
        return MS.getLiveOnEntryDef();
      BB = N->getBlock();
      if (auto *Ds = MS.getBlockDefs(BB))
        return const_cast<MemoryAccess *>(&*Ds->rbegin());
    }
  }
  static bool slotStore(Instruction *I, Value *S, Type *Ty) {
    auto *St = dyn_cast<StoreInst>(I);
    return St && St->isSimple() && St->getPointerOperand()->stripPointerCasts() == S &&
           St->getValueOperand()->getType() == Ty;
  }
  // false when a path from F's entry reaches From without a store to S
  bool noInitialRead(MemoryAccess *From, Value *S, Type *Ty) {
    MemorySSA &MS = mssa();
    SmallVector<MemoryAccess *, 16> WL{From};
    SmallPtrSet<MemoryAccess *, 32> Seen;
    while (!WL.empty()) {
      MemoryAccess *A = WL.pop_back_val();
      if (!Seen.insert(A).second)
        continue;
      if (Seen.size() > 4096 || MS.isLiveOnEntryDef(A))
        return false;
      if (auto *Ph = dyn_cast<MemoryPhi>(A)) {
        for (Value *In : Ph->incoming_values())
          WL.push_back(cast<MemoryAccess>(In));
        continue;
      }
      auto *D = cast<MemoryDef>(A);
      if (!slotStore(D->getMemoryInst(), S, Ty))
        WL.push_back(D->getDefiningAccess());
    }
    return true;
  }
  bool slotInvariant(Value *S, Type *Ty, Value *E, uint64_t Esz, unsigned D) {
    if (PhiAssumed.count({S, E})) {
      pnote("slot-end-pair-assumed");
      return true;
    }
    // [LLM-generated] RC-44: a slot annotation (assumed; checked apart)
    if (CurSpec && isa<Argument>(S) && isa<Argument>(E) &&
        CurSpec->Checking != S &&
        CurSpec->slotAssumed(&F, cast<Argument>(S)->getArgNo(),
                             cast<Argument>(E)->getArgNo(), Esz)) {
      pnote("spec-slot");
      return true;
    }
    // after proving: F's own slot contract (proven with the points-to sets,
    // which alias analysis alone may not match)
    if (!ProvingContracts && CurContracts && isa<Argument>(S) && isa<Argument>(E)) {
      unsigned Si = cast<Argument>(S)->getArgNo(), Qi = cast<Argument>(E)->getArgNo();
      for (auto It = CurContracts->SlotEnd.lower_bound({&F, Si, Qi, 0});
           It != CurContracts->SlotEnd.end() && std::get<0>(*It) == &F &&
           std::get<1>(*It) == Si && std::get<2>(*It) == Qi;
           ++It)
        if (std::get<3>(*It) % Esz == 0) {
          pnote("slot-contract");
          return true;
        }
    }
    auto *EI = dyn_cast<Instruction>(E);
    if (!(isa<Argument>(E) || isa<Constant>(E) ||
          (EI && EI->getParent() == &F.getEntryBlock())))
      return false;
    if (++PairSteps > 4000)
      return false;
    uint64_t Sz = DL.getTypeStoreSize(Ty).getFixedValue();
    MemoryLocation Loc(S, LocationSize::precise(Sz));
    PhiAssumed.insert({S, E});
    bool Ok = true;
    for (Instruction &I : instructions(F)) {
      if (!I.mayWriteToMemory())
        continue;
      if (slotStore(&I, S, Ty)) {
        auto *St = cast<StoreInst>(&I);
        if (!endPairAt(St->getValueOperand(), E, Esz, St, D)) {
          Ok = false;
          break;
        }
        continue;
      }
      if (!isModSet(AA.getModRefInfo(&I, Loc)))
        continue;
      if (ProvingContracts && ModSkip && (*ModSkip)(&I, S, Sz))
        continue;
      Ok = false;
      break;
    }
    PhiAssumed.erase({S, E});
    if (Ok)
      pnote("slot-end-pair");
    return Ok;
  }
  bool slotLoadPair(LoadInst *L, Value *E, uint64_t Esz, unsigned D) {
    Value *S = L->getPointerOperand()->stripPointerCasts();
    if (!isa<Argument>(S) && !isa<AllocaInst>(S))
      return false;
    if (CurContracts && !CurContracts->SlotEnd.empty()) {
      MemoryAccess *C = mssa().getWalker()->getClobberingMemoryAccess(L);
      for (unsigned K = 0; K < 32; ++K) {
        auto *MD = dyn_cast_or_null<MemoryDef>(C);
        Instruction *I = MD ? MD->getMemoryInst() : nullptr;
        if (!I)
          break;
        if (auto *CB = dyn_cast<CallBase>(I))
          if (Function *Cal = CB->getCalledFunction(); Cal && xbody(Cal)) // RC-52
            for (auto It = CurContracts->SlotEnd.lower_bound({Cal, 0, 0, 0});
                 It != CurContracts->SlotEnd.end() && std::get<0>(*It) == Cal; ++It) {
              auto [Fn, Si, Qi, Ez] = *It;
              if (Si < CB->arg_size() && Qi < CB->arg_size() &&
                  CB->getArgOperand(Si)->stripPointerCasts() == S &&
                  CB->getArgOperand(Qi)->stripPointerCasts() == E && Ez % Esz == 0) {
                pnote("after-call-slot-end-pair");
                return true;
              }
            }
        uint64_t Sz = DL.getTypeStoreSize(L->getType()).getFixedValue();
        if (!(ProvingContracts && ModSkip && (*ModSkip)(I, S, Sz)))
          break;
        C = mssa().getWalker()->getClobberingMemoryAccess(MD->getDefiningAccess(),
                                                          MemoryLocation::get(L));
      }
    }
    MemoryAccess *A = mssa().getMemoryAccess(L);
    if (!A || !noInitialRead(cast<MemoryUse>(A)->getDefiningAccess(), S, L->getType()))
      return false;
    return slotInvariant(S, L->getType(), E, Esz, D);
  }
  // [LLM-generated] RC-42 mod/ref: (F, s, q, esz) holds at every return
  bool slotReturnPair(unsigned Si, unsigned Qi, uint64_t Esz) {
    Value *S = F.getArg(Si);
    Type *Ty = nullptr;
    for (User *U : S->users())
      if (auto *St = dyn_cast<StoreInst>(U); St && St->getPointerOperand() == S)
        Ty = St->getValueOperand()->getType();
    if (!Ty || Ty != F.getArg(Qi)->getType())
      return false;
    for (BasicBlock &BB : F)
      if (isa<ReturnInst>(BB.getTerminator()) &&
          !noInitialRead(accessBefore(BB.getTerminator()), S, Ty))
        return false;
    PairSteps = 0;
    return slotInvariant(S, Ty, F.getArg(Qi), Esz, 0);
  }
  // [LLM-generated] RC-45: the slot's stored type (stores of S), or null
  Type *slotType(Value *S) {
    Type *Ty = nullptr;
    for (User *U : S->users())
      if (auto *St = dyn_cast<StoreInst>(U); St && St->getPointerOperand() == S)
        Ty = St->getValueOperand()->getType();
    return Ty;
  }
  // [LLM-generated] RC-45: why store checks cannot enforce the slot
  // (Si, Qi), or null: the slot holds capabilities of E's type, every
  // return follows a store to it, and every other write leaves it alone, is
  // a store of the slot's type through a pointer that may alias it (Alias:
  // checked when the addresses are equal), or is shadowed: a store to the
  // slot follows it on every path to a return or a load of the slot.
  std::string SlotRtWhy;
  // a path from From back to a write in Bad (or, AtEntry, to F's entry)
  // with no store to S
  bool slotReaches(MemoryAccess *From, Value *S, Type *Ty,
                   const SmallPtrSetImpl<Instruction *> &Bad, bool AtEntry) {
    MemorySSA &MS = mssa();
    SmallVector<MemoryAccess *, 16> WL{From};
    SmallPtrSet<MemoryAccess *, 32> Seen;
    while (!WL.empty()) {
      MemoryAccess *A = WL.pop_back_val();
      if (!Seen.insert(A).second)
        continue;
      if (Seen.size() > 4096)
        return true;
      if (MS.isLiveOnEntryDef(A)) {
        if (AtEntry)
          return true;
        continue;
      }
      if (auto *Ph = dyn_cast<MemoryPhi>(A)) {
        for (Value *In : Ph->incoming_values())
          WL.push_back(cast<MemoryAccess>(In));
        continue;
      }
      Instruction *I = cast<MemoryDef>(A)->getMemoryInst();
      if (Bad.count(I))
        return true;
      if (!slotStore(I, S, Ty))
        WL.push_back(cast<MemoryDef>(A)->getDefiningAccess());
    }
    return false;
  }
  const char *slotRtWhy(unsigned Si, unsigned Qi,
                        SmallVectorImpl<StoreInst *> &Alias) {
    Value *S = F.getArg(Si);
    Type *Ty = slotType(S);
    if (!Ty || Ty != F.getArg(Qi)->getType() || !specRtPtr(F.getArg(Qi), DL))
      return "no capability store";
    for (BasicBlock &BB : F)
      if (isa<ReturnInst>(BB.getTerminator()) &&
          !noInitialRead(accessBefore(BB.getTerminator()), S, Ty))
        return "a return may leave it unwritten";
    uint64_t Sz = DL.getTypeStoreSize(Ty).getFixedValue();
    MemoryLocation Loc(S, LocationSize::precise(Sz));
    SmallPtrSet<Instruction *, 8> Other;
    for (Instruction &I : instructions(F)) {
      if (!I.mayWriteToMemory() || slotStore(&I, S, Ty) ||
          !isModSet(AA.getModRefInfo(&I, Loc)))
        continue;
      if (ProvingContracts && ModSkip && (*ModSkip)(&I, S, Sz))
        continue;
      if (auto *St = dyn_cast<StoreInst>(&I);
          St && St->isSimple() && St->getValueOperand()->getType() == Ty &&
          specRtPtr(St->getPointerOperand(), DL)) {
        Alias.push_back(St);
        continue;
      }
      Other.insert(&I);
    }
    if (Other.empty())
      return nullptr;
    // the other writes must be shadowed
    for (Instruction &I : instructions(F)) {
      MemoryAccess *From = nullptr;
      if (auto *L = dyn_cast<LoadInst>(&I);
          L && L->getPointerOperand()->stripPointerCasts() == S) {
        if (auto *A = mssa().getMemoryAccess(L))
          From = cast<MemoryUse>(A)->getDefiningAccess();
      } else if (isa<ReturnInst>(&I))
        From = accessBefore(&I);
      if (!From || !slotReaches(From, S, Ty, Other, false))
        continue;
      Instruction *W = *Other.begin();
      for (Instruction *O : Other)
        if (slotReaches(From, S, Ty, SmallPtrSet<Instruction *, 1>{O}, false)) {
          W = O;
          break;
        }
      SlotRtWhy = "another write may change it: " + locOf(W);
      if (auto *CB = dyn_cast<CallBase>(W))
        SlotRtWhy += CB->getCalledFunction()
                         ? " (call " + CB->getCalledFunction()->getName().str() + ")"
                         : " (indirect call)";
      SlotRtWhy += isa<ReturnInst>(&I) ? ", then a return" : ", then a load";
      return SlotRtWhy.c_str();
    }
    return nullptr;
  }
  // [LLM-generated] RC-45: the stores to the slot (Si, Qi) whose value is
  // not proven end-paired with Qi (by induction: the slot's reloads hold
  // the pair, every store being proven or checked). False: no slot type.
  // [LLM-generated] RC-49: St stores begin + (X - begin) (a one-byte GEP by
  // cap.diff(X, begin)): its address is X's, and X is proven end-paired with
  // Qi (after a callee's slot of the same end, say), the slot's own stores
  // assumed as in slotUnproven. Then only X >= begin is left to check.
  bool slotEndVia(unsigned Si, unsigned Qi, uint64_t Esz, StoreInst *St) {
    Value *S = F.getArg(Si), *E = F.getArg(Qi);
    auto *G = dyn_cast<GetElementPtrInst>(St->getValueOperand());
    if (!G || G->getNumIndices() != 1 ||
        DL.getTypeAllocSize(G->getSourceElementType()) != 1)
      return false;
    auto *D = dyn_cast<IntrinsicInst>(G->getOperand(1));
    if (!D || D->getIntrinsicID() != Intrinsic::cheri_cap_diff ||
        D->getArgOperand(1) != G->getPointerOperand())
      return false;
    PhiAssumed.insert({S, E});
    PairSteps = 0;
    bool Ok = endPairAt(D->getArgOperand(0), E, Esz, St, 0);
    PhiAssumed.erase({S, E});
    return Ok;
  }
  bool slotUnproven(unsigned Si, unsigned Qi, uint64_t Esz,
                    SmallVectorImpl<StoreInst *> &Out) {
    Value *S = F.getArg(Si), *E = F.getArg(Qi);
    Type *Ty = slotType(S);
    if (!Ty || Ty != E->getType())
      return false;
    PhiAssumed.insert({S, E});
    for (Instruction &I : instructions(F))
      if (slotStore(&I, S, Ty)) {
        auto *St = cast<StoreInst>(&I);
        PairSteps = 0;
        if (!endPairAt(St->getValueOperand(), E, Esz, St, 0))
          Out.push_back(St);
      }
    PhiAssumed.erase({S, E});
    return true;
  }
  // [LLM-generated] RC-55: V = cap.diff(A, B) with A a GEP of B itself
  // (after pointer casts): the byte offset of that GEP. One i8 index (any
  // flags: address arithmetic is modular and so is the difference, so the
  // value is exact; no wrap condition), or all-constant indices. The offset
  // may itself be such a difference (nested copies), folded up to 4 deep.
  // nullptr: not of that form. See -cheri-contract-fold-capdiff.
  Value *foldCapDiff(Value *V, unsigned D = 0) {
    if (!ContractFoldCapDiff || D > 4)
      return nullptr;
    auto *II = dyn_cast<IntrinsicInst>(V);
    if (!II || II->getIntrinsicID() != Intrinsic::cheri_cap_diff ||
        !II->getType()->isIntegerTy(64))
      return nullptr;
    auto *G = dyn_cast<GEPOperator>(II->getArgOperand(0)->stripPointerCasts());
    Value *B = II->getArgOperand(1)->stripPointerCasts();
    if (!G || G->getPointerOperand()->stripPointerCasts() != B ||
        DL.getIndexTypeSizeInBits(G->getType()) != 64)
      return nullptr;
    APInt Off(64, 0);
    if (G->accumulateConstantOffset(DL, Off))
      return ConstantInt::get(II->getType(), Off);
    if (G->getNumIndices() != 1 || !G->getSourceElementType()->isIntegerTy(8) ||
        !G->getOperand(1)->getType()->isIntegerTy(64))
      return nullptr;
    Value *K = G->getOperand(1);
    if (Value *K2 = foldCapDiff(K, D + 1))
      K = K2;
    pnote("capdiff-fold");
    return K;
  }
  // P <= E, E - P a multiple of Esz, [P, E) in P's object, proven at Ctx.
  bool endPairAt(Value *P, Value *E, uint64_t Esz, Instruction *Ctx,
                 unsigned D = 0) {
    P = P->stripPointerCasts();
    E = E->stripPointerCasts();
    if (P == E) {
      pnote("empty-range");
      return true;
    }
    if (endContract(P, E, Esz))
      return true;
    if (ContractParamPairs && endPairRules(P, E, Esz, Ctx, D))
      return true;
    if (D > 3)
      return false;
    // Reloads of the stored pair (visible stores, no clobber between).
    auto *LP = dyn_cast<LoadInst>(P), *LE = dyn_cast<LoadInst>(E);
    if (LP || LE) {
      Value *P2 = P, *E2 = E;
      if (LP)
        if (StoreInst *St = forwardingStore(LP))
          P2 = St->getValueOperand();
      if (LE)
        if (StoreInst *St = forwardingStore(LE))
          E2 = St->getValueOperand();
      if (P2 != P || E2 != E) {
        pnote("reload->stored-values");
        return endPairAt(P2, E2, Esz, Ctx, D + 1);
      }
    }
    // Pairwise phis / selects.
    auto *PP = dyn_cast<PHINode>(P), *PE = dyn_cast<PHINode>(E);
    if (PP && PE && PP->getParent() == PE->getParent()) {
      for (BasicBlock *In : PP->blocks())
        if (!endPairAt(PP->getIncomingValueForBlock(In),
                       PE->getIncomingValueForBlock(In), Esz,
                       In->getTerminator(), D + 1))
          return false;
      return true;
    }
    auto *SP = dyn_cast<SelectInst>(P), *SE2 = dyn_cast<SelectInst>(E);
    if (SP && SE2 && SP->getCondition() == SE2->getCondition())
      return endPairAt(SP->getTrueValue(), SE2->getTrueValue(), Esz, Ctx, D + 1) &&
             endPairAt(SP->getFalseValue(), SE2->getFalseValue(), Esz, Ctx, D + 1);
    auto *G = dyn_cast<GEPOperator>(E);
    if (!G || G->getPointerOperand()->stripPointerCasts() != P)
      return false;
    Type *IT = DL.getIndexType(G->getType());
    APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
    if (G->accumulateConstantOffset(DL, Off)) {
      if (Off.isNegative() || Off.getZExtValue() % Esz)
        return false;
      return countPairAt(P, ConstantInt::get(IT, Off), 1, Ctx);
    }
    if (G->getNumIndices() != 1)
      return false;
    uint64_t Sz =
        DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
    Value *Idx = G->getOperand(1);
    if (Sz == 1)
      if (Value *K = foldCapDiff(Idx)) // RC-55
        Idx = K;
    if (Sz && Sz % Esz == 0)
      return countPairAt(P, Idx, Sz, Ctx);
    if (Sz == 1 && isPowerOf2_64(Esz) &&
        SE.getMinTrailingZeros(SE.getSCEV(Idx)) >= Log2_64(Esz))
      return countPairAt(P, Idx, 1, Ctx);
    if (Sz == 1 && diffMultiple(Idx, Esz, Ctx, D))
      return countPairAt(P, Idx, 1, Ctx);
    return false;
  }
  // [LLM-generated] RC-55: N = cap.diff(X, Y) with (Y, X) a proven end pair
  // of element size Esz (so X - Y is a multiple of Esz, and >= 0). See
  // -cheri-contract-diff-multiple. Only the divisibility is used here; the
  // caller still proves [P, P + N) in P's object.
  bool diffMultiple(Value *N, uint64_t Esz, Instruction *Ctx, unsigned D) {
    if (!ContractDiffMultiple || Esz <= 1 || D > 3)
      return false;
    auto *II = dyn_cast<IntrinsicInst>(N);
    if (!II || II->getIntrinsicID() != Intrinsic::cheri_cap_diff)
      return false;
    if (!endPairAt(II->getArgOperand(1), II->getArgOperand(0), Esz, Ctx, D + 1))
      return false;
    pnote("diff-of-pair-multiple");
    return true;
  }

  // ---- the compare --------------------------------------------------------
  // [LLM-generated] Round 6: X >= 0 (signed) by structure: non-negative
  // constants, sext/zext of a non-negative value, add/mul/addrec with a
  // no-wrap flag over non-negative operands, phis whose incoming values are
  // all non-negative (bounded depth), else value tracking.
  bool provedNN(const SCEV *X, SmallPtrSetImpl<const Value *> &Seen,
                unsigned Depth) {
    if (SE.isKnownNonNegative(X))
      return true;
    if (Depth > 6)
      return false;
    if (isa<SCEVSignExtendExpr>(X) || isa<SCEVZeroExtendExpr>(X))
      return provedNN(cast<SCEVCastExpr>(X)->getOperand(0), Seen, Depth + 1);
    if (auto *N = dyn_cast<SCEVNAryExpr>(X)) {
      if (!isa<SCEVAddExpr>(N) && !isa<SCEVMulExpr>(N) &&
          !isa<SCEVAddRecExpr>(N) && !isa<SCEVSMaxExpr>(N) &&
          !isa<SCEVUMinExpr>(N) && !isa<SCEVSMinExpr>(N))
        return false;
      if ((isa<SCEVAddExpr>(N) || isa<SCEVMulExpr>(N) ||
           isa<SCEVAddRecExpr>(N)) &&
          !N->hasNoSignedWrap() && !N->hasNoUnsignedWrap())
        return false;
      // Unsigned no-wrap of a sum of non-negatives may still exceed signed
      // max; only nsw keeps the result non-negative.
      if ((isa<SCEVAddExpr>(N) || isa<SCEVMulExpr>(N) ||
           isa<SCEVAddRecExpr>(N)) &&
          !N->hasNoSignedWrap())
        return false;
      for (const SCEV *Op : N->operands())
        if (!provedNN(Op, Seen, Depth + 1))
          return false;
      return true;
    }
    auto *U = dyn_cast<SCEVUnknown>(X);
    if (!U)
      return false;
    Value *V = U->getValue();
    if (!Seen.insert(V).second)
      return true; // cycle: induction on the other incoming values
    if (auto *PN = dyn_cast<PHINode>(V)) {
      for (Value *In : PN->incoming_values())
        if (!In->getType()->isIntegerTy() ||
            !provedNN(SE.getSCEV(In), Seen, Depth + 1))
          return false;
      return true;
    }
    if (auto *T = dyn_cast<TruncInst>(V)) {
      // trunc of a value known to fit below the narrow signed max.
      const SCEV *W = SE.getSCEV(T->getOperand(0));
      unsigned NB = T->getType()->getIntegerBitWidth();
      if (SE.getUnsignedRangeMax(W).ult(APInt::getOneBitSet(
              W->getType()->getIntegerBitWidth(), NB - 1)))
        return true;
      return false;
    }
    return isKnownNonNegative(V, SimplifyQuery(DL, &DT, nullptr, nullptr));
  }

  // [LLM-generated] Round 9: X >= 0 from a dominating branch at Ctx (any
  // condition that implies X >= 0 on the edge taken, e.g. x >= 0, x < n
  // unsigned with n >= 0, or a sibling and-ed condition).
  // [LLM-generated] Round 9: X > 0 at Ctx: no-wrap scaling of a value that a
  // dominating branch proves positive.
  // [LLM-generated] Round 13: X != 0 at Ctx: a constant, a no-wrap product
  // or shift of a value != 0 (nuw: a dropped bit would be poison), an
  // extension, or a dominating test.
  bool nzByGuard(Value *X, Instruction *Ctx, unsigned Depth = 0) {
    if (auto *C = dyn_cast<ConstantInt>(X))
      return !C->isZero();
    if (Depth < 4) {
      Value *Y;
      const APInt *K;
      if (match(X, m_ZExt(m_Value(Y))) || match(X, m_SExt(m_Value(Y))) ||
          match(X, m_NUWShl(m_Value(Y), m_APInt(K))) ||
          (match(X, m_NUWMul(m_Value(Y), m_APInt(K))) && !K->isZero()))
        if (nzByGuard(Y, Ctx, Depth + 1))
          return true;
    }
    return guardImplies(X, ICmpInst::ICMP_NE, Constant::getNullValue(X->getType()), Ctx) ||
           posByGuard(X, Ctx);
  }
  // [LLM-generated] Round 13: S = gep P, cap.diff(E, Q) with Q = P + c (byte
  // GEPs): S's address is E - c, so E - S = c. Semantics of the intrinsic
  // (address difference) and of GEP only.
  std::optional<int64_t> capRebaseDiff(Value *E, Value *S) {
    auto *G = dyn_cast<GEPOperator>(S);
    if (!G || G->getNumIndices() != 1 || !G->getSourceElementType()->isIntegerTy(8))
      return std::nullopt;
    auto *II = dyn_cast<IntrinsicInst>(G->getOperand(1));
    if (!II || II->getIntrinsicID() != Intrinsic::cheri_cap_diff || II->getArgOperand(0) != E)
      return std::nullopt;
    Value *P = G->getPointerOperand();
    APInt Off(DL.getIndexTypeSizeInBits(P->getType()), 0);
    const Value *Q = II->getArgOperand(1)->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/true);
    if (Q != P || Off.getSignificantBits() > 32)
      return std::nullopt;
    return Off.getSExtValue();
  }

  bool posByGuard(Value *X, Instruction *Ctx, unsigned Depth = 0) {
    if (auto *C = dyn_cast<ConstantInt>(X))
      return C->getValue().isStrictlyPositive();
    if (Depth < 4) {
      Value *Y;
      const APInt *K;
      if (match(X, m_SExt(m_Value(Y))) || match(X, m_ZExt(m_Value(Y))) ||
          match(X, m_NSWShl(m_Value(Y), m_APInt(K))) ||
          (match(X, m_NSWMul(m_Value(Y), m_APInt(K))) &&
           K->isStrictlyPositive()))
        if (posByGuard(Y, Ctx, Depth + 1))
          return true;
    }
    return guardImplies(X, ICmpInst::ICMP_SGT,
                        Constant::getNullValue(X->getType()), Ctx);
  }

  bool guardImplies(Value *X, CmpInst::Predicate Pred, Constant *Z,
                    Instruction *Ctx) {
    if (!Ctx || !Ctx->getParent())
      return false;
    DomTreeNode *N = DT.getNode(Ctx->getParent());
    for (unsigned K = 0; N && N->getIDom() && K < 32; ++K, N = N->getIDom()) {
      BasicBlock *Dom = N->getIDom()->getBlock();
      auto *Br = dyn_cast<CondBrInst>(Dom->getTerminator());
      if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
        continue;
      for (bool T : {true, false}) {
        BasicBlockEdge E(Dom, Br->getSuccessor(T ? 0 : 1));
        if (!DT.dominates(E, Ctx->getParent()))
          continue;
        std::optional<bool> R =
            isImpliedCondition(Br->getCondition(), Pred, X, Z, DL, T);
        if (R && *R)
          return true;
      }
    }
    return false;
  }

  bool nnByGuard(Value *X, Instruction *Ctx) {
    if (!Ctx || !Ctx->getParent())
      return false;
    Constant *Z = Constant::getNullValue(X->getType());
    DomTreeNode *N = DT.getNode(Ctx->getParent());
    for (unsigned K = 0; N && N->getIDom() && K < 32; ++K, N = N->getIDom()) {
      BasicBlock *Dom = N->getIDom()->getBlock();
      auto *Br = dyn_cast<CondBrInst>(Dom->getTerminator());
      if (!Br)
        continue;
      for (bool T : {true, false}) {
        BasicBlockEdge E(Dom, Br->getSuccessor(T ? 0 : 1));
        if (Br->getSuccessor(0) == Br->getSuccessor(1) ||
            !DT.dominates(E, Ctx->getParent()))
          continue;
        std::optional<bool> R = isImpliedCondition(
            Br->getCondition(), ICmpInst::ICMP_SGE, X, Z, DL, T);
        if (R && *R)
          return true;
        // x <u n with n proved >= 0 (one level).
        Value *A, *B;
        CmpPredicate P;
        if (match(Br->getCondition(), m_ICmp(P, m_Value(A), m_Value(B)))) {
          if (!T)
            P = CmpInst::getInversePredicate(P);
          if (A != X && B == X) {
            std::swap(A, B);
            P = CmpInst::getSwappedPredicate(P);
          }
          if (A == X && (P == ICmpInst::ICMP_ULT || P == ICmpInst::ICMP_ULE) &&
              B->getType() == X->getType() &&
              isKnownNonNegative(B, SimplifyQuery(DL, &DT, nullptr, Br)))
            return true;
        }
      }
    }
    return false;
  }

  // [LLM-generated] Round 9: X >= 0 by IR structure. No-wrap flags are facts
  // (a wrapping operation yields poison). Phi cycles are proved by induction
  // over the non-cyclic incoming values; each incoming value is also tried
  // with the guards dominating its incoming edge.
  bool nnIR(Value *V, Instruction *Ctx, SmallPtrSetImpl<const Value *> &Seen,
            unsigned Depth) {
    if (!V->getType()->isIntegerTy())
      return false;
    if (auto *C = dyn_cast<ConstantInt>(V))
      return !C->isNegative();
    if (isKnownNonNegative(V, SimplifyQuery(DL, &DT, nullptr, Ctx)))
      return true;
    if (Ctx && nnByGuard(V, Ctx))
      return true;
    // [LLM-generated] Round 10: n >= 0 at every call (caller contract).
    if (auto *A = dyn_cast<Argument>(V);
        A && CurContracts && CurContracts->NonNeg.count({&F, A->getArgNo()})) {
      ++S.ContractUsed;
      return true;
    }
    if (Depth > 12 || ++NNBudget > 400)
      return false;
    auto *I = dyn_cast<Instruction>(V);
    if (!I)
      return false;
    // Seen holds the values on the current proof path only: a phi met again
    // on the path closes a cycle (induction hypothesis); any other repeat is
    // re-proved.
    if (Seen.count(V))
      return isa<PHINode>(V);
    Seen.insert(V);
    bool Res = nnOp(I, Seen, Depth);
    Seen.erase(V);
    return Res;
  }
  unsigned NNBudget = 0;

  bool nnOp(Instruction *I, SmallPtrSetImpl<const Value *> &Seen,
            unsigned Depth) {
    auto R = [&](Value *W, Instruction *C2 = nullptr) {
      return nnIR(W, C2 ? C2 : I, Seen, Depth + 1);
    };
    switch (I->getOpcode()) {
    case Instruction::ZExt:
      return true;
    case Instruction::SExt:
      return R(I->getOperand(0));
    case Instruction::Add:
    case Instruction::Mul:
    case Instruction::Shl:
      return I->hasNoSignedWrap() && R(I->getOperand(0)) &&
             (I->getOpcode() == Instruction::Shl || R(I->getOperand(1)));
    case Instruction::LShr: {
      auto *C = dyn_cast<ConstantInt>(I->getOperand(1));
      return (C && !C->isZero()) || R(I->getOperand(0));
    }
    case Instruction::AShr:
    case Instruction::UDiv:
    case Instruction::SRem:
      return R(I->getOperand(0));
    case Instruction::SDiv:
      return R(I->getOperand(0)) && R(I->getOperand(1));
    case Instruction::URem:
    case Instruction::And:
      return R(I->getOperand(0)) || R(I->getOperand(1));
    case Instruction::Or:
    case Instruction::Xor:
      return R(I->getOperand(0)) && R(I->getOperand(1));
    case Instruction::Select:
      return R(I->getOperand(1)) && R(I->getOperand(2));
    case Instruction::PHI: {
      auto *PN = cast<PHINode>(I);
      for (unsigned K = 0, E = PN->getNumIncomingValues(); K < E; ++K)
        if (!R(PN->getIncomingValue(K),
               PN->getIncomingBlock(K)->getTerminator()))
          return false;
      return true;
    }
    case Instruction::Call:
      if (auto *II = dyn_cast<IntrinsicInst>(I))
        switch (II->getIntrinsicID()) {
        case Intrinsic::umin:
          return R(II->getArgOperand(0)) || R(II->getArgOperand(1));
        case Intrinsic::smax:
          return R(II->getArgOperand(0)) || R(II->getArgOperand(1));
        case Intrinsic::smin:
        case Intrinsic::umax:
          return R(II->getArgOperand(0)) && R(II->getArgOperand(1));
        default:
          break;
        }
      return false;
    default:
      return false;
    }
  }

  bool nonNeg(Value *V, Instruction *Ctx) {
    const SCEV *SV = SE.getSCEV(V);
    return SE.isKnownNonNegative(SV) ||
           [&] {
             SmallPtrSet<const Value *, 16> Seen;
             NNBudget = 0;
             return nnIR(V, Ctx, Seen, 0);
           }() ||
           SE.isKnownPredicateAt(ICmpInst::ICMP_SGE, SV,
                                 SE.getZero(SV->getType()), Ctx) ||
           isKnownNonNegative(V, SimplifyQuery(DL, &DT, nullptr, Ctx)) ||
           [&] { // [LLM-generated] round 6: phis, sext/zext, nsw by structure
             SmallPtrSet<const Value *, 16> Seen;
             return provedNN(SV, Seen, 0);
           }();
  }

  // \p Edges: bit 0 the true edge may be the in-range edge, bit 1 the false.
  void orients(ICmpInst *IC, CondBrInst *Br, SmallVectorImpl<Orient> &Os,
               unsigned Edges = 3, Value *Sibling = nullptr) {
    Value *A = IC->getOperand(0), *B = IC->getOperand(1);
    Value *PtrBase = nullptr;
    if (A->getType()->isPointerTy()) {
      // gep(b, i) pred gep(b, n), same element type, single index.
      auto *GA = dyn_cast<GEPOperator>(A), *GB = dyn_cast<GEPOperator>(B);
      if (!GA || !GB || GA->getNumIndices() != 1 || GB->getNumIndices() != 1 ||
          GA->getPointerOperand() != GB->getPointerOperand() ||
          GA->getSourceElementType() != GB->getSourceElementType())
        return;
      PtrBase = GA->getPointerOperand();
      A = GA->getOperand(1);
      B = GB->getOperand(1);
    } else if (!A->getType()->isIntegerTy())
      return;
    if (isa<Constant>(A) && isa<Constant>(B))
      return;
    CmpInst::Predicate P = IC->getPredicate();
    // The in-range edge is either successor; try both readings.
    for (bool TrueEdge : {true, false}) {
      if (!(Edges & (TrueEdge ? 1 : 2)))
        continue;
      CmpInst::Predicate Q = TrueEdge ? P : CmpInst::getInversePredicate(P);
      Orient O;
      O.Sibling = Sibling;
      O.SiblingTrue = TrueEdge;
      O.Ok = Br->getSuccessor(TrueEdge ? 0 : 1);
      O.Fail = Br->getSuccessor(TrueEdge ? 1 : 0);
      O.Signed = ICmpInst::isSigned(Q);
      O.PtrBase = PtrBase;
      O.NeedNonNeg = O.Signed || PtrBase;
      switch (ICmpInst::getUnsignedPredicate(Q)) {
      case ICmpInst::ICMP_ULT: O.V = A, O.Lim = B, O.Strict = true; break;
      case ICmpInst::ICMP_ULE: O.V = A, O.Lim = B, O.Strict = false; break;
      case ICmpInst::ICMP_UGT: O.V = B, O.Lim = A, O.Strict = true; break;
      case ICmpInst::ICMP_UGE: O.V = B, O.Lim = A, O.Strict = false; break;
      default: continue;
      }
      if (isa<Constant>(O.V))
        continue; // the index side must vary
      // i <= K (from i > K / i >= K + 1) is i < K + 1 for a constant K.
      if (auto *K = dyn_cast<ConstantInt>(O.Lim))
        if (!O.Strict && !(O.Signed ? K->isMaxValue(true) : K->isMaxValue(false))) {
          O.Lim = ConstantInt::get(K->getType(), K->getValue() + 1);
          O.Strict = true;
        }
      Os.push_back(O);
    }
  }

  // [LLM-generated] Audit fix: Idx already lies in [0, Lim) from its own
  // width or masking, without using a dominating compare. AccBytes is the
  // access size in bytes from the start of element Idx (typically <= Esz).
  bool idxAlreadyFits(Value *Idx, Value *Lim, bool Strict, uint64_t Esz,
                      uint64_t AccBytes) {
    if (!Idx->getType()->isIntegerTy() || !Lim->getType()->isIntegerTy() || !Esz)
      return false;
    unsigned IB = Idx->getType()->getIntegerBitWidth();
    unsigned LB = Lim->getType()->getIntegerBitWidth();
    if (IB > 64 || LB > 64)
      return false;
    // No DT, no context instruction: ignore dominating compares.
    SimplifyQuery SQ(DL);
    auto rangeOf = [&](Value *V) {
      unsigned VW = V->getType()->getIntegerBitWidth();
      ConstantRange R = computeConstantRangeIncludingKnownBits(V, false, SQ);
      // Walk zext / and / lshr of constants so a typeless full-width zext
      // still sees the source mask or shift (the i64 zext alone is often a
      // full set).
      Value *S = V;
      while (auto *Z = dyn_cast<ZExtInst>(S))
        S = Z->getOperand(0);
      auto tighten = [&](Value *X) {
        ConstantRange RX =
            computeConstantRangeIncludingKnownBits(X, false, SQ);
        unsigned XW = X->getType()->getIntegerBitWidth();
        Value *Y;
        const APInt *C;
        if (match(X, m_And(m_Value(Y), m_APInt(C))) && !C->isMaxValue()) {
          APInt Lo = APInt::getZero(C->getBitWidth());
          RX = RX.intersectWith(ConstantRange(Lo, *C + 1));
        }
        if (match(X, m_LShr(m_Value(Y), m_APInt(C))) && C->ult(XW) &&
            !APInt::getAllOnes(XW).lshr(*C).isMaxValue()) {
          APInt UMax = APInt::getAllOnes(XW).lshr(*C);
          RX = RX.intersectWith(
              ConstantRange(APInt::getZero(XW), UMax + 1));
        }
        if (RX.getBitWidth() < VW)
          R = R.intersectWith(RX.zeroExtend(VW));
        else if (RX.getBitWidth() == VW)
          R = R.intersectWith(RX);
      };
      tighten(S);
      if (S != V)
        tighten(V);
      return R;
    };
    ConstantRange RI = rangeOf(Idx);
    ConstantRange RL = rangeOf(Lim);
    unsigned WB = std::max(std::max(IB, LB), 64u);
    APInt IMax = RI.getUnsignedMax().zext(WB);
    APInt LMin = RL.getUnsignedMin().zext(WB);
    if (!Strict) {
      if (LMin.isMaxValue())
        return false;
      ++LMin;
    }
    if (IMax.uge(LMin))
      return false;
    bool Ov = false;
    APInt IBytes = IMax.umul_ov(APInt(WB, Esz), Ov);
    if (Ov)
      return false;
    IBytes = IBytes.uadd_ov(APInt(WB, AccBytes), Ov);
    if (Ov)
      return false;
    APInt LBytes = LMin.umul_ov(APInt(WB, Esz), Ov);
    if (Ov)
      return false;
    return IBytes.ule(LBytes);
  }

  // [LLM-generated] Audit fix: every incoming of a rotated-loop phi is
  // justified by a compare with the same bound and in-range successor.
  bool allIncomingTested(PHINode *Ph, const Orient *O, BasicBlock *BB) {
    for (unsigned I = 0, N = Ph->getNumIncomingValues(); I != N; ++I) {
      BasicBlock *Pred = Ph->getIncomingBlock(I);
      Value *In = Ph->getIncomingValue(I);
      if (Pred == BB && In == O->Lim)
        continue;
      BasicBlock *TestBB = Pred;
      if (!dyn_cast_or_null<CondBrInst>(TestBB->getTerminator())) {
        if (BasicBlock *P = TestBB->getSinglePredecessor())
          if (TestBB->getFirstNonPHIOrDbg()->isTerminator())
            TestBB = P;
      }
      auto *PBr = dyn_cast<CondBrInst>(TestBB->getTerminator());
      auto *PIC = PBr ? dyn_cast<ICmpInst>(PBr->getCondition()) : nullptr;
      if (!PIC || !PIC->isRelational())
        return false;
      // Same orientation as tryRange (pointer compares too: orients()
      // only handles two GEPs of one base).
      bool Ok = false;
      CmpInst::Predicate P = PIC->getPredicate();
      for (bool TrueEdge : {true, false}) {
        CmpInst::Predicate Q =
            TrueEdge ? P : CmpInst::getInversePredicate(P);
        Value *A = PIC->getOperand(0), *B = PIC->getOperand(1);
        Value *V = nullptr, *Lim = nullptr;
        bool Strict = true, Signed = ICmpInst::isSigned(Q);
        switch (ICmpInst::getUnsignedPredicate(Q)) {
        case ICmpInst::ICMP_ULT: V = A; Lim = B; Strict = true; break;
        case ICmpInst::ICMP_ULE: V = A; Lim = B; Strict = false; break;
        case ICmpInst::ICMP_UGT: V = B; Lim = A; Strict = true; break;
        case ICmpInst::ICMP_UGE: V = B; Lim = A; Strict = false; break;
        default: continue;
        }
        if (Signed != O->Signed || Strict != O->Strict || V != O->V ||
            Lim != In)
          continue;
        BasicBlock *POk = PBr->getSuccessor(TrueEdge ? 0 : 1);
        if (POk == Pred || POk == O->Ok)
          Ok = true;
      }
      if (!Ok)
        return false;
    }
    return true;
  }

  // Access index A is in range when V is: A == V, or V = X + C (no wrap) and
  // A = X + c' with 0 <= c' <= C (strict) / c' < C (V <= lim).
  bool indexInRange(const Orient &O, Value *A, bool &Ovf) {
    const SCEV *SA = SE.getSCEV(A);
    const SCEV *SV = SE.getSCEV(O.V);
    if (!SA->getType()->isIntegerTy() ||
        SV->getType()->getIntegerBitWidth() > SA->getType()->getIntegerBitWidth())
      return false;
    Type *T = SA->getType();
    SmallVector<const SCEV *, 2> Vs = {SE.getNoopOrZeroExtend(SV, T)};
    if (O.NeedNonNeg || O.Signed || nonNeg(O.V, &*O.Ok->getFirstNonPHIOrDbg()))
      Vs.push_back(SE.getNoopOrSignExtend(SV, T));
    for (const SCEV *SVe : Vs) {
      if (O.Strict && SVe == SA)
        return true;
      if (auto *Add = dyn_cast<SCEVAddExpr>(SVe))
        if (auto *C = dyn_cast<SCEVConstant>(Add->getOperand(0)))
          if (C->getAPInt().isStrictlyPositive()) {
            const SCEV *Rest = minus(SVe, C);
            if (auto *Off = dyn_cast_or_null<SCEVConstant>(minus(SA, Rest))) {
              const APInt &CO = Off->getAPInt(), &CC = C->getAPInt();
              bool InWin = !CO.isNegative() &&
                           (O.Strict ? CO.ule(CC) : CO.ult(CC));
              if (InWin) {
                if (Add->hasNoUnsignedWrap())
                  return true;
                Ovf = true;
              }
            }
          }
    }
    // V = add X, C in IR. SCEV keeps nuw only when it can prove it, so read
    // the IR flag too (a wrapped nuw add is poison and branching on it is UB).
    // Without nuw the access may sit below a wrapped V: overflow.
    Value *X;
    const APInt *C;
    if (match(O.V, m_Add(m_Value(X), m_APInt(C))) && C->isStrictlyPositive()) {
      const SCEV *SX = SE.getSCEV(X);
      if (SX->getType()->getIntegerBitWidth() <= T->getIntegerBitWidth())
        if (auto *Off = dyn_cast_or_null<SCEVConstant>(
                minus(SA, SE.getNoopOrZeroExtend(SX, T)))) {
          const APInt &CO = Off->getAPInt();
          bool InWin = !CO.isNegative() &&
                       (O.Strict ? CO.ule(C->getZExtValue())
                                 : CO.ult(C->getZExtValue()));
          if (InWin) {
            if (cast<OverflowingBinaryOperator>(O.V)->hasNoUnsignedWrap())
              return true;
            Ovf = true;
          }
        }
    }
    return false;
  }

  FailKind failKind(BasicBlock *Pred, BasicBlock *Ok, BasicBlock *Fail,
                    CallBase *&NoRet) {
    NoRet = nullptr;
    SmallPtrSet<BasicBlock *, 8> Seen;
    BasicBlock *B = Fail;
    bool EndsInRet = false;
    for (unsigned K = 0; B && K < 6 && Seen.insert(B).second; ++K) {
      for (Instruction &I : *B)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (CB->doesNotReturn()) {
            if (B == Fail)
              NoRet = CB;
            return FK_Abort;
          }
      if (isa<UnreachableInst>(B->getTerminator()))
        return FK_Abort;
      if (isa<ReturnInst>(B->getTerminator()))
        EndsInRet = true;
      B = B->getUniqueSuccessor();
    }
    // The out-of-range edge leaves the loop: a header / latch / exit test.
    if (Loop *L = LI.getLoopFor(Pred))
      if (!L->contains(Fail))
        return FK_LoopExit;
    // A merged return block with a PHI is an error return; a merge point
    // the in-range path also reaches is the "skip the access" form.
    if (EndsInRet && !Fail->phis().empty())
      return FK_Return;
    if (isPotentiallyReachable(Ok, Fail, nullptr, &DT, &LI))
      return FK_Skip;
    return FK_Return;
  }

  bool rustcCheck(CondBrInst *Br) {
    for (BasicBlock *Succ : Br->successors())
      for (Instruction &I : *Succ)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (memannot::hasMemCheck(*CB))
            return true;
    return false;
  }

  const Orient *CurO = nullptr; // the reading being matched (sibling facts)
  bool SignedNNUsed = false;    // round 3 (a) made the match
  bool SawImpliedWidth = false; // [LLM-generated] audit fix

  // A constant non-zero offset from some pointer: a struct member.
  bool fieldBase(Value *B) {
    auto *FG = dyn_cast<GEPOperator>(B->stripPointerCasts());
    if (!FG || !FG->isInBounds())
      return false;
    APInt Off(DL.getIndexTypeSizeInBits(FG->getType()), 0);
    return FG->accumulateConstantOffset(DL, Off) && Off.isStrictlyPositive();
  }

  // [LLM-generated] Round 4: the access of I through G stays inside element
  // idx: constant trailing offset + access size <= Esz.
  bool accessInElem(Instruction &I, GetElementPtrInst *G, unsigned VarOp,
                    Type *ElemTy, uint64_t Esz) {
    SmallVector<Value *, 4> Idx = {
        ConstantInt::get(Type::getInt64Ty(F.getContext()), 0)};
    for (unsigned K = VarOp + 1, N = G->getNumOperands(); K < N; ++K)
      Idx.push_back(G->getOperand(K));
    int64_t In = DL.getIndexedOffsetInType(ElemTy, Idx);
    if (In < 0)
      return false;
    Type *T = nullptr;
    if (auto *Ld = dyn_cast<LoadInst>(&I))
      T = Ld->getType();
    else if (auto *St = dyn_cast<StoreInst>(&I))
      T = St->getValueOperand()->getType();
    else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I))
      T = RMW->getValOperand()->getType();
    else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I))
      T = CX->getNewValOperand()->getType();
    else if (auto *MI = dyn_cast<AnyMemIntrinsic>(&I)) {
      auto *LC = dyn_cast<ConstantInt>(MI->getLength());
      return LC && LC->getZExtValue() + uint64_t(In) <= Esz;
    }
    if (!T)
      return false;
    TypeSize TS = DL.getTypeStoreSize(T);
    return !TS.isScalable() && TS.getFixedValue() + uint64_t(In) <= Esz;
  }

  // [LLM-generated] Round 6: Lim = (E - P) [/ Div] as a capability difference
  // or ptrtoint subtraction, Div an exact power-of-two shift or division.
  bool ptrDiffParts(Value *Lim, Value *&E, Value *&P, uint64_t &Div) {
    Value *L = stripIntCasts(Lim), *Diff = nullptr;
    const APInt *C;
    Div = 1;
    if (match(L, m_Exact(m_AShr(m_Value(Diff), m_APInt(C)))) ||
        match(L, m_Exact(m_LShr(m_Value(Diff), m_APInt(C))))) {
      if (C->uge(32))
        return false;
      Div = uint64_t(1) << C->getZExtValue();
    } else if (match(L, m_Exact(m_SDiv(m_Value(Diff), m_APInt(C)))) ||
               match(L, m_Exact(m_UDiv(m_Value(Diff), m_APInt(C))))) {
      if (!C->isStrictlyPositive() || C->getActiveBits() > 32)
        return false;
      Div = C->getZExtValue();
    } else
      Diff = L;
    if (auto *II = dyn_cast<IntrinsicInst>(Diff);
        II && II->getIntrinsicID() == Intrinsic::cheri_cap_diff) {
      E = II->getArgOperand(0);
      P = II->getArgOperand(1);
      return true;
    }
    return match(Diff, m_Sub(m_PtrToInt(m_Value(E)), m_PtrToInt(m_Value(P))));
  }

  // [LLM-generated] RC-56: the field a load reads by its struct-path TBAA
  // tag (old format): the first type node on the tag's path whose name
  // starts with Pfx and names no unnamed type ("Ut" [n] "_"), and the offset
  // in it. False when there is none.
  static bool unnamedType(StringRef N) { // "Ut" [digits] "_"
    for (size_t I = N.find("Ut"); I != StringRef::npos; I = N.find("Ut", I + 1)) {
      StringRef R = N.drop_front(I + 2).ltrim("0123456789");
      if (R.starts_with("_"))
        return true;
    }
    return false;
  }
  // [LLM-generated] RC-66 step 7: the name of a load's TBAA base type
  static StringRef tbaaBaseName(const LoadInst *L) {
    MDNode *Tag = L->getMetadata(LLVMContext::MD_tbaa);
    if (!Tag || Tag->getNumOperands() < 3)
      return "";
    auto *Base = dyn_cast<MDNode>(Tag->getOperand(0));
    if (!Base || !Base->getNumOperands())
      return "";
    auto *N = dyn_cast_or_null<MDString>(Base->getOperand(0).get());
    return N ? N->getString() : "";
  }
  static bool tbaaField(const LoadInst *L, StringRef Pfx, uint64_t &Off) {
    MDNode *Tag = L->getMetadata(LLVMContext::MD_tbaa);
    if (!Tag || Tag->getNumOperands() < 3)
      return false;
    auto *Base = dyn_cast<MDNode>(Tag->getOperand(0));
    auto *OC = mdconst::dyn_extract<ConstantInt>(Tag->getOperand(2));
    if (!Base || !OC || OC->getValue().getActiveBits() > 63)
      return false;
    uint64_t O = OC->getZExtValue();
    for (unsigned D = 0; Base && D < 8; ++D) {
      auto *Name = dyn_cast_or_null<MDString>(Base->getOperand(0).get());
      if (!Name) // the new TBAA format (or not a type node)
        return false;
      StringRef N = Name->getString();
      if (N.starts_with(Pfx) && !unnamedType(N.drop_front(Pfx.size()))) {
        Off = O;
        return true;
      }
      // the field holding offset O: the last one at or below it
      MDNode *Next = nullptr;
      uint64_t NO = 0;
      for (unsigned I = 1; I + 1 < Base->getNumOperands(); I += 2) {
        auto *FT = dyn_cast<MDNode>(Base->getOperand(I));
        auto *FO = mdconst::dyn_extract<ConstantInt>(Base->getOperand(I + 1));
        if (!FT || !FO || FO->getValue().getActiveBits() > 63)
          return false;
        if (FO->getZExtValue() <= O) {
          Next = FT;
          NO = FO->getZExtValue();
        }
      }
      if (!Next)
        return false;
      O -= NO;
      Base = Next;
    }
    return false;
  }
  // [LLM-generated] RC-56: LB and LE are the begin and end of one vector
  // (spec "vec"), read in one state: simple loads of capabilities in one
  // block with no write between, at the spec's begin and end offsets of the
  // vector type node their tags name, from one base address End - Begin
  // apart.
  bool vecLoads(Value *VB, Value *VE) {
    auto *LB = dyn_cast<LoadInst>(VB), *LE = dyn_cast<LoadInst>(VE);
    if (!LB || !LE || LB == LE || !LB->isSimple() || !LE->isSimple() ||
        !specRtPtr(LB, DL) || LB->getType() != LE->getType() ||
        !sameState(LB, LE))
      return false;
    unsigned W = DL.getIndexTypeSizeInBits(LB->getPointerOperandType());
    APInt OB(W, 0), OE(W, 0);
    Value *SB = LB->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, OB, /*AllowNonInbounds=*/false);
    Value *SE = LE->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, OE, /*AllowNonInbounds=*/false);
    if (SB != SE)
      return false;
    for (const VecSpec &Sp : CurSpec->Vec) {
      uint64_t FB, FE;
      // [LLM-generated] RC-66 step 7: libc++ "vec" records stay behind
      // -cheri-contract-spec-vec; !cheri.inv items: the exact type name
      if (!Sp.Inv && !ContractSpecVec)
        continue;
      if (Sp.Inv && (tbaaBaseName(LB) != Sp.Tbaa || tbaaBaseName(LE) != Sp.Tbaa))
        continue;
      if (!tbaaField(LB, Sp.Tbaa, FB) || !tbaaField(LE, Sp.Tbaa, FE) ||
          FB != uint64_t(Sp.Begin) || FE != uint64_t(Sp.End))
        continue;
      if ((OE - OB).getSExtValue() == Sp.End - Sp.Begin)
        return true;
    }
    return false;
  }
  // [LLM-generated] RC-56: (B, E) is the begin and end of one vector by the
  // spec "vec" record: a pair of loads (vecLoads), or a pair of phis of one
  // block whose incoming values on each edge are such a pair (loops
  // allowed: the phis only ever hold the incoming pairs). Records a 'v'
  // check after each pair of loads, so the pair is checked before any use;
  // refused when none may be recorded.
  // [LLM-generated] RC-57: Count: E is a count N instead, an exact
  // (end - B) / Esz (then the end pair (B, end)) or a phi of such counts
  // beside a phi of their bases (each edge's (base, count) again such).
  // [LLM-generated] RC-58: the pair is a candidate: its 'v' checks carry the
  // candidate, the use Ctx gets !cheri.spec.use with it, and the check is
  // labeled with origin spec; the CHERI lowering (CheriSpecLowering) decides
  // whether the checks pay and are emitted, or the label goes back to the
  // reading without the pair (recorded by the caller, VecOff).
  bool VecOff = false;
  bool specVec(Value *B, Value *E, uint64_t Esz, Instruction *Ctx,
               bool Count = false) {
    if (!(ContractSpecVec || (CurSpec && CurSpec->InvVec)) || !CurSpec ||
        CurSpec->Vec.empty() ||
        !ContractSpecChecks || SpecRtNoRecord || ProvingContracts || !Esz ||
        !Ctx || Ctx->getFunction() != &F || VecOff)
      return false;
    // (Off by default: the pair pays only through -cheri-infer-elide-paired,
    // which removes a check only when its narrow [B, B + Lim * Esz) is exact
    // for every Lim, at most 4095 bytes by the known bits of Lim: never for
    // a (end - begin) / esz limit. Until then the checks cost and remove
    // nothing.)
    B = B->stripPointerCasts();
    E = E->stripPointerCasts();
    SmallVector<std::tuple<Value *, Value *, bool>, 8> Work{{B, E, Count}};
    // phi pairs being proved
    std::set<std::tuple<Value *, Value *, bool>> Seen;
    SmallVector<std::pair<LoadInst *, LoadInst *>, 4> Leaves;
    while (!Work.empty()) {
      auto [VB, VE, IsN] = Work.pop_back_val();
      if (IsN) { // [LLM-generated] RC-57
        Value *PE, *PP;
        uint64_t Div;
        if (ptrDiffParts(VE, PE, PP, Div)) {
          if (Div != Esz || PP->stripPointerCasts() != VB)
            return false;
          Work.push_back({VB, PE->stripPointerCasts(), false});
          continue;
        }
        auto *PB = dyn_cast<PHINode>(VB), *PN = dyn_cast<PHINode>(VE);
        if (!PB || !PN || PB->getParent() != PN->getParent())
          return false;
        if (!Seen.insert({PB, PN, true}).second)
          continue;
        if (Seen.size() > 32)
          return false;
        for (unsigned I = 0, N = PB->getNumIncomingValues(); I < N; ++I) {
          BasicBlock *Pred = PB->getIncomingBlock(I);
          Work.push_back({PB->getIncomingValue(I)->stripPointerCasts(),
                          PN->getIncomingValueForBlock(Pred), true});
        }
        continue;
      }
      if (vecLoads(VB, VE)) {
        Leaves.push_back({cast<LoadInst>(VB), cast<LoadInst>(VE)});
        continue;
      }
      auto *PB = dyn_cast<PHINode>(VB), *PE = dyn_cast<PHINode>(VE);
      if (!PB || !PE || PB == PE || PB->getParent() != PE->getParent())
        return false;
      if (!Seen.insert({PB, PE, false}).second)
        continue; // (a loop: holds if the other incoming pairs do)
      if (Seen.size() > 32)
        return false;
      for (unsigned I = 0, N = PB->getNumIncomingValues(); I < N; ++I) {
        BasicBlock *Pred = PB->getIncomingBlock(I);
        Work.push_back({PB->getIncomingValue(I)->stripPointerCasts(),
                        PE->getIncomingValueForBlock(Pred)->stripPointerCasts(),
                        false});
      }
    }
    // (no pair read anywhere: nothing to check)
    if (Leaves.empty())
      return false;
    uint64_t Cand = ++SpecVecCands;
    for (auto [LB, LE] : Leaves) {
      Instruction *Later = LB->comesBefore(LE) ? LE : LB;
      specRt('v', Later->getNextNode(), LB, LE, Esz, nullptr, nullptr, false,
             Cand);
    }
    LLVMContext &C = F.getContext();
    SmallVector<Metadata *, 2> Us;
    if (MDNode *N = Ctx->getMetadata("cheri.spec.use"))
      Us.append(N->op_begin(), N->op_end());
    Us.push_back(ConstantAsMetadata::get(
        ConstantInt::get(Type::getInt64Ty(C), Cand)));
    Ctx->setMetadata("cheri.spec.use", MDNode::get(C, Us));
    LastVecCand = Cand;
    return true;
  }
  uint64_t LastVecCand = 0;

  // [LLM-generated] Round 4: Lim is (End - B) / Esz (or End - B, Esz == 1).
  // Returns 1 when End derives from B, 2 for two fields of one object, 0 no.
  // [LLM-generated] RC-56: 3 for begin and end of one vector (spec "vec",
  // checked at run time where read; Ctx the use, null: not tried).
  unsigned ptrDiffPair(Value *B, Value *Lim, uint64_t Esz,
                       Instruction *Ctx = nullptr) {
    Value *L = stripIntCasts(Lim), *Diff = nullptr;
    const APInt *C;
    uint64_t Div = 1;
    if (match(L, m_AShr(m_Value(Diff), m_APInt(C))) ||
        match(L, m_LShr(m_Value(Diff), m_APInt(C)))) {
      if (C->uge(63))
        return 0;
      Div = uint64_t(1) << C->getZExtValue();
    } else if (match(L, m_SDiv(m_Value(Diff), m_APInt(C))) ||
               match(L, m_UDiv(m_Value(Diff), m_APInt(C)))) {
      if (!C->isStrictlyPositive() || C->getActiveBits() > 63)
        return 0;
      Div = C->getZExtValue();
    } else
      Diff = L;
    Value *E = nullptr, *Bg = nullptr;
    if (auto *II = dyn_cast<IntrinsicInst>(Diff);
        II && II->getIntrinsicID() == Intrinsic::cheri_cap_diff) {
      E = II->getArgOperand(0);
      Bg = II->getArgOperand(1);
    } else if (!match(Diff, m_Sub(m_PtrToInt(m_Value(E)),
                                  m_PtrToInt(m_Value(Bg)))))
      return 0;
    // From here on the limit is a pointer difference: count refusals.
    if (Div != Esz || Bg->stripPointerCasts() != B->stripPointerCasts()) {
      LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName()
                        << ": ptr_diff refused: "
                        << (Div != Esz ? "divisor " : "other base ") << Div
                        << " esz " << Esz << "\n");
      ++S.PtrDiffRej;
      return 0;
    }
    if (forwardFrom(E, Bg))
      return 1;
    // [LLM-generated] Round 10: begin/end proven by a field or caller contract.
    if (endContract(Bg, E, Esz))
      return 2;
    if (Ctx && specVec(Bg, E, Esz, Ctx))
      return 3;
    if (InferPtrDiffFields) {
      auto *LE = dyn_cast<LoadInst>(E->stripPointerCasts());
      auto *LB = dyn_cast<LoadInst>(Bg->stripPointerCasts());
      if (LE && LB && LE->isSimple() && LB->isSimple()) {
        unsigned W = DL.getIndexTypeSizeInBits(LE->getPointerOperandType());
        APInt OE(W, 0), OB(W, 0);
        Value *SE = LE->getPointerOperand()->stripAndAccumulateConstantOffsets(
            DL, OE, /*AllowNonInbounds=*/false);
        Value *SB = LB->getPointerOperand()->stripAndAccumulateConstantOffsets(
            DL, OB, /*AllowNonInbounds=*/false);
        if (SE == SB && OE != OB)
          return 2;
      }
    }
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName()
                      << ": ptr_diff refused: end not paired with begin\n");
    ++S.PtrDiffRej;
    return 0;
  }

  // [LLM-generated] Round 4: B is a dereferenceable(N) parameter at offset 0
  // and the constant Lim * Esz <= N.
  bool derefParam(Value *B, Value *Lim, uint64_t Esz) {
    auto *A = dyn_cast<Argument>(B->stripPointerCasts());
    auto *LC = dyn_cast<ConstantInt>(Lim);
    if (!A || !LC || LC->getValue().getActiveBits() > 63)
      return false;
    uint64_t N = A->getDereferenceableBytes();
    if (!N)
      return false;
    bool Ov = false;
    APInt Need =
        LC->getValue().zextOrTrunc(64).umul_ov(APInt(64, Esz), Ov);
    if (Ov || Need.ugt(N)) {
      ++S.DerefSmall;
      return false;
    }
    return true;
  }
  unsigned LastPtrDiff = 0; // 1 derived, 2 fields, 3 spec vec (stats)

  // [LLM-generated] Round 5: the object a loaded value comes from. Ptr: a
  // simple load from S + c, or (InObj) a constant inbounds offset of S.
  // Cond receives the select condition when a select is followed.
  Value *loadRoot(Value *V, bool IsPtr, Value *&Cond, unsigned D = 0) {
    if (D > 8)
      return nullptr;
    V = IsPtr ? V->stripPointerCasts() : V;
    if (!IsPtr) {
      const APInt *C;
      Value *X;
      if (match(V, m_ZExtOrSExt(m_Value(X))) || match(V, m_Trunc(m_Value(X))) ||
          match(V, m_LShr(m_Value(X), m_APInt(C))) ||
          match(V, m_And(m_Value(X), m_APInt(C))))
        return loadRoot(X, false, Cond, D + 1);
    }
    if (auto *SI = dyn_cast<SelectInst>(V)) {
      if (Cond && Cond != SI->getCondition())
        return nullptr;
      Cond = SI->getCondition();
      Value *C1 = Cond, *C2 = Cond;
      Value *A = loadRoot(SI->getTrueValue(), IsPtr, C1, D + 1);
      Value *B = loadRoot(SI->getFalseValue(), IsPtr, C2, D + 1);
      return A && A == B && C1 == Cond && C2 == Cond ? A : nullptr;
    }
    if (auto *LI = dyn_cast<LoadInst>(V)) {
      if (!LI->isSimple())
        return nullptr;
      unsigned W = DL.getIndexTypeSizeInBits(LI->getPointerOperandType());
      APInt Off(W, 0);
      Value *R = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, /*AllowNonInbounds=*/false);
      PairFields.push_back(Off.getSExtValue());
      return R;
    }
    if (IsPtr) {
      if (auto *G = dyn_cast<GEPOperator>(V); G && G->isInBounds()) {
        unsigned W = DL.getIndexTypeSizeInBits(G->getType());
        APInt Off(W, 0);
        if (G->accumulateConstantOffset(DL, Off) && !Off.isNegative())
          return G->getPointerOperand()->stripPointerCasts();
      }
    }
    return nullptr;
  }

  // [LLM-generated] Round 5: B and Lim both rooted in one object. A select
  // base needs a select limit on the same condition.
  SmallVector<int64_t, 4> PairFields; // offsets of the loads followed
  bool loadedPair(Value *B, Value *Lim) {
    PairFields.clear();
    Value *CB = nullptr, *CL = nullptr;
    Value *RB = loadRoot(B, true, CB);
    if (!RB)
      return false;
    Value *RL = loadRoot(Lim, false, CL);
    if (!RL || RL != RB || CB != CL)
      return false;
    // A function that writes one of these fields itself is left to the
    // visible field_pair analysis (the invariant is being set up here).
    for (Instruction &I : instructions(F)) {
      auto *St = dyn_cast<StoreInst>(&I);
      if (!St)
        continue;
      unsigned W = DL.getIndexTypeSizeInBits(St->getPointerOperandType());
      APInt Off(W, 0);
      Value *R = St->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, /*AllowNonInbounds=*/false);
      if (R == RB && is_contained(PairFields, Off.getSExtValue())) {
        ++S.LoadedWritten;
        return false;
      }
    }
    if (CB)
      ++S.LoadedSelect;
    return true;
  }

  struct Found {
    GetElementPtrInst *G;
    Value *Base;
    uint64_t Esz, Str;
    bool Incl = false; // [LLM-generated] round 6: limit Lim + 1 (i <= Lim)
    // [LLM-generated] RC-58: a spec vector candidate (Str ptr_diff, origin
    // spec) and the strength without it (0: no reading)
    uint64_t Cand = 0, FStr = 0;
  };

  // One reading of the compare. Returns the matched accesses (same base) or
  // the furthest reject reason.
  bool siblingImplies(const Orient &O, CmpInst::Predicate P, Value *A,
                      Value *B) {
    if (!O.Sibling || A->getType() != B->getType())
      return false;
    std::optional<bool> R =
        isImpliedCondition(O.Sibling, P, A, B, DL, O.SiblingTrue);
    return R && *R;
  }

  Reason tryOrient(const Orient &O, CondBrInst *Br,
                   SmallVectorImpl<Found> &Out) {
    BasicBlock *BB = Br->getParent();
    // [LLM-generated] Round 3 (a): without a proof at the compare, an access
    // may still prove idx >= 0 itself (zext nneg / nuw GEP); only such
    // accesses are guarded then.
    bool NN = true;
    if (O.NeedNonNeg && !nonNeg(O.V, Br) &&
        !siblingImplies(O, ICmpInst::ICMP_SGE, O.V,
                        Constant::getNullValue(O.V->getType()))) {
      if (O.PtrBase || !InferRange)
        return R_Signed;
      NN = false;
    }
    SignedNNUsed = false;
    CurO = &O;
    bool NeedUnmatched = false; // [LLM-generated] audit fix
    // [LLM-generated] Round 6: i <= n with a variable n reads as i < n + 1.
    bool Incl = InferInclusive && !O.Strict && !O.PtrBase &&
                O.Lim->getType()->isIntegerTy() && !isa<Constant>(O.Lim);
    Orient OS = O;
    if (Incl)
      OS.Strict = true;
    // n + 1 cannot wrap: from n's range, or i >= 0 and i <=s n (n <= smax).
    bool InclNoWrap =
        Incl && (O.Signed ||
                 !SE.getUnsignedRange(SE.getSCEV(O.Lim)).getUnsignedMax()
                      .isMaxValue());
    bool AnyIdx = false, AnyGuarded = false, Wrap = false, Ovf = false;
    bool SignedSkip = false;
    BasicBlockEdge E(BB, O.Ok);
    for (Instruction &I : instructions(F)) {
      SmallVector<Value *, 2> Ptrs;
      if (auto *Ld = dyn_cast<LoadInst>(&I))
        Ptrs.push_back(Ld->getPointerOperand());
      else if (auto *St = dyn_cast<StoreInst>(&I))
        Ptrs.push_back(St->getPointerOperand());
      else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I))
        Ptrs.push_back(RMW->getPointerOperand());
      else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I))
        Ptrs.push_back(CX->getPointerOperand());
      else if (auto *MI = dyn_cast<AnyMemTransferInst>(&I)) {
        Ptrs.push_back(MI->getRawDest());
        Ptrs.push_back(MI->getRawSource());
      } else if (auto *MS = dyn_cast<AnyMemSetInst>(&I))
        Ptrs.push_back(MS->getRawDest());
      for (Value *Ptr : Ptrs) {
        auto *G = dyn_cast<GetElementPtrInst>(Ptr->stripPointerCasts());
        if (!G || G->getNumIndices() < 1)
          continue;
        // p[i] / p[i].f: gep T, p, i, <consts>. a[i] of an array object:
        // gep [N x T], a, 0, i, <consts> (element size of T).
        unsigned VarOp = 1;
        Type *ElemTy = G->getSourceElementType();
        if (auto *Z = dyn_cast<ConstantInt>(G->getOperand(1));
            Z && Z->isZero() && G->getNumIndices() >= 2 &&
            isa<ArrayType>(ElemTy)) {
          VarOp = 2;
          ElemTy = cast<ArrayType>(ElemTy)->getElementType();
        }
        Value *A = G->getOperand(VarOp);
        if (isa<Constant>(A))
          continue;
        bool Rest = true; // the remaining indices are constants
        for (unsigned K = VarOp + 1, N = G->getNumOperands(); K < N; ++K)
          Rest &= isa<ConstantInt>(G->getOperand(K));
        if (!Rest)
          continue;
        // [LLM-generated] Round 9: a rotated loop whose test guards the next
        // iteration through a header phi: the access sits in block J, its
        // index is a phi of J whose value on the path from this test (the
        // in-range successor itself, or its single trampoline into J) is the
        // tested value. On that path the index is the tested value.
        bool ViaPhi = false;
        if (auto *PN = dyn_cast<PHINode>(A);
            PN && I.getParent() == PN->getParent()) {
          BasicBlock *J = PN->getParent(), *From = nullptr;
          if (J == O.Ok)
            From = BB;
          else if (O.Ok->getSinglePredecessor() == BB &&
                   O.Ok->getSingleSuccessor() == J)
            From = O.Ok;
          if (From && PN->getBasicBlockIndex(From) >= 0 &&
              PN->getIncomingValueForBlock(From) == O.V &&
              (J != O.Ok || Br->getSuccessor(0) != Br->getSuccessor(1))) {
            ViaPhi = true;
            A = O.V;
            // The fact holds on this path only: never a guard (narrowing).
            PathOnly.insert(G);
          }
        }
        // [LLM-generated] Runtime element-size field (esz=@<Off>):
        // gep i8, ptr %elts, i64 (mul nuw %idx, %sz) under %idx < %len.
        if (!Incl && DL.getTypeAllocSize(ElemTy).getFixedValue() == 1) {
          if (auto *BO = dyn_cast<BinaryOperator>(A);
              BO && BO->getOpcode() == Instruction::Mul &&
              BO->hasNoUnsignedWrap()) {
            Value *IdxV = nullptr, *SzV = nullptr;
            if (indexInRange(O, BO->getOperand(0), Ovf)) {
              IdxV = BO->getOperand(0);
              SzV = BO->getOperand(1);
            } else if (indexInRange(O, BO->getOperand(1), Ovf)) {
              IdxV = BO->getOperand(1);
              SzV = BO->getOperand(0);
            }
            if (IdxV && SzV &&
                matchRuntimeElemSizeFieldPair(G->getPointerOperand(), O.Lim,
                                              SzV)) {
              if (!O.Signed || nonNeg(IdxV, Br)) {
                Value *B = G->getPointerOperand();
                if (Out.empty() || (Out[0].Base == B && Out[0].Esz == 1)) {
                  bool Dup = false;
                  for (Found &Fd : Out)
                    Dup |= Fd.G == G;
                  if (!Dup)
                    Out.push_back({G, B, 1, memannot::IS_FieldPair, false});
                }
                continue;
              }
            }
          }
        }
        if (!indexInRange(Incl ? OS : O, A, Ovf))
          continue;
        if (!NN) {
          auto *ZI = dyn_cast<ZExtInst>(A);
          bool Own = (ZI && ZI->hasNonNeg()) ||
                     (G->hasNoUnsignedWrap() && !isa<ZExtInst>(A));
          if (!Own) {
            SignedSkip = true;
            continue;
          }
        }
        AnyIdx = true;
        if (!ViaPhi && !DT.dominates(E, I.getParent()))
          continue;
        S.PhiFwd += ViaPhi;
        AnyGuarded = true;
        Value *B = G->getPointerOperand();
        if (O.PtrBase &&
            B->stripPointerCasts() != O.PtrBase->stripPointerCasts())
          continue;
        uint64_t Esz = DL.getTypeAllocSize(ElemTy).getFixedValue();
        if (!Esz)
          continue;
        // [LLM-generated] Round 3 fix: a mem intrinsic covers [g, g + len);
        // only a constant length inside the element is guarded by idx.
        if (auto *MI = dyn_cast<AnyMemIntrinsic>(&I)) {
          SmallVector<Value *, 4> Idx = {
              ConstantInt::get(Type::getInt64Ty(F.getContext()), 0)};
          for (unsigned K = VarOp + 1, N = G->getNumOperands(); K < N; ++K)
            Idx.push_back(G->getOperand(K));
          int64_t In = DL.getIndexedOffsetInType(ElemTy, Idx);
          auto *LC = dyn_cast<ConstantInt>(MI->getLength());
          if (!LC || In < 0 || LC->getZExtValue() + uint64_t(In) > Esz) {
            ++S.MemLenRej;
            continue;
          }
        }
        // [LLM-generated] Round 7: every strength needs the access inside
        // element idx (constant trailing offset + access size <= Esz); a
        // wider access is not covered by base + n * Esz.
        if (!isa<AnyMemIntrinsic>(&I) &&
            !accessInElem(I, G, VarOp, ElemTy, Esz)) {
          ++S.WidthRej;
          continue;
        }
        if (Incl) {
          // Only strengths that hold for n + 1: the loaded pair (string's
          // terminator, assumed) or a proved n + 1 with no pairing.
          if (!(G->isInBounds() || G->hasNoUnsignedWrap()) ||
              !accessInElem(I, G, VarOp, ElemTy, Esz))
            continue;
          uint64_t IS = 0;
          if (InferLoadedPair && loadedPair(B, O.Lim))
            IS = memannot::IS_LoadedPair;
          else if (InclNoWrap && InferUnpaired)
            IS = memannot::IS_Unpaired;
          if (!IS) {
            NeedUnmatched = true;
            continue;
          }
          // [LLM-generated] Audit fix: skip an access already in range
          // without the compare (implied by the index width).
          if (idxAlreadyFits(A, O.Lim, O.Strict, Esz, Esz)) {
            SawImpliedWidth = true;
            continue;
          }
          if (!NN)
            SignedNNUsed = true;
          if (!Out.empty() && (Out[0].Base != B || Out[0].Esz != Esz))
            continue;
          bool Dup = false;
          for (Found &Fd : Out)
            Dup |= Fd.G == G;
          if (!Dup)
            Out.push_back({G, B, Esz, IS, true});
          continue;
        }
        MatchR R = matchBase(B, O.Lim, Esz, O.Signed, Br);
        Wrap |= R.Wrap;
        // [LLM-generated] Round 3: a constant limit on a field-like base.
        if (!R.Str && InferCheckRange && !O.PtrBase &&
            isa<ConstantInt>(O.Lim) && fieldBase(B))
          R.Str = memannot::IS_CheckRange;
        // [LLM-generated] Round 4: pointer difference and dereferenceable
        // parameter pairs. The access must stay inside element i and the GEP
        // offset may not wrap.
        // [LLM-generated] Round 8: a small constant limit K bounds i * esz
        // below K * esz without any no-wrap flag (check_range / deref_param
        // checks in their proven form).
        bool SmallK = false;
        if (auto *KC = dyn_cast<ConstantInt>(O.Lim))
          SmallK = KC->getValue().getActiveBits() <= 32 && Esz < (1u << 20);
        // [LLM-generated] Round 9: an index extended from 32 bits or fewer
        // cannot wrap i * esz either (esz < 2^20).
        if (auto *CI = dyn_cast<CastInst>(A);
            CI && (isa<SExtInst>(CI) || isa<ZExtInst>(CI)) &&
            CI->getSrcTy()->getIntegerBitWidth() <= 32 && Esz < (1u << 20) &&
            G->getNumIndices() == VarOp)
          SmallK = true;
        bool R4Ok = !R.Str && !O.PtrBase && O.Strict &&
                    (G->isInBounds() || G->hasNoUnsignedWrap() || SmallK) &&
                    accessInElem(I, G, VarOp, ElemTy, Esz);
        // [LLM-generated] RC-58: the pairings in order, Vec: with a spec
        // vector candidate (specVec) or not (VecOff)
        auto Pairing = [&](uint64_t &Str, unsigned &Last) {
          if (R4Ok && InferPtrDiff) {
            if (unsigned K = ptrDiffPair(B, O.Lim, Esz, Br)) {
              Str = memannot::IS_PtrDiff;
              Last = K;
            } else if (specVec(B, O.Lim, Esz, Br, /*Count=*/true)) {
              // [LLM-generated] RC-57: a phi of vector counts
              Str = memannot::IS_PtrDiff;
              Last = 3;
            }
          }
          if (!Str && R4Ok && InferDerefParam && derefParam(B, O.Lim, Esz))
            Str = memannot::IS_DerefParam;
          if (!Str && R4Ok && InferLoadedPair && !isa<Constant>(O.Lim) &&
              loadedPair(B, O.Lim))
            Str = memannot::IS_LoadedPair;
          // [LLM-generated] Round 6: proved, but no pairing.
          if (!Str && R4Ok && InferUnpaired)
            Str = memannot::IS_Unpaired;
        };
        uint64_t VecCand = 0, FStr = 0;
        {
          uint64_t Str = R.Str;
          unsigned Last = LastPtrDiff;
          Pairing(Str, Last);
          R.Str = Str;
          LastPtrDiff = Last;
        }
        // [LLM-generated] RC-58: a spec vector candidate: also the reading
        // without it (as when the lowering does not verify it), its stats
        // dropped (this check counts as labeled) and its checks recorded as
        // IfFail. (Its own LastPtrDiff never reaches the label: a ptr_diff
        // pair without the candidate is never origin spec.)
        if (R.Str == memannot::IS_PtrDiff && LastPtrDiff == 3) {
          VecCand = LastVecCand;
          Stats Sv = S;
          auto SSO = SpecSSOUsed;
          VecOff = true;
          SpecRtIfFail = VecCand;
          unsigned Last = 0;
          Pairing(FStr, Last);
          SpecRtIfFail = 0;
          VecOff = false;
          SpecSSOUsed = std::move(SSO);
          S = Sv;
        }
        if (!R.Str) {
          NeedUnmatched = true;
          continue;
        }
        // [LLM-generated] Audit fix: skip an access already in range
        // without the compare (implied by the index width).
        if (idxAlreadyFits(A, O.Lim, O.Strict, Esz, Esz)) {
          SawImpliedWidth = true;
          continue;
        }
        if (!NN)
          SignedNNUsed = true;
        if (!Out.empty() && (Out[0].Base != B || Out[0].Esz != Esz))
          continue; // one marker per check: the first matched base
        bool Dup = false;
        for (Found &Fd : Out)
          Dup |= Fd.G == G;
        if (!Dup)
          Out.push_back({G, B, Esz, R.Str, false, VecCand, FStr});
      }
    }
    if (!Out.empty()) {
      if (Out[0].Incl)
        ++(InclNoWrap ? S.InclProved : S.InclAssumed);
      return R_Num;
    }
    // [LLM-generated] Audit fix: every access the compare would have
    // labeled already fits without it.
    if (SawImpliedWidth && !NeedUnmatched)
      return R_NoAccess;
    if (!NN)
      return R_Signed; // as v1: no proof at the compare, none from an access
    if (Ovf && !AnyIdx)
      return R_Overflow;
    (void)SignedSkip;
    if (!AnyIdx)
      return R_NoAccess;
    if (!AnyGuarded)
      return R_NotGuarded;
    if (Wrap)
      return R_Overflow;
    if (limitIsOtherSize(O.Lim))
      return R_NotOnBase;
    return R_LimitUnbound;
  }

  // The limit is the size operand of some allocation in this function.
  bool limitIsOtherSize(Value *Lim) {
    Value *L = stripIntCasts(Lim);
    for (Instruction &I : instructions(F)) {
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        Value *Size, *N, *ESz;
        bool CP;
        if (allocArgs(CB, Size, N, ESz, CP))
          for (Value *X : {Size, N})
            if (X && (X == L || stripIntCasts(X) == L))
              return true;
        if (Size) {
          Value *Y;
          if (match(Size, m_c_Mul(m_Value(Y), m_Value())) ||
              match(Size, m_Shl(m_Value(Y), m_Value())))
            if (stripIntCasts(Y) == L)
              return true;
        }
      }
    }
    return false;
  }

  unsigned rank(Reason R) {
    // Furthest along the four tests wins when no reading matched.
    switch (R) {
    case R_NoAccess: return 0;
    case R_Signed: return 1;
    case R_NotGuarded: return 2;
    case R_LimitUnbound: return 3;
    case R_NotOnBase: return 4;
    case R_Overflow: return 5;
    default: return 6;
    }
  }

  bool avail(Value *X, Instruction *At) {
    auto *I = dyn_cast<Instruction>(X);
    return !I || DT.dominates(I, At);
  }

  void census(BasicBlock &BB) {
    auto *Br = dyn_cast<CondBrInst>(BB.getTerminator());
    if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
      return;
    Value *Cond = Br->getCondition();
    Value *L, *R;
    // a && b: both hold on the true edge. a || b: both fail on the false edge.
    if (match(Cond, m_LogicalAnd(m_Value(L), m_Value(R)))) {
      checkLeaf(BB, Br, L, 1, R);
      checkLeaf(BB, Br, R, 1, L);
      return;
    }
    if (match(Cond, m_LogicalOr(m_Value(L), m_Value(R)))) {
      checkLeaf(BB, Br, L, 2, R);
      checkLeaf(BB, Br, R, 2, L);
      return;
    }
    checkLeaf(BB, Br, Cond, 3, nullptr);
  }

  // [LLM-generated] Round 3: " at file:line" of the compare (or branch).
  static std::string where(const Instruction *I, const Instruction *Alt) {
    std::string Str;
    raw_string_ostream OS(Str);
    const DebugLoc &DLc = I->getDebugLoc() ? I->getDebugLoc() : Alt->getDebugLoc();
    if (DLc)
      OS << " at " << DLc->getFilename() << ":" << DLc.getLine();
    return Str;
  }

  void checkLeaf(BasicBlock &BB, CondBrInst *Br, Value *Cond, unsigned Edges,
                 Value *Sibling) {
    auto *IC = dyn_cast<ICmpInst>(Cond);
    if (!IC)
      return;
    // [LLM-generated] RC-36: a type test lowered by LowerTypeTests (marked
    // under -cheri-contract-cfi) is a CFI check, not a bounds check.
    if (IC->getMetadata("cheri.cfi.guard")) {
      ++S.CFIGuard;
      return;
    }
    if (!IC->isRelational()) {
      // [LLM-generated] Round 3 (e): an eq / ne loop exit (rotated latch,
      // countdown). Only through the exit count; v1 never saw these.
      if (!InferRange || Edges != 3 || !IC->getOperand(0)->getType()->isIntOrPtrTy())
        return;
      Loop *L = LI.getLoopFor(&BB);
      // [LLM-generated] Round 7: !empty() before front()/back() (not a loop
      // exit).
      if (!(L && L->contains(Br->getSuccessor(0)) !=
                     L->contains(Br->getSuccessor(1))) &&
          !rustcCheck(Br)) {
        if (tryNonEmpty(BB, Br, IC)) {
          ++S.CandEq;
          return;
        }
      }
      if (!L || L->contains(Br->getSuccessor(0)) == L->contains(Br->getSuccessor(1)))
        return;
      if (rustcCheck(Br)) {
        ++S.Rustc;
        return;
      }
      ++S.CandEq;
      if (!tryRange(BB, Br, IC, Edges, nullptr))
        LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                          << " -> eq_no_match" << where(IC, Br) << "\n");
      return;
    }
    SmallVector<Orient, 2> Os;
    orients(IC, Br, Os, Edges, Sibling);
    bool PtrCmp = IC->getOperand(0)->getType()->isPointerTy();
    if (Os.empty() && !(InferRange && PtrCmp))
      return;
    if (rustcCheck(Br)) {
      ++S.Rustc; // already a front-end mem.check: never relabeled
      return;
    }
    if (Os.empty()) {
      // [LLM-generated] Round 3 (b): a pointer compare v1 had no reading for
      // (not two GEPs of one base). Counted apart from v1's candidates.
      ++S.CandPtr;
      if (!tryRange(BB, Br, IC, Edges, Sibling))
        LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                          << " -> ptr_no_match" << where(IC, Br) << "\n");
      return;
    }
    ++S.Candidates;
    Reason Best = R_NoAccess;
    SawImpliedWidth = false;
    for (const Orient &O : Os) {
      SmallVector<Found, 2> Out;
      Reason R = tryOrient(O, Br, Out);
      CurO = nullptr;
      if (R == R_Num) {
        matched(BB, Br, IC, O, Out);
        return;
      }
      if (rank(R) > rank(Best))
        Best = R;
    }
    if (InferRange && tryRange(BB, Br, IC, Edges, Sibling))
      return;
    // [LLM-generated] Audit fix: the only accesses already fit without the
    // compare. Not a bounds check; not counted as a match.
    if (SawImpliedWidth && Best == R_NoAccess) {
      ++S.ImpliedWidth;
      LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                        << " -> implied_width" << where(IC, Br) << "\n");
      return;
    }
    ++S.Rej[Best];
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                      << " -> " << ReasonName[Best] << where(IC, Br) << "\n");
  }

  // ---- round 3: byte ranges by SCEV ---------------------------------------
  struct Acc {
    Instruction *I;
    Value *Ptr;
    const SCEV *Size; // bytes, in the pointer's index type
    bool ViaCall;     // a mem intrinsic or a library call with a length
    bool IsStore;
    // [LLM-generated] Round 7: Size = esz * idx read from a gep nuw (no
    // unsigned wrap in this access's context; not set on the SCEV node,
    // which is shared).
    bool MulNUW = false;
  };

  void accessesOf(Instruction &I, SmallVectorImpl<Acc> &Out) {
    auto Fixed = [&](Value *P, Type *T, bool St) {
      if (!P->getType()->isPointerTy() || !T->isSized())
        return;
      Type *IT = DL.getIndexType(P->getType());
      Out.push_back({&I, P,
                     SE.getConstant(IT, DL.getTypeStoreSize(T).getFixedValue()),
                     false, St});
    };
    auto Len = [&](Value *P, Value *L, bool St) {
      if (!P->getType()->isPointerTy() || !L->getType()->isIntegerTy())
        return;
      Type *IT = DL.getIndexType(P->getType());
      // [LLM-generated] Round 7: a length computed as a capability
      // difference cap.diff(X, Y) is the address difference X - Y; read it
      // through SCEV when both have one base (copy_n's (p + n) - p = n * esz).
      if (auto *II = dyn_cast<IntrinsicInst>(L))
        if (II->getIntrinsicID() == Intrinsic::cheri_cap_diff) {
          // gep nuw Y, idx (one index of esz bytes): idx * esz without
          // unsigned wrap (the nuw flag covers the scaled offset).
          if (auto *G = dyn_cast<GEPOperator>(II->getArgOperand(0)))
            if (G->hasNoUnsignedWrap() && G->getNumIndices() == 1 &&
                G->getPointerOperand() == II->getArgOperand(1) &&
                G->getSourceElementType()->isSized()) {
              uint64_t Esz =
                  DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
              Value *Idx = *G->idx_begin();
              if (Esz && Idx->getType()->getIntegerBitWidth() <=
                             IT->getIntegerBitWidth()) {
                ++S.DiffLen;
                const SCEV *IS = SE.getNoopOrZeroExtend(SE.getSCEV(Idx), IT);
                Out.push_back({&I, P,
                               Esz == 1 ? IS
                                        : SE.getMulExpr(SE.getConstant(IT, Esz),
                                                        IS),
                               true, St, true});
                return;
              }
            }
          const SCEV *X = SE.getSCEV(II->getArgOperand(0));
          const SCEV *Y = SE.getSCEV(II->getArgOperand(1));
          if (X->getType()->isPointerTy() && Y->getType() == X->getType() &&
              SE.getPointerBase(X) == SE.getPointerBase(Y)) {
            const SCEV *D = SE.getMinusSCEV(X, Y);
            if (!isa<SCEVCouldNotCompute>(D) &&
                D->getType()->getIntegerBitWidth() <= IT->getIntegerBitWidth()) {
              ++S.DiffLen;
              Out.push_back({&I, P, SE.getNoopOrZeroExtend(D, IT), true, St});
              return;
            }
          }
        }
      if (const SCEV *Sz = ext(L, IT))
        Out.push_back({&I, P, Sz, true, St});
    };
    if (auto *Ld = dyn_cast<LoadInst>(&I))
      return Fixed(Ld->getPointerOperand(), Ld->getType(), false);
    if (auto *St = dyn_cast<StoreInst>(&I))
      return Fixed(St->getPointerOperand(), St->getValueOperand()->getType(),
                   true);
    if (auto *R = dyn_cast<AtomicRMWInst>(&I))
      return Fixed(R->getPointerOperand(), R->getValOperand()->getType(), true);
    if (auto *X = dyn_cast<AtomicCmpXchgInst>(&I))
      return Fixed(X->getPointerOperand(), X->getNewValOperand()->getType(),
                   true);
    if (auto *MT = dyn_cast<AnyMemTransferInst>(&I)) {
      Len(MT->getRawDest(), MT->getLength(), true);
      Len(MT->getRawSource(), MT->getLength(), false);
      return;
    }
    if (auto *MS = dyn_cast<AnyMemSetInst>(&I))
      return Len(MS->getRawDest(), MS->getLength(), true);
    auto *CB = dyn_cast<CallBase>(&I);
    if (!CB || isa<IntrinsicInst>(CB))
      return;
    Function *Callee = CB->getCalledFunction();
    LibFunc LF;
    if (!Callee || !TLI.getLibFunc(*Callee, LF) || !TLI.has(LF))
      return;
    auto A = [&](unsigned K) { return CB->getArgOperand(K); };
    switch (LF) {
    case LibFunc_memcpy:
    case LibFunc_memmove:
      Len(A(0), A(2), true);
      Len(A(1), A(2), false);
      break;
    case LibFunc_memset:
      Len(A(0), A(2), true);
      break;
    case LibFunc_bcopy:
      Len(A(1), A(2), true);
      Len(A(0), A(2), false);
      break;
    case LibFunc_bzero:
      Len(A(0), A(1), true);
      break;
    case LibFunc_strlcpy:
    case LibFunc_strlcat:
    case LibFunc_strncpy:
      Len(A(0), A(2), true);
      break;
    case LibFunc_memchr:
      Len(A(0), A(2), false);
      break;
    case LibFunc_memcmp:
    case LibFunc_bcmp:
      Len(A(0), A(2), false);
      Len(A(1), A(2), false);
      break;
    case LibFunc_snprintf:
    case LibFunc_vsnprintf:
    case LibFunc_fgets:
    case LibFunc_fgets_unlocked:
      Len(A(0), A(1), true);
      break;
    default:
      break;
    }
  }

  // P is R plus non-negative, non-wrapping steps (through PHIs and selects).
  DenseMap<std::pair<Value *, Value *>, int> FwdMemo; // 1 yes, 0 no, 2 busy
  bool forwardFrom(Value *P, Value *R, unsigned D = 0) {
    P = P->stripPointerCasts();
    R = R->stripPointerCasts();
    if (P == R)
      return true;
    auto Key = std::make_pair(P, R);
    auto It = FwdMemo.find(Key);
    if (It != FwdMemo.end())
      return It->second != 0; // busy: a PHI cycle, decided by its entries
    if (D > 16)
      return false;
    FwdMemo[Key] = 2;
    bool Ok = false;
    if (auto *G = dyn_cast<GEPOperator>(P)) {
      bool NonNeg = G->hasNoUnsignedWrap();
      if (!NonNeg && G->isInBounds())
        NonNeg = all_of(G->indices(), [&](Value *Ix) {
          return isKnownNonNegative(Ix, SimplifyQuery(DL));
        });
      Ok = NonNeg && forwardFrom(G->getPointerOperand(), R, D + 1);
    } else if (auto *PN = dyn_cast<PHINode>(P)) {
      Ok = all_of(PN->incoming_values(),
                  [&](Value *In) { return forwardFrom(In, R, D + 1); });
    } else if (auto *SI = dyn_cast<SelectInst>(P)) {
      Ok = forwardFrom(SI->getTrueValue(), R, D + 1) &&
           forwardFrom(SI->getFalseValue(), R, D + 1);
    }
    FwdMemo[Key] = Ok;
    return Ok;
  }

  // A non-negative constant D with Hi - Lo == D (so Lo <= Hi for every
  // object smaller than 2^62 bytes).
  bool constLE(const SCEV *Lo, const SCEV *Hi) {
    auto *D = dyn_cast_or_null<SCEVConstant>(minus(Hi, Lo));
    return D && !D->getAPInt().isNegative() &&
           D->getAPInt().ule(APInt::getOneBitSet(64, 62).zextOrTrunc(
               D->getAPInt().getBitWidth()));
  }

  bool CurEqExit = false; // [LLM-generated] round 6: access in a p != end loop
  struct Hit {
    Value *Base, *Len;
    uint64_t Esz, Str;
    SmallVector<Instruction *, 4> Accs;
    bool Store = false;
    unsigned Shape = 0;
    int64_t BaseOff = 0; // [LLM-generated] round 6: base is Base + BaseOff bytes
    bool LenEnd = false; // [LLM-generated] round 6: Len is an end pointer
  };
  enum : unsigned {
    SH_PtrRange = 1,
    SH_Call = 2,
    SH_LoopEC = 4,
    SH_Coind = 8,
    SH_Countdown = 16,
    SH_EqLatch = 32
  };

  /// [LLM-generated] Round 7: the eq exit test \p Br is the only way out of
  /// \p L (see the p != end rules); otherwise the valid-range assumption.
  DenseMap<Loop *, bool> OnlyExitCache;
  bool orderOK(Loop *L, CondBrInst *Br) {
    auto It = OnlyExitCache.find(L);
    bool Only;
    if (It != OnlyExitCache.end()) {
      Only = It->second;
    } else {
      Only = true;
      for (BasicBlock *B : L->blocks())
        for (Instruction &I : *B)
          if (!isGuaranteedToTransferExecutionToSuccessor(&I)) {
            Only = false;
            break;
          }
      OnlyExitCache[L] = Only;
    }
    // [LLM-generated] Round 8: the single-exit argument relies on forward
    // progress and inbounds poison (language rules), so it counts as the
    // range-order assumption.
    if (Only && L->getExitingBlock() == Br->getParent() && InferRangeOrder) {
      ++S.OrderAssumed;
      return true;
    }
    // Or the entry guards order the start before E (after it, counting
    // down) and E - start is a multiple of the step: step 1, or both known
    // aligned to it.
    if (auto *IC = dyn_cast<ICmpInst>(Br->getCondition()))
      for (unsigned XI : {0u, 1u}) {
        auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(IC->getOperand(XI)));
        const SCEV *ES = SE.getSCEV(IC->getOperand(1 - XI));
        if (!XR || XR->getLoop() != L || !XR->isAffine() ||
            !SE.isLoopInvariant(ES, L))
          continue;
        auto *St = dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE));
        if (!St || St->getAPInt().isZero() ||
            St->getAPInt().getSignificantBits() > 16)
          continue;
        int64_t StV = St->getAPInt().getSExtValue();
        uint64_t A = StV < 0 ? -StV : StV;
        bool Whole = A == 1;
        if (!Whole && isPowerOf2_64(A)) {
          unsigned TZ = Log2_64(A);
          Whole = SE.getMinTrailingZeros(XR->getStart()) >= TZ &&
                  SE.getMinTrailingZeros(ES) >= TZ;
        }
        // (A rotated test X = phi + step: phi0 < E gives X0 <= E, the
        // recurrence not wrapping.)
        const SCEV *Prev = SE.getMinusSCEV(XR->getStart(), St);
        bool NW = XR->hasNoSelfWrap() || XR->hasNoUnsignedWrap();
        if (Whole &&
            (SE.isLoopEntryGuardedByCond(
                 L, StV > 0 ? ICmpInst::ICMP_ULE : ICmpInst::ICMP_UGE,
                 XR->getStart(), ES) ||
             (NW && SE.isLoopEntryGuardedByCond(
                        L, StV > 0 ? ICmpInst::ICMP_ULT : ICmpInst::ICMP_UGT,
                        Prev, ES)))) {
          ++S.OrderProved;
          return true;
        }
        // [LLM-generated] Round 13: E = gep inbounds/nuw S0, off with off != 0
        // (nuw) or off > 0 (inbounds) on entry: S0 <u E; E - S0 a multiple of
        // the step (SCEV). S0 is the start (or, for a rotated test X = phi +
        // step, the start minus one step).
        if (InferShapes13 && StV > 0) {
          auto *EG = dyn_cast<GEPOperator>(IC->getOperand(1 - XI));
          Instruction *Ctx = &*L->getHeader()->getFirstNonPHIIt();
          if (EG && EG->getNumIndices() == 1 && L->getLoopPredecessor())
            for (const SCEV *S0S : {(const SCEV *)XR->getStart(), (const SCEV *)Prev}) {
              if (SE.getSCEV(EG->getPointerOperand()) != S0S)
                continue;
              const SCEV *D = SE.getMinusSCEV(ES, S0S);
              if (isa<SCEVCouldNotCompute>(D) || SE.getConstantMultiple(D).urem(A) != 0)
                continue;
              Value *Off = EG->getOperand(1);
              bool Ok = (EG->hasNoUnsignedWrap() && nzByGuard(Off, Ctx)) ||
                        (EG->isInBounds() && posByGuard(Off, Ctx));
              if (Ok) {
                ++S.OrderProved;
                return true;
              }
            }
        }
        // [LLM-generated] Round 10: the start and E are a proven begin/end
        // pair (field or caller contract) whose element size the step
        // divides: start <= E and E - start a whole number of steps. A
        // rotated test (X = phi + step) needs start != E on entry too.
        if (CurContracts && St && !St->getAPInt().isZero() &&
            St->getAPInt().getSignificantBits() <= 16) {
          Value *EV = IC->getOperand(1 - XI);
          auto Val = [](const SCEV *X) -> Value * {
            auto *U = dyn_cast<SCEVUnknown>(X);
            return U ? U->getValue() : nullptr;
          };
          for (bool Rot : {false, true}) {
            Value *S0 = Rot ? Val(Prev) : Val(XR->getStart());
            if (!S0 || !S0->getType()->isPointerTy())
              continue;
            bool Pair = StV > 0 ? endPairAt(S0, EV, A, Br) : endPairAt(EV, S0, A, Br);
            if (Pair && (!Rot || SE.isLoopEntryGuardedByCond(
                                    L, ICmpInst::ICMP_NE, Prev, ES))) {
              ++S.OrderContract;
              return true;
            }
          }
        }
      }
    if (InferRangeOrder) {
      ++S.OrderAssumed;
      return true;
    }
    return false;
  }

  /// [LLM-generated] Round 7: front()/back() after !empty().
  /// - n != 0 with an access at d (size sz): n >= 1, so [d, d + sz) lies in
  ///   [d, d + n * sz). Proved; the strength says how d and n are paired
  ///   (loaded pair, used param), unpaired otherwise.
  /// - b != e (pointers) with an access at b (front) or at e - sz (back):
  ///   [b, e) is a valid range of sz-byte elements only under the
  ///   valid-range assumption (-cheri-infer-bounds-range-order: b <= e and
  ///   e - b a multiple of sz); then b + sz <= e. Limit e - b.
  bool lenEvidence(Value *D, Value *X) {
    const SCEV *XS = SE.getSCEV(X);
    for (Instruction &I : instructions(F)) {
      SmallVector<Acc, 2> As;
      accessesOf(I, As);
      for (const Acc &A : As) {
        const SCEV *PS = SE.getSCEV(A.Ptr);
        auto *B = dyn_cast<SCEVUnknown>(SE.getPointerBase(PS));
        if (!B || B->getValue() != D)
          continue;
        auto Has = [&](const SCEV *E) {
          return SCEVExprContains(E, [&](const SCEV *Y) {
            if (Y == XS)
              return true;
            if (auto *C = dyn_cast<SCEVCastExpr>(Y))
              return C->getOperand(0) == XS;
            return false;
          });
        };
        if (Has(PS) || Has(A.Size))
          return true;
      }
    }
    return false;
  }

  bool endsPaired(Value *P, Value *Q) {
    if (isa<Argument>(P) && isa<Argument>(Q))
      return true;
    auto *LP = dyn_cast<LoadInst>(P), *LQ = dyn_cast<LoadInst>(Q);
    if (!LP || !LQ || LP->isVolatile() || LQ->isVolatile())
      return false;
    const SCEV *AP = SE.getSCEV(LP->getPointerOperand());
    const SCEV *AQ = SE.getSCEV(LQ->getPointerOperand());
    return SE.getPointerBase(AP) == SE.getPointerBase(AQ) &&
           isa<SCEVConstant>(SE.getMinusSCEV(AQ, AP)) && AP != AQ;
  }

  // [LLM-generated] Round 9: a library hardening trap (llvm.trap,
  // __builtin_verbose_trap, libc++'s verbose abort), not assert() or abort().
  static bool hardeningTrap(CallBase *CB) {
    if (auto *II = dyn_cast<IntrinsicInst>(CB))
      return II->getIntrinsicID() == Intrinsic::trap ||
             II->getIntrinsicID() == Intrinsic::ubsantrap;
    Function *Fn = CB->getCalledFunction();
    return Fn && Fn->getName().contains("libcpp_verbose_abort");
  }

  bool tryNonEmpty(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC) {
    if (!InferNonEmpty)
      return false;
    Value *X = IC->getOperand(0), *Y = IC->getOperand(1);
    BasicBlock *Ok = Br->getSuccessor(IC->getPredicate() == ICmpInst::ICMP_EQ);
    BasicBlock *Fail = Br->getSuccessor(IC->getPredicate() != ICmpInst::ICMP_EQ);
    if (Ok == Fail)
      return false;
    bool Ptr = X->getType()->isPointerTy();
    // [LLM-generated] Round 10: without the range-order assumption, b != e
    // only with (b, e) a proven begin/end contract.
    if (Ptr && (isa<Constant>(X) || isa<Constant>(Y) ||
                (!InferRangeOrder && !endContract(X, Y, 1) &&
                 !endContract(Y, X, 1))))
      return false;
    if (!Ptr) {
      if (isa<ConstantInt>(X))
        std::swap(X, Y);
      auto *Z = dyn_cast<ConstantInt>(Y);
      if (!Z || !Z->isZero() || isa<Constant>(X))
        return false;
    }
    BasicBlockEdge E(&BB, Ok);
    SmallVector<Hit, 4> Hits;
    CallBase *NoRet = nullptr;
    bool AbortFail = !Ptr && failKind(&BB, Ok, Fail, NoRet) == FK_Abort &&
                     NoRet && hardeningTrap(NoRet);
    for (Instruction &I : instructions(F)) {
      SmallVector<Acc, 2> As;
      accessesOf(I, As);
      for (const Acc &A : As) {
        if (!DT.dominates(E, I.getParent()))
          continue;
        auto *SzC = dyn_cast<SCEVConstant>(A.Size);
        if (!SzC || SzC->getAPInt().isZero() ||
            SzC->getAPInt().getActiveBits() > 16)
          continue;
        uint64_t Sz = SzC->getAPInt().getZExtValue();
        const SCEV *PS = SE.getSCEV(A.Ptr);
        if (Ptr) {
          for (unsigned K : {0u, 1u}) {
            Value *P = K ? Y : X, *Q = K ? X : Y;
            if (P->getType() != A.Ptr->getType())
              continue;
            // Only a begin/end pair: two fields of one object (loads at
            // constant offsets from the same base) or two parameters.
            uint64_t SzE = Sz;
            if (InferRangeOrder ? !endsPaired(P, Q) : !endContract(P, Q, SzE))
              continue;
            bool Front = PS == SE.getSCEV(P);
            bool Back = !Front && PS == SE.getMinusSCEV(SE.getSCEV(Q), SzC);
            if (!Front && !Back)
              continue;
            ++(InferRangeOrder ? S.OrderAssumed : S.OrderContract);
            ++S.NonEmptyPtr;
            addHit(Hits, P, Q, 1, memannot::IS_Unpaired, A, SH_PtrRange, 0,
                   /*LenEnd=*/true);
            break;
          }
          continue;
        }
        // n != 0: the access exactly at a pointer d (no offset).
        auto *B0 = dyn_cast<SCEVUnknown>(PS);
        if (!B0 || X->getType()->getIntegerBitWidth() >
                       DL.getIndexTypeSizeInBits(A.Ptr->getType()))
          continue;
        Value *D = B0->getValue();
        // n must act as d's length somewhere in the function (an offset or a
        // length of an access based on d mentions n: d[n - 1], d[n >> 1],
        // memcpy(d, .., n)); a flag or a divisor tested against 0 is not a
        // bounds check.
        // [LLM-generated] Round 9: or the test guards a trap (a hardening
        // assert): the compare exists only as a check.
        if (!lenEvidence(D, X) && !AbortFail)
          continue;
        MatchR M = matchBase(D, X, Sz, false, Br);
        // Round 8: proven-only, an unpaired label (n >= 1 is all the fact
        // needs; the pairing is not claimed).
        if (!M.Str && InferUnpaired && !M.Wrap)
          M.Str = memannot::IS_Unpaired;
        if (!M.Str)
          continue;
        ++S.NonEmptyInt;
        addHit(Hits, D, X, Sz, M.Str, A, 0);
      }
    }
    if (Hits.empty())
      return false;
    Hit *Best = &Hits[0];
    for (Hit &H : Hits)
      if ((H.Str != memannot::IS_Unpaired && Best->Str == memannot::IS_Unpaired) ||
          H.Accs.size() > Best->Accs.size())
        Best = &H;
    Best->Shape |= SH_EqLatch;
    matchedRange(BB, Br, IC, Ok, Fail, *Best);
    return true;
  }

  bool tryRange(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC, unsigned Edges,
                Value *Sibling) {
    (void)Sibling;
    bool Rel = IC->isRelational();
    CmpInst::Predicate P = IC->getPredicate();
    Loop *L = LI.getLoopFor(&BB);
    for (bool TrueEdge : {true, false}) {
      if (!(Edges & (TrueEdge ? 1 : 2)))
        continue;
      BasicBlock *Ok = Br->getSuccessor(TrueEdge ? 0 : 1);
      BasicBlock *Fail = Br->getSuccessor(TrueEdge ? 1 : 0);
      // Relational reading on this edge: V < Lim (Strict) / V <= Lim.
      std::optional<Orient> O;
      if (Rel) {
        CmpInst::Predicate Q = TrueEdge ? P : CmpInst::getInversePredicate(P);
        Orient X;
        X.Ok = Ok;
        X.Fail = Fail;
        X.Signed = ICmpInst::isSigned(Q);
        Value *A = IC->getOperand(0), *B = IC->getOperand(1);
        bool Good = true;
        switch (ICmpInst::getUnsignedPredicate(Q)) {
        case ICmpInst::ICMP_ULT: X.V = A, X.Lim = B, X.Strict = true; break;
        case ICmpInst::ICMP_ULE: X.V = A, X.Lim = B, X.Strict = false; break;
        case ICmpInst::ICMP_UGT: X.V = B, X.Lim = A, X.Strict = true; break;
        case ICmpInst::ICMP_UGE: X.V = B, X.Lim = A, X.Strict = false; break;
        default: Good = false;
        }
        Value *PE, *PP;
        uint64_t PD;
        // [LLM-generated] Round 6: K <= end - p (a constant needed length).
        bool KDiff = Good && InferUnpaired && isa<ConstantInt>(X.V) &&
                     !cast<ConstantInt>(X.V)->isNegative() &&
                     X.Lim->getType()->isIntegerTy() &&
                     ptrDiffParts(X.Lim, PE, PP, PD);
        if (Good && (!isa<Constant>(X.V) || KDiff) &&
            (!X.Signed || X.V->getType()->isPointerTy() || KDiff ||
             nonNeg(X.V, Br)))
          O = X;
      }
      // Loop exit reading: the iteration count of this exiting block.
      const SCEV *EC = nullptr;
      bool EqExit = false; // [LLM-generated] round 6: p != end exit test
      if (Edges == 3 && L && L->contains(Ok) && !L->contains(Fail) &&
          L->getLoopLatch() && DT.dominates(&BB, L->getLoopLatch())) {
        EqExit = IC->isEquality() && InferUnpaired &&
                 IC->getOperand(0)->getType()->isPointerTy();
        // The compare must test an induction of this loop (a counter or a
        // cursor). A sentinel test of loaded data (`while (t->key != 0)`)
        // can have an exit count too (SCEV simulates a constant table), but
        // it is not a bounds check.
        bool IV = any_of(IC->operands(), [&](Value *X) {
          auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X));
          return XR && XR->getLoop() == L;
        });
        const SCEV *X =
            IV ? SE.getExitCount(L, &BB, ScalarEvolution::SymbolicMaximum)
               : SE.getCouldNotCompute();
        if (!isa<SCEVCouldNotCompute>(X) && X->getType()->isIntegerTy())
          EC = X;
      }
      if (!O && !EC && !EqExit)
        continue;
      BasicBlockEdge E(&BB, Ok);
      SmallVector<Hit, 4> Hits;
      for (Instruction &I : instructions(F)) {
        SmallVector<Acc, 2> As;
        accessesOf(I, As);
        if (As.empty())
          continue;
        bool Dom = DT.dominates(E, I.getParent());
        bool InL = EC && LI.getLoopFor(I.getParent()) == L;
        bool InLE = EqExit && L->contains(&I);
        bool InOk = O && I.getParent() == Ok; // round 9: lowerPtr via a phi
        if (!Dom && !InL && !InLE && !InOk)
          continue;
        for (const Acc &A : As)
          {
            CurEqExit = InLE;
            rangeAccess(A, O ? &*O : nullptr, Dom, InL ? EC : nullptr, L, IC,
                        Br, Hits);
            CurEqExit = false;
          }
      }
      if (Hits.empty() && O && Rel && InferUnpaired)
        loopPtrLt(*O, L, &BB, IC, Br, Hits);
      // [LLM-generated] Audit fix: drop hits already in range without the
      // compare (implied by the index width).
      Hits.erase(llvm::remove_if(Hits,
                                 [&](const Hit &H) {
                                   if (!hitAlreadyFits(H))
                                     return false;
                                   SawImpliedWidth = true;
                                   return true;
                                 }),
                 Hits.end());
      if (Hits.empty())
        continue;
      // One marker per check: prefer a paired limit (round 6), then a
      // written base, then the most accesses.
      Hit *Best = &Hits[0];
      auto Paired = [](const Hit &H) {
        return H.Str != memannot::IS_Unpaired;
      };
      for (Hit &H : Hits)
        if ((Paired(H) && !Paired(*Best)) ||
            (Paired(H) == Paired(*Best) &&
             ((H.Store && !Best->Store) ||
              (H.Store == Best->Store && H.Accs.size() > Best->Accs.size()))))
          Best = &H;
      if (!Rel)
        Best->Shape |= SH_EqLatch;
      matchedRange(BB, Br, IC, Ok, Fail, *Best);
      return true;
    }
    return false;
  }

  // [LLM-generated] Round 9: a pointer loop X <u E (E loop-invariant) in the
  // exiting block BB that dominates the only latch, with the in-loop edge Ok.
  // Header phi Ph = {S0, +, st} (st a power of two, no wrap), X = Ph + x0,
  // an access at Ph + d (d >= 0, constant size sz) in L itself. E - S0 is a
  // multiple of st (SCEV multiple, or both aligned to st), so a passed test
  // gives Ph + x0 + st <= E.
  //  - access dominated by Ok: needs d + sz <= x0 + st;
  //  - otherwise iteration i >= 1 follows a passed test: d + sz <= x0, and
  //    iteration 0 needs the loop entry guarded by S0 + d + sz <= E
  //    (S0 <u E proved at entry and d + sz <= st).
  // The accesses lie in [S0, E): limit E - S0 (unpaired). Nothing here
  // assumes the range is valid: every bound is a test or a flag in the IR.
  void loopPtrLt(const Orient &O, Loop *L, BasicBlock *BB, ICmpInst *IC,
                 CondBrInst *Br, SmallVectorImpl<Hit> &Hits) {
    if (!L || !O.Strict || O.Signed || !O.V->getType()->isPointerTy() ||
        !L->contains(O.Ok) || L->contains(O.Fail) || !L->getLoopLatch() ||
        !DT.dominates(BB, L->getLoopLatch()) || !L->getLoopPredecessor())
      return;
    (void)IC;
    Value *E = O.Lim;
    const SCEV *ES = SE.getSCEV(E);
    if (!SE.isLoopInvariant(ES, L) || E->getType() != O.V->getType())
      return;
    auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(O.V));
    if (!XR || XR->getLoop() != L || !XR->isAffine())
      return;
    auto *StC = dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE));
    if (!StC || !StC->getAPInt().isStrictlyPositive() ||
        !StC->getAPInt().isPowerOf2() || StC->getAPInt().ugt(4096))
      return;
    uint64_t St = StC->getAPInt().getZExtValue();
    BasicBlock *Pred = L->getLoopPredecessor();
    for (PHINode &Ph : L->getHeader()->phis()) {
      if (Ph.getType() != E->getType())
        continue;
      auto *PhR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(&Ph));
      if (!PhR || PhR->getLoop() != L || PhR->getStepRecurrence(SE) != StC ||
          !(PhR->hasNoUnsignedWrap() || PhR->hasNoSelfWrap()))
        continue;
      auto *X0C = dyn_cast<SCEVConstant>(SE.getMinusSCEV(XR, PhR));
      if (!X0C || X0C->getAPInt().isNegative() ||
          X0C->getAPInt().getActiveBits() > 32)
        continue;
      int64_t X0 = X0C->getAPInt().getSExtValue();
      if (X0 % int64_t(St))
        continue; // X itself must stay a multiple of st away from E
      Value *S0 = Ph.getIncomingValueForBlock(Pred);
      const SCEV *S0S = SE.getSCEV(S0);
      // E - S0 is a multiple of st.
      bool Mult = false;
      const SCEV *Diff = SE.getMinusSCEV(ES, S0S);
      if (!isa<SCEVCouldNotCompute>(Diff) &&
          SE.getConstantMultiple(Diff).urem(St) == 0)
        Mult = true;
      if (!Mult)
        Mult = getKnownAlignment(S0, DL, Pred->getTerminator(), nullptr, &DT)
                       .value() >= St &&
               getKnownAlignment(E, DL, Br, nullptr, &DT).value() >= St;
      if (!Mult && InferShapes13)
        if (auto C = capRebaseDiff(E, S0); C && *C > 0 && *C % int64_t(St) == 0)
          Mult = true;
      if (!Mult)
        continue;
      bool EntryLt = SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_ULT, S0S, ES);
      if (!EntryLt && !isa<SCEVCouldNotCompute>(Diff)) {
        // E = gep inbounds/nuw S0, off with off > 0 at entry: E >u S0.
        auto *EG = dyn_cast<GEPOperator>(E);
        EntryLt = EG && (EG->isInBounds() || EG->hasNoUnsignedWrap()) &&
                  EG->getPointerOperand() == S0 && EG->getNumIndices() == 1 &&
                  (SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_SGT, Diff,
                                               SE.getZero(Diff->getType())) ||
                   posByGuard(EG->getOperand(1),
                              &*L->getHeader()->getFirstNonPHIIt()));
      }
      unsigned Before = Hits.size();
      for (BasicBlock *LB : L->blocks()) {
        if (LI.getLoopFor(LB) != L)
          continue;
        for (Instruction &I : *LB) {
          SmallVector<Acc, 2> As;
          accessesOf(I, As);
          for (const Acc &A : As) {
            auto *SzC = dyn_cast<SCEVConstant>(A.Size);
            if (!SzC || A.Ptr->getType() != E->getType() ||
                SzC->getAPInt().getActiveBits() > 32)
              continue;
            auto *DC = dyn_cast<SCEVConstant>(
                SE.getMinusSCEV(SE.getSCEV(A.Ptr), PhR));
            if (!DC || DC->getAPInt().isNegative() ||
                DC->getAPInt().getActiveBits() > 32)
              continue;
            int64_t D = DC->getAPInt().getSExtValue();
            int64_t Sz = SzC->getAPInt().getSExtValue();
            bool Dom = DT.dominates(BasicBlockEdge(BB, O.Ok), LB);
            bool Ok = Dom ? D + Sz <= X0 + int64_t(St)
                          : (D + Sz <= X0 && EntryLt && D + Sz <= int64_t(St));
            if (!Ok)
              continue;
            uint64_t Str = matchEndFieldPair(S0, E)
                               ? uint64_t(memannot::IS_FieldPair)
                               : uint64_t(memannot::IS_Unpaired);
            addHit(Hits, S0, E, 1, Str, A,
                   SH_LoopEC | SH_PtrRange, 0, /*LenEnd=*/true);
          }
        }
      }
      if (Hits.size() > Before) {
        ++S.LoopPtrLt;
        return;
      }
    }
  }

  // [LLM-generated] Reject inflated unpaired recovered checks whose limit is
  // a positive constant offset past a paired end/length field or length arg
  // (e.g. s->end + 4 or n + 4): the extent must come from the paired field or
  // parameter, never from the buggy overrun expression.
  bool isInflatedUnpairedLimit(Value *Base, Value *Len, uint64_t Str,
                               bool LenEnd) {
    if (Str != memannot::IS_Unpaired || !Len)
      return false;
    if (LenEnd) {
      if (auto *G = dyn_cast<GEPOperator>(Len->stripPointerCasts())) {
        APInt Off(64, 0);
        if (G->accumulateConstantOffset(DL, Off) && Off.isStrictlyPositive()) {
          Value *LimBase = G->getPointerOperand()->stripPointerCasts();
          if (matchEndFieldPair(Base, LimBase))
            return true;
          if (auto *LI = dyn_cast<LoadInst>(LimBase))
            if (LI->getMetadata(memannot::StructFieldMD))
              return true;
          if (isa<Argument>(LimBase))
            return true;
        }
      }
      return false;
    }
    if (auto *BO = dyn_cast<BinaryOperator>(Len)) {
      if (BO->getOpcode() == Instruction::Add) {
        if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1));
            C && C->getValue().isStrictlyPositive()) {
          Value *Inner = BO->getOperand(0);
          if (auto *Cast = dyn_cast<CastInst>(Inner))
            Inner = Cast->getOperand(0);
          if (isa<Argument>(Inner))
            return true;
          if (auto *LI = dyn_cast<LoadInst>(Inner))
            if (LI->getMetadata(memannot::StructFieldMD))
              return true;
        }
      }
    }
    return false;
  }

  void addHit(SmallVectorImpl<Hit> &Hits, Value *Base, Value *Len,
              uint64_t Esz, uint64_t Str, const Acc &A, unsigned Shape,
              int64_t BaseOff = 0, bool LenEnd = false) {
    if (isInflatedUnpairedLimit(Base, Len, Str, LenEnd))
      return;
    for (Hit &H : Hits)
      if (H.Base == Base && H.Len == Len && H.Esz == Esz &&
          H.BaseOff == BaseOff && H.LenEnd == LenEnd) {
        if (!is_contained(H.Accs, A.I))
          H.Accs.push_back(A.I);
        H.Store |= A.IsStore;
        H.Shape |= Shape;
        return;
      }
    Hit H{Base, Len, Esz, Str, {A.I}, A.IsStore, Shape, BaseOff, LenEnd};
    Hits.push_back(H);
  }

  // [LLM-generated] Audit fix: every access of H already lies in
  // [Base, Base + Len * Esz) from the index width, without a compare.
  bool hitAlreadyFits(const Hit &H) {
    if (H.LenEnd || !H.Len->getType()->isIntegerTy() || H.Accs.empty())
      return false;
    for (Instruction *Acc : H.Accs) {
      Value *Ptr = nullptr;
      Type *Ty = nullptr;
      if (auto *Ld = dyn_cast<LoadInst>(Acc)) {
        Ptr = Ld->getPointerOperand();
        Ty = Ld->getType();
      } else if (auto *St = dyn_cast<StoreInst>(Acc)) {
        Ptr = St->getPointerOperand();
        Ty = St->getValueOperand()->getType();
      } else
        return false;
      uint64_t Sz = DL.getTypeStoreSize(Ty).getFixedValue();
      const SCEV *PS = SE.getSCEV(Ptr);
      const SCEV *BS = SE.getSCEV(H.Base);
      if (H.BaseOff)
        BS = SE.getAddExpr(
            BS, SE.getConstant(DL.getIndexType(H.Base->getType()), H.BaseOff));
      const SCEV *Off = minus(PS, BS);
      if (!Off)
        return false;
      Value *Idx = nullptr;
      if (auto *U = dyn_cast<SCEVUnknown>(Off))
        Idx = U->getValue();
      else if (auto *Z = dyn_cast<SCEVZeroExtendExpr>(Off)) {
        if (auto *U = dyn_cast<SCEVUnknown>(Z->getOperand()))
          Idx = U->getValue();
      } else if (auto *T = dyn_cast<SCEVTruncateExpr>(Off)) {
        if (auto *U = dyn_cast<SCEVUnknown>(T->getOperand()))
          Idx = U->getValue();
      }
      if (!Idx) {
        if (auto *G = dyn_cast<GetElementPtrInst>(Ptr->stripPointerCasts())) {
          unsigned VarOp = 1;
          if (auto *Z = dyn_cast<ConstantInt>(G->getOperand(1));
              Z && Z->isZero() && G->getNumIndices() >= 2 &&
              isa<ArrayType>(G->getSourceElementType()))
            VarOp = 2;
          if (G->getNumOperands() > VarOp &&
              !isa<Constant>(G->getOperand(VarOp)))
            Idx = G->getOperand(VarOp);
        }
      }
      if (!Idx || !idxAlreadyFits(Idx, H.Len, /*Strict=*/true, H.Esz, Sz))
        return false;
    }
    return true;
  }

  // [LLM-generated] Round 9: lower bound, Q < P then an access at P + d
  // (d < 0, d + size <= 0): `*--p` after p > first. P - Q is a positive
  // multiple of m (SCEV multiple or the alignment of both), so P - Q >= m >=
  // -d and the access lies in [Q, P). Limit P - Q (unpaired). The access is
  // dominated by the in-range edge, or sits in the in-range successor itself
  // at Ph + d where Ph is a phi whose value on this edge is P (a rotated
  // loop: each incoming value has its own test).
  bool lowerPtr(const Acc &A, const Orient *O, bool Dom, BasicBlock *BB,
                CondBrInst *Br, SmallVectorImpl<Hit> &Hits, unsigned Shape) {
    if (!O || !InferUnpaired || !O->Strict || O->Signed ||
        !O->V->getType()->isPointerTy() ||
        O->Lim->getType() != A.Ptr->getType() ||
        O->V->getType() != A.Ptr->getType())
      return false;
    bool InOk = A.I->getParent() == O->Ok;
    if (!Dom && !InOk)
      return false;
    const SCEV *PS = SE.getSCEV(A.Ptr);
    auto *SzC = dyn_cast<SCEVConstant>(A.Size);
    const SCEV *LS = SE.getSCEV(O->Lim);
    auto *DC = Dom ? dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, LS)) : nullptr;
    PHINode *PathPh = nullptr;
    if (!DC && InOk)
      for (PHINode &Ph : O->Ok->phis()) {
        if (Ph.getBasicBlockIndex(BB) < 0 ||
            Ph.getIncomingValueForBlock(BB) != O->Lim)
          continue;
        if ((DC = dyn_cast<SCEVConstant>(
                 SE.getMinusSCEV(PS, SE.getSCEV(&Ph))))) {
          PathPh = &Ph;
          break;
        }
      }
    if (!SzC || !DC || !DC->getAPInt().isNegative() ||
        DC->getAPInt().getSignificantBits() > 32)
      return false;
    int64_t D = DC->getAPInt().getSExtValue();
    int64_t Sz = SzC->getAPInt().getSExtValue();
    uint64_t M = 1;
    const SCEV *Diff = SE.getMinusSCEV(LS, SE.getSCEV(O->V));
    if (!isa<SCEVCouldNotCompute>(Diff)) {
      APInt CM = SE.getConstantMultiple(Diff);
      if (CM.getActiveBits() <= 32)
        M = CM.getZExtValue();
    }
    Align AQ = getKnownAlignment(O->V, DL, Br, nullptr, &DT);
    Align AL = getKnownAlignment(O->Lim, DL, Br, nullptr, &DT);
    M = std::max<uint64_t>(M, std::min(AQ, AL).value());
    if (D + Sz > 0 || uint64_t(-D) > M)
      return false;
    // [LLM-generated] Audit fix: a rotated-loop lowerPtr is labeled only
    // when every incoming value of the phi has its own test (each
    // iteration's access is dominated by that iteration's test).
    if (PathPh) {
      if (!allIncomingTested(PathPh, O, BB))
        return false;
      PathOnly.insert(A.I); // fact on this path only: never a guard
    }
    addHit(Hits, O->V, O->Lim, 1, memannot::IS_Unpaired, A,
           Shape | SH_PtrRange, 0, /*LenEnd=*/true);
    ++S.LowerPtr;
    return true;
  }

  void rangeAccess(const Acc &A, const Orient *O, bool Dom, const SCEV *EC,
                   Loop *L, ICmpInst *IC, CondBrInst *Br,
                   SmallVectorImpl<Hit> &Hits) {
    const SCEV *PS = SE.getSCEV(A.Ptr);
    auto *B0 = dyn_cast<SCEVUnknown>(SE.getPointerBase(PS));
    if (!B0)
      return;
    Value *Root = B0->getValue();
    const SCEV *Off = minus(PS, B0);
    if (!Off)
      return;
    Type *IT = Off->getType();
    unsigned Shape = A.ViaCall ? SH_Call : 0;
    if (lowerPtr(A, O, Dom, IC->getParent(), Br, Hits, Shape))
      return;
    // 1. Direct: the access ends at or below the compared value.
    // [LLM-generated] Round 6: K (+1 if strict) <= (E - P) / Div with the
    // access at P + c, c + size <= K * Div: the accesses lie in [P, E).
    if (Dom && O && InferUnpaired && isa<ConstantInt>(O->V)) {
      Value *PE, *PP;
      uint64_t Div;
      auto *SzC = dyn_cast<SCEVConstant>(A.Size);
      if (SzC && ptrDiffParts(O->Lim, PE, PP, Div) &&
          PP->getType() == A.Ptr->getType()) {
        uint64_t K = cast<ConstantInt>(O->V)->getZExtValue() + (O->Strict ? 1 : 0);
        auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, SE.getSCEV(PP)));
        if (D && !D->getAPInt().isNegative() && K < (1u << 20) &&
            D->getAPInt().getZExtValue() + SzC->getAPInt().getZExtValue() <=
                K * Div) {
          uint64_t Str = memannot::IS_Unpaired;
          if (matchEndFieldPair(PP, PE))
            Str = memannot::IS_FieldPair;
          else if (InferPtrDiff && ptrDiffPair(PP, O->Lim, Div))
            Str = memannot::IS_PtrDiff;
          addHit(Hits, PP, O->Lim, Div, Str, A, Shape | SH_PtrRange);
          ++S.KDiff;
        }
      }
    }
    if (Dom && O && !isa<Constant>(O->V)) {
      if (O->V->getType()->isPointerTy()) {
        // (b) [p', p' + size) <= V (+1 if strict) <= Lim = gep(R, n).
        const SCEV *VS = SE.getSCEV(O->V);
        if (O->Strict)
          VS = SE.getAddExpr(VS, SE.getOne(IT));
        const SCEV *End = SE.getAddExpr(PS, A.Size);
        auto *LG = dyn_cast<GEPOperator>(O->Lim->stripPointerCasts());
        if (constLE(End, VS) && LG && LG->getNumIndices() == 1 &&
            LG->getOperand(1)->getType()->isIntegerTy() &&
            forwardFrom(A.Ptr, LG->getPointerOperand())) {
          Value *R = LG->getPointerOperand();
          uint64_t Esz =
              DL.getTypeAllocSize(LG->getSourceElementType()).getFixedValue();
          if (Esz) {
            MatchR M = matchBase(R, LG->getOperand(1), Esz, false, Br);
            if (!M.Str && InferUnpaired)
              M.Str = memannot::IS_Unpaired;
            if (M.Str) {
              addHit(Hits, R, LG->getOperand(1), Esz, M.Str, A,
                     Shape | SH_PtrRange);
              return;
            }
          }
        }
        // [LLM-generated] Round 7: p + k <= E (p + k < E) with E unrelated
        // to p (ip6opt "opt + 2 > lim", a walk pointer): the access at
        // p + c ends at or below p + k (+1). p + k is an inbounds or nuw gep
        // of p with k >= 0, so p <= p + k <= E: the accesses lie in [p, E).
        // Limit E - p (unpaired).
        if (InferUnpaired && constLE(End, VS) &&
            O->Lim->getType() == Root->getType()) {
          auto *VG = dyn_cast<GEPOperator>(O->V);
          auto *KC = dyn_cast<SCEVConstant>(
              SE.getMinusSCEV(SE.getSCEV(O->V), SE.getSCEV(Root)));
          auto *OC = dyn_cast<SCEVConstant>(Off);
          if (VG && (VG->isInBounds() || VG->hasNoUnsignedWrap()) && KC &&
              OC && !KC->getAPInt().isNegative() &&
              !OC->getAPInt().isNegative() &&
              KC->getAPInt().getActiveBits() < 32 &&
              SE.getPointerBase(SE.getSCEV(O->V)) == B0) {
            uint64_t Str = (matchEndFieldPair(Root, O->Lim) ||
                            matchEndFieldPair(O->V, O->Lim))
                               ? uint64_t(memannot::IS_FieldPair)
                               : uint64_t(memannot::IS_Unpaired);
            addHit(Hits, Root, O->Lim, 1, Str, A,
                   Shape | SH_PtrRange, 0, /*LenEnd=*/true);
            ++S.PtrPlusK;
            return;
          }
        }
        // [LLM-generated] Round 6: p < E with E not derived from the base (a
        // parameter or loaded end). The access [p + c, p + c + size) ends at
        // or below E when c + size <= the common alignment a of p and E (E - p
        // is then a positive multiple of a), or c + size <= 1. The offset from
        // the root must be provably non-negative and non-wrapping; the
        // accesses then lie in [Root, E). Limit E - Root (unpaired).
        if (InferUnpaired && O->Strict) {
          auto *SzC = dyn_cast<SCEVConstant>(A.Size);
          auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, SE.getSCEV(O->V)));
          uint64_t Al = 1;
          if (SzC && D && !D->getAPInt().isNegative()) {
            Align AP = getKnownAlignment(O->V, DL, A.I, nullptr, &DT);
            if (auto *LdI = dyn_cast<LoadInst>(A.I); LdI && D->isZero())
              AP = std::max(AP, LdI->getAlign());
            if (auto *StI = dyn_cast<StoreInst>(A.I); StI && D->isZero())
              AP = std::max(AP, StI->getAlign());
            Align AE = getKnownAlignment(O->Lim, DL, Br, nullptr, &DT);
            Al = std::min(AP, AE).value();
          }
          bool OffOK = false;
          SmallPtrSet<const Value *, 16> Seen;
          if (auto *OC = dyn_cast<SCEVConstant>(Off))
            OffOK = !OC->getAPInt().isNegative();
          else if (auto *OR = dyn_cast<SCEVAddRecExpr>(Off)) {
            auto *PR = dyn_cast<SCEVAddRecExpr>(PS);
            auto *StC2 = dyn_cast<SCEVConstant>(OR->getStepRecurrence(SE));
            OffOK = OR->isAffine() && StC2 &&
                    StC2->getAPInt().isStrictlyPositive() &&
                    (OR->hasNoUnsignedWrap() || OR->hasNoSelfWrap() ||
                     (PR && (PR->hasNoUnsignedWrap() || PR->hasNoSelfWrap()))) &&
                    provedNN(OR->getStart(), Seen, 0);
          }
          if (SzC && D && OffOK &&
              D->getAPInt().getZExtValue() + SzC->getAPInt().getZExtValue() <=
                  std::max<uint64_t>(Al, 1) &&
              O->Lim->getType() == Root->getType()) {
            uint64_t Str = (matchEndFieldPair(Root, O->Lim) ||
                            matchEndFieldPair(O->V, O->Lim))
                               ? uint64_t(memannot::IS_FieldPair)
                               : uint64_t(memannot::IS_Unpaired);
            addHit(Hits, Root, O->Lim, 1, Str, A,
                   Shape | SH_PtrRange, 0, /*LenEnd=*/true);
            ++S.PtrLt;
            return;
          }
        }
      } else if (O->V->getType()->isIntegerTy() &&
                 O->V->getType()->getIntegerBitWidth() <=
                     IT->getIntegerBitWidth()) {
        // (d) and byte indices: off + size <= V (+1 if strict) <= Lim.
        const SCEV *VS = SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT);
        if (O->Strict)
          VS = SE.getAddExpr(VS, SE.getOne(IT));
        const SCEV *End = plus(Off, A.Size);
        // [LLM-generated] Round 7: a byte offset compared with a constant
        // (pp < parts + 4 as idx <= 15) and known to be a multiple of 2^tz
        // reaches at most the largest multiple of 2^tz below the bound K, so
        // an access of size <= 2^tz stays below K. Limit K bytes.
        // (Off is V itself under an unsigned compare with a small constant,
        // so it is in [0, K) on this edge.)
        if (End && isa<ConstantInt>(O->Lim) &&
            SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT) == Off)
          if (auto *SzC = dyn_cast<SCEVConstant>(A.Size)) {
            const APInt &LV = cast<ConstantInt>(O->Lim)->getValue();
            if (LV.getActiveBits() < 40 && !O->Signed) {
              uint64_t K = LV.getZExtValue() + (O->Strict ? 0 : 1); // Off < K
              uint32_t TZ =
                  std::min<uint32_t>(SE.getMinTrailingZeros(Off), 16);
              uint64_t Max = K ? ((K - 1) >> TZ) << TZ : 0;
              if (K && Max + SzC->getAPInt().getZExtValue() <= K) {
                Value *KC = ConstantInt::get(IT, K);
                MatchR M = matchBase(Root, KC, 1, false, Br);
                if (!M.Str && InferUnpaired)
                  M.Str = memannot::IS_Unpaired;
                if (M.Str) {
                  ++S.AlignedOff;
                  addHit(Hits, Root, KC, 1, M.Str, A, Shape);
                  return;
                }
              }
            }
          }
        // [LLM-generated] Round 7: the rest of a buffer, string::copy: the
        // access at Root + pos of length (Lim - pos) or umin(Lim - pos, ..)
        // after pos <= Lim (unsigned): it ends at or below Root + Lim (no
        // wrap: the length is at most the true difference Lim - pos).
        if (!O->Signed && O->Lim->getType()->isIntegerTy() &&
            O->Lim->getType()->getIntegerBitWidth() <= IT->getIntegerBitWidth() &&
            Off == SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT)) {
          const SCEV *LS = SE.getNoopOrZeroExtend(SE.getSCEV(O->Lim), IT);
          SmallVector<const SCEV *, 4> Parts;
          if (auto *UM = dyn_cast<SCEVUMinExpr>(A.Size))
            for (const SCEV *X : UM->operands())
              Parts.push_back(X);
          else
            Parts.push_back(A.Size);
          bool Rest = any_of(Parts, [&](const SCEV *X) {
            return X->getType() == IT && SE.getAddExpr(Off, X) == LS;
          });
          if (Rest) {
            MatchR M = matchBase(Root, O->Lim, 1, false, Br);
            if (!M.Str && InferUnpaired && !M.Wrap)
              M.Str = memannot::IS_Unpaired;
            if (M.Str) {
              ++S.RestCopy;
              addHit(Hits, Root, O->Lim, 1, M.Str, A, Shape);
              return;
            }
          }
        }
        // [LLM-generated] Round 7: an element-count copy, length n * esz
        // after n <= N (n < N): the access [Root + c, Root + c + n * esz)
        // ends at or below Root + c + N * esz. The product must not wrap
        // (nuw), and n must be unsigned or proved non-negative. Base Root + c,
        // limit N elements of esz bytes.
        if (auto *SzM = dyn_cast<SCEVMulExpr>(A.Size))
          if (SzM->getNumOperands() == 2 &&
              (SzM->hasNoUnsignedWrap() || A.MulNUW) &&
              (!O->Signed || nonNeg(O->V, Br)))
            if (auto *EC2 = dyn_cast<SCEVConstant>(SzM->getOperand(0)))
              if (auto *OC = dyn_cast<SCEVConstant>(Off))
                if (SzM->getOperand(1) ==
                        SE.getNoopOrZeroExtend(SE.getSCEV(O->V), IT) &&
                    !OC->getAPInt().isNegative() &&
                    OC->getAPInt().getActiveBits() < 32 &&
                    EC2->getAPInt().getActiveBits() <= 16 &&
                    !EC2->getAPInt().isZero() &&
                    O->Lim->getType()->isIntegerTy() &&
                    O->Lim->getType()->getIntegerBitWidth() <=
                        IT->getIntegerBitWidth()) {
                  uint64_t Esz = EC2->getAPInt().getZExtValue();
                  int64_t C = OC->getAPInt().getSExtValue();
                  MatchR M = C ? (C > 0 && matchTailLenPair(Root, uint64_t(C), O->Lim, Esz)
                                      ? MatchR{memannot::IS_FieldPair, false}
                                      : MatchR())
                               : matchBase(Root, O->Lim, Esz, O->Signed, Br);
                  if (!M.Str && InferUnpaired && !M.Wrap)
                    M.Str = memannot::IS_Unpaired;
                  if (M.Str) {
                    ++S.CountCopy;
                    addHit(Hits, Root, O->Lim, Esz, M.Str, A, Shape, C);
                    return;
                  }
                }
        if (End && SE.isKnownNonNegative(Off) && constLE(End, VS)) {
          MatchR M = matchBase(Root, O->Lim, 1, O->Signed, Br);
          if (!M.Str && InferUnpaired && !M.Wrap)
            M.Str = memannot::IS_Unpaired;
          if (M.Str) {
            addHit(Hits, Root, O->Lim, 1, M.Str, A, Shape);
            return;
          }
        }
      }
    }
    // 2. Loop: the access offset is an affine recurrence of this loop and the
    //    exit count of the check bounds the iteration.
    // [LLM-generated] Round 6: iterator loops, p != end. The exit test is
    // X == E with X = {s + c, +, step} a non-wrapping recurrence of this
    // loop, E loop invariant, and the access at X - c with size <= c. In a
    // loop that must make progress the execution leaves through this test
    // when X reaches E (or earlier through another exit), and X increases
    // without wrapping, so every access ends at or below E: the accesses lie
    // in [Root, E). Limit E - Root bytes, materialized as a capability
    // difference.
    // [LLM-generated] Round 7: "X reaches E" holds only when the loop cannot
    // leave otherwise: the end test is its only exit and every instruction
    // in it transfers execution to its successor (no call that may not
    // return or unwind). Then a start beyond E never ends without UB. With
    // another exit a start past E runs until that exit, outside [Root, E):
    // this needs the valid-range assumption (-cheri-infer-bounds-range-order).
    bool EqRule = CurEqExit && L && L->contains(A.I) && isMustProgress(L) &&
                  IC->getOperand(0)->getType()->isPointerTy();
    if (EqRule && !orderOK(L, Br)) {
      ++S.OrderRej;
      EqRule = false;
    }
    if (EqRule) {
      auto *SzC = dyn_cast<SCEVConstant>(A.Size);
      auto *OR = dyn_cast<SCEVAddRecExpr>(Off);
      SmallPtrSet<const Value *, 16> Seen;
      auto *PR = dyn_cast<SCEVAddRecExpr>(PS);
      // [LLM-generated] Round 6: countdown, *--p after p != first. The
      // compared X = {.., +, -st} (no self-wrap) reaches the lower bound E
      // exactly (the loop must progress), so X >= E in every iteration and
      // X >= E + st where the test passed. With the access at Phi + d' of a
      // header phi of the same step: it ends at or below the phi's start U
      // when d' + size <= 0, and starts at or above E when (Dom: st) - x0 +
      // d' >= 0 (X = Phi + x0). Accesses in [E, U); limit U - E.
      if (SzC && PR && PR->getLoop() == L && PR->isAffine() &&
          L->getLoopPreheader())
        if (auto *St = dyn_cast<SCEVConstant>(PR->getStepRecurrence(SE));
            St && St->getAPInt().isNegative() && St->getAPInt().sge(-4096))
          for (unsigned XI : {0u, 1u}) {
            Value *X = IC->getOperand(XI), *E = IC->getOperand(1 - XI);
            auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X));
            if (!XR || XR->getLoop() != L || !XR->hasNoSelfWrap() ||
                XR->getStepRecurrence(SE) != St ||
                !SE.isLoopInvariant(SE.getSCEV(E), L) ||
                E->getType() != Root->getType())
              continue;
            int64_t StV = -St->getAPInt().getSExtValue();
            int64_t Sz = SzC->getAPInt().getSExtValue();
            for (PHINode &Ph : L->getHeader()->phis()) {
              if (Ph.getType() != A.Ptr->getType())
                continue;
              auto *PhR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(&Ph));
              if (!PhR || PhR->getLoop() != L ||
                  PhR->getStepRecurrence(SE) != St)
                continue;
              auto *Dp = dyn_cast<SCEVConstant>(SE.getMinusSCEV(PS, PhR));
              auto *X0 = dyn_cast<SCEVConstant>(SE.getMinusSCEV(XR, PhR));
              if (!Dp || !X0 || Dp->getAPInt().getSignificantBits() > 32 ||
                  X0->getAPInt().getSignificantBits() > 32)
                continue;
              int64_t D1 = Dp->getAPInt().getSExtValue();
              int64_t X0v = X0->getAPInt().getSExtValue();
              bool DomA = DT.dominates(BasicBlockEdge(Br->getParent(),
                                                      L->contains(Br->getSuccessor(0))
                                                          ? Br->getSuccessor(0)
                                                          : Br->getSuccessor(1)),
                                       A.I->getParent());
              if (D1 + Sz > 0 || (DomA ? StV : 0) - X0v + D1 < 0)
                continue;
              Value *U = Ph.getIncomingValueForBlock(L->getLoopPreheader());
              addHit(Hits, E, U, 1, memannot::IS_Unpaired, A,
                     Shape | SH_LoopEC | SH_PtrRange | SH_Countdown, 0,
                     /*LenEnd=*/true);
              ++S.EndLoop;
              return;
            }
          }
      if (!OR || OR->getLoop() != L || !OR->isAffine() ||
          !(OR->hasNoUnsignedWrap() || OR->hasNoSelfWrap() ||
            (PR && (PR->hasNoUnsignedWrap() || PR->hasNoSelfWrap()))) ||
          !provedNN(OR->getStart(), Seen, 0))
        SzC = nullptr;
      for (unsigned XI : {0u, 1u}) {
        Value *X = IC->getOperand(XI), *E = IC->getOperand(1 - XI);
        auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X));
        auto *XSt = XR ? dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE))
                       : nullptr;
        if (!SzC || !XR || XR->getLoop() != L || !XSt ||
            !XSt->getAPInt().isStrictlyPositive() ||
            !SE.isLoopInvariant(SE.getSCEV(E), L) ||
            !(XR->hasNoUnsignedWrap() || XR->hasNoSelfWrap()))
          continue;
        auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(XR, PS));
        // [LLM-generated] Round 7: after the test passed (X != E, X reaches E
        // by whole steps) X + step <= E, so an access at X - d needs only
        // size <= d + step (*++p after ++p != end: d = 0).
        bool DomOk = DT.dominates(
            BasicBlockEdge(Br->getParent(), L->contains(Br->getSuccessor(0))
                                                ? Br->getSuccessor(0)
                                                : Br->getSuccessor(1)),
            A.I->getParent());
        if (!D || D->getAPInt().isNegative() ||
            D->getAPInt().getActiveBits() > 32 ||
            (D->getAPInt().ult(SzC->getAPInt()) &&
             !(DomOk && D->getAPInt().getZExtValue() + XSt->getAPInt().getZExtValue() >=
                            SzC->getAPInt().getZExtValue())))
          continue;
        addHit(Hits, Root, E, 1, memannot::IS_Unpaired, A,
               Shape | SH_LoopEC | SH_PtrRange, 0, /*LenEnd=*/true);
        ++S.EndLoop;
        return;
      }
    }
    if (!EC)
      return;
    auto *AR = dyn_cast<SCEVAddRecExpr>(Off);
    if (!AR || AR->getLoop() != L || !AR->isAffine())
      return;
    auto *StC = dyn_cast<SCEVConstant>(AR->getStepRecurrence(SE));
    if (!StC || !StC->getAPInt().isStrictlyPositive())
      return;
    const SCEV *Start = AR->getStart();
    auto *PAR = dyn_cast<SCEVAddRecExpr>(PS);
    bool NoWrap = AR->hasNoUnsignedWrap() || AR->hasNoSelfWrap() ||
                  (PAR && (PAR->hasNoUnsignedWrap() || PAR->hasNoSelfWrap()));
    // [LLM-generated] Round 6: a start proved non-negative at loop entry
    // (entry guards, value tracking through sext/zext), and nsw with such a
    // start and a positive step (values stay in [0, signed max]: no
    // unsigned wrap either).
    bool StartNN = SE.isKnownNonNegative(Start);
    if (!StartNN) {
      StartNN = SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_SGE, Start,
                                            SE.getZero(Start->getType()));
      if (!StartNN) {
        SmallPtrSet<const Value *, 16> Seen;
        StartNN = provedNN(Start, Seen, 0);
      }
    }
    if (StartNN &&
        (AR->hasNoSignedWrap() || (PAR && PAR->hasNoSignedWrap())))
      NoWrap = true;
    if (!NoWrap || !StartNN || !SE.isLoopInvariant(A.Size, L))
      return;
    if (EC->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
      return;
    // The bound is computed in twice the width, so it cannot wrap: an exit
    // count like n - 1 of a do-while with n == 0 is 2^64 - 1 there, not -1
    // folded back to a small number.
    Type *WT = IntegerType::get(F.getContext(), 2 * IT->getIntegerBitWidth());
    auto W = [&](const SCEV *X) { return SE.getZeroExtendExpr(X, WT); };
    if (!compatible(Start, EC) || !compatible(A.Size, EC))
      return;
    // Widen the exit count. C + X with a negative constant C widens to
    // C + zext(X) only when X >= -C, proved from "X + k != 0" tests on the
    // edges into the loop (the rotated-loop guards: n != 0, n - 1 != 0).
    const SCEV *ECw = W(EC);
    // [LLM-generated] Round 6: widen structurally where the parts provably
    // do not wrap, so that a variable start and an exit count like C - x
    // cancel (append-to-array loops: for (i = n; i < MAX; i++) a[i] = ..).
    std::function<const SCEV *(const SCEV *, unsigned)> Wd =
        [&](const SCEV *X, unsigned D) -> const SCEV * {
      if (D > 6)
        return W(X);
      SmallPtrSet<const Value *, 16> Seen;
      if (isa<SCEVSignExtendExpr>(X) || isa<SCEVZeroExtendExpr>(X)) {
        const SCEV *Y = cast<SCEVCastExpr>(X)->getOperand(0);
        if (isa<SCEVZeroExtendExpr>(X) || provedNN(Y, Seen, 0))
          return Wd(Y, D + 1); // already WT-wide
        return W(X);
      }
      auto *N = dyn_cast<SCEVNAryExpr>(X);
      if (!N || !(isa<SCEVAddExpr>(N) || isa<SCEVMulExpr>(N)))
        return W(X);
      // C + (-1 * Y): C - Y with 0 <= Y <= C at loop entry.
      if (auto *Add = dyn_cast<SCEVAddExpr>(N))
        if (Add->getNumOperands() == 2)
          if (auto *C = dyn_cast<SCEVConstant>(Add->getOperand(0)))
            if (auto *M = dyn_cast<SCEVMulExpr>(Add->getOperand(1)))
              if (M->getNumOperands() == 2 &&
                  M->getOperand(0) ==
                      SE.getMinusOne(M->getOperand(0)->getType()) &&
                  !C->getAPInt().isNegative()) {
                const SCEV *Y = M->getOperand(1);
                if (provedNN(Y, Seen, 0) &&
                    (SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_ULE, Y, C) ||
                     SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_SLE, Y, C)))
                  return SE.getMinusSCEV(SE.getZeroExtendExpr(C, WT),
                                         Wd(Y, D + 1));
                return W(X);
              }
      if (!N->hasNoSignedWrap() || !provedNN(X, Seen, 0))
        return W(X);
      SmallVector<SCEVUse, 4> Ops;
      for (const SCEV *Op : N->operands())
        Ops.push_back(Wd(Op, D + 1));
      return isa<SCEVAddExpr>(N) ? SE.getAddExpr(Ops) : SE.getMulExpr(Ops);
    };
    const SCEV *ECs = nullptr; // structural variant, tried in addition
    if (!isa<SCEVConstant>(EC)) {
      const SCEV *E2 = Wd(EC, 0);
      if (E2 != ECw)
        ECs = E2;
    }
    if (auto *Add = dyn_cast<SCEVAddExpr>(EC))
      if (auto *C = dyn_cast<SCEVConstant>(Add->getOperand(0)))
        if (C->getAPInt().isNegative() && C->getAPInt().sge(-4)) {
          SmallVector<SCEVUse, 4> Rest(Add->operands().begin() + 1,
                                       Add->operands().end());
          const SCEV *R = SE.getAddExpr(Rest);
          uint64_t NegC = -C->getAPInt().getSExtValue();
          SmallPtrSet<const SCEV *, 8> NZ = entryNonZero(L);
          bool OK = true;
          for (uint64_t J = 0; J < NegC && OK; ++J)
            OK = NZ.count(SE.getAddExpr(R, SE.getConstant(R->getType(),
                                                          -J, true)));
          // [LLM-generated] Round 7: or zext(Y) with Y >=s NegC on entry (the
          // rotated guard "n > 1" before a loop to n - 1): Y >=s NegC > 0
          // implies Y >=u NegC, and zext keeps it.
          const SCEV *RIn = R;
          if (auto *ZX = dyn_cast<SCEVZeroExtendExpr>(R))
            RIn = ZX->getOperand(0);
          if (!OK && RIn != R)
            OK = SE.isLoopEntryGuardedByCond(
                L, ICmpInst::ICMP_SGE, RIn,
                SE.getConstant(RIn->getType(), NegC));
          if (OK || SE.isLoopEntryGuardedByCond(
                        L, ICmpInst::ICMP_UGE, R,
                        SE.getConstant(R->getType(), NegC)))
            ECw = SE.getAddExpr(W(R), SE.getConstant(WT, -NegC, true));
        }
    // After the test in the same iteration: k <= EC - 1; before it: k <= EC.
    const SCEV *K = Dom ? SE.getMinusSCEV(ECw, SE.getOne(WT)) : ECw;
    const SCEV *MaxEnd = SE.getAddExpr(
        SE.getAddExpr(W(Start), SE.getMulExpr(K, W(StC))), W(A.Size));
    const SCEV *Ks =
        ECs ? (Dom ? SE.getMinusSCEV(ECs, SE.getOne(WT)) : ECs) : nullptr;
    const SCEV *MaxEndS =
        Ks ? SE.getAddExpr(SE.getAddExpr(Wd(Start, 0),
                                         SE.getMulExpr(Ks, W(StC))),
                           W(A.Size))
           : nullptr;
    // (MaxEnd is re-read by ProvedLE; round 6 rebases it below.)
    auto ProvedLE1 = [&](const SCEV *ME, const SCEV *Lim) {
      if (!compatible(ME, Lim))
        return false;
      if (auto *D = dyn_cast<SCEVConstant>(SE.getMinusSCEV(Lim, ME)))
        return !D->getAPInt().isNegative();
      if (!SE.isAvailableAtLoopEntry(ME, L) ||
          !SE.isAvailableAtLoopEntry(Lim, L))
        return false;
      return SE.isLoopEntryGuardedByCond(L, ICmpInst::ICMP_ULE, ME, Lim);
    };
    auto ProvedLE = [&](const SCEV *Lim) {
      return ProvedLE1(MaxEnd, Lim) || (MaxEndS && ProvedLE1(MaxEndS, Lim));
    };
    // Candidate limits: the compare's operands, the (ptr, int) parameters,
    // the allocation's size operand.
    SmallVector<Value *, 6> Ns;
    for (Value *X : IC->operands())
      if (X->getType()->isIntegerTy())
        Ns.push_back(X);
    if (isa<Argument>(Root))
      for (Argument &Arg : F.args())
        if (Arg.getType()->isIntegerTy())
          Ns.push_back(&Arg);
    if (std::optional<Fact> Fc = factOf(Root)) {
      if (Fc->SizeV)
        Ns.push_back(Fc->SizeV);
      if (auto *BC = dyn_cast_or_null<SCEVConstant>(Fc->Bytes))
        Ns.push_back(ConstantInt::get(IT, BC->getAPInt().getZExtValue()));
      if (auto *CC = dyn_cast_or_null<SCEVConstant>(Fc->Count))
        Ns.push_back(ConstantInt::get(IT, CC->getAPInt().getZExtValue()));
    }
    uint64_t Step = StC->getAPInt().getZExtValue();
    bool Countdown = false, SameIV = false;
    for (Value *X : IC->operands())
      if (X->getType()->isIntegerTy())
        if (auto *XR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(X)))
          if (XR->getLoop() == L) {
            if (auto *XS = dyn_cast<SCEVConstant>(XR->getStepRecurrence(SE)))
              Countdown |= XS->getAPInt().isNegative();
            if (XR->getType()->getIntegerBitWidth() <=
                IT->getIntegerBitWidth()) {
              const SCEV *XE = SE.getNoopOrSignExtend(XR, IT);
              const SCEV *XZ = SE.getNoopOrZeroExtend(XR, IT);
              for (const SCEV *Y : {XE, XZ})
                SameIV |= Y == Off ||
                          SE.getMulExpr(Y, SE.getConstant(IT, Step)) == Off;
            }
          }
    unsigned LShape = Shape | SH_LoopEC | (Countdown ? SH_Countdown : 0) |
                      (SameIV ? 0 : SH_Coind);
    if (IC->getOperand(0)->getType()->isPointerTy())
      LShape |= SH_PtrRange;
    Value *FirstN = nullptr; // [LLM-generated] round 6: first proved limit
    uint64_t FirstEsz = 0;
    for (Value *N : Ns) {
      if (N->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth())
        continue;
      for (uint64_t Esz : {uint64_t(1), Step}) {
        const SCEV *LimB = SE.getMulExpr(W(SE.getSCEV(N)),
                                         SE.getConstant(WT, Esz));
        if (!ProvedLE(LimB))
          continue;
        MatchR M = matchBase(Root, N, Esz, false, Br);
        if (M.Str) {
          addHit(Hits, Root, N, Esz, M.Str, A, LShape);
          return;
        }
        if (!FirstN) {
          FirstN = N;
          FirstEsz = Esz;
        }
        if (Step == 1)
          break;
      }
    }
    if (FirstN && InferUnpaired) {
      addHit(Hits, Root, FirstN, FirstEsz, memannot::IS_Unpaired, A, LShape);
      return;
    }
    // [LLM-generated] Round 6: a constant start inside the object (a field
    // array, s->a[i]): the accesses lie in [Root + c, Root + c + K * step +
    // size); prove that end against the compare's own operand from Root + c.
    auto *SC = dyn_cast<SCEVConstant>(Start);
    if (!SC || !SC->getAPInt().isStrictlyPositive() ||
        SC->getAPInt().getActiveBits() > 40)
      return;
    MaxEnd = SE.getAddExpr(SE.getMulExpr(K, W(StC)), W(A.Size));
    if (Ks)
      MaxEndS = SE.getAddExpr(SE.getMulExpr(Ks, W(StC)), W(A.Size));
    for (Value *N : IC->operands()) {
      if (!N->getType()->isIntegerTy() ||
          N->getType()->getIntegerBitWidth() > IT->getIntegerBitWidth() ||
          (!isa<ConstantInt>(N) && !InferUnpaired))
        continue;
      for (uint64_t Esz : {Step, uint64_t(1)}) {
        if (!ProvedLE(SE.getMulExpr(W(SE.getSCEV(N)), SE.getConstant(WT, Esz))))
          continue;
        ++S.Rebased;
        addHit(Hits, Root, N, Esz,
               isa<ConstantInt>(N) && InferCheckRange ? memannot::IS_CheckRange
                                                      : memannot::IS_Unpaired,
               A, LShape, SC->getAPInt().getSExtValue());
        return;
      }
    }
  }

  /// SCEVs known non-zero on entry to \p L: from "V ==/!= C" branches whose
  /// "differs" edge dominates the header. Holds V - C.
  SmallPtrSet<const SCEV *, 8> entryNonZero(Loop *L) {
    SmallPtrSet<const SCEV *, 8> NZ;
    BasicBlock *H = L->getHeader();
    for (DomTreeNode *N = DT.getNode(H)->getIDom(); N; N = N->getIDom()) {
      auto *Br = dyn_cast<CondBrInst>(N->getBlock()->getTerminator());
      if (!Br)
        continue;
      auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
      if (!IC || !IC->isEquality() || !IC->getOperand(0)->getType()->isIntegerTy())
        continue;
      auto *C = dyn_cast<ConstantInt>(IC->getOperand(1));
      if (!C)
        continue;
      BasicBlock *Diff = Br->getSuccessor(IC->getPredicate() == ICmpInst::ICMP_EQ);
      if (Diff == Br->getSuccessor(IC->getPredicate() != ICmpInst::ICMP_EQ) ||
          !DT.dominates(BasicBlockEdge(N->getBlock(), Diff), H))
        continue;
      NZ.insert(SE.getMinusSCEV(SE.getSCEV(IC->getOperand(0)), SE.getConstant(C)));
      // [LLM-generated] Round 6: an exact division of a non-zero value is
      // non-zero (vector size (end - begin) >> 3 after end - begin != 0).
      if (C->isZero())
        for (User *U : IC->getOperand(0)->users())
          if (auto *BO = dyn_cast<PossiblyExactOperator>(U))
            if (BO->isExact() && BO->getOperand(0) == IC->getOperand(0) &&
                isa<ConstantInt>(BO->getOperand(1)) &&
                (BO->getOpcode() == Instruction::AShr ||
                 BO->getOpcode() == Instruction::LShr ||
                 BO->getOpcode() == Instruction::SDiv ||
                 BO->getOpcode() == Instruction::UDiv))
              NZ.insert(SE.getSCEV(BO));
    }
    return NZ;
  }

  // [LLM-generated] RC-42: the strength of a proven (Base, Len) pair
  // (count, or end when LenEnd), else 0.
  uint64_t provenPair(Value *Base, Value *Len, bool LenEnd, uint64_t Esz,
                      Instruction *Ctx) {
    if (!Base->getType()->isPointerTy() || !Esz)
      return 0;
    if (LenEnd) {
      if (!Len->getType()->isPointerTy())
        return 0;
      return endPairAt(Base, Len, Esz, Ctx) ? memannot::IS_UsedParam : 0;
    }
    if (!Len->getType()->isIntegerTy())
      return 0;
    if (uint64_t S2 = matchBase(Base, Len, Esz, false, Ctx).Str;
        provenPairStr(S2))
      return S2;
    return countPairAt(Base, Len, Esz, Ctx) ? memannot::IS_UsedParam : 0;
  }

  void matchedRange(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC,
                    BasicBlock *Ok, BasicBlock *Fail, Hit &H) {
    // [LLM-generated] Audit fix: a check whose hits are all path-only is
    // reported as path_fact, not counted as a match.
    bool AllPath = !H.Accs.empty() && all_of(H.Accs, [&](Instruction *I) {
      return PathOnly.count(I);
    });
    CallBase *NoRet;
    FailKind FK = failKind(&BB, Ok, Fail, NoRet);
    // [LLM-generated] RC-42: an unpaired check whose (base, limit) is a
    // proven pair.
    if (ContractParamPairs && H.Str == memannot::IS_Unpaired && !H.BaseOff)
      if (uint64_t P2 = provenPair(H.Base, H.Len, H.LenEnd, H.Esz, Br)) {
        H.Str = P2;
        ++S.PairUpgrade;
      }
    if (AllPath)
      ++S.PathFact;
    else {
      ++S.Matched;
      ++S.Match[H.Str];
      ++S.Fail[FK];
    }
    S.ShapePtrRange += !!(H.Shape & SH_PtrRange);
    S.ShapeCall += !!(H.Shape & SH_Call);
    S.ShapeLoopEC += !!(H.Shape & SH_LoopEC);
    S.ShapeCoind += !!(H.Shape & SH_Coind);
    S.ShapeCountdown += !!(H.Shape & SH_Countdown);
    S.ShapeEqLatch += !!(H.Shape & SH_EqLatch);
    if (isa<ConstantInt>(H.Len))
      ++S.AllocConst;
    else
      ++S.AllocDynamic;
    LLVM_DEBUG({
      dbgs() << "cheri-infer: " << F.getName() << ": " << *IC << " -> "
             << (AllPath ? "path_fact " : "match ") << StrengthName[H.Str]
             << " fail=" << FailName[FK] << " shape=";
      const char *SN[] = {"ptr_range", "call", "loop_ec", "coinduction",
                          "countdown", "eq_latch"};
      for (unsigned K = 0; K < 6; ++K)
        if (H.Shape & (1u << K))
          dbgs() << SN[K] << ",";
      dbgs() << " guards=" << H.Accs.size() << where(IC, Br) << "\n";
    });
    if (!InferLabel) {
      if (!AllPath)
        ++S.CensusOnly;
      return;
    }
    if (!avail(H.Base, Br) || !avail(H.Len, Br) || Fail->isEHPad() ||
        !(H.Len->getType()->isIntegerTy() || H.LenEnd)) {
      ++S.NoCarrier;
      return;
    }
    Plan Pl{&BB, Fail, nullptr, H.Base, H.Len, H.Esz,
            memannot::CHK_Index | memannot::CHKF_Inferred |
                (H.Str << memannot::CHKF_StrengthShift) |
                (pairOrigin(H.Str) << memannot::CHKF_OriginShift),
            {}};
    if (NoRet && Fail->getSinglePredecessor() == &BB &&
        !isa<IntrinsicInst>(NoRet) && !memannot::hasMemCheck(*NoRet) &&
        !isa<CallBrInst>(NoRet))
      Pl.Carrier = NoRet;
    Pl.BaseOff = H.BaseOff;
    Pl.LenEnd = H.LenEnd;
    for (Instruction *I : H.Accs)
      if (!PathOnly.count(I) && !I->getMetadata(memannot::GuardMD) &&
          Guarded.insert(I).second)
        Pl.Guards.push_back(I);
    Plans.push_back(std::move(Pl));
  }

  void matched(BasicBlock &BB, CondBrInst *Br, ICmpInst *IC, const Orient &O,
               ArrayRef<Found> Out) {
    // [LLM-generated] Audit fix: a check whose hits are all path-only is
    // reported as path_fact, not counted as a match.
    bool AllPath = !Out.empty() && all_of(Out, [&](const Found &Fd) {
      return PathOnly.count(Fd.G);
    });
    uint64_t Str = Out[0].Str;
    // [LLM-generated] RC-42: an unpaired check whose (base, limit) is a
    // proven pair (strict, no n + 1 reading).
    if (ContractParamPairs && Str == memannot::IS_Unpaired && O.Strict &&
        !O.PtrBase && O.Lim->getType()->isIntegerTy() &&
        none_of(Out, [](const Found &Fd) { return Fd.Incl; }) &&
        all_of(Out, [&](const Found &Fd) {
          return Fd.Base == Out[0].Base && Fd.Esz == Out[0].Esz;
        }))
      if (uint64_t P2 = provenPair(Out[0].Base, O.Lim, false, Out[0].Esz, Br)) {
        Str = P2;
        ++S.PairUpgrade;
      }
    // [LLM-generated] RC-58: a label by a spec vector candidate (origin
    // spec): the label without it, as above (strength, the RC-42 upgrade).
    // Without the candidate the accesses read the same unless one has no
    // reading at all (-cheri-infer-bounds-unpaired=false): then no label.
    uint64_t VecCand = 0, FKind = 0;
    if (Str == memannot::IS_PtrDiff && LastPtrDiff == 3 && Out[0].Cand) {
      VecCand = Out[0].Cand;
      if (all_of(Out, [](const Found &Fd) { return !Fd.Cand || Fd.FStr; })) {
        uint64_t FStr = Out[0].FStr;
        if (ContractParamPairs && FStr == memannot::IS_Unpaired && O.Strict &&
            !O.PtrBase && O.Lim->getType()->isIntegerTy() &&
            none_of(Out, [](const Found &Fd) { return Fd.Incl; }) &&
            all_of(Out, [&](const Found &Fd) {
              return Fd.Base == Out[0].Base && Fd.Esz == Out[0].Esz;
            })) {
          Stats Sv = S;
          auto SSO = SpecSSOUsed;
          SpecRtIfFail = VecCand;
          if (uint64_t P2 =
                  provenPair(Out[0].Base, O.Lim, false, Out[0].Esz, Br))
            FStr = P2;
          SpecRtIfFail = 0;
          SpecSSOUsed = std::move(SSO);
          S = Sv;
        }
        FKind = memannot::CHK_Index | memannot::CHKF_Inferred |
                (FStr << memannot::CHKF_StrengthShift) |
                (pairOrigin(FStr) << memannot::CHKF_OriginShift);
      }
    }
    CallBase *NoRet;
    FailKind FK = failKind(&BB, O.Ok, O.Fail, NoRet);
    if (AllPath)
      ++S.PathFact;
    else {
      ++S.Matched;
      ++S.Match[Str];
      ++S.Fail[FK];
    }
    // Allocation-strength pairs with a constant or a dynamic limit
    // (informational; RC-58: their exactness under CSetBounds is the CHERI
    // lowering's census).
    if (Str == memannot::IS_AllocBytes || Str == memannot::IS_ElemCount ||
        Str == memannot::IS_ConstN || Str == memannot::IS_FieldPair) {
      if (isa<ConstantInt>(O.Lim))
        ++S.AllocConst;
      else
        ++S.AllocDynamic;
    }
    if (SignedNNUsed)
      ++S.ShapeSignedNN;
    if (Str == memannot::IS_CheckRange)
      ++S.ShapeCheckRange;
    if (Str == memannot::IS_PtrDiff)
      ++(LastPtrDiff == 1   ? S.PtrDiffDerived
         : LastPtrDiff == 3 ? S.PtrDiffSpecVec
                            : S.PtrDiffFields);
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC
                      << " -> " << (AllPath ? "path_fact " : "match ")
                      << StrengthName[Str] << " fail="
                      << FailName[FK] << " shape="
                      << (SignedNNUsed ? "signed_nn," : "")
                      << (Str == memannot::IS_CheckRange ? "check_range," : "")
                      << " guards=" << Out.size() << where(IC, Br) << "\n");
    if (!InferLabel) {
      if (!AllPath)
        ++S.CensusOnly;
      return;
    }
    Value *Base = Out[0].Base;
    // [LLM-generated] Round 5: a base (or limit) computed only after the
    // check (span / string_view load data after the size test) gets its
    // llvm.mem.fact in the in-range region instead: at the first guard of the
    // guards' common dominator, which the in-range edge dominates. The fact
    // holds there (the compare passed); the failure path is untouched.
    Instruction *OkAt = nullptr;
    if (O.Lim->getType()->isIntegerTy() &&
        (!avail(Base, Br) || !avail(O.Lim, Br)) && InferOkCarrier) {
      BasicBlock *NCD = Out[0].G->getParent();
      for (const Found &Fd : Out)
        NCD = DT.findNearestCommonDominator(NCD, Fd.G->getParent());
      Instruction *At = NCD->getTerminator();
      for (const Found &Fd : Out)
        if (Fd.G->getParent() == NCD && Fd.G->comesBefore(At))
          At = Fd.G;
      if (DT.dominates(BasicBlockEdge(&BB, O.Ok), NCD) && avail(Base, At) &&
          avail(O.Lim, At))
        OkAt = At;
    }
    if (!OkAt && (!avail(Base, Br) || !avail(O.Lim, Br) || O.Fail->isEHPad() ||
                  !O.Lim->getType()->isIntegerTy())) {
      ++S.NoCarrier;
      return;
    }
    Plan P{&BB, O.Fail, nullptr, Base, O.Lim, Out[0].Esz,
           memannot::CHK_Index | memannot::CHKF_Inferred |
               (Str << memannot::CHKF_StrengthShift) |
               // [LLM-generated] RC-56: a vector pair checked where it
               // is read
               ((Str == memannot::IS_PtrDiff && LastPtrDiff == 3
                     ? uint64_t(memannot::CHKO_Spec)
                     : pairOrigin(Str))
                << memannot::CHKF_OriginShift),
           {}};
    P.OkAt = OkAt;
    P.LenPlus1 = Out[0].Incl;
    P.VecCand = VecCand;
    P.FKind = FKind;
    if (!OkAt && NoRet && O.Fail->getSinglePredecessor() == &BB &&
        !isa<IntrinsicInst>(NoRet) && !memannot::hasMemCheck(*NoRet) &&
        !isa<CallBrInst>(NoRet))
      P.Carrier = NoRet;
    // !mem.guard only on a GEP whose every user runs on the in-range edge: a
    // hoisted GEP shared with an unguarded sibling access is not covered.
    BasicBlockEdge E(&BB, O.Ok);
    for (const Found &Fd : Out) {
      bool AllDom = all_of(Fd.G->users(), [&](User *U) {
        auto *UI = dyn_cast<Instruction>(U);
        return UI && DT.dominates(E, UI->getParent());
      });
      if (AllDom && !PathOnly.count(Fd.G) &&
          !Fd.G->getMetadata(memannot::GuardMD) &&
          Guarded.insert(Fd.G).second)
        P.Guards.push_back(Fd.G);
    }
    Plans.push_back(std::move(P));
  }

  bool apply() {
    if (Plans.empty())
      return false;
    Module &M = *F.getParent();
    LLVMContext &Ctx = M.getContext();
    Type *I64 = Type::getInt64Ty(Ctx);
    // Two leaves of one `and` share the failure edge: one carrier call (the
    // first label), one edge block.
    DenseMap<std::pair<BasicBlock *, BasicBlock *>, BasicBlock *> EdgeBlock;
    SmallPtrSet<CallBase *, 4> UsedCarrier;
    for (Plan &P : Plans)
      if (P.Carrier && !UsedCarrier.insert(P.Carrier).second)
        P.Carrier = nullptr;
    for (Plan &P : Plans) {
      uint64_t Site = NextSite++;
      // [LLM-generated] Round 6: a rebased base, materialized right after
      // the root (so it dominates the check and its accesses).
      if (P.BaseOff) {
        Instruction *IP = nullptr;
        if (auto *BI = dyn_cast<Instruction>(P.Base)) {
          if (!BI->isTerminator())
            IP = isa<PHINode>(BI) ? &*BI->getParent()->getFirstInsertionPt()
                                  : BI->getNextNode();
        } else {
          IP = &*F.getEntryBlock().getFirstInsertionPt();
        }
        if (!IP)
          { ++S.NoMaterialize; continue; }
        Type *IdxT = DL.getIndexType(P.Base->getType());
        P.Base = GetElementPtrInst::Create(
            Type::getInt8Ty(Ctx), P.Base, {ConstantInt::get(IdxT, P.BaseOff)},
            "infer.base", IP->getIterator());
      }
      // Where the marker goes: the in-range region, the failure path's
      // noreturn call, or an llvm.mem.fact on the failure edge. C error
      // handling (return, goto, skip): no user code runs, the error path
      // itself is untouched. A shared failure block gets its own edge block
      // so the marker's single predecessor is the check.
      Instruction *At = P.OkAt ? P.OkAt : P.Carrier;
      if (!At) {
        BasicBlock *&Into = EdgeBlock[{P.Pred, P.Fail}];
        if (!Into) {
          Into = P.Fail;
          if (P.Fail->getSinglePredecessor() != P.Pred) {
            Into = SplitEdge(P.Pred, P.Fail);
            ++S.SplitEdges;
          }
        }
        At = &*Into->getFirstInsertionPt();
      }
      // [LLM-generated] Round 6: a limit n + 1 of an inclusive check (no
      // wrap: proved or the stated assumption) and a limit end - base, right
      // before the marker (base and limit are available there).
      if (P.LenPlus1)
        P.Len = BinaryOperator::CreateNUWAdd(
            P.Len, ConstantInt::get(P.Len->getType(), 1), "infer.len",
            At->getIterator());
      if (P.LenEnd) {
        Function *DiffF = Intrinsic::getOrInsertDeclaration(
            &M, Intrinsic::cheri_cap_diff, {I64});
        P.Len = CallInst::Create(DiffF, {P.Len, P.Base}, "infer.len",
                                 At->getIterator());
      }
      Value *In[] = {P.Base, P.Len, ConstantInt::get(I64, P.Esz),
                     ConstantInt::get(I64, Site), ConstantInt::get(I64, P.Kind)};
      OperandBundleDef OB(memannot::TagCheck.str(), In);
      Function *FactF =
          Intrinsic::getOrInsertDeclaration(&M, Intrinsic::mem_fact);
      if (P.OkAt) {
        CallInst::Create(FactF, {}, {OB}, "", P.OkAt->getIterator());
        ++S.LabeledOk;
      } else if (P.Carrier) {
        SmallVector<OperandBundleDef, 2> Bs;
        P.Carrier->getOperandBundlesAsDefs(Bs);
        Bs.push_back(OB);
        CallBase *N = CallBase::Create(P.Carrier, Bs, P.Carrier->getIterator());
        N->copyMetadata(*P.Carrier);
        N->takeName(P.Carrier);
        P.Carrier->replaceAllUsesWith(N);
        P.Carrier->eraseFromParent();
        ++S.LabeledCall;
      } else {
        CallInst::Create(FactF, {}, {OB}, "", At->getIterator());
        ++S.LabeledFact;
      }
      MDNode *G = MDNode::get(
          Ctx, {ConstantAsMetadata::get(ConstantInt::get(I64, Site))});
      for (Instruction *GI : P.Guards)
        GI->setMetadata(memannot::GuardMD, G);
      // [LLM-generated] RC-58: !{site, candidate, kind without it}
      if (P.VecCand)
        M.getOrInsertNamedMetadata("cheri.spec.vec")
            ->addOperand(MDNode::get(
                Ctx, {ConstantAsMetadata::get(ConstantInt::get(I64, Site)),
                      ConstantAsMetadata::get(ConstantInt::get(I64, P.VecCand)),
                      ConstantAsMetadata::get(ConstantInt::get(I64, P.FKind))}));
    }
    return true;
  }

  // [LLM-generated] Round 9: a folded clamp. `if (len > n) len = n;` before
  // memcpy(d, s, len) is folded into len = umin(x, n) (possibly through one
  // sext/zext, both monotone in unsigned order). Then [d, d + len) and
  // [s, s + len) lie in [., . + ext(n)): a check with no failure edge. The
  // label goes right before the access (llvm.mem.fact, unpaired).
  // The limit is the constant operand if there is one, else the second.
  void tryClamps() {
    if (!InferUnpaired)
      return;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || Guarded.count(CB))
        continue;
      Value *P = nullptr, *L = nullptr;
      if (auto *MI = dyn_cast<AnyMemIntrinsic>(CB)) {
        P = MI->getRawDest();
        L = MI->getLength();
      } else if (Function *Fn = CB->getCalledFunction()) {
        LibFunc LF;
        if (TLI.getLibFunc(*Fn, LF) && TLI.has(LF) &&
            (LF == LibFunc_memchr || LF == LibFunc_memcmp ||
             LF == LibFunc_bcmp) && CB->arg_size() == 3) {
          P = CB->getArgOperand(0);
          L = CB->getArgOperand(2);
        }
      }
      if (!P || !L || !L->getType()->isIntegerTy())
        continue;
      Value *Inner = L;
      Instruction::CastOps Cast = Instruction::CastOpsEnd;
      if (auto *CI = dyn_cast<CastInst>(L);
          CI && (isa<SExtInst>(CI) || isa<ZExtInst>(CI))) {
        Cast = CI->getOpcode();
        Inner = CI->getOperand(0);
      }
      Value *A, *B;
      if (!match(Inner, m_UMin(m_Value(A), m_Value(B))))
        continue;
      Value *N = isa<Constant>(A) ? A : B;
      if (isa<Constant>(N) && Cast != Instruction::CastOpsEnd)
        N = ConstantFoldCastOperand(Cast, cast<Constant>(N), L->getType(), DL);
      else if (Cast != Instruction::CastOpsEnd)
        N = CastInst::Create(Cast, N, L->getType(), "infer.clamp",
                             CB->getIterator());
      if (!N)
        continue;
      ++S.Matched;
      ++S.Match[memannot::IS_Unpaired];
      ++S.Clamp;
      LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": "
                        << *cast<Instruction>(Inner)
                        << " -> match unpaired fail=clamp shape=call, guards=1"
                        << where(cast<Instruction>(Inner), CB) << "\n");
      if (!InferLabel) {
        ++S.CensusOnly;
        continue;
      }
      Plan Pl{CB->getParent(), nullptr, nullptr, P, N, 1,
              memannot::CHK_Index | memannot::CHKF_Inferred |
                  (memannot::IS_Unpaired << memannot::CHKF_StrengthShift),
              {}};
      // Labeled only: the call is not tagged as guarded (the label's base is
      // the destination; the source has its own, unlabeled, range).
      Pl.OkAt = CB;
      Plans.push_back(std::move(Pl));
    }
  }

  bool run() {
    for (BasicBlock &BB : F)
      census(BB);
    tryClamps();
    return apply();
  }
};

void report(Module &M, const Stats &S) {
  if (!InferStats && InferStatsOut.empty())
    return;
  std::string Line;
  raw_string_ostream OS(Line);
  OS << "cheri-infer-bounds-checks: " << M.getModuleIdentifier()
     << " candidates=" << S.Candidates << " rustc_checks=" << S.Rustc;
  for (unsigned R = 0; R < R_Num; ++R)
    OS << " rej_" << ReasonName[R] << "=" << S.Rej[R];
  OS << " matched=" << S.Matched;
  for (unsigned K = 1; K < NumStrength; ++K)
    OS << " match_" << StrengthName[K] << "=" << S.Match[K];
  for (unsigned K = 0; K < FK_Num; ++K)
    OS << " fail_" << FailName[K] << "=" << S.Fail[K];
  OS << " labeled_call=" << S.LabeledCall << " labeled_fact=" << S.LabeledFact
     << " split_edges=" << S.SplitEdges << " no_carrier=" << S.NoCarrier
     << " census_only=" << S.CensusOnly << " alloc_const=" << S.AllocConst
     << " alloc_dynamic=" << S.AllocDynamic << " mul_visible=" << S.MulVisible
     << " mul_may_wrap=" << S.MulMayWrap << " candidates_eq=" << S.CandEq
     << " candidates_ptr=" << S.CandPtr
     << " shape_signed_nn=" << S.ShapeSignedNN
     << " shape_ptr_range=" << S.ShapePtrRange
     << " shape_call=" << S.ShapeCall << " shape_loop_ec=" << S.ShapeLoopEC
     << " shape_coinduction=" << S.ShapeCoind
     << " shape_countdown=" << S.ShapeCountdown
     << " shape_eq_latch=" << S.ShapeEqLatch
     << " shape_check_range=" << S.ShapeCheckRange
     << " scev_guard=" << S.ScevGuard << " memlen_rej=" << S.MemLenRej
     << " ptr_diff_derived=" << S.PtrDiffDerived
     << " ptr_diff_fields=" << S.PtrDiffFields
     << " ptr_diff_rej=" << S.PtrDiffRej << " deref_small=" << S.DerefSmall
     << " loaded_select=" << S.LoadedSelect
     << " loaded_written=" << S.LoadedWritten << " labeled_ok=" << S.LabeledOk
     << " rebased=" << S.Rebased << " incl_proved=" << S.InclProved
     << " incl_assumed=" << S.InclAssumed << " end_loop=" << S.EndLoop << " loop_ptr_lt=" << S.LoopPtrLt << " lower_ptr=" << S.LowerPtr << " clamp=" << S.Clamp << " phi_fwd=" << S.PhiFwd << " k_diff=" << S.KDiff
     << " ptr_lt=" << S.PtrLt << " no_materialize=" << S.NoMaterialize << " width_rej=" << S.WidthRej << " aligned_off=" << S.AlignedOff << " order_proved=" << S.OrderProved << " order_assumed=" << S.OrderAssumed << " order_rej=" << S.OrderRej << " non_empty_int=" << S.NonEmptyInt << " non_empty_ptr=" << S.NonEmptyPtr << " diff_len=" << S.DiffLen << " count_copy=" << S.CountCopy << " rest_copy=" << S.RestCopy << " ptr_plus_k=" << S.PtrPlusK
     << " order_contract=" << S.OrderContract << " contract_used=" << S.ContractUsed
     << " path_fact=" << S.PathFact << " implied_width=" << S.ImpliedWidth
     << " cfi_guards=" << S.CFIGuard;
  if (S.InvUsed) // [LLM-generated] RC-66
    OS << " inv_used=" << S.InvUsed;
  if (ContractParamPairs)
    OS << " pair_upgrade=" << S.PairUpgrade;
  if (ContractSpec) // [LLM-generated] RC-44
    OS << " spec_sso_pairs=" << SpecSSOUsed.size();
  // [LLM-generated] RC-58: the run-time checks' spec_rt_* counts (RC-45..
  // RC-56) are on the CHERI lowering's line (cheri-spec-lowering:), which
  // emits them
  if (ContractSpec && ContractSpecChecks && ContractSpecVec) // RC-56
    OS << " ptr_diff_spec_vec=" << S.PtrDiffSpecVec;
  OS << "\n";
  memannot::emitInferStatsLine(Line);
}


// ===----------------------------------------------------------------------===
// [LLM-generated] Round 10: CheriContractFacts, whole-program contracts.
//
// Caller contracts (internal functions whose every use is a direct call):
//   count (p, n, esz): at every call site the actual pair (P, N) is proven
//     from the IR there ([P, P + zext(N) * esz) inside P's object: N == 0,
//     an allocation / array size, a visible field pair, n <= cap, the
//     caller's own proven contract, or a proven field contract);
//   end (p, e, esz): (P, E) with P == E, E = P + k proven as above, or a
//     proven contract pair;
//   nonneg (n): N >= 0 proven at the call (IR structure, guards, contracts).
// Field contracts (struct-path TBAA base type T, two field offsets):
//   count (B, L, esz) / end (B, E, esz): every store to either field in the
//   module keeps the pair consistent: the two fields stored together in one
//   block with nothing reading or writing memory between them, from a proven
//   pair; or the count / end alone set to 0 / begin, or moved down (count
//   to a value <= its old value; end to end - esz after end != begin). Any
//   other write that TBAA does not separate from the fields (untagged or
//   char stores, memset / memcpy / memmove, atomics, unseen callees that may
//   write) blocks the contract unless every object it may write is too
//   small to hold the fields. Globals read directly as T must have
//   consistent initializers.
// Greatest fixpoint: every candidate is assumed, then any candidate with a
// failing site or store is dropped until nothing changes (induction over
// the dynamic call / store order). External or indirect callers, address-
// taken functions and non-local linkage block a caller contract.
// Proven contracts are attached as metadata (!cheri.contracts on functions,
// !cheri.field.contracts named metadata) that the recognizer reads.
// ===----------------------------------------------------------------------===

// ===----------------------------------------------------------------------===
// [LLM-generated] Round 11: CheriContractFacts as a whole-program data-flow
// invariant analysis (LTO module pass).
//
// 1. Points-to by unification over the whole module (Steensgaard): every
//    pointer-carrying SSA value has a node, pt(n) is the class of memory it
//    may point to, and the contents of a class point to pt(class). Objects
//    are allocation sites (allocas, globals, heap calls); classes merge only
//    where pointers flow together. U is memory reachable by code outside the
//    module (unknown callers, external callees, exported globals); pt(U) = U,
//    so anything that flows to U takes everything reachable from it along.
// 2. Writes of every function (stores, atomics, memset / memcpy, external
//    calls by their IR memory effects) are attributed to classes, and
//    bottom-up summaries over the resolved call graph (Tarjan SCCs to a
//    fixpoint) give, for each function, the classes it or its callees may
//    write. Reachability runs from the roots (exported functions, functions
//    whose address reaches U, global ctors).
// 3. Field facts per (class, T, B, L / E, esz): every T object in that class
//    keeps the pair. Established by pair stores proven from IR at the store
//    (allocation size, derived pointers, dominating checks, earlier facts) or
//    whole-object copies from a class with the fact; preserved when every
//    other write that may touch the class is separated by TBAA (a compiler
//    fact), too small, or never reaches the class. An escaped class keeps it
//    only if no outside writer exists in the program.
// 4. Argument facts per function: proven at every call site (direct, and
//    indirect sites the points-to resolves), greatest fixpoint; the call-site
//    proofs may forward loads across writes the oracle (classes + summaries)
//    shows harmless. Functions reachable from outside are blocked.
// Facts are attached as metadata: argument facts on functions, field facts
// on each load that reads field B of an object in a proven class, so the
// recognizer uses them only where they hold.
// ===----------------------------------------------------------------------===

struct FnBundle {
  TargetLibraryInfo TLI;
  AssumptionCache AC;
  DominatorTree DT;
  LoopInfo LI;
  ScalarEvolution SE;
  AAResults AA;
  BasicAAResult BAR;
  FnInfer FI;
  FnBundle(Function &F, TargetLibraryInfoImpl &TLII, Stats &S, uint64_t &NS)
      : TLI(TLII, &F), AC(F), DT(F), LI(DT), SE(F, TLI, AC, DT, LI), AA(TLI),
        BAR(F.getDataLayout(), F, TLI, AC, &DT),
        FI(F, TLI, DT, LI, SE, AA, S, NS) {
    AA.addAAResult(BAR);
  }
};

// Offsets at which struct type node U contains T (U != T), recursively.
static void tbaaContains(const MDNode *U, const MDNode *T, int64_t Base,
                         SmallVectorImpl<int64_t> &Out, unsigned D = 0) {
  if (D > 8)
    return;
  for (unsigned K = 1; K + 1 < U->getNumOperands(); K += 2) {
    auto *M = dyn_cast<MDNode>(U->getOperand(K));
    auto *O = mdconst::dyn_extract<ConstantInt>(U->getOperand(K + 1));
    if (!M || !O)
      continue;
    int64_t At = Base + O->getSExtValue();
    if (M == T)
      Out.push_back(At);
    else
      tbaaContains(M, T, At, Out, D + 1);
  }
}

static bool mayHoldPtr(Type *T, unsigned D = 0) {
  if (T->isPointerTy())
    return true;
  if (D > 6)
    return true;
  if (auto *VT = dyn_cast<VectorType>(T))
    return mayHoldPtr(VT->getElementType(), D + 1);
  if (auto *AT = dyn_cast<ArrayType>(T))
    return mayHoldPtr(AT->getElementType(), D + 1);
  if (auto *ST = dyn_cast<StructType>(T)) {
    for (Type *E : ST->elements())
      if (mayHoldPtr(E, D + 1))
        return true;
  }
  return false;
}

static std::string locOf(const Instruction *I) {
  std::string S;
  raw_string_ostream OS(S);
  OS << I->getFunction()->getName();
  if (const DebugLoc &DLc = I->getDebugLoc()) {
    OS << " (" << DLc->getFilename() << ":" << DLc.getLine() << ")";
  } else {
    OS << " [" << I->getParent()->getName() << "]";
  }
  return S;
}

struct PointsTo {
  std::vector<unsigned> Par;
  std::vector<int> Pt;
  std::vector<SmallVector<Function *, 1>> Fns;
  std::vector<const Value *> Site; // first allocation site of an object class
  DenseMap<const Value *, unsigned> VN;
  DenseMap<const Value *, unsigned> SiteNode; // RC-66 step 6: raw object node
  unsigned U = 0, UPtr = 0;
  unsigned Logged = 0;
  const Value *Ctx = nullptr; // what is being solved (debug)
  // [LLM-generated] RC-66 step 6: why a class joined the unknown class (the
  // escape cause, first one; trace only). ParNC is Par without path
  // compression, so a node's chain to U can be walked afterwards.
  const char *Why = "value flow";
  std::vector<unsigned> ParNC;
  std::vector<const char *> AbsWhy;
  std::vector<const Value *> AbsCtx;
  PointsTo() {
    U = make();
    Pt[U] = U;
    UPtr = make();
    Pt[UPtr] = U;
  }
  unsigned make() {
    Par.push_back(Par.size());
    ParNC.push_back(ParNC.size());
    AbsWhy.push_back(nullptr);
    AbsCtx.push_back(nullptr);
    Pt.push_back(-1);
    Fns.emplace_back();
    Site.push_back(nullptr);
    return Par.size() - 1;
  }
  unsigned find(unsigned X) {
    while (Par[X] != X) {
      Par[X] = Par[Par[X]];
      X = Par[X];
    }
    return X;
  }
  unsigned pt(unsigned N) {
    N = find(N);
    if (Pt[N] < 0) {
      unsigned M = make();
      Pt[N] = M;
    }
    return find(Pt[N]);
  }
  void unify(unsigned A, unsigned B) {
    SmallVector<std::pair<unsigned, unsigned>, 8> W{{A, B}};
    while (!W.empty()) {
      auto [X, Y] = W.pop_back_val();
      X = find(X);
      Y = find(Y);
      if (X == Y)
        continue;
      // keep U as the representative of its class
      if (Y == find(U))
        std::swap(X, Y);
      // [LLM-generated] RC-66 step 6: the side that is not yet unknown (U or
      // the unknown-pointer class) records the cause of joining it
      bool XK = X == find(U) || X == find(UPtr), YK = Y == find(U) || Y == find(UPtr);
      if (XK != YK) {
        unsigned J = XK ? Y : X;
        if (!AbsWhy[J]) {
          AbsWhy[J] = Why;
          AbsCtx[J] = Ctx;
        }
      }
      if (X == find(U) && Logged < 60 && (!Fns[Y].empty() || Site[Y])) {
        ++Logged;
        LLVM_DEBUG({
          dbgs() << "cheri-pt: U absorbs ";
          if (!Fns[Y].empty())
            dbgs() << "fn " << Fns[Y][0]->getName();
          else
            dbgs() << "site " << Site[Y]->getName();
          dbgs() << " at ";
          if (auto *I = dyn_cast_or_null<Instruction>(Ctx))
            dbgs() << I->getFunction()->getName() << ": " << *I;
          else if (Ctx)
            dbgs() << Ctx->getName();
          dbgs() << "\n";
        });
      }
      Par[Y] = X;
      ParNC[Y] = X;
      for (Function *F : Fns[Y])
        Fns[X].push_back(F);
      Fns[Y].clear();
      if (!Site[X])
        Site[X] = Site[Y];
      int PX = Pt[X], PY = Pt[Y];
      if (PX < 0)
        Pt[X] = PY;
      else if (PY >= 0)
        W.push_back({unsigned(PX), unsigned(PY)});
    }
  }
  bool isU(unsigned C) { return find(C) == find(U); }
  // [LLM-generated] RC-66 step 6: the escape cause of raw node N (the node
  // on its uncompressed chain that joined U), or null.
  std::pair<const char *, const Value *> escCause(unsigned N) {
    for (unsigned K = 0; K < Par.size(); ++K) {
      if (AbsWhy[N])
        return {AbsWhy[N], AbsCtx[N]};
      if (ParNC[N] == N)
        break;
      N = ParNC[N];
    }
    return {nullptr, nullptr};
  }

  // Node of a pointer-carrying value, or -1 (null, undef, data constants).
  int node(const Value *V) {
    if (!mayHoldPtr(V->getType()))
      return -1;
    if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V) ||
        isa<ConstantAggregateZero>(V) || isa<ConstantDataSequential>(V) ||
        isa<ConstantTargetNone>(V))
      return -1;
    if (auto *GA = dyn_cast<GlobalAlias>(V))
      return node(GA->getAliasee());
    auto It = VN.find(V);
    if (It != VN.end())
      return find(It->second);
    if (auto *CE = dyn_cast<ConstantExpr>(V)) {
      if (CE->getOpcode() == Instruction::IntToPtr) {
        // [CHERI purecap] a capability made from a constant integer has no
        // tag and grants access to no object (vtable offset slots).
        if (isa<ConstantInt>(CE->getOperand(0)))
          return -1;
        return find(UPtr);
      }
      unsigned N = make();
      VN[V] = N;
      for (const Value *Op : CE->operands())
        if (int M = node(Op); M >= 0)
          unify(N, M);
      return find(N);
    }
    if (isa<ConstantAggregate>(V)) {
      unsigned N = make();
      VN[V] = N;
      for (const Value *Op : cast<Constant>(V)->operands())
        if (int M = node(Op); M >= 0)
          unify(N, M);
      return find(N);
    }
    if (isa<GlobalIFunc>(V))
      return find(UPtr);
    if (isa<Constant>(V) && !isa<GlobalObject>(V))
      return find(UPtr); // other constant pointers: unknown, conservatively
    unsigned N = make();
    VN[V] = N;
    if (isa<GlobalObject>(V) || isa<AllocaInst>(V)) {
      unsigned O = make();
      Pt[N] = O;
      Site[O] = V;
      SiteNode[V] = O;
      if (auto *F = dyn_cast<Function>(V))
        Fns[O].push_back(const_cast<Function *>(F));
    }
    return find(N);
  }
  // Class a pointer value points into, or -1.
  int cls(const Value *V) {
    int N = node(V);
    return N < 0 ? -1 : int(pt(N));
  }
};

// [LLM-generated] RC-36: a LowerTypeTests jump table. It is called only
// through an entry, which jumps to that entry's function; its own body is
// inline asm. With -cheri-contract-cfi, !cheri.cfi.jumptable lists the
// entries; without it, a call through the table has an unknown callee.
static bool isLTTJumpTable(const Function *F) {
  return F && (F->getMetadata("cheri.cfi.jumptable") ||
               F->getName().starts_with(".cfi.jumptable"));
}
// Replace jump tables in Ts by the functions their entries jump to (the
// field-insensitive points-to does not know which entry). False if some
// entry is unknown (no metadata, or the function is gone).
static bool expandLTTJumpTables(SmallVectorImpl<Function *> &Ts) {
  if (none_of(Ts, isLTTJumpTable))
    return true;
  bool Ok = true;
  SmallVector<Function *, 8> R;
  for (Function *T : Ts) {
    if (!isLTTJumpTable(T)) {
      if (!is_contained(R, T))
        R.push_back(T);
      continue;
    }
    MDNode *MD = T->getMetadata("cheri.cfi.jumptable");
    if (!MD) {
      Ok = false;
      continue;
    }
    for (unsigned I = 1; I < MD->getNumOperands(); ++I) {
      auto *F = mdconst::dyn_extract_or_null<Function>(MD->getOperand(I));
      if (!F || isLTTJumpTable(F))
        Ok = false;
      else if (!is_contained(R, F))
        R.push_back(F);
    }
  }
  Ts.assign(R.begin(), R.end());
  return Ok;
}

struct ContractProver {
  Module &M;
  const DataLayout &DL;
  TargetLibraryInfoImpl TLII;
  Stats S;
  uint64_t NS = 0;
  ContractSet Hyp;
  DenseMap<Function *, std::unique_ptr<FnBundle>> Bs;
  PointsTo P;
  std::unique_ptr<TargetLibraryInfo> TLIc;
  // census
  unsigned FnsInternal = 0, FnsBlocked = 0;
  std::map<std::string, unsigned> FieldBlock;
  unsigned CandCount = 0, CandEnd = 0, CandNN = 0, CandFC = 0, CandFE = 0;
  unsigned CandExt = 0, CandRet = 0; // [LLM-generated] RC-42
  unsigned CandSlot = 0;               // [LLM-generated] RC-42 mod/ref
  // [LLM-generated] RC-44: spec annotations: per annotation its visible
  // uses (call sites; a slot: the function body) and the failing ones.
  struct SpecUse {
    bool Slot;
    const Function *F;
    unsigned A, Q;
    uint64_t E;
    std::string Unseen; // why not every caller is visible ("" all are)
    unsigned Sites = 0, ArSkip = 0;
    std::vector<CallBase *> Fail; // failing sites (with Kind: 'd'irect,
    std::vector<char> Kind;       // 'r'esolved to F alone, 'm'ay call F)
    bool BodyFail = false;
    // [LLM-generated] RC-45: unchecked, so checked at run time instead
    // (an entry check, or Stores store checks)
    bool RtChecked = false;
    unsigned Stores = 0;
    bool checked() const { return Unseen.empty() && Fail.empty() && !BodyFail; }
  };
  std::vector<SpecUse> SpecUses;
  // [LLM-generated] RC-45: annotations no run-time check can enforce
  // (dropped, so neither assumed nor used)
  std::vector<std::string> SpecRtDropped;
  // a slot's stores that may write it through another pointer
  std::map<std::tuple<const Function *, unsigned, unsigned, uint64_t>,
           std::vector<StoreInst *>>
      SlotAlias;
  unsigned SpecStores = 0, SpecStoresOk = 0, SpecStoresCap = 0;
  std::map<std::string, unsigned> SpecStoreWhy;
  std::vector<std::string> SpecStoreFail;

  ContractProver(Module &M)
      : M(M), DL(M.getDataLayout()), TLII(M.getTargetTriple()) {}

  FnInfer &fi(Function &F) {
    auto &B = Bs[&F];
    if (!B)
      B = std::make_unique<FnBundle>(F, TLII, S, NS);
    return B->FI;
  }
  const TargetLibraryInfo &tli(Function &F) {
    TLIc = std::make_unique<TargetLibraryInfo>(TLII, &F);
    return *TLIc;
  }

  // ---- [LLM-generated] Round 13: field-sensitive inclusion points-to ---------
  // Andersen-style, flow- and context-insensitive, with byte offsets inside
  // objects. Objects: allocas, globals, functions, allocation call sites, and
  // FU = memory and code we cannot see. A location is (object, offset) or
  // (object, ANY). Unseen code (bodyless calls, unknown callees, asm, the
  // program's callers) can read and write every escaped object and every
  // object reachable from one, except constant globals (IR: never written),
  // and can call every escaped function with escaped arguments. Used to
  // resolve indirect calls (a call resolves only if no location of its
  // callee value can hold a pointer written by unseen code) and to tell
  // whether an object may be written by unseen code.
  using FLoc = uint64_t;
  static constexpr int32_t FANY = INT32_MIN;
  static FLoc floc(unsigned O, int32_t K) { return (uint64_t(O) << 32) | uint32_t(K); }
  static unsigned fobj(FLoc L) { return unsigned(L >> 32); }
  static int32_t foff(FLoc L) { return int32_t(uint32_t(L)); }
  using FSet = SmallVector<FLoc, 2>; // sorted, unique
  std::vector<const Value *> FObj{nullptr}; // 0 = FU
  DenseMap<const Value *, unsigned> FObjOf;
  std::vector<uint8_t> FConst{0}, FEsc{1};
  bool FInitDone = false; // RC-43: constant globals hold their initializers only
  // [LLM-generated] RC-36: LowerTypeTests combined globals (!cheri.cfi.layout,
  // -cheri-contract-cfi) are split into one object per member global, as
  // before the merge. FMemberOf: for a member object, its combined global
  // and start offset (0: not a member). FSplit: for a combined global, its
  // members sorted by start (start, size, member object).
  struct FMember {
    int32_t Start;
    uint32_t Size;
    unsigned O;
  };
  std::vector<std::pair<unsigned, int32_t>> FMemberOf{{0, 0}};
  std::vector<uint8_t> FCanon{0}; // split, member or jump table: see fsplitCanon
  DenseMap<unsigned, SmallVector<FMember, 8>> FSplit;
  unsigned FSplitMembers = 0;
  // [LLM-generated] RC-36: LowerTypeTests jump tables (!cheri.cfi.jumptable):
  // entry size and, per entry, the object of the function it jumps to (0:
  // unknown, e.g. the function was deleted). A pointer to an entry is a
  // pointer to that function.
  DenseMap<unsigned, std::pair<uint32_t, SmallVector<unsigned, 8>>> FJT;
  unsigned FJTEntries = 0;
  std::vector<SmallVector<int32_t, 2>> FFields{{}};
  DenseMap<FLoc, FSet> FMem;
  DenseMap<const Value *, FSet> FVal, FConstCache;
  DenseMap<const Function *, FSet> FRet;
  DenseMap<CallBase *, SmallVector<Function *, 2>> FResolved; // indirect calls
  DenseSet<CallBase *> FUnresolved;
  // [LLM-generated] RC-34: indirect calls under an enforced CFI check and
  // their type id's members (-cheri-contract-cfi); calls resolved from it.
  CFIMap CFICallees;
  unsigned CFIUsed = 0, CFICapped = 0, CFINarrowed = 0;
  DenseMap<CallBase *, std::string> FWhy; // first reason an indirect call is open
  std::vector<unsigned> FEscList;
  // [LLM-generated] RC-37 (-cheri-contract-heap-context): allocator wrappers
  // and the one fresh allocation site each returns (an allocation call, or a
  // call of another wrapper); FCloneOf: for a per-call-site heap object (keyed
  // by the wrapper call), the wrapper's own object for that site.
  DenseMap<const Function *, const CallBase *> FWrapSite;
  DenseMap<unsigned, unsigned> FCloneOf;
  DenseSet<unsigned> FOriginEsc;
  unsigned FCapEsc = 0, FCapSets = 0;
  bool FChanged = false;
  unsigned FRounds = 0;

  unsigned fobjOf(const Value *V) {
    auto It = FObjOf.find(V);
    if (It != FObjOf.end())
      return It->second;
    unsigned N = FObj.size();
    FObj.push_back(V);
    FObjOf[V] = N;
    auto *GV = dyn_cast<GlobalVariable>(V);
    // RC-51: the initializer is the contents only when it is definitive (not
    // weak or interposable, not externally initialized)
    FConst.push_back(GV && GV->isConstant() && GV->hasDefinitiveInitializer());
    FMemberOf.push_back({0, 0});
    FCanon.push_back(0);
    FEsc.push_back(0);
    FFields.emplace_back();
    return N;
  }
  // union Src (offset shifted by D, or made ANY) into Dst; true if Dst grew
  // An escaped object that is not constant and not a function behaves exactly
  // like the unseen location FU: unseen code may write any value into it (reads
  // give FU), and whatever is written into it escapes. So it is folded into FU.
  bool fasU(unsigned O) const {
    return O == 0 || (FEsc[O] && !FConst[O] && !isa_and_nonnull<Function>(FObj[O]));
  }
  bool fjoin(FSet &Dst, const FSet &Src, int64_t D = 0, bool Any = false) {
    bool Grew = false;
    for (FLoc L : Src) {
      unsigned O = fobj(L);
      int32_t K = foff(L);
      if (O && fasU(O))
        O = 0;
      // RC-38 (-cheri-contract-fs-u-subsumes, default on): see fuSubsume
      if (O && FUSub && FEsc[O] && !Dst.empty() && fobj(Dst[0]) == 0)
        continue;
      if (O == 0 || Any || K == FANY)
        K = FANY;
      else {
        int64_t NK = int64_t(K) + D;
        K = (NK > INT32_MAX / 2 || NK < INT32_MIN / 2) ? FANY : int32_t(NK);
      }
      if (K != FANY && FCanon[O])
        fsplitCanon(O, K);
      FLoc N = floc(O, K);
      auto It = std::lower_bound(Dst.begin(), Dst.end(), N);
      if (It != Dst.end() && *It == N)
        continue;
      // (O, ANY) already covers (O, K)
      if (K != FANY && std::binary_search(Dst.begin(), Dst.end(), floc(O, FANY)))
        continue;
      Dst.insert(It, N);
      Grew = true;
    }
    if (Grew) {
      // widening: more than 8 offsets of one object collapse to ANY
      for (unsigned I = 0; I < Dst.size();) {
        unsigned J = I;
        while (J < Dst.size() && fobj(Dst[J]) == fobj(Dst[I]))
          ++J;
        bool HasAny = false;
        for (unsigned K2 = I; K2 < J; ++K2)
          HasAny |= foff(Dst[K2]) == FANY;
        if ((J - I > 8 || HasAny) && J - I > 1) {
          unsigned O = fobj(Dst[I]);
          Dst.erase(Dst.begin() + I, Dst.begin() + J);
          Dst.insert(Dst.begin() + I, floc(O, FANY));
          J = I + 1;
        }
        I = J;
      }
    }
    return Grew;
  }
  // [LLM-generated] RC-36: an exact offset in a split combined global, or
  // in one of its members, names the member that covers it (one past the end
  // stays in the member); an offset outside every member stays on the
  // combined global (which holds every member's fields: sound).
  void fsplitCanon(unsigned &O, int32_t &K) {
    if (auto JI = FJT.find(O); JI != FJT.end()) {
      auto &[Esz, Ts] = JI->second;
      if (K >= 0 && K % int32_t(Esz) == 0 && unsigned(K / Esz) < Ts.size() &&
          Ts[K / Esz]) {
        O = Ts[K / Esz];
        K = 0;
      }
      return;
    }
    if (auto [P, St] = FMemberOf[O]; P) {
      const FMember *M = nullptr;
      for (const FMember &X : FSplit[P])
        if (X.O == O)
          M = &X;
      if (K >= 0 && uint32_t(K) <= M->Size)
        return;
      O = P;
      K = int32_t(int64_t(K) + St);
    }
    auto It = FSplit.find(O);
    if (It == FSplit.end())
      return;
    auto &Ms = It->second;
    auto MI = std::upper_bound(Ms.begin(), Ms.end(), K,
                               [](int32_t V, const FMember &X) { return V < X.Start; });
    if (MI == Ms.begin())
      return;
    --MI;
    if (int64_t(K) - MI->Start <= int64_t(MI->Size)) {
      K -= MI->Start;
      O = MI->O;
    }
  }
  // build the members of each combined global, and the jump table entries
  void fsplitSetup() {
    for (Function &JF : M) {
      MDNode *MD = JF.getMetadata("cheri.cfi.jumptable");
      if (!MD || MD->getNumOperands() < 1)
        continue;
      auto *Esz = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(0));
      if (!Esz || Esz->isZero() || Esz->getZExtValue() > 4096)
        continue;
      SmallVector<unsigned, 8> Ts;
      for (unsigned I = 1; I < MD->getNumOperands(); ++I) {
        auto *F = mdconst::dyn_extract_or_null<Function>(MD->getOperand(I));
        Ts.push_back(F ? fobjOf(F) : 0);
      }
      FJTEntries += Ts.size();
      FCanon[fobjOf(&JF)] = 1;
      FJT[fobjOf(&JF)] = {uint32_t(Esz->getZExtValue()), std::move(Ts)};
    }
    for (GlobalVariable &GV : M.globals()) {
      MDNode *MD = GV.getMetadata("cheri.cfi.layout");
      auto *CS = GV.hasInitializer() ? dyn_cast<ConstantStruct>(GV.getInitializer()) : nullptr;
      if (!MD || !GV.isConstant() || !CS || MD->getNumOperands() % 2)
        continue;
      const StructLayout *SL = DL.getStructLayout(CS->getType());
      // member aliases (LowerTypeTests names them after the original globals)
      DenseMap<int64_t, const GlobalAlias *> Al;
      for (const GlobalAlias &GA : M.aliases()) {
        APInt Off(DL.getIndexTypeSizeInBits(GA.getType()), 0);
        if (GA.getAliasee()->stripAndAccumulateConstantOffsets(DL, Off, true) == &GV)
          Al.try_emplace(Off.getSExtValue(), &GA);
      }
      unsigned P = fobjOf(&GV);
      SmallVector<FMember, 8> Ms;
      bool Ok = true;
      for (unsigned I = 0; I + 1 < MD->getNumOperands() && Ok; I += 2) {
        auto *Off = mdconst::dyn_extract<ConstantInt>(MD->getOperand(I));
        auto *Sz = mdconst::dyn_extract<ConstantInt>(MD->getOperand(I + 1));
        if (!Off || !Sz || Off->getZExtValue() > INT32_MAX / 4 || Sz->getZExtValue() > INT32_MAX / 4) {
          Ok = false;
          break;
        }
        int64_t St = Off->getSExtValue();
        // the struct element that holds the member's initializer
        unsigned E = SL->getElementContainingOffset(St);
        if (SL->getElementOffset(E) != uint64_t(St) ||
            DL.getTypeAllocSize(CS->getOperand(E)->getType()) < Sz->getZExtValue()) {
          Ok = false;
          break;
        }
        const Value *Key = Al.lookup(St);
        if (!Key)
          Key = ConstantExpr::getGetElementPtr(
              Type::getInt8Ty(M.getContext()), &GV,
              ConstantInt::get(Type::getInt64Ty(M.getContext()), St));
        if (FObjOf.count(Key)) {
          Ok = false;
          break;
        }
        unsigned O = fobjOf(Key);
        FConst[O] = 1;
        FMemberOf[O] = {P, int32_t(St)};
        Ms.push_back({int32_t(St), uint32_t(Sz->getZExtValue()), O});
        finit(O, CS->getOperand(E), 0);
      }
      llvm::sort(Ms, [](const FMember &A, const FMember &B) { return A.Start < B.Start; });
      for (unsigned I = 1; I < Ms.size() && Ok; ++I)
        Ok = int64_t(Ms[I - 1].Start) + Ms[I - 1].Size <= Ms[I].Start;
      if (!Ok) { // malformed: members stay unsplit (only more conservative)
        for (FMember &X : Ms)
          FMemberOf[X.O] = {0, 0};
        continue;
      }
      FSplitMembers += Ms.size();
      FCanon[P] = 1;
      for (FMember &X : Ms)
        FCanon[X.O] = 1;
      FSplit[P] = std::move(Ms);
    }
  }
  // [LLM-generated] RC-38: the unknown location FU stands for every escaped
  // object. Escaped non-constant data objects already fold into it (fasU);
  // escaped functions and constant objects are kept by name because a set
  // without FU needs them (callees, initializer contents). In a set that
  // holds FU they add nothing: a call through it is an unseen call (which
  // then escapes all the arguments, see fcall, and an escaped function's
  // parameters and result are FU already), a load through FU gives FU (the contents of an escaped
  // object escape), and a store through FU escapes the value (a store to a
  // constant object would be UB). So with -cheri-contract-fs-u-subsumes they
  // are dropped from such sets, which keeps the sets that the
  // flow-insensitive smear fills with every escaped vtable, RTTI object and
  // virtual function small.
  bool FUSub = false;
  bool fuSubsume(FSet &S) {
    if (!FUSub || S.empty() || fobj(S[0]) != 0)
      return false;
    unsigned N0 = S.size();
    S.erase(std::remove_if(S.begin() + 1, S.end(), [&](FLoc L) { return FEsc[fobj(L)]; }),
            S.end());
    return S.size() != N0;
  }
  bool fadd(FSet &Dst, const FSet &Src, int64_t D = 0, bool Any = false) {
    bool G = fjoin(Dst, Src, D, Any);
    FChanged |= G;
    return G;
  }
  static bool fhasU(const FSet &S) { return !S.empty() && fobj(S[0]) == 0; }

  // constants: globals, functions, constant expressions, aggregates
  FSet fconst(const Constant *C) {
    auto It = FConstCache.find(C);
    if (It != FConstCache.end())
      return It->second;
    FSet R;
    if (auto *GA = dyn_cast<GlobalAlias>(C))
      R = fconst(GA->getAliasee());
    else if (isa<GlobalIFunc>(C))
      R = {floc(0, FANY)};
    else if (isa<GlobalObject>(C))
      R = {floc(fobjOf(C), 0)};
    else if (auto *CE = dyn_cast<ConstantExpr>(C)) {
      if (CE->getOpcode() == Instruction::IntToPtr) {
        // [CHERI purecap] a constant integer carries no capability
        if (!isa<ConstantInt>(CE->getOperand(0)))
          R = {floc(0, FANY)};
      } else if (CE->getOpcode() == Instruction::GetElementPtr) {
        auto *G = cast<GEPOperator>(CE);
        APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
        FSet B = fconst(cast<Constant>(G->getPointerOperand()));
        if (G->accumulateConstantOffset(DL, Off))
          fjoin(R, B, Off.getSExtValue());
        else
          fjoin(R, B, 0, true);
      } else if (CE->getOpcode() == Instruction::PtrToInt) {
      } else
        for (const Use &Op : CE->operands())
          if (auto *OC = dyn_cast<Constant>(Op))
            fjoin(R, fconst(OC), 0, !CE->isCast());
    } else if (isa<ConstantAggregate>(C)) {
      for (const Use &Op : C->operands())
        fjoin(R, fconst(cast<Constant>(Op)));
    }
    FConstCache[C] = R;
    return R;
  }
  FSet &fval(const Value *V) { return FVal[V]; }
  FSet fget(const Value *V) {
    if (auto *C = dyn_cast<Constant>(V))
      return fconst(C);
    auto It = FVal.find(V);
    return It == FVal.end() ? FSet() : It->second;
  }
  // constant initializers: pointers at their byte offsets
  void finit(unsigned O, const Constant *C, int64_t Off) {
    if (!mayHoldPtr(C->getType()) || C->isNullValue() || isa<UndefValue>(C))
      return;
    if (auto *CS = dyn_cast<ConstantStruct>(C)) {
      const StructLayout *SL = DL.getStructLayout(CS->getType());
      for (unsigned I = 0; I < CS->getNumOperands(); ++I)
        finit(O, CS->getOperand(I), Off + SL->getElementOffset(I));
      return;
    }
    if (isa<ConstantArray>(C) || isa<ConstantVector>(C)) {
      Type *ET = isa<ConstantArray>(C) ? cast<ArrayType>(C->getType())->getElementType()
                                       : cast<VectorType>(C->getType())->getElementType();
      uint64_t ES = DL.getTypeAllocSize(ET);
      for (unsigned I = 0; I < C->getNumOperands(); ++I)
        finit(O, cast<Constant>(C->getOperand(I)), Off + int64_t(I * ES));
      return;
    }
    fwrite1(O, Off > INT32_MAX / 2 ? FANY : int32_t(Off), fconst(C));
  }
  void fwrite1(unsigned O, int32_t K, const FSet &V) {
    if (V.empty())
      return;
    // RC-43: a store to a constant global is undefined, so a write that
    // reaches one only through points-to imprecision changes nothing
    if (ContractEscNarrow && FInitDone && O != 0 && FConst[O])
      return;
    if (O == 0 || FEsc[O]) {
      FCurDst = O, FCurViaDst = true; // RC-39: trace only
      fescape(V); // unseen code can read it from there
      FCurDst = 0, FCurViaDst = false;
      if (O == 0)
        return;
    }
    FLoc L = floc(O, K);
    if (ContractTrace && FCurI && isa<StoreInst>(FCurI)) {
      auto &SV = FStoresTo[O];
      const Value *SVal = cast<StoreInst>(FCurI)->getValueOperand();
      if (!is_contained(SV, SVal) && SV.size() < 64)
        SV.push_back(SVal);
    }
    if (K != FANY && !llvm::is_contained(FFields[O], K))
      FFields[O].push_back(K);
    fadd(FMem[L], V);
    if (ContractTrace && !FUM.count(L) && fsetU(FMem[L])) {
      FWhyU W;
      W.Seq = FSeq;
      W.Note = FCurI ? std::string("written by ") + FCurI->getOpcodeName() + "@" + locOf(FCurI) : "init";
      if (FCurI && isa<StoreInst>(FCurI))
        W.ViaV = cast<StoreInst>(FCurI)->getValueOperand();
      FUM[L] = W;
    }
  }
  // read Sz bytes at (O, K); Sz 0: one pointer field
  void fread1(unsigned O, int32_t K, uint64_t Sz, FSet &Out) {
    if (O == 0) {
      fjoin(Out, {floc(0, FANY)});
      return;
    }
    if (FEsc[O] && !FConst[O])
      fjoin(Out, {floc(0, FANY)});
    auto Get = [&](int32_t F) {
      auto It = FMem.find(floc(O, F));
      if (It != FMem.end())
        fjoin(Out, It->second);
    };
    Get(FANY);
    if (K == FANY) {
      for (int32_t F : FFields[O])
        Get(F);
      return;
    }
    if (Sz == 0) {
      Get(K);
      return;
    }
    for (int32_t F : FFields[O])
      if (F >= K && int64_t(F) < int64_t(K) + int64_t(Sz))
        Get(F);
  }
  // trace only: why each object escaped
  const Instruction *FCurI = nullptr;
  unsigned FCurHolder = 0;
  DenseMap<unsigned, std::string> FEscWhy;
  // [LLM-generated] RC-39 (trace only): the structured version of FEscWhy, for
  // the open-call root-cause classification: the escaped object that held this
  // one (0: none), the instruction that escaped it, and a tag for escapes made
  // outside any instruction (cap fallback)
  struct FEscBy {
    unsigned Holder = 0;
    const Instruction *I = nullptr;
    const char *Tag = nullptr;
    unsigned Stamp = 0; // FSeq when it escaped (a total order over events)
    unsigned Dst = 0;   // escaped by a write into this escaped object (0: unknown/none)
    bool ViaDst = false;
  };
  DenseMap<unsigned, FEscBy> FEscByMap;
  const char *FCurTag = nullptr;
  unsigned FCurDst = 0;
  bool FCurViaDst = false;
  DenseMap<const CallBase *, unsigned> FOpenRound;
  // trace only: first reason FU entered a value / memory cell / return set
  struct FWhyU {
    unsigned Seq = 0;
    std::string Note;            // terminal description, or step label
    const Value *ViaV = nullptr; // continue at this value
    FLoc ViaM = 0;               // or at this memory cell
    bool HasM = false;
    unsigned EscO = 0;           // or: escaped object
    unsigned ParamEscO = 0;      // RC-39: escaped function whose parameter this is
    const Function *ViaRet = nullptr;
  };
  DenseMap<const Value *, FWhyU> FUV;
  DenseMap<FLoc, FWhyU> FUM;
  DenseMap<const Function *, FWhyU> FUR;
  unsigned FWatch = 0; // trace only: track this object instead of FU
  bool fsetU(const FSet &S) {
    if (FWatch)
      return any_of(S, [&](FLoc L) { return fobj(L) == FWatch; });
    return !S.empty() && fobj(S[0]) == 0;
  }
  // reason a load / generic instruction got FU, computed right when it did
  FWhyU fwhyInst(const Instruction &I) {
    FWhyU W;
    W.Seq = FSeq;
    if (auto *LI = dyn_cast<LoadInst>(&I)) {
      const Value *P = LI->getPointerOperand();
      FSet PS = fget(P);
      if (!FWatch && fsetU(PS)) {
        W.Note = "load via ptr";
        W.ViaV = P;
        return W;
      }
      for (FLoc L : PS)
        if (FEsc[fobj(L)] && !FConst[fobj(L)]) {
          // RC-39: the earliest to escape, so the root-cause chains are well-founded
          if (W.EscO && FEscByMap.lookup(W.EscO).Stamp <= FEscByMap.lookup(fobj(L)).Stamp)
            continue;
          W.Note = "load of escaped";
          W.EscO = fobj(L);
        }
      if (W.EscO)
        return W;
      for (FLoc L : PS) {
        unsigned O = fobj(L);
        auto Try = [&](int32_t K) {
          auto It = FMem.find(floc(O, K));
          if (It != FMem.end() && fsetU(It->second)) {
            W.Note = "load of cell";
            W.ViaM = floc(O, K);
            W.HasM = true;
            return true;
          }
          return false;
        };
        if (Try(FANY) || Try(foff(L)))
          return W;
        for (int32_t K : FFields[O])
          if (Try(K))
            return W;
      }
      W.Note = "load ?";
      return W;
    }
    if (auto *CB = dyn_cast<CallBase>(&I)) {
      Function *F = CB->getCalledFunction();
      if (!F) {
        if (auto It = FResolvedNow(CB))
          F = It;
      }
      if (F && !F->isDeclaration() && fsetU(FRet[F])) {
        W.Note = "ret";
        W.ViaRet = F;
        return W;
      }
      W.Note = std::string("result of ") + (F ? F->getName().str() : "open indirect call") + " at " + locOf(CB);
      return W;
    }
    if (isa<IntToPtrInst>(I) || isa<LandingPadInst>(I) || isa<VAArgInst>(I)) {
      W.Note = std::string(I.getOpcodeName()) + " at " + locOf(&I);
      return W;
    }
    for (const Value *Op : I.operands())
      if (mayHoldPtr(Op->getType()) && fsetU(fget(Op))) {
        W.Note = I.getOpcodeName();
        W.ViaV = Op;
        return W;
      }
    W.Note = std::string(I.getOpcodeName()) + " ?";
    return W;
  }
  Function *FResolvedNow(const CallBase *CB) {
    FSet T = fget(CB->getCalledOperand());
    if (T.size() == 1 && fobj(T[0]))
      return dyn_cast_or_null<Function>(const_cast<Value *>(FObj[fobj(T[0])]));
    return nullptr;
  }
  // [LLM-generated] RC-39 (trace only): why an escaped object escaped, as a
  // short category path: the holder chain down to the escaping instruction.
  std::set<unsigned> EscSeen; // cycle guard for one root query
  std::string fescRoot(unsigned O, int Depth = 0) {
    if (Depth == 0 || Depth == 1000)
      EscSeen.clear();
    std::string Out;
    unsigned Hops = 0;
    for (; O && Hops < 64; ++Hops) {
      auto It = FEscByMap.find(O);
      if (It == FEscByMap.end()) {
        auto *F = dyn_cast_or_null<Function>(const_cast<Value *>(FObj[O]));
        return Out + (F && !F->hasLocalLinkage() ? "EXTERNAL-FN " + F->getName().str() : "INIT " + fname(O));
      }
      if (It->second.Holder) {
        O = It->second.Holder;
        continue;
      }
      if (It->second.Tag)
        return Out + "TAG-" + It->second.Tag;
      const Instruction *I = It->second.I;
      if (!I)
        return Out + "INIT " + fname(O);
      std::string R;
      unsigned T = It->second.Stamp;
      if (!EscSeen.insert(O).second)
        return Out + "CYCLE";
      if (auto *CB = dyn_cast<CallBase>(I)) {
        Function *F = CB->getCalledFunction();
        if (!F) {
          R = std::string(isa<InvokeInst>(I) ? "INVOKE" : "CALL") + "-INDIRECT@" + std::to_string(T) + "[" + locOf(I) + "]";
          if (Depth < 600)
            R += " (callee <- " + froot(CB->getCalledOperand(), Depth + 1) + ")";
        }
        else if (F->isIntrinsic())
          R = "INTRINSIC " + F->getName().str();
        else if (F->isDeclaration())
          R = "CALL-DECL " + F->getName().str();
        else
          R = "CALL-DEFINED " + F->getName().str();
      } else if (auto *SI = dyn_cast<StoreInst>(I)) {
        R = "STORE@" + std::to_string(T) + "[" + locOf(I) + "]";
        // the value was written into unknown memory or into an object that
        // had escaped: follow what made that destination unknown
        if (It->second.ViaDst && It->second.Dst) {
          if (Depth < 600)
            R += " (into escaped <- " + fescRoot(It->second.Dst, Depth + 1) + ")";
          else
            R += " (into escaped)";
        } else if (It->second.ViaDst)
          R += " (into unknown)";
        else if (Depth < 600)
          R += " (ptr <- " + froot(SI->getPointerOperand(), Depth + 1) + ")";
      } else
        R = I->getOpcodeName();
      return Out + R;
    }
    return Out + "...";
  }
  // [LLM-generated] RC-39 (trace only): the terminal cause of the unknown
  // location in V's points-to set (the end of fexplain2's chain).
  std::string froot(const Value *V, int Depth = 0) {
    FWhyU W;
    const Value *CurV = V;
    FLoc CurM = 0;
    bool IsM = false;
    const Function *CurR = nullptr;
    for (int D = 0; D < 60; ++D) {
      if (CurR) {
        auto It = FUR.find(CurR);
        if (It == FUR.end())
          return "ret-?";
        W = It->second;
      } else if (IsM) {
        auto It = FUM.find(CurM);
        if (It == FUM.end())
          return "cell-?";
        W = It->second;
        if (W.Note == "init")
          return "CELL-INIT";
      } else {
        if (auto *GV = dyn_cast<GlobalValue>(CurV))
          return "GLOBAL-ESCAPED <- " + fescRoot(fobjOf(GV), Depth);
        if (isa<Constant>(CurV))
          return "const";
        auto It = FUV.find(CurV);
        if (It == FUV.end())
          return "value-?";
        W = It->second;
      }
      CurR = nullptr;
      IsM = false;
      if (W.ParamEscO)
        return "ESCAPED-FN-PARAM@" + std::to_string(W.Seq) + "(" + fname(W.ParamEscO) + ") <- " + fescRoot(W.ParamEscO, Depth);
      if (W.EscO)
        return std::string(W.Note.rfind("load", 0) == 0 ? "LOAD-OF-ESCAPED" : W.Note.rfind("holds", 0) == 0 ? "CELL-HOLDS-ESCAPED" : "POINTS-TO-ESCAPED") +
               "@" + std::to_string(W.Seq) + "(" + fname(W.EscO) + ") <- " + fescRoot(W.EscO, Depth);
      if (W.ViaRet)
        CurR = W.ViaRet;
      else if (W.HasM) {
        IsM = true;
        CurM = W.ViaM;
      } else if (W.ViaV)
        CurV = W.ViaV;
      else {
        std::string N = W.Note;
        if (N.rfind("result of ", 0) == 0) {
          size_t A = N.find(" at ");
          return "UNSEEN-RESULT " + N.substr(10, A == std::string::npos ? std::string::npos : A - 10);
        }
        if (size_t A = N.find(" at "); A != std::string::npos)
          N = N.substr(0, A);
        return "OTHER " + N;
      }
    }
    return "...";
  }
  std::string fexplain2(const Value *V) {
    std::string Out;
    FWhyU W;
    const Value *CurV = V;
    FLoc CurM = 0;
    bool IsM = false;
    const Function *CurR = nullptr;
    for (int D = 0; D < 40; ++D) {
      if (CurR) {
        auto It = FUR.find(CurR);
        if (It == FUR.end())
          return Out + " <- ret of " + CurR->getName().str() + " ?";
        W = It->second;
        Out += " <- ret of " + CurR->getName().str();
      } else if (IsM) {
        auto It = FUM.find(CurM);
        if (It == FUM.end())
          return Out + " <- cell ?";
        W = It->second;
        Out += " <- cell " + fname(fobj(CurM)) + "+" + std::to_string(foff(CurM));
      } else {
        if (auto *GV = dyn_cast<GlobalValue>(CurV)) {
          unsigned O = fobjOf(GV);
          return Out + " <- @" + GV->getName().str() + " [" + FEscWhy.lookup(O) + "]";
        }
        if (isa<Constant>(CurV))
          return Out + " <- const";
        auto It = FUV.find(CurV);
        if (It == FUV.end())
          return Out + " <- value ?";
        W = It->second;
        if (auto *I = dyn_cast<Instruction>(CurV))
          Out += " <- " + std::string(I->getOpcodeName()) + "@" + locOf(I);
        else if (auto *A = dyn_cast<Argument>(CurV))
          Out += " <- arg" + std::to_string(A->getArgNo()) + " of " + A->getParent()->getName().str();
      }
      Out += " {" + W.Note + "}";
      CurR = nullptr;
      IsM = false;
      if (W.EscO)
        return Out + " escaped " + fname(W.EscO) + " [" + FEscWhy.lookup(W.EscO) + "]";
      if (W.ViaRet)
        CurR = W.ViaRet;
      else if (W.HasM) {
        IsM = true;
        CurM = W.ViaM;
      } else if (W.ViaV)
        CurV = W.ViaV;
      else
        return Out;
    }
    return Out + " ...";
  }
  unsigned FSeq = 0;
  std::string fname(unsigned O) {
    if (!O)
      return "<unseen>";
    const Value *V = FObj[O];
    std::string S;
    raw_string_ostream OS(S);
    if (auto *I = dyn_cast<Instruction>(V))
      OS << I->getOpcodeName() << " in " << I->getFunction()->getName() << " (" << locOf(I) << ")";
    else
      OS << "@" << V->getName();
    return S;
  }
  void fescape(const FSet &V) {
    for (FLoc L : V) {
      unsigned O = fobj(L);
      if (O && !FEsc[O]) {
        FEsc[O] = 1;
        FEscList.push_back(O);
        FChanged = true;
        if (ContractTrace)
          FEscByMap[O] = {FCurHolder, FCurI, FCurTag, FSeq, FCurDst, FCurViaDst};
        if (ContractTrace)
          FEscWhy[O] = "r" + std::to_string(FRounds) + " s" + std::to_string(FSeq) + " " + std::string() + (FCurHolder ? "held by escaped " + fname(FCurHolder)
                       : FCurI    ? std::string(FCurI->getOpcodeName()) +
                                     (isa<CallBase>(FCurI)
                                          ? (cast<CallBase>(FCurI)->getCalledFunction()
                                                 ? " " + cast<CallBase>(FCurI)->getCalledFunction()->getName().str()
                                                 : std::string(" indirect"))
                                          : std::string()) +
                                     " at " + locOf(FCurI) +
                                     " in " + FCurI->getFunction()->getName().str()
                                  : std::string("start"));
      }
    }
  }
  // closure: what an escaped object holds escapes; escaped functions are
  // called by unseen code with unseen arguments and their results escape
  void fescClosure() {
    for (unsigned I = 0; I < FEscList.size(); ++I) {
      unsigned O = FEscList[I];
      FCurHolder = O;
      // RC-36: a member's capability may reach the whole combined global
      if (unsigned P = FMemberOf[O].first)
        fescape({floc(P, 0)});
      // RC-37: a per-call-site copy escaping: the same allocation, named by
      // the wrapper's own object, escapes after the wrapper returns. The
      // solver needs nothing (the wrapper never sees it again), but the
      // escape queries on that object say so (FOriginEsc).
      if (auto CI = FCloneOf.find(O); CI != FCloneOf.end())
        FOriginEsc.insert(CI->second);
      for (int32_t F : FFields[O])
        if (auto It = FMem.find(floc(O, F)); It != FMem.end())
          fescape(FSet(It->second));
      if (auto It = FMem.find(floc(O, FANY)); It != FMem.end())
        fescape(FSet(It->second));
      if (auto *F = dyn_cast_or_null<Function>(const_cast<Value *>(FObj[O])))
        if (!F->isDeclaration()) {
          for (Argument &A : F->args())
            if (mayHoldPtr(A.getType()))
            {
              fadd(fval(&A), {floc(0, FANY)});
              if (ContractTrace && !FUV.count(&A)) {
                FWhyU W;
                W.Seq = FSeq;
                W.Note = "param of escaped fn [" + FEscWhy.lookup(O) + "]";
                W.ParamEscO = O;
                FUV[&A] = W;
              }
            }
          fescape(FRet[F]);
        }
    }
    FCurHolder = 0;
  }
  void funseenCall(CallBase *CB, bool EscapeAll = false) {
    MemoryEffects ME = CB->getMemoryEffects();
    bool NoWrite = !isModSet(ME.getModRef()) && !EscapeAll;
    FSet R;
    for (unsigned K = 0; K < CB->arg_size(); ++K) {
      Value *A = CB->getArgOperand(K);
      if (!mayHoldPtr(A->getType()))
        continue;
      FSet S = fget(A);
      if (!(NoWrite && CB->doesNotCapture(K)))
        fescape(S);
      fjoin(R, S, 0, true);
    }
    if (mayHoldPtr(CB->getType())) {
      R.push_back(floc(0, FANY));
      llvm::sort(R);
      R.erase(std::unique(R.begin(), R.end()), R.end());
      fadd(fval(CB), R);
    }
  }
  DenseMap<const Function *, SmallSetVector<const CallBase *, 4>> FCallers; // trace only
  // [LLM-generated] RC-43 (-cheri-contract-escape-narrow): the receiver of
  // a call whose callee is loaded at a constant offset K from a pointer
  // that was itself loaded from an argument P: callee = *(*P + K), or
  // (Direct) from the argument P itself: callee = *(P + K), the shape of a
  // C object with its own function pointer (obj->destructor(obj)). Returns
  // P's argument number, or -1 for another shape.
  // [LLM-generated] RC-51: -cheri-contract-callee-entry rests on capability
  // calls: a data capability has no execute permission and a sentry cannot be
  // offset, so the call traps. Not for an integer-address (addrspace 0) call.
  bool calleeEntry(const CallBase *CB) const {
    return ContractCalleeEntry && CB && specRtPtr(CB->getCalledOperand(), DL);
  }
  // [LLM-generated] RC-51: a body that is the code a call runs: not a
  // declaration, and an exact definition (a linkonce_odr / weak / interposable
  // body may be replaced at link time by another, differently refined copy).
  static bool fexact(const Function &F) {
    return !F.isDeclaration() && F.hasExactDefinition();
  }
  int fvcallRecv(const CallBase *CB, int64_t &K, bool &Direct) {
    if (!ContractEscNarrow || CB->arg_size() == 0)
      return -1;
    auto *L1 = dyn_cast<LoadInst>(CB->getCalledOperand()->stripPointerCasts());
    if (!L1)
      return -1;
    K = 0;
    const Value *P = L1->getPointerOperand()->stripPointerCasts();
    if (auto *GO = dyn_cast<GEPOperator>(P)) {
      APInt A(DL.getIndexTypeSizeInBits(GO->getType()), 0);
      if (!GO->accumulateConstantOffset(DL, A) || !A.isSignedIntN(30))
        return -1;
      K = A.getSExtValue();
      P = GO->getPointerOperand()->stripPointerCasts();
    }
    Direct = true;
    for (unsigned J = 0; J < CB->arg_size(); ++J)
      if (CB->getArgOperand(J)->getType()->isPointerTy() &&
          CB->getArgOperand(J)->stripPointerCasts() == P)
        return int(J);
    Direct = false;
    auto *L2 = dyn_cast<LoadInst>(P);
    if (!L2)
      return -1;
    const Value *B = L2->getPointerOperand()->stripPointerCasts();
    for (unsigned J = 0; J < CB->arg_size(); ++J)
      if (CB->getArgOperand(J)->getType()->isPointerTy() &&
          CB->getArgOperand(J)->stripPointerCasts() == B)
        return int(J);
    return -1;
  }
  // RC-43: the receiver locations that can make the call above reach F: an
  // object whose pointer field at the receiver's offset may hold a pointer
  // to memory with F at offset K. Sound for the flow-insensitive sets: the
  // callee loaded at run time is in the field read at (vptr object, offset
  // + K), and the vptr in the field read at the receiver's location (any
  // field for an unknown offset; Direct: the receiver is the vptr), so a
  // location whose reads cannot yield F never reaches F here. Kept when we
  // cannot tell: the unknown location, a field read that yields the unknown
  // location, an alias, a function at a nonzero offset or a jump table, or
  // (without -cheri-contract-callee-entry) a data object. Dropped when the
  // reads hold only other functions, data or nothing (calling a null or
  // untagged value traps).
  FSet fvcallRecvFor(const FSet &Recv, int64_t K, bool Direct, const Function &F) {
    FSet R;
    for (FLoc L : Recv) {
      unsigned O = fobj(L);
      bool Keep = O == 0;
      if (!Keep) {
        FSet V;
        if (Direct)
          V.push_back(L);
        else
          fread1(O, foff(L), 0, V);
        for (FLoc VL : V) {
          unsigned VO = fobj(VL);
          if (VO == 0) {
            Keep = true;
            break;
          }
          // an unknown offset reads every field
          int64_t FK = int64_t(foff(VL)) + K;
          if (foff(VL) == FANY || FK > INT32_MAX / 2 || FK < 0)
            FK = FANY;
          FSet Fn;
          fread1(VO, int32_t(FK), 0, Fn);
          for (FLoc FL : Fn) {
            const Value *OV = fobj(FL) ? FObj[fobj(FL)] : nullptr;
            auto *G = dyn_cast_or_null<Function>(OV);
            // with -cheri-contract-callee-entry a data object is not a
            // target: calling it traps (see fcallee)
            bool Data = false;
            if (calleeEntry(CurRecvCall) && OV && !G && !isa<GlobalIFunc>(OV)) {
              auto *GA = dyn_cast<GlobalAlias>(OV);
              Data = !GA || (!GA->isInterposable() &&
                             isa_and_nonnull<GlobalVariable>(GA->getAliaseeObject()));
            }
            if (Data)
              continue;
            if (!G || G == &F || foff(FL) != 0 || isLTTJumpTable(G)) {
              Keep = true;
              break;
            }
          }
          if (Keep)
            break;
        }
      }
      if (Keep)
        R.push_back(L);
      else
        FRecvCalls.insert(CurRecvCall);
    }
    return R;
  }
  const CallBase *CurRecvCall = nullptr;
  DenseSet<const CallBase *> FRecvCalls; // RC-43: a receiver dropped at least once
  void fbind(CallBase *CB, Function &F) {
    // RC-43: the receiver locations that can reach F; none (of some): the
    // call never reaches F, so nothing is bound
    int64_t RK = 0;
    bool RD = false;
    int RJ = fvcallRecv(CB, RK, RD);
    FSet RS;
    if (RJ >= 0) {
      FSet R0 = fget(CB->getArgOperand(RJ));
      CurRecvCall = CB;
      RS = fvcallRecvFor(R0, RK, RD, F);
      if (RS.empty() && !R0.empty())
        return;
      if (RS.size() == R0.size())
        RJ = -1; // nothing dropped
    }
    if (ContractTrace)
      FCallers[&F].insert(CB);
    for (unsigned K = 0; K < CB->arg_size(); ++K) {
      Value *A = CB->getArgOperand(K);
      if (!mayHoldPtr(A->getType()))
        continue;
      if (K < F.arg_size()) {
        if (int(K) == RJ)
          fadd(fval(F.getArg(K)), RS);
        else
          fadd(fval(F.getArg(K)), fget(A));
        if (ContractTrace && !FUV.count(F.getArg(K)) && fsetU(fval(F.getArg(K)))) {
          FWhyU W;
          W.Seq = FSeq;
          W.Note = "passed at " + locOf(CB);
          W.ViaV = A;
          FUV[F.getArg(K)] = W;
        }
      }
      else
        fescape(fget(A)); // varargs: read back through va_arg as unseen
    }
    if (mayHoldPtr(CB->getType())) {
      if (auto WI = FWrapSite.find(&F); WI != FWrapSite.end())
        return fbindWrapper(CB, WI->second);
      fadd(fval(CB), FRet[&F]);
    }
  }
  // [LLM-generated] RC-37: the result of a call of an allocator wrapper.
  // The wrapper's fresh object A is reachable only through its result (see
  // findAllocWrappers), so each call site may name its own copy C (keyed by
  // the call) holding what A holds, A itself replaced by C. Sound: one
  // dynamic allocation is A inside the wrapper and C after it returns, and
  // nothing keeps A past the return; if C escapes, A escapes (fescClosure).
  void fbindWrapper(CallBase *CB, const CallBase *Site) {
    unsigned A = fobjOf(Site), C = fobjOf(CB);
    FCloneOf[C] = A;
    auto Sub = [&](const FSet &S) {
      FSet R;
      for (FLoc L : S)
        R.push_back(fobj(L) == A ? floc(C, foff(L)) : L);
      llvm::sort(R);
      R.erase(std::unique(R.begin(), R.end()), R.end());
      return R;
    };
    if (FEsc[A]) // A folds into FU in the sets, which then hide C: C escapes
      fescape({floc(C, 0)});
    SmallVector<int32_t, 8> Fs(FFields[A].begin(), FFields[A].end());
    Fs.push_back(FANY);
    for (int32_t K : Fs)
      if (auto It = FMem.find(floc(A, K)); It != FMem.end()) {
        FSet V = Sub(It->second);
        fwrite1(C, K, V);
      }
    fadd(fval(CB), Sub(FRet[cast<CallBase>(Site)->getFunction()]));
  }
  // [LLM-generated] RC-37: allocator wrappers, from the IR: a defined
  // function returning a pointer whose every return value is null or derived
  // (GEP, casts, phi, select, non-writing intrinsics) from one allocation
  // site in it - an allocation call or a call of another wrapper, not in a
  // loop - and whose derived values are used only as load / store / memory
  // intrinsic addresses, in compares and pointer-to-int, freed, or returned.
  // So the fresh object never reaches memory, a call, or anything but the
  // result.
  void findAllocWrappers() {
    auto Derived = [](const Value *V) {
      if (isa<GetElementPtrInst>(V) || isa<CastInst>(V) || isa<PHINode>(V) ||
          isa<SelectInst>(V))
        return !isa<PtrToIntInst>(V) && !isa<IntToPtrInst>(V);
      if (auto *II = dyn_cast<IntrinsicInst>(V))
        return !II->mayWriteToMemory() && II->getType()->isPointerTy();
      return false;
    };
    for (bool Grew = true; Grew;) {
      Grew = false;
      for (Function &F : M) {
        // (RC-52: and only a body the link keeps: a wrapper by its shape)
        if (!xbody(&F) || !F.getReturnType()->isPointerTy() || FWrapSite.count(&F))
          continue;
        // backward: the return values' sources
        const CallBase *Site = nullptr;
        bool Ok = true;
        SmallVector<const Value *, 16> Work;
        SmallPtrSet<const Value *, 32> Seen;
        for (BasicBlock &BB : F)
          if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator()))
            Work.push_back(R->getReturnValue());
        while (!Work.empty() && Ok) {
          const Value *V = Work.pop_back_val();
          if (!Seen.insert(V).second)
            continue;
          if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V) || isa<PoisonValue>(V))
            continue;
          if (auto *CB = dyn_cast<CallBase>(V)) {
            auto *Callee = dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
            if (Callee && Callee != &F && !isa<IntrinsicInst>(CB) &&
                (isAllocLike(const_cast<CallBase *>(CB)) || FWrapSite.count(Callee)) &&
                (!Site || Site == CB)) {
              Site = CB;
              continue;
            }
          }
          if (Derived(V)) {
            for (const Value *Op : cast<User>(V)->operands())
              if (Op->getType()->isPointerTy())
                Work.push_back(Op);
            continue;
          }
          Ok = false;
        }
        if (!Ok || !Site)
          continue;
        // the site runs at most once per call: not in a cycle
        {
          SmallVector<const BasicBlock *, 8> W2(succ_begin(Site->getParent()),
                                                succ_end(Site->getParent()));
          SmallPtrSet<const BasicBlock *, 16> S2;
          while (!W2.empty() && Ok) {
            const BasicBlock *B = W2.pop_back_val();
            if (B == Site->getParent())
              Ok = false;
            else if (S2.insert(B).second)
              W2.append(succ_begin(B), succ_end(B));
          }
        }
        // forward: the fresh pointer goes nowhere but the result
        SmallVector<const Value *, 16> Fw{Site};
        SmallPtrSet<const Value *, 32> FSeen;
        while (!Fw.empty() && Ok) {
          const Value *V = Fw.pop_back_val();
          if (!FSeen.insert(V).second)
            continue;
          for (const Use &U : V->uses()) {
            auto *UI = cast<Instruction>(U.getUser());
            if (isa<ReturnInst>(UI) || isa<ICmpInst>(UI) || isa<PtrToIntInst>(UI) ||
                isa<PtrToAddrInst>(UI))
              continue;
            if (auto *LI = dyn_cast<LoadInst>(UI); LI && LI->getPointerOperand() == V)
              continue;
            if (auto *SI = dyn_cast<StoreInst>(UI); SI && SI->getPointerOperand() == V &&
                                                     SI->getValueOperand() != V)
              continue;
            if (isa<MemSetInst>(UI) || isa<AnyMemTransferInst>(UI) ||
                (isa<IntrinsicInst>(UI) && ignorableIntrinsic(cast<IntrinsicInst>(UI)->getIntrinsicID()) &&
                 UI->getType()->isVoidTy()))
              continue;
            if (auto *CB = dyn_cast<CallBase>(UI);
                CB && getFreedOperand(CB, &tli(F)) == V)
              continue;
            if (Derived(UI)) {
              Fw.push_back(UI);
              continue;
            }
            Ok = false;
            break;
          }
        }
        if (!Ok)
          continue;
        FWrapSite[&F] = Site;
        Grew = true;
      }
    }
  }
  void fcall(CallBase *CB) {
    if (CB->isInlineAsm())
      return funseenCall(CB);
    if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
      Intrinsic::ID ID = II->getIntrinsicID();
      if (auto *MT = dyn_cast<AnyMemTransferInst>(II)) {
        auto *Len = dyn_cast<ConstantInt>(MT->getLength());
        FSet D = fget(MT->getRawDest()), Sr = fget(MT->getRawSource());
        for (FLoc SL : Sr) {
          FSet V;
          uint64_t N = Len ? Len->getZExtValue() : 0;
          unsigned SO = fobj(SL);
          int32_t SK = foff(SL);
          if (!Len || SK == FANY || SO == 0) {
            fread1(SO, FANY, 0, V);
            for (FLoc DLc : D)
              fwrite1(fobj(DLc), FANY, V);
            continue;
          }
          // field-wise copy
          SmallVector<std::pair<int32_t, FSet>, 4> Fs;
          if (FEsc[SO] && !FConst[SO])
            Fs.push_back({FANY, {floc(0, FANY)}});
          if (auto It = FMem.find(floc(SO, FANY)); It != FMem.end())
            Fs.push_back({FANY, It->second});
          for (int32_t F : FFields[SO])
            if (F >= SK && int64_t(F) < int64_t(SK) + int64_t(N))
              if (auto It = FMem.find(floc(SO, F)); It != FMem.end())
                Fs.push_back({F - SK, It->second});
          for (FLoc DLc : D)
            for (auto &[Rel, V2] : Fs) {
              int32_t DK = foff(DLc);
              fwrite1(fobj(DLc), (Rel == FANY || DK == FANY) ? FANY : DK + Rel, V2);
            }
        }
        return;
      }
      if (isa<AnyMemSetInst>(II) || ignorableIntrinsic(ID) || ID == Intrinsic::vaend)
        return;
      if (ID == Intrinsic::vastart || ID == Intrinsic::vacopy) {
        for (FLoc L : fget(CB->getArgOperand(0)))
          fwrite1(fobj(L), FANY, {floc(0, FANY)});
        return;
      }
      if (!CB->mayWriteToMemory()) {
        if (mayHoldPtr(CB->getType())) {
          FSet R;
          for (Value *A : CB->args())
            if (mayHoldPtr(A->getType()))
              fjoin(R, fget(A));
          fadd(fval(CB), R, 0, true); // address may be changed (cap.address.set, ptrmask)
        }
        return;
      }
      return funseenCall(CB);
    }
    Function *Callee = dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
    if (Callee && isAllocLike(CB)) {
      unsigned O = fobjOf(CB);
      fadd(fval(CB), {floc(O, 0)});
      if (Value *Old = getReallocatedOperand(CB)) {
        FSet V;
        for (FLoc L : fget(Old))
          fread1(fobj(L), FANY, 0, V);
        fwrite1(O, FANY, V);
      }
      return;
    }
    if (Callee && getFreedOperand(CB, &tli(*CB->getFunction())))
      return;
    if (Callee)
      return !fexact(*Callee) ? funseenCall(CB) : fbind(CB, *Callee);
    if (auto It = FGuardCallees.find(CB); It != FGuardCallees.end()) { // RC-43
      for (Function *F : It->second)
        if (!fexact(*F))
          funseenCall(CB);
        else
          fbind(CB, *F);
      return;
    }
    if (ContractCFI)
      if (auto It = CFICallees.find(CB); It != CFICallees.end()) {
        // enforced CFI: any other target traps before the call. RC-36: and
        // the target is one the points-to allows (fcfiTargets).
        for (Function *F : fcfiTargets(CB, It->second))
          if (!fexact(*F))
            funseenCall(CB);
          else
            fbind(CB, *F);
        return;
      }
    FSet T = fcallee(CB);
    bool Open = false;
    for (FLoc L : T) {
      unsigned O = fobj(L);
      auto *F = O ? dyn_cast_or_null<Function>(const_cast<Value *>(FObj[O])) : nullptr;
      if (!F || foff(L) != 0 || isLTTJumpTable(F)) { // RC-36: unmapped jump table
        if (!Open && !FWhy.count(CB)) {
          FWhy[CB] = O == 0 ? "callee value may come from unseen code"
                            : "callee value may point to a non-function object";
          if (ContractTrace) {
            FWhy[CB] += " (" + fname(O) + "+" + std::to_string(foff(L)) + "; via" +
                        fexplain2(CB->getCalledOperand()) + ")";
          }
          if (ContractTrace)
            FOpenRound[CB] = FSeq;
        }
        Open = true;
        continue;
      }
      if (!fexact(*F))
        funseenCall(CB);
      else
        fbind(CB, *F);
    }
    // RC-38: with -cheri-contract-fs-u-subsumes the escaped functions in an
    // open callee set are not bound here (fuSubsume), so the arguments
    // escape even through a read-only no-capture call: such a callee may
    // still read them and return what it read, which only the escape
    // covers.
    if (Open)
      funseenCall(CB, FUSub);
  }
  // [LLM-generated] RC-40 (-cheri-contract-vcall-slots): the targets of a
  // virtual call from the vtables. Clang tags exactly the loads and stores
  // of an object's vtable pointer with the TBAA access type "vtable
  // pointer". Under the Itanium C++ ABI a vtable pointer only ever holds a
  // vtable address point: a constructor or destructor stores a constant
  // address point or one read from a VTT, and a copy of an object copies a
  // vtable pointer that was stored so. A virtual call loads its callee at a
  // constant offset K from the vtable pointer, so it calls the entry at
  // AP + K of the vtable of some address point AP stored in the module.
  // Calling anything else is undefined (an object outside its lifetime, a
  // wrong dynamic type, a slot past the end of the vtable, a signature that
  // does not match the slot's). Assumed: every vtable is in the module, so
  // no code outside it creates objects with its own vtables or writes a
  // vtable pointer (whole program; with CFI the check on the call enforces
  // it). The address points are closed: if a vtable pointer store holds
  // anything but a constant address point or a value loaded (from a VTT),
  // or a stored address point is not in a defined constant global, nothing
  // is narrowed (FVSOk false). So is a module that defines a function other
  // than main for outside callers (not an internalized whole program).
  std::vector<std::pair<const GlobalVariable *, int64_t>> FVSAPs;
  DenseMap<const GlobalVariable *, std::vector<std::pair<int64_t, const Constant *>>> FVSFlat;
  DenseMap<std::pair<int64_t, unsigned>, std::optional<SmallVector<Function *, 8>>> FVSSlot;
  bool FVSBuilt = false, FVSOk = false;
  DenseSet<const CallBase *> FVSCalls; // narrowed at least once
  std::string FVSWhy;
  static bool isVTablePtrAccess(const Instruction *I) {
    auto *T = dyn_cast_or_null<MDNode>(I->getMetadata(LLVMContext::MD_tbaa));
    if (!T || T->getNumOperands() < 1)
      return false;
    const MDNode *AT = T;
    if (T->getNumOperands() >= 3 && isa<MDNode>(T->getOperand(0))) // struct-path tag
      AT = dyn_cast<MDNode>(T->getOperand(1));
    if (!AT || AT->getNumOperands() < 1)
      return false;
    auto *Name = dyn_cast<MDString>(AT->getOperand(0));
    return Name && Name->getString() == "vtable pointer";
  }
  // the defined constant global (through aliases and constant offsets) V points into
  bool fvsBase(const Value *V, const GlobalVariable *&GV, int64_t &Off) {
    Off = 0;
    for (int D = 0; D < 16; ++D) {
      V = V->stripPointerCasts();
      if (auto *GO = dyn_cast<GEPOperator>(V)) {
        APInt A(DL.getIndexTypeSizeInBits(GO->getType()), 0);
        if (!GO->accumulateConstantOffset(DL, A))
          return false;
        Off += A.getSExtValue();
        V = GO->getPointerOperand();
      } else if (auto *GA = dyn_cast<GlobalAlias>(V)) {
        if (GA->isInterposable())
          return false;
        V = GA->getAliasee();
      } else {
        GV = dyn_cast<GlobalVariable>(V);
        return GV && GV->isConstant() && GV->hasDefinitiveInitializer();
      }
    }
    return false;
  }
  void fvsFlatten(const Constant *C, int64_t Off,
                  std::vector<std::pair<int64_t, const Constant *>> &Out) {
    if (auto *CS = dyn_cast<ConstantStruct>(C)) {
      const StructLayout *SL = DL.getStructLayout(CS->getType());
      for (unsigned I = 0; I < CS->getNumOperands(); ++I)
        fvsFlatten(CS->getOperand(I), Off + SL->getElementOffset(I), Out);
    } else if (auto *CA = dyn_cast<ConstantArray>(C)) {
      uint64_t ES = DL.getTypeAllocSize(CA->getType()->getElementType());
      for (unsigned I = 0; I < CA->getNumOperands(); ++I)
        fvsFlatten(CA->getOperand(I), Off + I * ES, Out);
    } else if (isa<ConstantAggregateZero>(C) || isa<ConstantDataSequential>(C)) {
      // no pointers
    } else
      Out.push_back({Off, C});
  }
  const std::vector<std::pair<int64_t, const Constant *>> &fvsFlat(const GlobalVariable *GV) {
    auto [It, New] = FVSFlat.try_emplace(GV);
    if (New) {
      std::vector<std::pair<int64_t, const Constant *>> Es;
      fvsFlatten(GV->getInitializer(), 0, Es);
      FVSFlat[GV] = std::move(Es);
    }
    return FVSFlat[GV];
  }
  // [LLM-generated] RC-51: the C runtime the closure of -cheri-contract-
  // vcall-slots allows outside the module: none of it creates C++ objects or
  // writes vtable pointers. A function: a library function TargetLibraryInfo
  // knows by name and prototype, except the C++ ones (_Z..., __cxa_...), or a
  // CheriBSD libc / libthr / libunwind entry point (pthread_*, system call
  // stubs __sys_* and _read-style aliases, __libc_*, __unw_*, _Unwind_*). A
  // global: one that cannot hold a pointer, or C library data (environ,
  // stdio streams, locale and error tables). Not the dynamic loader
  // (dlopen, dlsym: code that is not the module's).
  static bool fvsCxxName(StringRef N) {
    // C library parts of the Itanium ABI (libc defines them: they only run
    // the destructors registered with them, on the objects given)
    if (N == "__cxa_atexit" || N == "__cxa_finalize" || N == "__cxa_thread_atexit" ||
        N == "__cxa_thread_atexit_impl")
      return false;
    return N.starts_with("_Z") || N.starts_with("__cxa") || N.starts_with("__gxx") ||
           N.starts_with("__dynamic_cast") || N.starts_with("_ZT");
  }
  bool fvsRuntimeFn(Function &F) {
    StringRef N = F.getName();
    if (F.isIntrinsic())
      return true;
    if (fvsCxxName(N))
      return false;
    LibFunc LF;
    const TargetLibraryInfo &T = tli(F);
    if (T.getLibFunc(F, LF) && T.has(LF))
      return true;
    return fvsRuntimeName(N);
  }
  // the name part of fvsRuntimeFn (no prototype: a .symver target)
  bool fvsRuntimeName(StringRef N) {
    if (fvsCxxName(N))
      return false;
    LibFunc LF;
    const TargetLibraryInfo &T = tli(*FAnyFn);
    if (T.getLibFunc(N, LF) && T.has(LF))
      return true;
    for (StringRef Pre : {"pthread_", "_pthread_", "___pthread_", "__sys_", "__libc_",
                          "__unw_", "_Unwind_"})
      if (N.starts_with(Pre))
        return true;
    static const char *const Names[] = {
        "_exit", "issetugid", "reallocf", "mmap", "munmap", "raise", "lseek",
        "logAPIs", "logUnwinding", "__error", "__stack_chk_fail", "abort",
        "sigaction", "sigprocmask", "getpid", "kill", "nanosleep", "clock_gettime",
        "qsort_r",
        // locales, message catalogs, multibyte and wide characters (C, POSIX)
        "newlocale", "freelocale", "duplocale", "uselocale", "querylocale",
        "setlocale", "localeconv", "catopen", "catgets", "catclose", "mblen",
        "mbtowc", "wctomb", "mbstowcs", "mbrlen", "mbrtowc", "wcrtomb",
        "mbsrtowcs", "mbsnrtowcs", "wcsnrtombs", "mbsinit", "btowc", "wctob",
        "fgetwc", "fputwc", "ungetwc", "getwc", "putwc", "getwchar", "putwchar",
        "fgetws", "fputws", "getc", "ungetc", "putc", "asprintf", "vasprintf"};
    for (const char *X : Names)
      if (N == X)
        return true;
    // Names C reserves for its library (C11 7.31: is*, to*, str*, mem*, wcs*,
    // followed by a lowercase letter; wmem*), and names reserved for the
    // implementation (two leading underscores; the C++ ones, __cxa_*, __gxx_*,
    // __dynamic_cast, are refused above). A program cannot define them, so
    // they name C runtime code, which makes no C++ objects.
    for (StringRef Pre : {"is", "to", "str", "mem", "wcs", "wmem"})
      if (N.size() > Pre.size() && N.starts_with(Pre) &&
          isLower(N[Pre.size()]))
        return true;
    if (N.starts_with("__"))
      return true;
    // the locale-explicit variant of a runtime function (strtod_l, mbrlen_l)
    if (N.size() > 2 && N.ends_with("_l") && fvsRuntimeName(N.drop_back(2)))
      return true;
    // a libc-internal alias of a library function (_read, _write, _fstat)
    if (N.size() > 1 && N[0] == '_' && N[1] != '_') {
      StringRef B = N.drop_front();
      LibFunc LF2;
      if ((T.getLibFunc(B, LF2) && T.has(LF2)) || B == "fstat" || B == "close" ||
          B == "read" || B == "write")
        return true;
    }
    return false;
  }
  bool fvsRuntimeGV(const GlobalVariable &GV) {
    if (!mayHoldPtr(GV.getValueType()))
      return true;
    StringRef N = GV.getName();
    if (fvsCxxName(N))
      return false;
    // reserved for the implementation (C++ runtime names refused above)
    if (N.starts_with("__"))
      return true;
    static const char *const Names[] = {
        "__dso_handle", "environ", "__progname", "__uprefix", "sys_errlist",
        "_thread_autoinit_dummy_decl", "__stdinp", "__stdoutp", "__stderrp",
        "_DefaultRuneLocale", "_CurrentRuneLocale", "__gdtoa_locks", "__stack_chk_guard"};
    for (const char *X : Names)
      if (N == X)
        return true;
    return false;
  }
  Function *FAnyFn = nullptr; // for TargetLibraryInfo by name
  bool fvsClosedRuntime(std::string &Why) {
    for (Function &F : M)
      if (!FAnyFn || !F.isDeclaration())
        FAnyFn = &F;
    if (!FAnyFn)
      return true;
    // module-level asm: only symbol plumbing (CheriBSD libc: .weak / .equ /
    // .set / .symver aliases and versions, link-time warnings in .gnu.warning
    // sections) and .ident. These name symbols of the module or of the
    // runtime and define no code; an alias exports a module function under
    // another name, like main is exported (callers outside are then only what
    // the dynamic linker brings without the module declaring it: the residual
    // assumption, as for main). Any other text (a label, an instruction, data
    // elsewhere) may define code or data outside the analysis.
    for (const Module::GlobalAsmFragment &Fr : M.getModuleInlineAsm()) {
      SmallVector<StringRef, 8> Lines;
      StringRef(Fr.Asm).split(Lines, '\n');
      bool Warn = false; // inside a .gnu.warning section
      for (StringRef Ln : Lines) {
        Ln = Ln.trim();
        if (Ln.empty() || Ln.starts_with(".ident"))
          continue;
        auto [Dir, Ops] = Ln.split(' ');
        Ops = Ops.trim();
        bool Ok = false;
        if (Dir == ".section") {
          Warn = Ops.starts_with(".gnu.warning");
          Ok = Warn;
        } else if (Dir == ".previous" || Dir == ".popsection") {
          Ok = Warn;
          Warn = false;
        } else if (Dir == ".asciz" || Dir == ".ascii") {
          Ok = Warn;
        } else if (Dir == ".weak" || Dir == ".globl" || Dir == ".global" ||
                   Dir == ".hidden" || Dir == ".equ" || Dir == ".set" ||
                   Dir == ".symver") {
          // symbol operands only (no expression that could compute an address)
          SmallVector<StringRef, 2> Syms;
          Ops.split(Syms, ',');
          Ok = !Syms.empty() && Syms.size() <= 2;
          for (StringRef Sy : Syms) {
            Sy = Sy.trim().split('@').first.trim();
            if (Sy.empty() || Sy.find_first_not_of(
                                  "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$") !=
                                  StringRef::npos)
              Ok = false;
          }
        }
        if (!Ok) {
          Why = "module-level asm may define code outside the analysis: " + Ln.str();
          return false;
        }
      }
    }
    if (ContractWholeProgram)
      return true;
    for (Function &F : M)
      if (F.isDeclaration() && !F.use_empty() && !fvsRuntimeFn(F)) {
        Why = "outside code may create objects with vtables not in the module: " +
              F.getName().str() + " (declared)";
        return false;
      }
    for (GlobalVariable &GV : M.globals())
      if (GV.isDeclaration() && !GV.use_empty() && !fvsRuntimeGV(GV)) {
        Why = "outside data may hold objects with vtables not in the module: " +
              GV.getName().str() + " (declared)";
        return false;
      }
    return true;
  }
  void fvsBuild() {
    FVSBuilt = true;
    FVSOk = true;
    // a whole program: only main is defined for outside callers (an
    // internalized LTO link); a single translation unit defines what other
    // units call, and those may hold their own classes and vtables
    for (Function &F : M)
      if (!F.isDeclaration() && !F.hasLocalLinkage() && F.getName() != "main") {
        FVSWhy = "not a whole program: " + F.getName().str() + " is defined for outside callers";
        FVSOk = false;
        return;
      }
    // RC-51: and no code outside the module that can make objects with
    // vtables of its own or write vtable pointers: such code would give a
    // virtual call a target in no vtable here (a C++ library linked
    // dynamically: std::bad_alloc from operator new; a plugin's derived class
    // through an extern "C" factory; an object a dlopen'd module returns).
    // Module-level asm may define such code; every other outside code is
    // what the module declares. Without -cheri-contract-whole-program each
    // declared function and global must be a C runtime symbol.
    if (!fvsClosedRuntime(FVSWhy)) {
      FVSOk = false;
      return;
    }
    std::set<std::pair<const GlobalVariable *, int64_t>> APs;
    auto AddAP = [&](const Value *V, const Instruction *At) {
      const GlobalVariable *GV;
      int64_t Off;
      if (isa<ConstantPointerNull>(V))
        return;
      if (!fvsBase(V, GV, Off)) {
        if (FVSOk)
          FVSWhy = At ? "vtable address point outside a defined constant at " + locOf(At)
                      : "VTT entry outside a defined constant";
        FVSOk = false;
        return;
      }
      APs.insert({GV, Off});
    };
    bool VTTLoads = false;
    for (Function &F : M)
      for (Instruction &I : instructions(F)) {
        auto *SI = dyn_cast<StoreInst>(&I);
        if (!SI || !isVTablePtrAccess(SI))
          continue;
        SmallVector<const Value *, 4> W{SI->getValueOperand()};
        SmallPtrSet<const Value *, 8> Seen;
        while (!W.empty()) {
          const Value *V = W.pop_back_val()->stripPointerCasts();
          if (!Seen.insert(V).second)
            continue;
          if (auto *Sel = dyn_cast<SelectInst>(V)) {
            W.push_back(Sel->getTrueValue());
            W.push_back(Sel->getFalseValue());
          } else if (auto *Phi = dyn_cast<PHINode>(V)) {
            for (const Value *In : Phi->incoming_values())
              W.push_back(In);
          } else if (isa<LoadInst>(V)) {
            VTTLoads = true; // read from a VTT: all VTT entries below
          } else if (isa<Constant>(V)) {
            AddAP(V, SI);
          } else {
            if (FVSOk)
              FVSWhy = "vtable pointer store of a non-constant at " + locOf(SI);
            FVSOk = false;
          }
        }
      }
    if (VTTLoads)
      for (GlobalVariable &GV : M.globals())
        if (GV.getName().starts_with("_ZTT")) {
          if (!GV.isConstant() || !GV.hasDefinitiveInitializer()) {
            if (FVSOk)
              FVSWhy = "VTT not defined in the module: " + GV.getName().str();
            FVSOk = false;
            continue;
          }
          for (auto &E : fvsFlat(&GV))
            if (E.second->getType()->isPointerTy())
              AddAP(E.second, nullptr);
        }
    FVSAPs.assign(APs.begin(), APs.end());
  }
  // the functions at AP + K with arity N, or none if an entry there is not
  // a function, null, data or an integer (we cannot name its target)
  std::optional<SmallVector<Function *, 8>> fvsSlot(int64_t K, unsigned N) {
    auto [It, New] = FVSSlot.try_emplace({K, N});
    if (!New)
      return It->second;
    SmallVector<Function *, 8> R;
    bool Ok = true;
    for (auto &[GV, AP] : FVSAPs)
      for (auto &[O, E] : fvsFlat(GV)) {
        if (O != AP + K)
          continue;
        const Value *V = E->stripPointerCasts();
        if (auto *GA = dyn_cast<GlobalAlias>(V)) {
          if (GA->isInterposable()) {
            Ok = false;
            continue;
          }
          V = GA->getAliaseeObject();
        }
        if (auto *Fn = dyn_cast_or_null<Function>(V)) {
          if (isLTTJumpTable(Fn)) {
            Ok = false;
            continue;
          }
          if (Fn->arg_size() == N || (Fn->isVarArg() && Fn->arg_size() <= N))
            R.push_back(const_cast<Function *>(Fn));
        } else if (!V || isa<ConstantPointerNull>(V) || isa<GlobalVariable>(V) ||
                   (isa<ConstantExpr>(V) &&
                    cast<ConstantExpr>(V)->getOpcode() == Instruction::IntToPtr)) {
          // null, an integer or data: calling it traps
        } else
          Ok = false;
      }
    llvm::sort(R, [](const Function *A, const Function *B) { return A->getName() < B->getName(); });
    R.erase(std::unique(R.begin(), R.end()), R.end());
    if (Ok)
      It = FVSSlot.find({K, N}), It->second = R;
    else
      It = FVSSlot.find({K, N}), It->second = std::nullopt;
    return It->second;
  }
  void fvslots(const CallBase *CB, FSet &T) {
    bool Bad = T.empty();
    for (FLoc L : T)
      if (fobj(L) == 0 || foff(L) != 0 || !isa_and_nonnull<Function>(FObj[fobj(L)]) ||
          isLTTJumpTable(dyn_cast<Function>(FObj[fobj(L)])))
        Bad = true;
    if (!Bad)
      return;
    auto *L1 = dyn_cast<LoadInst>(CB->getCalledOperand()->stripPointerCasts());
    if (!L1)
      return;
    int64_t K = 0;
    const Value *P = L1->getPointerOperand()->stripPointerCasts();
    if (auto *GO = dyn_cast<GEPOperator>(P)) {
      APInt A(DL.getIndexTypeSizeInBits(GO->getType()), 0);
      if (!GO->accumulateConstantOffset(DL, A))
        return;
      K = A.getSExtValue();
      P = GO->getPointerOperand()->stripPointerCasts();
    }
    auto *L2 = dyn_cast<LoadInst>(P);
    if (!L2 || !isVTablePtrAccess(L2))
      return;
    if (!FVSBuilt)
      fvsBuild();
    if (!FVSOk)
      return;
    auto Cands = fvsSlot(K, CB->arg_size());
    if (!Cands || Cands->empty())
      return;
    FSet R;
    for (FLoc L : T)
      if (fobj(L) && foff(L) == 0)
        if (auto *Fn = dyn_cast_or_null<Function>(FObj[fobj(L)]); Fn && !isLTTJumpTable(Fn))
          R.push_back(L);
    for (Function *Fn : *Cands)
      R.push_back(floc(fobjOf(Fn), 0));
    llvm::sort(R);
    R.erase(std::unique(R.begin(), R.end()), R.end());
    T = std::move(R);
    FVSCalls.insert(CB);
  }
  // [LLM-generated] RC-43 (-cheri-contract-escape-narrow): a virtual call
  // that lost its CFI callee metadata (SimplifyCFG sank two guarded calls
  // into one, the vtable pointer now a phi of the guarded values). The
  // callee is loaded at a constant offset K from a vtable pointer V (or
  // from each incoming value of a phi V); if V's address is compared equal
  // to the address of a constant AP in a defined constant global on an
  // edge that dominates the call (for a phi: the incoming block), the load
  // reads the global's initializer at AP + K, so it yields that function.
  // Sound without trusting the check: equal addresses name the same
  // memory, and a constant global's memory is its initializer (a store to
  // it is undefined). Not resolved when any value has no such guard or an
  // entry is not a function we can name.
  DenseMap<const CallBase *, SmallVector<Function *, 2>> FGuardCallees;
  DenseMap<Function *, std::unique_ptr<DominatorTree>> FGuardDTs;
  // the address point AP (global, offset) V's address equals on an edge
  // that dominates block At, or the phi use PU when given
  bool fguardAP(const Value *V, const BasicBlock *At, const Use *PU, const GlobalVariable *&GV,
                int64_t &Off) {
    Function *F = const_cast<Function *>(At->getParent());
    for (const User *U : V->users()) {
      if (!isa<PtrToAddrInst>(U) && !isa<PtrToIntInst>(U))
        continue;
      for (const User *U2 : U->users()) {
        auto *IC = dyn_cast<ICmpInst>(U2);
        if (!IC || !IC->isEquality() || IC->getFunction() != F)
          continue;
        const Value *C = IC->getOperand(0) == U ? IC->getOperand(1) : IC->getOperand(0);
        auto *CE = dyn_cast<ConstantExpr>(C);
        if (!CE || (CE->getOpcode() != Instruction::PtrToAddr &&
                    CE->getOpcode() != Instruction::PtrToInt))
          continue;
        APInt A(DL.getIndexTypeSizeInBits(CE->getOperand(0)->getType()), 0);
        auto *G = dyn_cast<GlobalVariable>(
            CE->getOperand(0)->stripAndAccumulateConstantOffsets(DL, A, true));
        if (!G || !G->isConstant() || !G->hasDefinitiveInitializer() || A.isNegative())
          continue;
        for (const User *U3 : IC->users()) {
          auto *Br = dyn_cast<CondBrInst>(U3);
          if (!Br || Br->getCondition() != IC)
            continue;
          BasicBlock *Eq = Br->getSuccessor(IC->getPredicate() == ICmpInst::ICMP_EQ ? 0 : 1);
          if (Eq == Br->getSuccessor(0) && Eq == Br->getSuccessor(1))
            continue;
          auto &DT = FGuardDTs[F];
          if (!DT)
            DT = std::make_unique<DominatorTree>(*F);
          BasicBlockEdge E(Br->getParent(), Eq);
          if (PU ? DT->dominates(E, *PU) : DT->dominates(E, At)) {
            GV = G, Off = A.getSExtValue();
            return true;
          }
        }
      }
    }
    return false;
  }
  void fguardCalls() {
    for (Function &F : M)
      for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || !CB->isIndirectCall() || CB->isInlineAsm() || CFICallees.count(CB))
          continue;
        auto *LI = dyn_cast<LoadInst>(CB->getCalledOperand()->stripPointerCasts());
        if (!LI || LI->isVolatile() || !LI->getType()->isPointerTy())
          continue;
        APInt KA(DL.getIndexTypeSizeInBits(LI->getPointerOperandType()), 0);
        const Value *V = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, KA, true);
        if (KA.isNegative() || !KA.isSignedIntN(30))
          continue;
        SmallVector<std::pair<const Value *, const Use *>, 4> Vs;
        if (auto *Phi = dyn_cast<PHINode>(V)) {
          for (unsigned J = 0; J < Phi->getNumIncomingValues(); ++J)
            Vs.push_back({Phi->getIncomingValue(J), &Phi->getOperandUse(J)});
        } else
          Vs.push_back({V, nullptr});
        SmallVector<Function *, 2> Ts;
        bool Ok = true;
        for (auto &[In, PU] : Vs) {
          const GlobalVariable *G = nullptr;
          int64_t Off = 0;
          if (!fguardAP(In, LI->getParent(), PU, G, Off)) {
            Ok = false;
            break;
          }
          Constant *E = getPointerAtOffset(const_cast<Constant *>(G->getInitializer()),
                                           uint64_t(Off) + KA.getZExtValue(), M);
          auto *Fn = E && E->getType()->isPointerTy() ? dyn_cast<Function>(E->stripPointerCasts()) : nullptr;
          if (!Fn || isLTTJumpTable(Fn)) {
            Ok = false;
            break;
          }
          if (!is_contained(Ts, Fn))
            Ts.push_back(Fn);
        }
        if (Ok)
          FGuardCallees[CB] = std::move(Ts);
      }
    FGuardDTs.clear();
  }
  // [LLM-generated] RC-40: the callee value of an indirect call as the
  // locations it may be called at. With -cheri-contract-callee-entry a data
  // object is dropped and a function at an unknown offset becomes the
  // function: the call either branches to a function entry or traps, so
  // these are the only targets it can reach. A function at a known nonzero
  // offset is dropped too, except an LTT jump table (its entries are
  // callable at offsets). The unknown location stays.
  FSet fcallee(const CallBase *CB) {
    FSet T = fget(CB->getCalledOperand());
    if (ContractVCallSlots)
      fvslots(CB, T);
    if (!calleeEntry(CB))
      return T;
    FSet R;
    for (FLoc L : T) {
      unsigned O = fobj(L);
      if (O == 0) {
        R.push_back(L);
        continue;
      }
      auto *Fn = dyn_cast_or_null<Function>(FObj[O]);
      if (!Fn)
        continue; // data: no execute permission, the call traps
      if (foff(L) == 0 || isLTTJumpTable(Fn))
        R.push_back(L);
      else if (foff(L) == FANY)
        R.push_back(floc(O, 0));
    }
    llvm::sort(R);
    R.erase(std::unique(R.begin(), R.end()), R.end());
    return R;
  }
  // [LLM-generated] RC-36: targets of an enforced CFI call: members of the
  // CFI set the points-to allows. The callee value holds the functions in
  // its points-to set, and if that set holds FU (unseen code), any function
  // unseen code can name: an escaped one or a declaration. A member outside
  // both cannot be the callee, a non-member traps. So the points-to answer is
  // intersected with the CFI set, never widened by it.
  SmallVector<Function *, 2> fcfiTargets(CallBase *CB, ArrayRef<Function *> CFI) {
    FSet T = fcallee(CB);
    bool U = false;
    SmallVector<Function *, 4> Pts;
    for (FLoc L : T) {
      unsigned O = fobj(L);
      if (O == 0)
        U = true;
      else if (auto *Fn = dyn_cast_or_null<Function>(FObj[O]); isLTTJumpTable(Fn))
        return SmallVector<Function *, 2>(CFI.begin(), CFI.end()); // unmapped entry
      else if (Fn && foff(L) == 0)
        Pts.push_back(const_cast<Function *>(Fn));
    }
    SmallVector<Function *, 2> R;
    for (Function *F : CFI)
      if (is_contained(Pts, F) ||
          (U && (F->isDeclaration() || FEsc[fobjOf(F)])))
        R.push_back(F);
    return R;
  }
  // [LLM-generated] RC-40 (trace only): what an open indirect call offers for
  // a type-based narrowing. Shape: the callee is a load at constant byte
  // offset K from a loaded vtable pointer (a virtual call) or anything else
  // (a function pointer). Type id: the call carries !cheri.cfi.callees, or
  // the vtable pointer feeds llvm.type.test / llvm.public.type.test, or the
  // callee comes from llvm.type.checked.load. Slot candidates: the functions
  // at byte AP+K of a vtable for every address point AP the module stores
  // into an object or lists in a VTT (constant GEPs into _ZTV / _ZTC
  // globals).
  std::vector<std::pair<const GlobalVariable *, int64_t>> FVTAPs;
  DenseMap<const GlobalVariable *, std::vector<std::pair<int64_t, const Constant *>>> FVTFlat;
  bool FVTBuilt = false;
  void fvtFlatten(const Constant *C, int64_t Off,
                  std::vector<std::pair<int64_t, const Constant *>> &Out) {
    if (auto *CS = dyn_cast<ConstantStruct>(C)) {
      const StructLayout *SL = DL.getStructLayout(CS->getType());
      for (unsigned I = 0; I < CS->getNumOperands(); ++I)
        fvtFlatten(CS->getOperand(I), Off + SL->getElementOffset(I), Out);
    } else if (auto *CA = dyn_cast<ConstantArray>(C)) {
      uint64_t ES = DL.getTypeAllocSize(CA->getType()->getElementType());
      for (unsigned I = 0; I < CA->getNumOperands(); ++I)
        fvtFlatten(CA->getOperand(I), Off + I * ES, Out);
    } else
      Out.push_back({Off, C});
  }
  void fvtBuild() {
    FVTBuilt = true;
    std::set<std::pair<const GlobalVariable *, int64_t>> APs;
    auto Note = [&](const Value *V) {
      int64_t O = 0;
      const Value *B = V;
      for (int D = 0; D < 4; ++D) {
        B = B->stripPointerCasts();
        if (auto *GO = dyn_cast<GEPOperator>(B)) {
          APInt A(DL.getIndexTypeSizeInBits(GO->getType()), 0);
          if (!GO->accumulateConstantOffset(DL, A))
            return;
          O += A.getSExtValue();
          B = GO->getPointerOperand();
        } else
          break;
      }
      auto *GV = dyn_cast<GlobalVariable>(B);
      if (GV && GV->hasInitializer() &&
          (GV->getName().starts_with("_ZTV") || GV->getName().starts_with("_ZTC")))
        APs.insert({GV, O});
    };
    for (Function &F : M)
      for (Instruction &I : instructions(F))
        if (auto *SI = dyn_cast<StoreInst>(&I))
          Note(SI->getValueOperand());
    // VTTs: the address points of construction vtables
    for (GlobalVariable &GV : M.globals())
      if (GV.hasInitializer() && GV.getName().starts_with("_ZTT")) {
        std::vector<std::pair<int64_t, const Constant *>> Es;
        fvtFlatten(GV.getInitializer(), 0, Es);
        for (auto &E : Es)
          Note(E.second);
      }
    for (auto &AP : APs) {
      FVTAPs.push_back(AP);
      if (!FVTFlat.count(AP.first))
        fvtFlatten(AP.first->getInitializer(), 0, FVTFlat[AP.first]);
    }
  }
  std::string fcoverage(CallBase *CB) {
    std::string R;
    bool CFIMd = CB->getMetadata("cheri.cfi.callees");
    const Value *C = CB->getCalledOperand()->stripPointerCasts();
    if (auto *EV = dyn_cast<ExtractValueInst>(C))
      if (auto *II = dyn_cast<IntrinsicInst>(EV->getAggregateOperand());
          II && II->getIntrinsicID() == Intrinsic::type_checked_load)
        return "shape=checked-load typeid=1";
    auto *L1 = dyn_cast<LoadInst>(C);
    if (!L1)
      return std::string("shape=fnptr(") + std::to_string(C->getValueID()) + ") cfi-md=" + (CFIMd ? "1" : "0");
    int64_t K = 0;
    const Value *P = L1->getPointerOperand()->stripPointerCasts();
    if (auto *GO = dyn_cast<GEPOperator>(P)) {
      APInt A(DL.getIndexTypeSizeInBits(GO->getType()), 0);
      if (!GO->accumulateConstantOffset(DL, A))
        return std::string("shape=fnptr(var-index) cfi-md=") + (CFIMd ? "1" : "0");
      K = A.getSExtValue();
      P = GO->getPointerOperand()->stripPointerCasts();
    }
    auto *L2 = dyn_cast<LoadInst>(P);
    if (!L2)
      return std::string("shape=fnptr(load-from-") +
             (isa<Argument>(P) ? "arg" : isa<GlobalValue>(P) ? "global" : "inst") +
             ") cfi-md=" + (CFIMd ? "1" : "0");
    bool TT = false;
    for (const Value *V : {cast<Value>(L2), P})
      for (const User *U : V->users())
        if (auto *II = dyn_cast<IntrinsicInst>(U))
          if (II->getIntrinsicID() == Intrinsic::type_test ||
              II->getIntrinsicID() == Intrinsic::public_type_test)
            TT = true;
    if (!FVTBuilt)
      fvtBuild();
    std::set<const Function *> Cands;
    unsigned NVT = 0, NTy = 0;
    std::set<const GlobalVariable *> VTs;
    for (auto &[GV, AP] : FVTAPs)
      for (auto &[O, E] : FVTFlat[GV])
        if (O == AP + K)
          if (auto *Fn = dyn_cast<Function>(E->stripPointerCasts())) {
            Cands.insert(Fn);
            if (VTs.insert(GV).second) {
              ++NVT;
              NTy += GV->hasMetadata(LLVMContext::MD_type);
            }
          }
    bool VU = false, VN = false;
    for (FLoc L : fget(L2))
      (fobj(L) == 0 ? VU : VN) = true;
    R = "shape=vcall slot=" + std::to_string(K) + " cfi-md=" + (CFIMd ? "1" : "0") +
        " typetest=" + (TT ? "1" : "0") + " slot-cands=" + std::to_string(Cands.size()) +
        " vtables=" + std::to_string(NVT) + " vtables-with-type=" + std::to_string(NTy) +
        " vptr-set=" + (VU ? "U" : "") + (VN ? "N" : "") +
        " aps=" + std::to_string(FVTAPs.size());
    return R;
  }
  void finst(Instruction &I) {
    if (auto *CB = dyn_cast<CallBase>(&I))
      return fcall(CB);
    switch (I.getOpcode()) {
    case Instruction::Alloca:
      fadd(fval(&I), {floc(fobjOf(&I), 0)});
      return;
    case Instruction::Load: {
      if (!mayHoldPtr(I.getType()))
        return;
      uint64_t Sz = I.getType()->isPointerTy() ? 0 : DL.getTypeStoreSize(I.getType());
      FSet Out;
      for (FLoc L : fget(cast<LoadInst>(I).getPointerOperand()))
        fread1(fobj(L), foff(L), Sz, Out);
      fadd(fval(&I), Out);
      return;
    }
    case Instruction::Store: {
      auto &St = cast<StoreInst>(I);
      Value *V = St.getValueOperand();
      if (!mayHoldPtr(V->getType()))
        return;
      FSet VS = fget(V);
      bool Agg = !V->getType()->isPointerTy();
      for (FLoc L : fget(St.getPointerOperand()))
        fwrite1(fobj(L), Agg ? FANY : foff(L), VS);
      return;
    }
    case Instruction::AtomicRMW:
    case Instruction::AtomicCmpXchg: {
      Value *Ptr = getLoadStorePointerOperand(&I);
      if (!Ptr)
        Ptr = isa<AtomicRMWInst>(I) ? cast<AtomicRMWInst>(I).getPointerOperand()
                                    : cast<AtomicCmpXchgInst>(I).getPointerOperand();
      Value *V = isa<AtomicRMWInst>(I) ? cast<AtomicRMWInst>(I).getValOperand()
                                       : cast<AtomicCmpXchgInst>(I).getNewValOperand();
      FSet PS = fget(Ptr);
      if (mayHoldPtr(V->getType()))
        for (FLoc L : PS)
          fwrite1(fobj(L), foff(L), fget(V));
      if (mayHoldPtr(I.getType())) {
        FSet Out;
        for (FLoc L : PS)
          fread1(fobj(L), foff(L), 0, Out);
        fadd(fval(&I), Out);
      }
      return;
    }
    case Instruction::GetElementPtr: {
      auto &G = cast<GetElementPtrInst>(I);
      APInt Off(DL.getIndexTypeSizeInBits(G.getType()), 0);
      bool C = !G.getType()->isVectorTy() && G.accumulateConstantOffset(DL, Off);
      fadd(fval(&I), fget(G.getPointerOperand()), C ? Off.getSExtValue() : 0, !C);
      return;
    }
    case Instruction::IntToPtr:
      fadd(fval(&I), {floc(0, FANY)});
      return;
    case Instruction::PtrToInt:
      return;
    case Instruction::LandingPad:
    case Instruction::VAArg:
      if (mayHoldPtr(I.getType()))
        fadd(fval(&I), {floc(0, FANY)});
      return;
    case Instruction::Ret:
      if (Value *RV = cast<ReturnInst>(I).getReturnValue())
        if (mayHoldPtr(RV->getType()))
        {
          fadd(FRet[I.getFunction()], fget(RV));
          if (ContractTrace && !FUR.count(I.getFunction()) && fsetU(FRet[I.getFunction()])) {
            FWhyU W;
            W.Seq = FSeq;
            W.Note = "returned";
            W.ViaV = RV;
            FUR[I.getFunction()] = W;
          }
        }
      return;
    case Instruction::Resume:
      fescape(fget(I.getOperand(0))); // to the unwinder
      return;
    default:
      if (mayHoldPtr(I.getType())) {
        FSet R;
        bool Cast = isa<CastInst>(I) || isa<PHINode>(I) || isa<SelectInst>(I) ||
                    isa<FreezeInst>(I) || isa<ExtractValueInst>(I) ||
                    isa<InsertValueInst>(I) || isa<ExtractElementInst>(I) ||
                    isa<InsertElementInst>(I) || isa<ShuffleVectorInst>(I);
        for (Value *Op : I.operands())
          if (!isa<BasicBlock>(Op) && mayHoldPtr(Op->getType()))
            fjoin(R, fget(Op), 0, !Cast);
        fadd(fval(&I), R);
      }
      return;
    }
  }
  void fsolve() {
    for (GlobalVariable &GV : M.globals()) {
      unsigned O = fobjOf(&GV);
      if (GV.isDeclaration() || !GV.hasLocalLinkage()) {
        FEsc[O] = 1;
        FEscList.push_back(O);
      }
    }
    fsplitSetup(); // RC-36: before any constant is folded (FConstCache)
    if (ContractEscNarrow)
      fguardCalls(); // RC-43
    if (ContractTrace && (FSplitMembers || FJTEntries))
      errs() << "cheri-contract-trace: cfi layout: " << FSplit.size()
             << " combined globals, " << FSplitMembers << " members, "
             << FJT.size() << " jump tables, " << FJTEntries << " entries\n";
    for (GlobalVariable &GV : M.globals()) {
      if (GV.hasInitializer())
        finit(fobjOf(&GV), GV.getInitializer(), 0);
      // RC-51: the loader (or other outside code) writes an
      // externally_initialized global before the program runs, so its
      // contents are not only the initializer: outside code wrote them.
      if (GV.isExternallyInitialized() && !FEsc[fobjOf(&GV)]) {
        FEsc[fobjOf(&GV)] = 1;
        FEscList.push_back(fobjOf(&GV));
      }
    }
    FInitDone = true;
    for (Function &F : M) {
      unsigned O = fobjOf(&F);
      // callable from outside: exported, or a personality routine (called
      // by the unwinder)
      bool Ext = !F.hasLocalLinkage();
      if (Ext && !FEsc[O]) {
        FEsc[O] = 1;
        FEscList.push_back(O);
      }
      if (F.hasPersonalityFn())
        fescape(fconst(F.getPersonalityFn()));
    }
    if (ContractTrace && !ContractDevirtWatch.empty())
      if (auto *GV = M.getNamedValue(ContractDevirtWatch))
        FWatch = fobjOf(GV);
    if (ContractHeapContext) {
      findAllocWrappers();
      if (ContractTrace)
        for (auto &[F, S] : FWrapSite)
          errs() << "cheri-contract-trace: alloc wrapper " << F->getName() << " site " << locOf(S) << "\n";
    }
    FUSub = ContractFSUSubsumes;
    for (FChanged = true; FChanged && FRounds < 200; ++FRounds) {
      FChanged = false;
      for (Function &F : M)
        if (!F.isDeclaration())
          for (Instruction &I : instructions(F)) {
            FCurI = &I;
            ++FSeq;
            finst(I);
            if (ContractTrace && !I.getType()->isVoidTy() && !FUV.count(&I)) {
              auto It = FVal.find(&I);
              if (It != FVal.end() && fsetU(It->second))
                FUV[&I] = fwhyInst(I);
            }
          }
      FCurI = nullptr;
      fescClosure();
      // [LLM-generated] RC-37 (-cheri-contract-fs-cap): a set over the cap
      // falls back to unknown: its objects escape (then fold into FU below),
      // exactly as if unseen code could reach them. Constants and functions
      // would not fold (they stay in the set as they are), so they are left
      // alone: escaping them would only lose precision (an escaped function
      // gets unseen arguments) without making the set smaller. Globals are
      // left alone too: there are only so many, and one escaped global (e.g.
      // a locale table of function pointers) opens every call through it.
      // Only stack and heap objects (allocas, allocation calls, per-call-site
      // heap copies), which the flow-insensitive smear multiplies, escape.
      if (ContractFSCap) {
        auto Cap = [&](const FSet &S) {
          if (S.size() <= ContractFSCap)
            return;
          FSet E;
          for (FLoc L : S) {
            unsigned O = fobj(L);
            if (O && isa_and_nonnull<Instruction>(FObj[O]))
              E.push_back(L);
          }
          unsigned N0 = FEscList.size();
          FCurTag = "cap";
          fescape(E);
          FCurTag = nullptr;
          if (FEscList.size() != N0) {
            ++FCapSets;
            FCapEsc += FEscList.size() - N0;
          }
        };
        std::vector<FSet> Big;
        for (auto &KV : FVal)
          if (KV.second.size() > ContractFSCap)
            Big.push_back(KV.second);
        for (auto &KV : FMem)
          if (KV.second.size() > ContractFSCap)
            Big.push_back(KV.second);
        for (auto &KV : FRet)
          if (KV.second.size() > ContractFSCap)
            Big.push_back(KV.second);
        for (const FSet &S : Big)
          Cap(S);
        fescClosure();
      }
      // fold objects that escaped this round into FU (same meaning, smaller sets)
      unsigned FoldO = 0;
      auto Canon = [&](FSet &S) {
        fuSubsume(S); // RC-38
        FoldO = 0;
        for (FLoc L : S)
          if (fobj(L) && fasU(fobj(L))) {
            // RC-39 (trace only): name the object that escaped first, so the
            // root-cause chains are well-founded
            if (ContractTrace && FoldO && FEscByMap.lookup(FoldO).Stamp <= FEscByMap.lookup(fobj(L)).Stamp)
              continue;
            FoldO = fobj(L);
            if (!ContractTrace)
              break;
          }
        if (!FoldO)
          return false;
        bool Had = fsetU(S);
        FSet N;
        fjoin(N, S);
        S.swap(N);
        return !Had;
      };
      for (auto &KV : FVal)
        if (Canon(KV.second) && ContractTrace && !FUV.count(KV.first)) {
          FWhyU W;
          W.Seq = FSeq;
          W.Note = "points to object that escaped";
          W.EscO = FoldO;
          FUV[KV.first] = W;
        }
      for (auto &KV : FMem)
        if (Canon(KV.second) && ContractTrace && !FUM.count(KV.first)) {
          FWhyU W;
          W.Seq = FSeq;
          W.Note = "holds object that escaped";
          W.EscO = FoldO;
          FUM[KV.first] = W;
        }
      for (auto &KV : FRet)
        Canon(KV.second);
      for (auto &KV : FConstCache)
        Canon(KV.second);
      if (ContractTrace) {
        size_t NV = 0, NM = 0, MaxS = 0;
        for (auto &KV : FVal)
          NV += KV.second.size(), MaxS = std::max(MaxS, KV.second.size());
        for (auto &KV : FMem)
          NM += KV.second.size(), MaxS = std::max(MaxS, KV.second.size());
        errs() << "cheri-contract-trace: fs round " << FRounds << " vals=" << FVal.size()
               << " sum=" << NV << " mem=" << FMem.size() << " sum=" << NM << " max=" << MaxS
               << " esc=" << FEscList.size() << "\n";
      }
    }
    // indirect calls: resolved when the callee value holds functions only
    for (Function &F : M)
      if (!F.isDeclaration())
        for (Instruction &I : instructions(F))
          if (auto *CB = dyn_cast<CallBase>(&I)) {
            if (CB->isInlineAsm() || isa<Function>(CB->getCalledOperand()->stripPointerCasts()))
              continue;
            FSet T = fcallee(CB);
            bool Ok = !T.empty();
            SmallVector<Function *, 2> Ts;
            for (FLoc L : T) {
              unsigned O = fobj(L);
              auto *Fn = O ? dyn_cast_or_null<Function>(FObj[O]) : nullptr;
              if (!Fn || foff(L) != 0 || isLTTJumpTable(Fn)) {
                Ok = false;
                break;
              }
              Ts.push_back(const_cast<Function *>(Fn));
            }
            auto CIt = CFICallees.find(CB);
            if (auto GIt = FGuardCallees.find(CB); GIt != FGuardCallees.end())
              FResolved[CB] = GIt->second; // RC-43
            else if (CIt != CFICallees.end()) {
              // RC-36: the points-to answer narrowed by the enforced CFI
              // set; for an open callee value, the escaped members.
              unsigned N0 = Ts.size();
              FResolved[CB] = fcfiTargets(CB, CIt->second);
              if (!Ok)
                ++CFIUsed;
              else
                CFINarrowed += FResolved[CB].size() < N0;
            } else if (Ok)
              FResolved[CB] = Ts;
            else {
              FUnresolved.insert(CB);
              if (!FWhy.count(CB))
                FWhy[CB] = T.empty() ? "callee value points to nothing" : "callee value open";
            }
          }
  }
  // trace only: one chain explaining why V's points-to set holds FU
  bool fhasU(const Value *V) {
    FSet S = fget(V);
    return !S.empty() && fobj(S[0]) == 0;
  }
  std::string fexplain(const Value *V, unsigned Depth = 0) {
    SmallPtrSet<const Value *, 16> Seen;
    std::string Out;
    while (V && Depth++ < 24) {
      if (!Seen.insert(V).second)
        return Out + " <cycle>";
      if (auto *A = dyn_cast<Argument>(V)) {
        const Function *F = A->getParent();
        Out += " <- arg" + std::to_string(A->getArgNo()) + " of " + F->getName().str();
        if (FEsc[fobjOf(F)])
          return Out + " [fn escaped: " + FEscWhy.lookup(fobjOf(F)) + "]";
        const Value *Next = nullptr;
        for (const CallBase *CB : FCallers.lookup(F))
          if (A->getArgNo() < CB->arg_size() && fhasU(CB->getArgOperand(A->getArgNo()))) {
            Out += " <- call at " + locOf(CB);
            Next = CB->getArgOperand(A->getArgNo());
            break;
          }
        V = Next;
        continue;
      }
      if (auto *GV = dyn_cast<GlobalValue>(V)) {
        unsigned O = fobjOf(GV);
        return Out + " <- @" + GV->getName().str() + (FEsc[O] ? " [escaped: " + FEscWhy.lookup(O) + "]" : "");
      }
      auto *I = dyn_cast<Instruction>(V);
      if (!I)
        return Out + " <- const";
      if (isa<AllocaInst>(I) ||
          (isa<CallBase>(I) && isAllocLike(const_cast<CallBase *>(cast<CallBase>(I))))) {
        unsigned O = fobjOf(I);
        return Out + " <- " + fname(O) + (FEsc[O] ? " [escaped: " + FEscWhy.lookup(O) + "]" : "");
      }
      if (auto *LI = dyn_cast<LoadInst>(I)) {
        Out += " <- load " + locOf(I);
        const Value *P = LI->getPointerOperand();
        if (fhasU(P)) {
          V = P;
          continue;
        }
        const Value *Next = nullptr;
        for (FLoc L : fget(P)) {
          unsigned O = fobj(L);
          if (FEsc[O] && !FConst[O])
            return Out + " <- reads escaped " + fname(O) + " [" + FEscWhy.lookup(O) + "]";
        }
        if (!Next) {
          // scan stores whose pointer may hit P's objects with an FU value
          for (FLoc L : fget(P))
            for (auto &KV : FStoresTo[fobj(L)])
              if (fhasU(KV)) {
                V = KV;
                Out += " <- stored";
                goto next;
              }
          return Out + " <- ?";
        }
      next:
        continue;
      }
      if (auto *CB = dyn_cast<CallBase>(I)) {
        if (FUnresolved.count(const_cast<CallBase *>(CB)) || !CB->getCalledFunction() ||
            CB->getCalledFunction()->isDeclaration())
          return Out + " <- result of " +
                 (CB->getCalledFunction() ? CB->getCalledFunction()->getName().str() : std::string("indirect")) +
                 " at " + locOf(CB);
        Out += " <- ret of " + CB->getCalledFunction()->getName().str();
        const Value *Next = nullptr;
        for (const BasicBlock &BB : *CB->getCalledFunction())
          if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator()))
            if (R->getReturnValue() && fhasU(R->getReturnValue()))
              Next = R->getReturnValue();
        V = Next;
        continue;
      }
      if (isa<IntToPtrInst>(I) || isa<LandingPadInst>(I) || isa<VAArgInst>(I))
        return Out + " <- " + I->getOpcodeName() + " at " + locOf(I);
      const Value *Next = nullptr;
      for (const Value *Op : I->operands())
        if (mayHoldPtr(Op->getType()) && fhasU(Op)) {
          Next = Op;
          break;
        }
      if (!Next) {
        for (const Value *Op : I->operands())
          if (mayHoldPtr(Op->getType()))
            for (FLoc L : fget(Op))
              if (fobj(L) && fasU(fobj(L)))
                return Out + " <- " + I->getOpcodeName() + " of escaped " + fname(fobj(L)) + " [" +
                       FEscWhy.lookup(fobj(L)) + "]";
        return Out + " <- " + I->getOpcodeName() + " ?";
      }
      Out += std::string(" <- ") + I->getOpcodeName();
      V = Next;
    }
    return Out;
  }
  DenseMap<unsigned, SmallVector<const Value *, 4>> FStoresTo; // trace only
  // may unseen code write the object(s) a pointer value points into?
  bool fescapedPtr(const Value *V) {
    FSet S = fget(V);
    if (S.empty())
      return true; // nothing known: conservative
    for (FLoc L : S)
      if (fobj(L) == 0 || (FEsc[fobj(L)] && !FConst[fobj(L)]) || FOriginEsc.count(fobj(L)))
        return true;
    return false;
  }
  bool fescapedSite(const Value *Site) {
    auto It = FObjOf.find(Site);
    if (It == FObjOf.end())
      return true;
    return (FEsc[It->second] && !FConst[It->second]) || FOriginEsc.count(It->second);
  }

  // ---- [LLM-generated] RC-42 mod/ref oracle (-cheri-contract-modref) -------
  // May a write change [V + D, + Sz)? From the field-sensitive points-to
  // (FS), which is context-insensitive, so its sets cover every activation.
  // A location is canonical (object, offset or UnkOff): a combined-global
  // member is its combined global at the member start; a per-call-site heap
  // copy is the wrapper's object. FU (object 0) is any escaped object: unseen
  // code writes FU, and a pointer whose set holds FU may point to any escaped
  // object; a named escaped object keeps its identity (a pointer whose set
  // holds only other objects cannot reach it). An empty set is unknown (may
  // write anything).
  struct MLoc {
    unsigned O;
    int64_t K;
    bool Esc; // O is escaped (FU overlaps it)
  };
  struct MSet {
    bool Any = false; // may write anything
    SmallVector<std::pair<MLoc, uint64_t>, 4> L; // location, size (0: unknown)
  };
  static bool modRefOn() {
    return ContractModRef && ContractParamPairs && ContractDevirt;
  }
  bool FModBuilt = false;
  DenseMap<const Function *, MSet> FMod;
  MSet FEscMod; // what unseen code may make escaped functions write
  unsigned ModQueries = 0, ModNo = 0;
  MLoc mcanon(FLoc L) {
    unsigned O = fobj(L);
    int64_t K = foff(L) == FANY ? UnkOffM : foff(L);
    bool Esc = O && (fasU(O) || FOriginEsc.count(O));
    if (auto CI = FCloneOf.find(O); CI != FCloneOf.end()) {
      O = CI->second;
      Esc |= fasU(O) || FOriginEsc.count(O);
    }
    if (O && O < FMemberOf.size() && FMemberOf[O].first) {
      int64_t St = FMemberOf[O].second;
      O = FMemberOf[O].first;
      Esc |= fasU(O) || FOriginEsc.count(O);
      if (K != UnkOffM)
        K += St;
    }
    if (!O)
      return {0, UnkOffM, true};
    // an escaped constant is never written; a function is no data
    Esc &= !FConst[O];
    return {O, K, Esc};
  }
  static constexpr int64_t UnkOffM = INT64_MIN;
  // V's locations shifted by D (false: unknown)
  bool mlocs(const Value *V, int64_t D, SmallVectorImpl<MLoc> &Out) {
    if (!V->getType()->isPointerTy())
      return false;
    FSet S = fget(V);
    if (S.empty())
      return false;
    for (FLoc L : S) {
      MLoc C = mcanon(L);
      if (C.K != UnkOffM)
        C.K += D;
      Out.push_back(C);
    }
    return true;
  }
  static bool moverlap1(MLoc A, uint64_t SA, MLoc B, uint64_t SB) {
    if (!A.O || !B.O)
      return (!A.O || A.Esc) && (!B.O || B.Esc);
    if (A.O != B.O)
      return false;
    if (A.K == UnkOffM || B.K == UnkOffM || !SA || !SB)
      return true;
    return !(A.K + int64_t(SA) <= B.K || B.K + int64_t(SB) <= A.K);
  }
  bool mhits(const MSet &W, ArrayRef<MLoc> T, uint64_t TSz) {
    if (W.Any)
      return true;
    for (auto &[L, Sz] : W.L)
      for (MLoc X : T)
        if (moverlap1(L, Sz, X, TSz))
          return true;
    return false;
  }
  static void madd(MSet &Dst, MLoc L, uint64_t Sz) {
    if (Dst.Any)
      return;
    for (auto &[L2, S2] : Dst.L)
      if (L2.O == L.O && L2.K == L.K && L2.Esc == L.Esc && S2 == Sz)
        return;
    if (Dst.L.size() >= 256) { // too many: anything
      Dst.Any = true;
      Dst.L.clear();
      return;
    }
    Dst.L.push_back({L, Sz});
  }
  bool munion(MSet &Dst, const MSet &Src) {
    if (Dst.Any)
      return false;
    if (Src.Any) {
      Dst.Any = true;
      Dst.L.clear();
      return true;
    }
    unsigned N = Dst.L.size();
    for (auto &[L, Sz] : Src.L)
      madd(Dst, L, Sz);
    return Dst.Any || Dst.L.size() != N;
  }
  void mwrites(MSet &Dst, const Value *Ptr, uint64_t Sz) {
    SmallVector<MLoc, 4> Ls;
    if (!mlocs(Ptr, 0, Ls)) {
      Dst.Any = true;
      Dst.L.clear();
      return;
    }
    for (MLoc L : Ls)
      madd(Dst, L, Sz);
  }
  // unseen code: every escaped object, what it may make escaped functions
  // write, and (when the call may write its arguments) their objects
  void munseen(MSet &Dst, CallBase *CB) {
    if (!CB->mayWriteToMemory())
      return;
    madd(Dst, {0, UnkOffM, true}, 0);
    munion(Dst, FEscMod);
    for (Value *A : CB->args())
      if (A->getType()->isPointerTy())
        mwrites(Dst, A, 0);
  }
  // what W itself may write (calls: their callees' summaries)
  void meffect(MSet &Dst, Instruction *W) {
    if (auto *St = dyn_cast<StoreInst>(W))
      return mwrites(Dst, St->getPointerOperand(),
                     DL.getTypeStoreSize(St->getValueOperand()->getType()).getFixedValue());
    if (auto *RMW = dyn_cast<AtomicRMWInst>(W))
      return mwrites(Dst, RMW->getPointerOperand(), 0);
    if (auto *CX = dyn_cast<AtomicCmpXchgInst>(W))
      return mwrites(Dst, CX->getPointerOperand(), 0);
    auto *CB = dyn_cast<CallBase>(W);
    if (!CB) {
      if (W->mayWriteToMemory() && !isa<FenceInst>(W) && !isa<LoadInst>(W)) {
        Dst.Any = true;
        Dst.L.clear();
      }
      return;
    }
    if (CB->isInlineAsm()) {
      Dst.Any = true;
      Dst.L.clear();
      return;
    }
    if (auto *MI = dyn_cast<AnyMemIntrinsic>(CB)) {
      auto *Len = dyn_cast<ConstantInt>(MI->getLength());
      return mwrites(Dst, MI->getRawDest(), Len ? Len->getZExtValue() : 0);
    }
    if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
      Intrinsic::ID ID = II->getIntrinsicID();
      // lifetime markers make the contents undefined: a write
      if (ID == Intrinsic::lifetime_start || ID == Intrinsic::lifetime_end)
        return mwrites(Dst, II->getArgOperand(II->arg_size() - 1), 0);
      if (ignorableIntrinsic(ID) || !CB->mayWriteToMemory())
        return;
      if (ID == Intrinsic::vastart || ID == Intrinsic::vacopy)
        return mwrites(Dst, CB->getArgOperand(0), 0);
      Dst.Any = true;
      Dst.L.clear();
      return;
    }
    Function *Callee = dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
    if (Callee && isAllocLike(CB)) {
      if (Value *Old = getReallocatedOperand(CB))
        mwrites(Dst, Old, 0);
      return;
    }
    if (Callee && getFreedOperand(CB, &tli(*CB->getFunction())))
      return mwrites(Dst, getFreedOperand(CB, &tli(*CB->getFunction())), 0);
    auto Target = [&](Function *T) {
      if (!fexact(*T)) // RC-51: or a body the link may replace
        munseen(Dst, CB);
      else
        munion(Dst, FMod[T]);
    };
    if (Callee)
      return Target(Callee);
    if (auto It = FResolved.find(CB); It != FResolved.end()) {
      for (Function *T : It->second)
        Target(T);
      return;
    }
    munseen(Dst, CB); // open: unseen code, or any escaped function
  }
  void buildFMod() {
    FModBuilt = true;
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (Function &F : M) {
        if (F.isDeclaration())
          continue;
        MSet Cur;
        for (Instruction &I : instructions(F))
          if (I.mayWriteToMemory())
            meffect(Cur, &I);
        Changed |= munion(FMod[&F], Cur);
        if (FEsc[fobjOf(&F)])
          Changed |= munion(FEscMod, FMod[&F]);
      }
    }
  }
  // may W change [V + D, + Sz)? (Sz 0: unknown size)
  bool mayMod(Instruction *W, const Value *V, int64_t D, uint64_t Sz) {
    if (!modRefOn())
      return true;
    ++ModQueries;
    SmallVector<MLoc, 4> T;
    if (!mlocs(V, D, T))
      return true;
    if (!FModBuilt)
      buildFMod();
    MSet E;
    meffect(E, W);
    if (mhits(E, T, Sz))
      return true;
    ++ModNo;
    return false;
  }
  bool mayModObj(Instruction *W, ArrayRef<MLoc> T, uint64_t Sz) {
    if (!modRefOn())
      return true;
    ++ModQueries;
    if (!FModBuilt)
      buildFMod();
    MSet E;
    meffect(E, W);
    if (mhits(E, T, Sz))
      return true;
    ++ModNo;
    return false;
  }

  // ---- 1. points-to ----------------------------------------------------------
  DenseMap<const Function *, unsigned> RetN;
  std::vector<CallBase *> Indirect;
  DenseMap<CallBase *, SmallPtrSet<Function *, 4>> Linked;
  DenseSet<CallBase *> UnknownDone;
  DenseSet<const Function *> EscapedDone;
  std::vector<Instruction *> OutsideWriters; // calls that may write U

  unsigned retNode(const Function *F) {
    auto It = RetN.find(F);
    if (It != RetN.end())
      return It->second;
    unsigned N = P.make();
    RetN[F] = N;
    return N;
  }
  void uni(int A, int B) {
    if (A >= 0 && B >= 0)
      P.unify(A, B);
  }
  void escape(const Value *V) { uni(P.node(V), P.UPtr); }

  bool isAllocLike(CallBase *CB) {
    Function &F = *CB->getFunction();
    Value *Sz, *N, *ESz;
    bool CP;
    return fi(F).allocArgs(CB, Sz, N, ESz, CP) ||
           isAllocationFn(CB, &tli(F));
  }
  static bool ignorableIntrinsic(Intrinsic::ID ID) {
    switch (ID) {
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::invariant_start:
    case Intrinsic::invariant_end:
    case Intrinsic::assume:
    case Intrinsic::sideeffect:
    case Intrinsic::trap:
    case Intrinsic::ubsantrap:
    case Intrinsic::donothing:
    case Intrinsic::experimental_noalias_scope_decl:
    case Intrinsic::stacksave:
    case Intrinsic::stackrestore:
    case Intrinsic::prefetch:
    case Intrinsic::pseudoprobe:
    case Intrinsic::dbg_declare:
    case Intrinsic::dbg_value:
    case Intrinsic::dbg_label:
      return true;
    default:
      return false;
    }
  }
  struct Eff {
    bool WOther = false, WArg = false, WInacc = false, ROther = false;
  };
  static Eff effOf(CallBase *CB) {
    MemoryEffects ME = CB->getMemoryEffects();
    MemoryEffects Rest = ME.getWithoutLoc(IRMemLocation::ArgMem)
                             .getWithoutLoc(IRMemLocation::InaccessibleMem)
                             .getWithoutLoc(IRMemLocation::ErrnoMem);
    Eff E;
    // [LLM-generated] Round 12 (demand mode): va_start/va_copy/va_end only
    // access the va_list they are given (LangRef), whatever their attributes.
    if (auto *II = dyn_cast<IntrinsicInst>(CB); ContractDemand && II &&
        (II->getIntrinsicID() == Intrinsic::vastart ||
         II->getIntrinsicID() == Intrinsic::vaend ||
         II->getIntrinsicID() == Intrinsic::vacopy)) {
      E.WArg = true;
      return E;
    }
    E.WOther = isModSet(Rest.getModRef());
    E.ROther = isRefSet(Rest.getModRef());
    E.WArg = isModSet(ME.getModRef(IRMemLocation::ArgMem));
    E.WInacc = isModSet(ME.getModRef(IRMemLocation::InaccessibleMem));
    return E;
  }

  // A call to code we cannot see (declaration, unknown target, asm).
  void externalCall(CallBase *CB) {
    Eff E = effOf(CB);
    const char *W0 = P.Why;
    if (CB->isInlineAsm() || E.WOther) {
      OutsideWriters.push_back(CB);
      const char *AW =
          CB->isInlineAsm()                                 ? "inline asm"
          : W0 && StringRef(W0).starts_with("argument of an") ? W0
                                     : "argument of an unseen call that may write any memory";
      P.Why = AW;
      for (unsigned K = 0; K < CB->arg_size(); ++K) {
        Value *A = CB->getArgOperand(K);
        // [LLM-generated] RC-66 step 6 (-cheri-contract-inv): a pointer
        // argument the callee may neither capture (nor return) nor write
        // through: its object stays private; only what the callee can read
        // out of it (pointers held in the object) becomes unknown.
        if (ContractInv && A->getType()->isPointerTy() &&
            CB->doesNotCapture(K) && CB->onlyReadsMemory(K) &&
            !CB->isInlineAsm()) {
          if (int N = P.node(A); N >= 0) {
            P.Why = "pointer held in an object passed read-only to an unseen call";
            uni(P.pt(P.pt(N)), P.U);
            P.Why = AW;
          }
          continue;
        }
        escape(A);
      }
      P.Why = "result of an unseen call";
      escape(CB);
      P.Why = W0;
      return;
    }
    P.Why = "argument/result of an unseen argmem-only call";
    // Writes nothing but its argument pointees (and inaccessible memory):
    // it can hand pointers only between its arguments and its result.
    SmallVector<int, 4> As;
    for (unsigned K = 0; K < CB->arg_size(); ++K) {
      Value *A = CB->getArgOperand(K);
      int N = P.node(A);
      if (N < 0)
        continue;
      As.push_back(N);
      if (E.WInacc && !CB->doesNotCapture(K))
        escape(A); // may be stashed where later calls find it
    }
    int R = P.node(CB);
    if (R >= 0) {
      for (int A : As) {
        uni(R, A);
        uni(P.pt(R), P.pt(P.pt(A))); // or a pointer read from it
      }
      if (E.ROther)
        uni(R, P.UPtr);
    }
    if (E.WArg)
      for (unsigned K = 1; K < As.size(); ++K)
        uni(P.pt(P.pt(As[0])), P.pt(P.pt(As[K])));
  }
  void linkCall(CallBase *CB, Function &F) {
    P.Why = "call argument/result";
    unsigned NP = F.arg_size();
    for (unsigned K = 0; K < CB->arg_size(); ++K) {
      Value *A = CB->getArgOperand(K);
      if (K < NP)
        uni(P.node(A), P.node(F.getArg(K)));
      else {
        P.Why = "variadic argument";
        escape(A); // varargs: read back through va_arg as unknown
      }
    }
    if (mayHoldPtr(CB->getType()))
      uni(P.node(CB), retNode(&F));
  }
  void handleCall(CallBase *CB) {
    if (CB->isInlineAsm()) {
      externalCall(CB);
      return;
    }
    if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
      Intrinsic::ID ID = II->getIntrinsicID();
      if (auto *MT = dyn_cast<AnyMemTransferInst>(II)) {
        P.Why = "copied by a memory transfer";
        int D = P.node(MT->getRawDest()), Sr = P.node(MT->getRawSource());
        if (D >= 0 && Sr >= 0)
          uni(P.pt(P.pt(D)), P.pt(P.pt(Sr)));
        return;
      }
      if (isa<AnyMemSetInst>(II) || ignorableIntrinsic(ID))
        return;
      if (ID == Intrinsic::vastart || ID == Intrinsic::vacopy) {
        if (int N = P.node(CB->getArgOperand(0)); N >= 0)
          uni(P.pt(P.pt(N)), P.U);
        return;
      }
      if (!CB->mayWriteToMemory()) {
        if (int R = P.node(CB); R >= 0)
          for (Value *A : CB->args())
            uni(R, P.node(A));
        return;
      }
      externalCall(CB);
      return;
    }
    Function *Callee =
        dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
    if (Callee && isAllocLike(CB)) {
      // trusted allocation semantics: fresh memory per call site
      int R = P.node(CB);
      if (R >= 0 && !P.Site[P.pt(R)])
        P.Site[P.pt(R)] = CB;
      if (R >= 0 && !P.SiteNode.count(CB))
        P.SiteNode[CB] = P.pt(R);
      if (Value *Old = getReallocatedOperand(CB))
        if (int O = P.node(Old); O >= 0 && R >= 0)
          uni(P.pt(P.pt(R)), P.pt(P.pt(O)));
      return;
    }
    if (Callee && getFreedOperand(CB, &tli(*CB->getFunction())))
      return;
    if (Callee && !Callee->isDeclaration()) {
      linkCall(CB, *Callee);
      if (!xbody(Callee)) { // RC-52: or another copy of it (unseen code)
        P.Why = "argument of a call whose callee has an unseen copy";
        externalCall(CB);
      }
      return;
    }
    if (Callee) {
      P.Why = "argument of an unseen call";
      externalCall(CB);
      return;
    }
    if (ContractDevirt || ContractCFI)
      if (auto It = FResolved.find(CB); It != FResolved.end()) {
        for (Function *T : It->second)
          if (T->isDeclaration())
            externalCall(CB);
          else {
            linkCall(CB, *T);
            if (!xbody(T)) // RC-52
              externalCall(CB);
          }
        return;
      }
    Indirect.push_back(CB);
  }

  void solveFunction(Function &F) {
    unsigned RN = retNode(&F);
    if (!F.hasLocalLinkage()) {
      P.Why = "parameter/return of an exported function";
      P.Ctx = &F;
      for (Argument &A : F.args())
        escape(&A);
      uni(RN, P.UPtr);
    }
    for (Instruction &I : instructions(F)) {
      P.Ctx = &I;
      P.Why = isa<StoreInst>(I)      ? "stored to memory reachable from outside"
              : isa<LoadInst>(I)     ? "loaded from memory reachable from outside"
              : isa<ReturnInst>(I)   ? "returned (to an exported function's caller)"
              : isa<IntToPtrInst>(I) ? "int to pointer"
              : isa<CallBase>(I)     ? "call argument/result"
                                     : "value flow";
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        handleCall(CB);
        continue;
      }
      switch (I.getOpcode()) {
      case Instruction::Alloca:
        P.node(&I);
        break;
      case Instruction::Load:
        if (mayHoldPtr(I.getType()))
          if (int A = P.node(cast<LoadInst>(I).getPointerOperand()); A >= 0)
            uni(P.pt(P.node(&I)), P.pt(P.pt(A)));
        break;
      case Instruction::Store: {
        auto &St = cast<StoreInst>(I);
        int V = P.node(St.getValueOperand());
        int A = P.node(St.getPointerOperand());
        if (V >= 0 && A >= 0)
          uni(P.pt(P.pt(A)), P.pt(V));
        break;
      }
      case Instruction::AtomicRMW: {
        auto &RMW = cast<AtomicRMWInst>(I);
        int A = P.node(RMW.getPointerOperand());
        if (A < 0)
          break;
        if (int V = P.node(RMW.getValOperand()); V >= 0)
          uni(P.pt(P.pt(A)), P.pt(V));
        if (mayHoldPtr(I.getType()))
          uni(P.pt(P.node(&I)), P.pt(P.pt(A)));
        break;
      }
      case Instruction::AtomicCmpXchg: {
        auto &CX = cast<AtomicCmpXchgInst>(I);
        int A = P.node(CX.getPointerOperand());
        if (A < 0)
          break;
        if (int V = P.node(CX.getNewValOperand()); V >= 0)
          uni(P.pt(P.pt(A)), P.pt(V));
        if (mayHoldPtr(I.getType()))
          uni(P.pt(P.node(&I)), P.pt(P.pt(A)));
        break;
      }
      case Instruction::IntToPtr:
        uni(P.node(&I), P.UPtr);
        break;
      case Instruction::LandingPad:
      case Instruction::VAArg:
        if (mayHoldPtr(I.getType()))
          uni(P.node(&I), P.UPtr);
        break;
      case Instruction::Ret:
        if (Value *RV = cast<ReturnInst>(I).getReturnValue())
          uni(RN, P.node(RV));
        break;
      case Instruction::PtrToInt:
        // [CHERI purecap] the integer carries no capability; nothing escapes.
        break;
      default:
        if (mayHoldPtr(I.getType())) {
          int N = P.node(&I);
          for (Value *Op : I.operands())
            if (!isa<BasicBlock>(Op))
              uni(N, P.node(Op));
        }
        break;
      }
    }
  }

  // [LLM-generated] RC-36: targets of an enforced CFI call whose callee
  // value is in class Cl: the CFI members among Cl's functions; if Cl is the
  // unknown class (its functions are the escaped ones), also the members that
  // are declarations (outside code). Never wider than the points-to answer.
  SmallVector<Function *, 2> pcfiTargets(unsigned Cl, ArrayRef<Function *> CFI) {
    bool U = P.isU(Cl);
    SmallVector<Function *, 8> Fs(P.Fns[P.find(Cl)].begin(), P.Fns[P.find(Cl)].end());
    // a pointer to a jump table entry is a pointer to the entry's function;
    // an unknown entry: any member
    if (!expandLTTJumpTables(Fs))
      return SmallVector<Function *, 2>(CFI.begin(), CFI.end());
    SmallVector<Function *, 2> R;
    for (Function *T : CFI)
      if (is_contained(Fs, T) || (U && T->isDeclaration()))
        R.push_back(T);
    return R;
  }

  void solve() {
    for (GlobalVariable &GV : M.globals()) {
      P.Ctx = &GV;
      P.Why = "non-local or external global";
      int N = P.node(&GV);
      // RC-51: an externally_initialized global holds what the loader wrote.
      if (GV.isDeclaration() || !GV.hasLocalLinkage() || GV.isExternallyInitialized())
        uni(N, P.UPtr);
      if (GV.hasInitializer())
        if (int C = P.node(GV.getInitializer()); C >= 0)
          uni(P.pt(P.pt(N)), P.pt(C));
    }
    for (Function &F : M)
      if (!F.isDeclaration())
        solveFunction(F);
    // Indirect calls and functions reachable from outside, to a fixpoint.
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (CallBase *CB : Indirect) {
        P.Ctx = CB;
        int C = P.node(CB->getCalledOperand());
        if (C < 0)
          continue;
        unsigned Cl = P.pt(C);
        // [LLM-generated] RC-36: enforced CFI call: link the points-to
        // targets that are in the CFI set, or (points-to unknown) the CFI set.
        if (auto CIt = CFICallees.find(CB); CIt != CFICallees.end()) {
          for (Function *T : pcfiTargets(Cl, CIt->second)) {
            if (!Linked[CB].insert(T).second)
              continue;
            if (T->isDeclaration())
              externalCall(CB);
            else {
              linkCall(CB, *T);
              if (!xbody(T)) // RC-52
                externalCall(CB);
            }
            Changed = true;
          }
          continue;
        }
        if (P.isU(Cl) && UnknownDone.insert(CB).second) {
          P.Why = "argument of an unresolved indirect call";
          externalCall(CB);
          if (!llvm::is_contained(OutsideWriters, CB))
            OutsideWriters.push_back(CB);
          for (Value *A : CB->args())
            escape(A);
          escape(CB);
          Changed = true;
        }
        SmallVector<Function *, 8> Ts(P.Fns[P.find(Cl)].begin(),
                                      P.Fns[P.find(Cl)].end());
        // [LLM-generated] RC-36: through a jump table, its entries' functions;
        // an unknown entry: an outside call
        if (!expandLTTJumpTables(Ts) && UnknownDone.insert(CB).second) {
          externalCall(CB);
          if (!llvm::is_contained(OutsideWriters, CB))
            OutsideWriters.push_back(CB);
          for (Value *A : CB->args())
            escape(A);
          escape(CB);
          Changed = true;
        }
        for (Function *T : Ts) {
          if (!Linked[CB].insert(T).second)
            continue;
          if (T->isDeclaration())
            externalCall(CB);
          else {
            linkCall(CB, *T);
            if (!xbody(T)) // RC-52
              externalCall(CB);
          }
          Changed = true;
        }
      }
      SmallVector<Function *, 16> Esc(P.Fns[P.find(P.U)].begin(),
                                      P.Fns[P.find(P.U)].end());
      for (Function *F : Esc)
        if (!F->isDeclaration() && EscapedDone.insert(F).second) {
          for (Argument &A : F->args())
            escape(&A);
          uni(retNode(F), P.UPtr);
          Changed = true;
        }
    }
  }

  // ---- 2. writes and summaries ------------------------------------------
  enum WKind : uint8_t { W_Store, W_Atomic, W_MemSet, W_MemCpy, W_ExtArg, W_ExtAny };
  struct WRec {
    Instruction *I;
    int Cls;
    WKind K;
  };
  DenseMap<Function *, std::vector<WRec>> LocalW;
  DenseMap<Function *, SmallVector<Function *, 4>> Callees;
  DenseMap<CallBase *, SmallVector<Function *, 2>> Targets; // defined targets
  DenseMap<Function *, std::vector<CallBase *>> CallersOf;
  DenseSet<CallBase *> CallsOutside; // the call may run outside code
  DenseMap<Function *, BitVector> SumCls, SumRd;
  DenseMap<Function *, bool> SumAny, SumRdAny;
  DenseMap<Function *, std::vector<int>> LocalR; // -1: any outside-reachable
  BitVector CbRd;
  unsigned NCls = 0;
  bool CbRdAny = false;
  DenseSet<Function *> Reach, Roots;
  bool OutsideWrites = false;
  Instruction *FirstOutside = nullptr;
  BitVector CbCls; // classes callbacks (escaped functions) write
  bool CbAny = false;

  void collectWrites() {
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      auto &W = LocalW[&F];
      auto &R = LocalR[&F];
      for (Instruction &I : instructions(F)) {
        if (auto *Ld = dyn_cast<LoadInst>(&I)) {
          if (int Cl = P.cls(Ld->getPointerOperand()); Cl >= 0)
            R.push_back(Cl);
          continue;
        }
        if (auto *MT = dyn_cast<AnyMemTransferInst>(&I))
          if (int Cl = P.cls(MT->getRawSource()); Cl >= 0)
            R.push_back(Cl);
        if (auto *CBr = dyn_cast<CallBase>(&I)) {
          Function *Cf = dyn_cast<Function>(CBr->getCalledOperand()->stripPointerCasts());
          bool Decl = CBr->isInlineAsm() || xunseen(Cf); // RC-52: or another copy
          if (Decl && !isa<AnyMemIntrinsic>(CBr) && CBr->mayReadFromMemory()) {
            Eff E = effOf(CBr);
            MemoryEffects ME = CBr->getMemoryEffects();
            if (CBr->isInlineAsm() || E.ROther || E.WOther)
              R.push_back(-1);
            if (isRefSet(ME.getModRef(IRMemLocation::ArgMem)))
              for (Value *A : CBr->args())
                if (int Cl = P.cls(A); Cl >= 0)
                  R.push_back(Cl);
          }
        }
        if (auto *St = dyn_cast<StoreInst>(&I)) {
          W.push_back({&I, P.cls(St->getPointerOperand()), W_Store});
          continue;
        }
        if (auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
          W.push_back({&I, P.cls(RMW->getPointerOperand()), W_Atomic});
          continue;
        }
        if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I)) {
          W.push_back({&I, P.cls(CX->getPointerOperand()), W_Atomic});
          continue;
        }
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        auto Ext = [&](CallBase *C) {
          Eff E = effOf(C);
          if (C->isInlineAsm() || E.WOther) {
            W.push_back({&I, -1, W_ExtAny});
            CallsOutside.insert(C);
            return;
          }
          if (E.WArg)
            for (Value *A : C->args())
              if (int Cl = P.cls(A); Cl >= 0)
                W.push_back({&I, Cl, W_ExtArg});
        };
        if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
          if (auto *MS = dyn_cast<AnyMemSetInst>(II)) {
            W.push_back({&I, P.cls(MS->getRawDest()), W_MemSet});
            continue;
          }
          if (auto *MT = dyn_cast<AnyMemTransferInst>(II)) {
            W.push_back({&I, P.cls(MT->getRawDest()), W_MemCpy});
            continue;
          }
          if (ignorableIntrinsic(II->getIntrinsicID()) || !CB->mayWriteToMemory())
            continue;
          Ext(CB);
          continue;
        }
        Function *Callee =
            dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
        if (Callee && (isAllocLike(CB) || getFreedOperand(CB, &tli(F))))
          continue;
        if (CB->isInlineAsm()) {
          Ext(CB);
          continue;
        }
        SmallVector<Function *, 4> Ts;
        bool Unknown = false;
        if (Callee)
          Ts.push_back(Callee);
        else if (auto FR = FResolved.find(CB);
                 (ContractDevirt || ContractCFI) && FR != FResolved.end())
          Ts.append(FR->second.begin(), FR->second.end());
        else if (int C = P.node(CB->getCalledOperand()); C >= 0) {
          unsigned Cl = P.pt(C);
          Unknown = P.isU(Cl);
          for (Function *T : P.Fns[P.find(Cl)])
            Ts.push_back(T);
          if (!expandLTTJumpTables(Ts)) // RC-36
            Unknown = true;
          // [LLM-generated] RC-36: an enforced CFI call: the points-to
          // targets in the CFI set, or the CFI set when points-to is unknown.
          if (auto CIt = CFICallees.find(CB); CIt != CFICallees.end()) {
            unsigned N0 = Ts.size();
            Ts.assign(pcfiTargets(Cl, CIt->second));
            if (Unknown)
              ++CFIUsed;
            else
              CFINarrowed += Ts.size() < N0;
            Unknown = false;
          }
        }
        if (Unknown) {
          W.push_back({&I, -1, W_ExtAny});
          CallsOutside.insert(CB);
        }
        for (Function *T : Ts) {
          if (T->isDeclaration()) {
            Ext(CB);
            continue;
          }
          // RC-52: this body, or another copy the link picks (unseen code)
          if (!xbody(T))
            Ext(CB);
          Callees[&F].push_back(T);
          Targets[CB].push_back(T);
          CallersOf[T].push_back(CB);
        }
      }
    }
  }

  // Bottom-up summaries: Tarjan SCCs over the resolved call graph, each SCC
  // iterated to a fixpoint (callees' SCCs are finished first).
  void summarize() {
    NCls = P.Par.size();
    CbCls.resize(NCls);
    CbRd.resize(NCls);
    for (auto &[F, V] : Callees) {
      llvm::sort(V);
      V.erase(std::unique(V.begin(), V.end()), V.end());
    }
    DenseMap<Function *, unsigned> Idx, Low;
    DenseSet<Function *> OnStack;
    std::vector<Function *> Stack;
    unsigned Next = 0;
    std::function<void(Function *)> Visit = [&](Function *F) {
      Idx[F] = Low[F] = Next++;
      Stack.push_back(F);
      OnStack.insert(F);
      for (Function *G : Callees[F]) {
        if (!Idx.count(G)) {
          Visit(G);
          Low[F] = std::min(Low[F], Low[G]);
        } else if (OnStack.count(G))
          Low[F] = std::min(Low[F], Idx[G]);
      }
      if (Low[F] != Idx[F])
        return;
      std::vector<Function *> SCC;
      Function *X;
      do {
        X = Stack.back();
        Stack.pop_back();
        OnStack.erase(X);
        SCC.push_back(X);
      } while (X != F);
      if (SCC.size() > 1 || llvm::is_contained(Callees[F], F))
        for (Function *G : SCC)
          RecFns.insert(G);
      // Members of one SCC reach each other, so they share one summary:
      // the union of their own effects and their callees' (finished) ones.
      BitVector Cls(NCls), Rd(NCls);
      bool Any = false, RdAny = false;
      DenseSet<Function *> InSCC(SCC.begin(), SCC.end());
      for (Function *G : SCC) {
        for (int C : LocalR[G]) {
          if (C < 0)
            RdAny = true;
          else
            Rd.set(P.find(C));
        }
        for (const WRec &W : LocalW[G]) {
          if (W.K == W_ExtAny)
            Any = true;
          else if (W.Cls >= 0)
            Cls.set(P.find(W.Cls));
        }
        for (Function *H : Callees[G]) {
          if (InSCC.count(H))
            continue;
          Cls |= SumCls[H];
          Rd |= SumRd[H];
          Any |= SumAny[H];
          RdAny |= SumRdAny[H];
        }
      }
      for (Function *G : SCC) {
        SumCls[G] = Cls;
        SumRd[G] = Rd;
        SumAny[G] = Any;
        SumRdAny[G] = RdAny;
      }
    };
    // Iterative-enough: recursion depth is the call-graph depth.
    for (Function &F : M)
      if (!F.isDeclaration() && !Idx.count(&F))
        Visit(&F);
    // Roots and reachability.
    for (Function &F : M)
      if (!F.isDeclaration() && !F.hasLocalLinkage())
        Roots.insert(&F);
    for (Function *F : P.Fns[P.find(P.U)])
      if (!F->isDeclaration())
        Roots.insert(F);
    std::vector<Function *> Wl(Roots.begin(), Roots.end());
    Reach = Roots;
    while (!Wl.empty()) {
      Function *F = Wl.back();
      Wl.pop_back();
      for (Function *G : Callees[F])
        if (Reach.insert(G).second)
          Wl.push_back(G);
    }
    // Outside code: writes U when any reachable call runs it, or when
    // exported entry points other than main let it run between our calls.
    for (Function &FF : M)
      for (const WRec &W : LocalW[&FF])
        if (Reach.count(&FF) && W.K == W_ExtAny) {
          OutsideWrites = true;
          if (!FirstOutside)
            FirstOutside = W.I;
        }
    for (Function *F : Roots)
      if (!F->hasLocalLinkage() && F->getName() != "main")
        OutsideWrites = true;
    // Callbacks: what escaped functions may write while outside code runs.
    for (Function *F : P.Fns[P.find(P.U)])
      if (!F->isDeclaration()) {
        CbAny |= SumAny[F];
        CbCls |= SumCls[F];
        CbRdAny |= SumRdAny[F];
        CbRd |= SumRd[F];
      }
  }

  // Oracle for forwarding loads: does write W leave what L reads unchanged?
  bool skipClobber(Instruction *W, LoadInst *L) {
    // [LLM-generated] RC-42 mod/ref: the points-to sets of W's writes and
    // the loaded location do not overlap
    if (modRefOn() &&
        !mayMod(W, L->getPointerOperand(), 0,
                DL.getTypeStoreSize(L->getType()).getFixedValue()))
      return true;
    int Lc = P.cls(L->getPointerOperand());
    if (Lc < 0)
      return false;
    unsigned LC = P.find(Lc);
    auto Other = [&](Value *Ptr) {
      int C = P.cls(Ptr);
      return C >= 0 && P.find(C) != LC;
    };
    if (auto *St = dyn_cast<StoreInst>(W))
      return Other(St->getPointerOperand());
    if (auto *MI = dyn_cast<AnyMemIntrinsic>(W))
      return Other(MI->getRawDest());
    auto *CB = dyn_cast<CallBase>(W);
    if (!CB)
      return false;
    if (auto *II = dyn_cast<IntrinsicInst>(CB))
      if (ignorableIntrinsic(II->getIntrinsicID()))
        return false; // lifetime markers end / start the object
    Function *Callee =
        dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
    if (Callee && isAllocLike(CB))
      return true; // fresh memory
    if (Callee && getFreedOperand(CB, &tli(*CB->getFunction())))
      return Other(getFreedOperand(CB, &tli(*CB->getFunction())));
    bool U = P.isU(LC);
    // outside code may run: it writes U and runs callbacks
    auto OutsideOK = [&]() {
      return !U && !CbCls.test(LC) && !(CbAny && U);
    };
    if (CB->isInlineAsm() || CallsOutside.count(CB))
      if (!OutsideOK())
        return false;
    auto TIt = Targets.find(CB);
    if (TIt != Targets.end())
      for (Function *T : TIt->second)
        if (SumCls[T].test(LC) || (SumAny[T] && !OutsideOK()))
          return false;
    // declarations among the targets
    SmallVector<Function *, 4> Decls;
    // (RC-52: and bodies another copy may replace)
    if (Callee && xunseen(Callee))
      Decls.push_back(Callee);
    else if (!Callee)
      if (int C = P.node(CB->getCalledOperand()); C >= 0)
        for (Function *T : P.Fns[P.find(P.pt(C))])
          if (xunseen(T))
            Decls.push_back(T);
    if (!Decls.empty() || isa<IntrinsicInst>(CB)) {
      Eff E = effOf(CB);
      if (E.WOther && !OutsideOK())
        return false;
      if (E.WArg)
        for (Value *A : CB->args())
          if (int C = P.cls(A); C >= 0 && P.find(C) == LC)
            return false;
    }
    if (!Callee && TIt == Targets.end() && Decls.empty() &&
        !CallsOutside.count(CB))
      return true; // no possible target (null callee)
    return true;
  }

  // ---- 3. candidates ------------------------------------------------------
  void eszOf(Value *V, std::set<uint64_t> &Out) {
    Out.insert(1);
    for (User *U : V->users()) {
      if (auto *G = dyn_cast<GEPOperator>(U)) {
        if (G->getPointerOperand() != V)
          continue;
        TypeSize TS = DL.getTypeAllocSize(G->getSourceElementType());
        if (!TS.isScalable() && TS.getFixedValue() &&
            TS.getFixedValue() < (1u << 20))
          Out.insert(TS.getFixedValue());
      } else if (auto *L = dyn_cast<LoadInst>(U)) {
        TypeSize TS = DL.getTypeStoreSize(L->getType());
        if (!TS.isScalable())
          Out.insert(TS.getFixedValue());
      } else if (auto *St = dyn_cast<StoreInst>(U)) {
        if (St->getPointerOperand() != V)
          continue;
        TypeSize TS = DL.getTypeStoreSize(St->getValueOperand()->getType());
        if (!TS.isScalable())
          Out.insert(TS.getFixedValue());
      }
    }
  }

  // Call sites of F if every call is visible, else false.
  DenseMap<Function *, std::vector<CallBase *>> CallsOf;
  std::map<const Function *, std::string> ArgBlock;
  bool callsOnly(Function &F) {
    if (!F.hasLocalLinkage()) {
      ArgBlock[&F] = "external linkage";
      return false;
    }
    if (EscapedDone.count(&F) || llvm::is_contained(P.Fns[P.find(P.U)], &F)) {
      ArgBlock[&F] = "address reaches outside code";
      return false;
    }
    for (CallBase *CB : CallersOf[&F])
      if (CB->arg_size() < F.arg_size()) {
        ArgBlock[&F] = "call with fewer arguments";
        return false;
      }
    return true;
  }
  void paramCandidates() {
    std::map<std::pair<Function *, unsigned>, std::set<uint64_t>> Es;
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      if (!callsOnly(F)) {
        if (F.hasLocalLinkage())
          ++FnsBlocked;
        continue;
      }
      ++FnsInternal;
      auto &Calls = CallersOf[&F];
      if (Calls.empty())
        continue;
      CallsOf[&F] = Calls;
      for (Argument &A : F.args())
        if (A.getType()->isPointerTy()) {
          std::set<uint64_t> &E = Es[{&F, A.getArgNo()}];
          eszOf(&A, E);
          for (uint64_t K : {2, 4, 8, 16})
            E.insert(K);
        }
    }
    for (unsigned It = 0; It < 8; ++It) {
      bool Grew = false;
      for (auto &[Callee, Calls] : CallsOf)
        for (CallBase *CB : Calls)
          for (Argument &A : Callee->args()) {
            auto *Ar = dyn_cast<Argument>(
                CB->getArgOperand(A.getArgNo())->stripPointerCasts());
            if (!Ar || !A.getType()->isPointerTy())
              continue;
            auto Src = Es.find({Callee, A.getArgNo()});
            auto Dst = Es.find({Ar->getParent(), Ar->getArgNo()});
            if (Src == Es.end() || Dst == Es.end())
              continue;
            for (uint64_t E : Src->second)
              Grew |= Dst->second.insert(E).second;
          }
      if (!Grew)
        break;
    }
    for (auto &[F, Calls] : CallsOf) {
      for (Argument &A : F->args()) {
        if (A.getType()->isIntegerTy() && A.getType()->getIntegerBitWidth() <= 64) {
          Hyp.NonNeg.insert({F, A.getArgNo()});
          ++CandNN;
        }
        if (!A.getType()->isPointerTy())
          continue;
        for (Argument &N : F->args()) {
          if (&N == &A)
            continue;
          for (uint64_t E : Es[{F, A.getArgNo()}]) {
            if (N.getType()->isIntegerTy() && N.getType()->getIntegerBitWidth() <= 64) {
              Hyp.Count.insert({F, A.getArgNo(), N.getArgNo(), E});
              ++CandCount;
            } else if (N.getType() == A.getType()) {
              Hyp.End.insert({F, A.getArgNo(), N.getArgNo(), E});
              ++CandEnd;
            }
          }
        }
        if (ContractParamPairs) {
          extentCandidates(F, A);
          // a pointer result with q's type: (F, q, esz) return contracts
          if (F->getReturnType() == A.getType())
            for (uint64_t E : {1, 2, 4, 8, 16})
              CandRet += Hyp.RetEnd.insert({F, A.getArgNo(), E}).second;
          // [LLM-generated] RC-42 mod/ref: F stores a pointer of q's type to
          // its out-parameter A: (F, A, q, esz) slot contracts
          if (modRefOn() && any_of(A.users(), [&](User *U) {
                auto *St = dyn_cast<StoreInst>(U);
                return St && St->getPointerOperand() == &A &&
                       St->getValueOperand()->getType()->isPointerTy();
              }))
            for (Argument &Q : F->args())
              if (&Q != &A && Q.getType() == A.getType())
                for (uint64_t E : {1, 2, 4, 8, 16})
                  CandSlot += Hyp.SlotEnd.insert({F, A.getArgNo(), Q.getArgNo(), E}).second;
        }
      }
    }
  }
  // [LLM-generated] RC-42: extent candidates (F, p, K): K = c * sz (and
  // (c + 1) * sz) for each constant c an index of a gep on p (element size
  // sz) is compared with, and p's dereferenceable bytes (at most 8 per p),
  // and the two largest constant offsets c of a gep on p (the end p + c).
  void extentCandidates(Function *F, Argument &A) {
    std::set<uint64_t> Ks, Ends;
    if (uint64_t DB = A.getDereferenceableBytes())
      Ks.insert(DB);
    for (User *U : A.users()) {
      auto *G = dyn_cast<GetElementPtrInst>(U);
      if (!G || G->getPointerOperand() != &A || G->getNumIndices() < 1)
        continue;
      bool Zeros = true;
      for (unsigned I = 1; I < G->getNumIndices(); ++I)
        if (auto *C = dyn_cast<ConstantInt>(G->getOperand(I)); !C || !C->isZero())
          Zeros = false;
      Value *Idx = G->getOperand(G->getNumIndices());
      uint64_t Sz =
          DL.getTypeAllocSize(G->getResultElementType()).getFixedValue();
      // a constant offset c: the end p + c.
      APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
      if (G->accumulateConstantOffset(DL, Off) && Off.isStrictlyPositive() &&
          Off.ule(1u << 20)) {
        Ends.insert(Off.getZExtValue());
        continue;
      }
      if (!Zeros || isa<Constant>(Idx) || !Sz || Sz > (1u << 16))
        continue;
      SmallVector<Value *, 3> Vs{Idx};
      if (Value *X = stripIntCasts(Idx); X != Idx)
        Vs.push_back(X);
      for (Value *V : Vs)
        for (User *W : V->users()) {
          auto *IC = dyn_cast<ICmpInst>(W);
          if (!IC)
            continue;
          for (Value *Op : IC->operands())
            if (auto *C = dyn_cast<ConstantInt>(Op);
                C && C->getBitWidth() <= 64 && !C->isNegative() &&
                C->getZExtValue() && C->getZExtValue() <= (1u << 16)) {
              Ks.insert(C->getZExtValue() * Sz);
              Ks.insert((C->getZExtValue() + 1) * Sz);
            }
        }
    }
    unsigned N = 0;
    for (uint64_t K : Ks) {
      if (N++ == 8)
        break;
      Hyp.Ext.insert({F, A.getArgNo(), K});
      ++CandExt;
    }
    // and the two furthest constant ends p + c
    N = 0;
    for (auto It = Ends.rbegin(); It != Ends.rend() && N < 2; ++It, ++N)
      CandExt += Hyp.Ext.insert({F, A.getArgNo(), *It}).second;
  }
  // ---- [LLM-generated] RC-44: spec annotations ---------------------------
  // An annotation stays assumed whatever its uses show (the default).
  static bool specKept(
      const std::set<std::tuple<const Function *, unsigned, unsigned, uint64_t>> *Set,
      const std::tuple<const Function *, unsigned, unsigned, uint64_t> &T) {
    return Set && specAssume() && Set->count(T);
  }
  // Annotations join the hypotheses: assumed (default), or, checked-only,
  // as ordinary candidates (entry pairs only of a function whose callers
  // are all visible; the string pairs once every setter store checks).
  //
  // [LLM-generated] RC-45 (-cheri-contract-spec-checks): every annotation
  // is assumed, except those no run-time check enforces, dropped here: a
  // pair or slot of non-capability pointers, and a slot that a write other
  // than a store of its type may change before a return or a reload (a
  // callee could store it unchecked; see slotRtWhy) or that a return may
  // leave unwritten (the caller's value was never checked).
  void specSeed() {
    for (auto It = CurSpec->Pair.begin(); It != CurSpec->Pair.end();) {
      auto &T = *It;
      Function *F = const_cast<Function *>(std::get<0>(T));
      if (ContractSpecChecks && (!specRtPtr(F->getArg(std::get<1>(T)), DL) ||
                                 !specRtPtr(F->getArg(std::get<2>(T)), DL))) {
        SpecRtDropped.push_back("pair " + F->getName().str() + ": not capabilities");
        It = CurSpec->Pair.erase(It);
        continue;
      }
      ++It;
      if (!specAssume() && !callsOnly(*F))
        continue;
      if (!specAssume() && !CallersOf[F].empty())
        CallsOf[F] = CallersOf[F];
      Hyp.End.insert(T);
    }
    if (modRefOn())
      for (auto It = CurSpec->Slot.begin(); It != CurSpec->Slot.end();) {
        auto [Fc, Si, Qi, E] = *It;
        Function *F = const_cast<Function *>(Fc);
        if (ContractSpecChecks) {
          SmallVector<StoreInst *, 4> Al;
          const char *Why = fi(*F).slotRtWhy(Si, Qi, Al);
          if (!Why)
            SlotAlias[*It].assign(Al.begin(), Al.end());
          if (Why) {
            SpecRtDropped.push_back("slot " + F->getName().str() + ": " + Why);
            It = CurSpec->Slot.erase(It);
            continue;
          }
        }
        Hyp.SlotEnd.insert(*It);
        ++It;
      }
    CurSpec->SSOOn = specAssume();
  }
  // Each annotation at its visible uses (with every assumption in force).
  void specCheck() {
    for (bool Slot : {false, true})
      for (auto &[Fc, A, Q, E] : Slot ? CurSpec->Slot : CurSpec->Pair) {
        Function *F = const_cast<Function *>(Fc);
        SpecUse U{Slot, F, A, Q, E};
        if (Slot) {
          // a postcondition: the function's own stores (callers rely on it)
          CurSpec->Checking = F->getArg(A);
          U.BodyFail = !modRefOn() || !fi(*F).slotReturnPair(A, Q, E);
          // [LLM-generated] RC-45: check the stores not proven
          if (U.BodyFail && ContractSpecChecks && modRefOn()) {
            SmallVector<StoreInst *, 4> Sts;
            if (fi(*F).slotUnproven(A, Q, E, Sts)) {
              for (StoreInst *St : Sts)
                specRt('s', St, St->getValueOperand(), F->getArg(Q), E,
                       nullptr, nullptr, fi(*F).slotEndVia(A, Q, E, St));
              auto &Al = SlotAlias[{Fc, A, Q, E}];
              for (StoreInst *St : Al)
                specRt('a', St, St->getValueOperand(), F->getArg(Q), E,
                       St->getPointerOperand(), F->getArg(A),
                       fi(*F).slotEndVia(A, Q, E, St));
              U.RtChecked = true;
              U.Stores = Sts.size() + Al.size();
            }
          }
          CurSpec->Checking = nullptr;
        } else {
          if (!callsOnly(*F))
            U.Unseen = ArgBlock[F];
          for (CallBase *CB : CallersOf[F]) {
            // an over-approximated indirect site with another arity cannot
            // call F (points-to merges; such a call would be UB)
            if (CB->arg_size() != F->arg_size()) {
              ++U.ArSkip;
              continue;
            }
            ++U.Sites;
            if (!siteEnd(CB, A, Q, E)) {
              U.Fail.push_back(CB);
              U.Kind.push_back(CB->getCalledFunction() == F ? 'd'
                               : Targets[CB].size() == 1    ? 'r'
                                                            : 'm');
            }
          }
        }
        // [LLM-generated] RC-45: a pair not checked at every caller is
        // checked at F's entry
        if (!Slot && ContractSpecChecks && !U.checked()) {
          specRt('e', &F->getEntryBlock().front(), F->getArg(A), F->getArg(Q),
                 E);
          U.RtChecked = true;
        }
        SpecUses.push_back(std::move(U));
      }
    // (the setter stores are checked without the string invariant, which
    // they establish)
    SpecRtNoRecord = true;
    specStores();
    SpecRtNoRecord = false;
    // [LLM-generated] RC-45: every setter store checks: the recognizer's
    // string pairs need no run-time check
    if (ContractSpecChecks)
      SpecSSOStatic =
          !CurSpec->SSO.empty() && SpecStores && SpecStoresOk == SpecStores;
    // checked-only: every setter store seen checks (and some are seen: the
    // module is the whole program under full LTO)
    if (!specAssume())
      CurSpec->SSOOn =
          !CurSpec->SSO.empty() && SpecStores && SpecStoresOk == SpecStores;
  }
  // The string setters' stores seen: short size (byte 0, size << 1 with
  // the flag clear) at most smax; long size and long pointer stored in one
  // function as a proven (pointer, size) pair; the capacity word is not
  // modeled (counted apart, unchecked).
  void specStores() {
    if (CurSpec->SSO.empty())
      return;
    const SSOSpec &Sp0 = CurSpec->SSO.front();
    uint64_t SMax = 0;
    for (const SSOSpec &Sp : CurSpec->SSO)
      SMax = std::max(SMax, Sp.SMax);
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      struct FS {
        StoreInst *St;
        Value *B;
        int64_t Off;
        StringRef Fn;
      };
      SmallVector<FS, 8> Ss;
      for (Instruction &I : instructions(F)) {
        auto *St = dyn_cast<StoreInst>(&I);
        if (!St || !St->isSimple())
          continue;
        StringRef File, Fn = innerFn(St, File);
        if (File != Sp0.File ||
            !(Fn == "__set_short_size" || Fn == "__set_long_size" ||
              Fn == "__set_long_pointer" || Fn == "__set_long_cap" ||
              Fn == "__init_internal_buffer" || Fn == "__reset_internal_buffer"))
          continue;
        APInt O(M.getDataLayout().getIndexTypeSizeInBits(
                    St->getPointerOperand()->getType()),
                0);
        Value *B = St->getPointerOperand()->stripAndAccumulateConstantOffsets(
            M.getDataLayout(), O, true);
        Ss.push_back({St, B, O.getSExtValue(), Fn});
      }
      auto Other = [&](const FS &X, int64_t Off) -> Value * {
        for (const FS &Y : Ss)
          if (Y.B == X.B && Y.Off == Off && Y.St != X.St)
            return Y.St->getValueOperand();
        return nullptr;
      };
      for (const FS &X : Ss) {
        Type *Ty = X.St->getValueOperand()->getType();
        Value *V = X.St->getValueOperand();
        std::string Why;
        bool Ok = false, Cap = false;
        if (X.Off == Sp0.Flag && Ty->isIntegerTy(8)) {
          // short size: bit 0 clear, size = v >> 1 <= smax
          KnownBits KB = computeKnownBits(V, M.getDataLayout());
          Value *Y;
          if (!KB.Zero[0])
            Why = "short: flag bit not known clear";
          else if (KB.getMaxValue().getZExtValue() >> 1 <= SMax)
            Ok = true;
          else if (match(V, m_Shl(m_Value(Y), m_SpecificInt(1))) &&
                   [&] {
                     // the size, or the wider value it is truncated from
                     ScalarEvolution &SE = fi(F).SE;
                     Type *I64 = Type::getInt64Ty(M.getContext());
                     Value *W = Y;
                     match(Y, m_Trunc(m_Value(W)));
                     if (!W->getType()->isIntegerTy() ||
                         W->getType()->getIntegerBitWidth() > 64)
                       W = Y;
                     return SE.isKnownPredicateAt(
                         ICmpInst::ICMP_ULE,
                         SE.getNoopOrZeroExtend(SE.getSCEV(W), I64),
                         SE.getConstant(I64, SMax), X.St);
                   }())
            Ok = true;
          else
            Why = "short: size not known <= smax";
        } else if (X.Off == Sp0.Flag) {
          Cap = true;
          Why = "capacity word (not modeled)";
        } else if (X.Off == Sp0.LSize && Ty->isIntegerTy(64)) {
          Value *Pv = Other(X, Sp0.LPtr);
          if (!Pv)
            Why = "long size: no long pointer stored here";
          else if (fi(F).countPairAt(Pv, V, 1, X.St))
            Ok = true;
          else
            Why = "long size: not paired with the stored pointer";
        } else if (X.Off == Sp0.LPtr && Ty->isPointerTy()) {
          Value *Nv = Other(X, Sp0.LSize);
          if (!Nv)
            Why = "long pointer: no long size stored here";
          else if (fi(F).countPairAt(V, Nv, 1, X.St))
            Ok = true;
          else
            Why = "long pointer: not paired with the stored size";
        } else
          continue; // not a field of the representation
        ++SpecStores;
        SpecStoresOk += Ok;
        SpecStoresCap += Cap;
        if (!Ok) {
          ++SpecStoreWhy[Why];
          if (SpecStoreFail.size() < 400)
            SpecStoreFail.push_back(locOf(X.St) + " (" + X.Fn.str() + " in " +
                                    F.getName().str() + "): " + Why);
        }
      }
    }
  }
  void specPrint(raw_ostream &OS) {
    for (const SpecUse &U : SpecUses) {
      OS << "cheri-contract-spec: " << (U.Slot ? "slot " : "pair ")
         << U.F->getName() << "(" << U.A << ", " << U.Q << ", esz=" << U.E
         << "): ";
      if (U.Slot)
        OS << (U.BodyFail ? "body not shown" : "body checked");
      else
        OS << U.Sites << " visible call(s), " << U.Fail.size() << " failing"
           << (U.ArSkip ? ", " + std::to_string(U.ArSkip) + " other-arity skipped" : "")
           << (U.Unseen.empty() ? "" : ", callers not all visible (" + U.Unseen + ")");
      OS << " -> "
         << (U.checked()     ? "checked"
             : !U.RtChecked  ? "unchecked"
             : U.Slot        ? "checked at run time (" + std::to_string(U.Stores) +
                                   " store check(s))"
                             : std::string("checked at run time (entry check)"))
         << "\n";
      for (unsigned I = 0; I < U.Fail.size(); ++I)
        OS << "cheri-contract-spec:   FAIL "
           << (U.Kind[I] == 'd' ? "direct" : U.Kind[I] == 'r' ? "resolved" : "may-call")
           << " call in " << U.Fail[I]->getFunction()->getName() << " at "
           << locOf(U.Fail[I]) << "\n";
    }
    for (const std::string &D : SpecRtDropped)
      OS << "cheri-contract-spec: dropped (no run-time check) " << D << "\n";
    for (auto &[W, N] : SpecStoreWhy)
      OS << "cheri-contract-spec: sso stores unchecked: " << N << " " << W << "\n";
    for (const std::string &L : SpecStoreFail)
      OS << "cheri-contract-spec:   store " << L << "\n";
  }
  // [LLM-generated] RC-42: every return of F passes (r, q) as an end pair.
  bool retEnd(const Function *F, unsigned Q, uint64_t E) {
    Function *Fn = const_cast<Function *>(F);
    FnInfer &FI = fi(*Fn);
    for (BasicBlock &BB : *Fn)
      if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator()))
        if (!R->getReturnValue() ||
            !FI.endPairAt(R->getReturnValue(), Fn->getArg(Q), E, R))
          return false;
    return true;
  }
  bool siteExt(CallBase *CB, unsigned A, uint64_t K) {
    Value *P = CB->getArgOperand(A);
    return fi(*CB->getFunction())
        .countPairAt(P, ConstantInt::get(Type::getInt64Ty(P->getContext()), K),
                     1, CB);
  }
  bool siteCount(CallBase *CB, unsigned A, unsigned N, uint64_t E) {
    return fi(*CB->getFunction())
        .countPairAt(CB->getArgOperand(A), CB->getArgOperand(N), E, CB);
  }
  bool siteEnd(CallBase *CB, unsigned A, unsigned Q, uint64_t E) {
    return fi(*CB->getFunction())
        .endPairAt(CB->getArgOperand(A), CB->getArgOperand(Q), E, CB);
  }
  bool siteNN(CallBase *CB, unsigned N) {
    return fi(*CB->getFunction()).nonNeg(CB->getArgOperand(N), CB);
  }

  struct FCand {
    unsigned Cls;
    bool End;
    const MDNode *T;
    int64_t Bo, Lo;
    uint64_t Esz;
    const MDNode *AccB, *AccL;
    uint64_t Need;
    // [LLM-generated] RC-66: ordered by the type's name, not the MDNode
    // address, so the fixpoint visits candidates (and attributes refusals)
    // in the same order on every run.
    static StringRef tkey(const MDNode *T) {
      if (T && T->getNumOperands())
        if (auto *S = dyn_cast<MDString>(T->getOperand(0)))
          return S->getString();
      return "";
    }
    bool operator<(const FCand &O) const {
      return std::make_tuple(Cls, End, tkey(T), Bo, Lo, Esz, T) <
             std::make_tuple(O.Cls, O.End, tkey(O.T), O.Bo, O.Lo, O.Esz, O.T);
    }
  };
  std::set<FCand> FCands;
  std::map<FCand, std::string> FDead;
  std::map<FCand, const Value *> FSample; // RC-66 step 6: an access pointer
  // [LLM-generated] RC-66 step 8: why the field-sensitive points-to does not
  // place the class's T accesses in private objects (trace)
  std::string fsWhy(const FCand &C) {
    auto It = TStartsWhy.find({C.Cls, C.T});
    if (It == TStartsWhy.end())
      return "; fs: no T starts";
    std::string S = std::string("; fs: ") + It->second.first;
    if (It->second.second)
      S += " at " + locOf(It->second.second);
    return S;
  }
  // [LLM-generated] RC-66 step 6: why a candidate's objects are escaped
  // (trace bucket; the first cause on the object's points-to chain).
  std::string escWhy(const FCand &C) {
    auto It = FSample.find(C);
    if (It == FSample.end())
      return "unknown";
    unsigned Hops = 0;
    std::string W = escWhyV(It->second, 0, Hops);
    if (Hops)
      W += " [after " + std::to_string(Hops) + " load/store hop" +
           (Hops > 1 ? "s" : "") + "]";
    return W;
  }
  // Root cause for the object Ptr points into: a cause recorded at a load or
  // store (propagation) is followed to the memory it accessed (up to 8 hops).
  std::string escWhyV(const Value *Ptr, unsigned Depth, unsigned &Hops) {
    const Value *O = getUnderlyingObject(Ptr, 0);
    auto Follow = [&](std::pair<const char *, const Value *> R,
                      const char *Tag) -> std::string {
      auto [W, Cx] = R;
      if (Depth < 8)
        if (auto *I = dyn_cast_or_null<Instruction>(Cx))
          if (isa<LoadInst>(I) || isa<StoreInst>(I)) {
            ++Hops;
            return escWhyV(getLoadStorePointerOperand(I), Depth + 1, Hops);
          } else if (auto *MT = dyn_cast<AnyMemTransferInst>(I)) {
            ++Hops;
            return escWhyV(MT->getRawSource(), Depth + 1, Hops);
          } else if (auto *CB = dyn_cast<CallBase>(I);
                     CB && W == StringRef("call argument/result")) {
            // through a defined callee: its parameter's cause
            Function *F = CB->getCalledFunction();
            if (!F)
              return "argument/result of a resolved indirect call";
            if (F->isDeclaration())
              return std::string("argument/result of a call to ") +
                     (F->isIntrinsic() ? "an intrinsic" : "an allocator/free or declaration");
            {
              if (!F->hasLocalLinkage())
                return "argument/result of an exported defined function";
              for (unsigned K = 0; K < CB->arg_size() && K < F->arg_size(); ++K) {
                int N = P.node(F->getArg(K));
                if (N >= 0 && (P.isU(P.pt(N)) || P.find(N) == P.find(P.UPtr))) {
                  ++Hops;
                  return escWhyV(F->getArg(K), Depth + 1, Hops);
                }
              }
            }
          }
      return std::string(W) + Tag;
    };
    if (auto Sn = P.SiteNode.find(O); Sn != P.SiteNode.end()) {
      if (auto R = P.escCause(Sn->second); R.first)
        return Follow(R, "");
    }
    if (auto Vn = P.VN.find(O); Vn != P.VN.end()) {
      if (auto R = P.escCause(Vn->second); R.first)
        return Follow(R, " [pointer]");
      for (unsigned N = Vn->second, K = 0; K < P.Par.size(); ++K) {
        if (P.Pt[N] >= 0)
          if (auto R = P.escCause(P.Pt[N]); R.first)
            return Follow(R, " [pointee]");
        if (P.ParNC[N] == N)
          break;
        N = P.ParNC[N];
      }
    }
    if (auto *A = dyn_cast<Argument>(O))
      return A->getParent()->hasLocalLinkage()
                 ? "object reached through a parameter (no site)"
                 : "object reached through a parameter of an exported function";
    if (isa<LoadInst>(O))
      return "object reached through a loaded pointer (no site)";
    if (isa<CallBase>(O))
      return "object returned by a call (no site)";
    if (auto *I = dyn_cast<Instruction>(O))
      return std::string("object of unknown origin (") + I->getOpcodeName() + ")";
    return isa<GlobalValue>(O) ? "object of unknown origin (global)"
                               : "object of unknown origin";
  }

  std::vector<LoadInst *> FieldLoads;
  std::vector<StoreInst *> FieldStores;

  void fieldCandidates() {
    DenseMap<BasicBlock *, SmallVector<LoadInst *, 8>> ByBB;
    for (Function &F : M)
      if (!F.isDeclaration() && Reach.count(&F))
        for (Instruction &I : instructions(F))
          if (auto *L = dyn_cast<LoadInst>(&I)) {
            const MDNode *T, *Acc;
            int64_t Off;
            if (fieldTag(L, T, Off, Acc)) {
              FieldLoads.push_back(L);
              ByBB[L->getParent()].push_back(L);
            }
          }
    for (auto &[BB, Ls] : ByBB) {
      FnInfer &FI = fi(*BB->getParent());
      for (LoadInst *A : Ls)
        for (LoadInst *B : Ls) {
          if (A == B || !A->getType()->isPointerTy())
            continue;
          FnInfer::FieldRef FA, FB;
          if (!FI.fieldOf(A, FA) || !FI.fieldOf(B, FB) ||
              !FnInfer::sameObject(FA, FB))
            continue;
          bool End = B->getType()->isPointerTy();
          if (!End && !B->getType()->isIntegerTy())
            continue;
          int C = P.cls(A->getPointerOperand());
          if (C < 0)
            continue;
          std::set<uint64_t> Es;
          eszOf(A, Es);
          if (End) {
            eszOf(B, Es);
            for (uint64_t E : {2, 4, 8, 16})
              Es.insert(E);
          }
          uint64_t Need = std::max(
              FA.Off + DL.getTypeStoreSize(A->getType()).getFixedValue(),
              FB.Off + DL.getTypeStoreSize(B->getType()).getFixedValue());
          for (uint64_t E : Es) {
            FCand FC{P.find(C), End, FA.T, FA.Off, FB.Off, E, FA.Acc, FB.Acc,
                     Need};
            FCands.insert(FC);
            FSample.emplace(FC, A->getPointerOperand());
          }
        }
    }
    for (const FCand &C : FCands)
      ++(C.End ? CandFE : CandFC);
  }

  // Field offsets in T a store tagged (U, Off) may write.
  static void storeFields(const MDNode *U, int64_t Off, const MDNode *T,
                          SmallVectorImpl<int64_t> &Out) {
    if (U == T) {
      Out.push_back(Off);
      return;
    }
    SmallVector<int64_t, 4> Ks;
    tbaaContains(U, T, 0, Ks);
    for (int64_t K : Ks)
      Out.push_back(Off - K);
    Ks.clear();
    tbaaContains(T, U, 0, Ks);
    for (int64_t K : Ks)
      Out.push_back(K + Off);
  }

  // TBAA (a compiler-emitted fact): access I cannot touch field (T, Acc, Off).
  std::unique_ptr<TypeBasedAAResult> TBAA;
  bool tbaaApart(Instruction *I, const MDNode *T, const MDNode *Acc,
                 int64_t Off) {
    MDNode *Tag = I->getMetadata(LLVMContext::MD_tbaa);
    if (!Tag)
      return false;
    LLVMContext &Ctx = M.getContext();
    MDNode *FT = MDNode::get(
        Ctx, {const_cast<MDNode *>(T), const_cast<MDNode *>(Acc),
              ConstantAsMetadata::get(
                  ConstantInt::get(Type::getInt64Ty(Ctx), Off))});
    AAMDNodes A, B;
    A.TBAA = Tag;
    B.TBAA = FT;
    Value *Ptr = getLoadStorePointerOperand(I);
    if (!Ptr)
      return false;
    MemoryLocation LA(Ptr, LocationSize::beforeOrAfterPointer(), A);
    MemoryLocation LB(Ptr, LocationSize::beforeOrAfterPointer(), B);
    SimpleAAQueryInfo AAQI(*TBAAWrap);
    return TBAA->alias(LA, LB, AAQI, nullptr) == AliasResult::NoAlias;
  }
  std::unique_ptr<TargetLibraryInfo> TBAATLI;
  std::unique_ptr<AAResults> TBAAWrap;

  // Every object Ptr may point into is smaller than Need bytes.
  bool tooSmall(Value *Ptr, uint64_t Need) {
    SmallVector<const Value *, 4> Objs;
    getUnderlyingObjects(Ptr, Objs, nullptr, 16);
    for (const Value *O : Objs) {
      std::optional<TypeSize> Sz;
      if (auto *AI = dyn_cast<AllocaInst>(O))
        Sz = AI->getAllocationSize(DL);
      else if (auto *GV = dyn_cast<GlobalVariable>(O))
        Sz = DL.getTypeAllocSize(GV->getValueType());
      if (!Sz || Sz->isScalable() || Sz->getFixedValue() >= Need)
        return false;
    }
    return !Objs.empty();
  }

  // ---- fields by offset ------------------------------------------------
  // Root, offset from the root, and field offset inside the T object for a
  // load or store. A struct-path tag gives the field directly; otherwise
  // (scalar tag, e.g. a write through a reference, or no tag) the T object's
  // start comes from the T-tagged accesses through the same root in the
  // function (struct-path TBAA: such an access is to a member of a T object).
  DenseMap<std::pair<const Value *, const MDNode *>, std::optional<int64_t>>
      RootBase;
  static Value *stripRoot(Value *Ptr, const DataLayout &DL, int64_t &Off) {
    APInt O(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
    Value *R = Ptr->stripAndAccumulateConstantOffsets(DL, O, false);
    Off = O.getSExtValue();
    return R;
  }
  std::optional<int64_t> baseOf(Value *Root, const MDNode *T, Function &F) {
    auto Key = std::make_pair((const Value *)Root, T);
    auto It = RootBase.find(Key);
    if (It != RootBase.end())
      return It->second;
    std::optional<int64_t> B;
    bool Ambig = false;
    for (Instruction &I : instructions(F)) {
      Value *Ptr = getLoadStorePointerOperand(&I);
      if (!Ptr)
        continue;
      const MDNode *T2, *Acc;
      int64_t Off;
      if (!fieldTag(&I, T2, Off, Acc))
        continue;
      SmallVector<int64_t, 4> Fs;
      storeFields(T2, Off, T, Fs);
      if (Fs.size() != 1)
        continue;
      int64_t G;
      if (stripRoot(Ptr, DL, G) != Root)
        continue;
      int64_t Base = G - Fs[0];
      if (B && *B != Base)
        Ambig = true;
      B = Base;
    }
    if (Ambig)
      B.reset();
    RootBase[Key] = B;
    return B;
  }
  bool fieldAt(Instruction *I, const MDNode *T, Value *&Root, int64_t &G,
               int64_t &Fld) {
    Value *Ptr = getLoadStorePointerOperand(I);
    if (!Ptr)
      return false;
    Root = stripRoot(Ptr, DL, G);
    const MDNode *T2, *Acc;
    int64_t Off;
    if (fieldTag(I, T2, Off, Acc)) {
      SmallVector<int64_t, 4> Fs;
      storeFields(T2, Off, T, Fs);
      if (Fs.size() == 1) {
        Fld = Fs[0];
        return true;
      }
      if (!Fs.empty())
        return false;
    }
    std::optional<int64_t> B = baseOf(Root, T, *I->getFunction());
    if (!B)
      return false;
    Fld = G - *B;
    return true;
  }
  uint64_t accSize(Instruction *I) {
    Type *Ty = isa<StoreInst>(I) ? cast<StoreInst>(I)->getValueOperand()->getType()
                                 : I->getType();
    return DL.getTypeStoreSize(Ty).getFixedValue();
  }
  bool overlapsFields(const FCand &C, int64_t Fld, uint64_t Sz) {
    auto Ov = [&](int64_t F, const MDNode *Acc) {
      (void)Acc;
      uint64_t FS = 16; // capability-sized or narrower: bound by the store
      int64_t Lo2 = std::max(Fld, F), Hi = std::min<int64_t>(Fld + Sz, F + FS);
      return Lo2 < Hi;
    };
    return Ov(C.Bo, C.AccB) || Ov(C.Lo, C.AccL);
  }

  // May I read field B or L of a T object in the class?
  bool readsFields(const FCand &C, Instruction *I) {
    if (auto *L = dyn_cast<LoadInst>(I)) {
      int Cl = P.cls(L->getPointerOperand());
      if (Cl < 0 || P.find(Cl) != C.Cls)
        return false;
      Value *R;
      int64_t G, Fld;
      if (fieldAt(L, C.T, R, G, Fld)) {
        uint64_t Sz = accSize(L);
        auto Hit = [&](int64_t F) { return Fld < F + 16 && F < Fld + int64_t(Sz); };
        return Hit(C.Bo) || Hit(C.Lo);
      }
      return !(tbaaApart(L, C.T, C.AccB, C.Bo) && tbaaApart(L, C.T, C.AccL, C.Lo)) &&
             !fsApart(C, L); // RC-66
    }
    if (auto *MT = dyn_cast<AnyMemTransferInst>(I)) {
      int Cl = P.cls(MT->getRawSource());
      return Cl >= 0 && P.find(Cl) == C.Cls &&
             !tooSmall(MT->getRawSource(), C.Need);
    }
    auto *CB = dyn_cast<CallBase>(I);
    if (!CB)
      return I->mayReadFromMemory() &&
             [&] {
               Value *Ptr = getLoadStorePointerOperand(I);
               if (auto *RMW = dyn_cast<AtomicRMWInst>(I))
                 Ptr = RMW->getPointerOperand();
               if (auto *CX = dyn_cast<AtomicCmpXchgInst>(I))
                 Ptr = CX->getPointerOperand();
               int Cl = Ptr ? P.cls(Ptr) : -1;
               return Cl < 0 || P.find(Cl) == C.Cls;
             }();
    if (auto *II = dyn_cast<IntrinsicInst>(CB))
      if (ignorableIntrinsic(II->getIntrinsicID()))
        return false;
    if (!CB->mayReadFromMemory())
      return false;
    Function *Callee =
        dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
    if (Callee && (isAllocLike(CB) || getFreedOperand(CB, &tli(*CB->getFunction()))))
      return false;
    bool U = P.isU(C.Cls);
    bool OutsideReads = U || CbRd.test(C.Cls) || (CbRdAny && U);
    if ((CB->isInlineAsm() || CallsOutside.count(CB)) && OutsideReads)
      return true;
    auto TIt = Targets.find(CB);
    if (TIt != Targets.end())
      for (Function *T : TIt->second)
        if (SumRd[T].test(C.Cls) || (SumRdAny[T] && OutsideReads))
          return true;
    // (RC-52: or a body another copy may replace)
    bool Decl = (Callee && xunseen(Callee)) || isa<IntrinsicInst>(CB);
    if (!Callee)
      if (int Cn = P.node(CB->getCalledOperand()); Cn >= 0)
        for (Function *T : P.Fns[P.find(P.pt(Cn))])
          Decl |= xunseen(T);
    if (Decl) {
      Eff E = effOf(CB);
      if (E.ROther && OutsideReads)
        return true;
      MemoryEffects ME = CB->getMemoryEffects();
      if (isRefSet(ME.getModRef(IRMemLocation::ArgMem)))
        for (Value *A : CB->args())
          if (int Cl = P.cls(A); Cl >= 0 && P.find(Cl) == C.Cls)
            return true;
    }
    return false;
  }

  // Torn-state window: from St (field Fld of the T object at Root, object
  // start Base), every path reaches a store to the other field of the same
  // object before anything may read B or L of the class, before the field is
  // written again, and before the function returns or unwinds.
  struct WinRes {
    bool Ok;
    SmallVector<StoreInst *, 4> Ps;
    std::string Why;
  };
  std::map<std::tuple<StoreInst *, unsigned, const MDNode *, int64_t, int64_t,
                      int64_t, int64_t>,
           WinRes>
      WinCache;
  bool windowOK(const FCand &C, StoreInst *St, Value *Root, int64_t Base,
                int64_t Fld, int64_t Other, SmallVectorImpl<StoreInst *> &Ps,
                std::string &Why) {
    auto Key = std::make_tuple(St, C.Cls, C.T, C.Bo, C.Lo, Fld, Other);
    auto It = WinCache.find(Key);
    if (It == WinCache.end()) {
      WinRes R;
      R.Ok = windowScan(C, St, Root, Base, Fld, Other, R.Ps, R.Why);
      It = WinCache.emplace(Key, std::move(R)).first;
    }
    Ps.append(It->second.Ps.begin(), It->second.Ps.end());
    Why = It->second.Why;
    return It->second.Ok;
  }
  bool windowScan(const FCand &C, StoreInst *St, Value *Root, int64_t Base,
                  int64_t Fld, int64_t Other, SmallVectorImpl<StoreInst *> &Ps,
                  std::string &Why) {
    SmallVector<Instruction *, 16> Work{St->getNextNode()};
    SmallPtrSet<BasicBlock *, 32> Seen;
    unsigned Steps = 0;
    // [LLM-generated] RC-66 (-cheri-contract-inv): a path on which the T
    // object (a local alloca of this function) dies first -- its
    // lifetime.end, or a return -- with no read of the class before, needs no
    // partner: nothing can observe the torn object afterwards.
    auto *RootA = ContractInv ? dyn_cast<AllocaInst>(Root) : nullptr;
    // RC-66 step 5: a root that is a phi/select of local allocas (every
    // underlying object one of this function's allocas). A return kills them
    // all; a lifetime.end kills the object only when there is exactly one.
    SmallVector<const Value *, 4> RootObjs;
    bool RootLocal = false;
    if (ContractInv && !RootA) {
      getUnderlyingObjects(Root, RootObjs, nullptr, 8);
      RootLocal = !RootObjs.empty() && all_of(RootObjs, [&](const Value *O) {
        auto *AI = dyn_cast<AllocaInst>(O);
        return AI && AI->getFunction() == St->getFunction();
      });
      if (RootLocal && RootObjs.size() == 1)
        RootA = const_cast<AllocaInst *>(cast<AllocaInst>(RootObjs[0]));
    }
    bool Died = false;
    while (!Work.empty()) {
      Instruction *I = Work.pop_back_val();
      for (; I; I = I->getNextNode()) {
        if (++Steps > 4096) {
          Why = "torn window too long";
          return false;
        }
        if (auto *S2 = dyn_cast<StoreInst>(I)) {
          Value *R2;
          int64_t G2, F2;
          int Cl = P.cls(S2->getPointerOperand());
          if (Cl >= 0 && P.find(Cl) == C.Cls && fieldAt(S2, C.T, R2, G2, F2) &&
              R2 == Root && G2 - F2 == Base) {
            if (F2 == Other) {
              if (!llvm::is_contained(Ps, S2))
                Ps.push_back(S2);
              break; // window closed on this path
            }
            if (F2 == Fld) {
              Why = "field written twice in a torn window";
              return false;
            }
          }
          continue;
        }
        if (RootA)
          if (auto *II = dyn_cast<IntrinsicInst>(I);
              II && II->getIntrinsicID() == Intrinsic::lifetime_end &&
              II->getArgOperand(II->arg_size() - 1)->stripPointerCasts() == RootA) {
            Died = true;
            break; // the object is dead on this path
          }
        if (I->mayReadFromMemory() && readsFields(C, I)) {
          Why = "read of the class in a torn window: " + locOf(I);
          return false;
        }
        if (I->isTerminator()) {
          if (isa<UnreachableInst>(I))
            break;
          if ((RootA || RootLocal) && isa<ReturnInst>(I)) {
            Died = true;
            break; // a local object dies at the return
          }
          if (isa<ReturnInst>(I) || isa<ResumeInst>(I) || I->getNumSuccessors() == 0) {
            Why = "function exits with the object torn";
            return false;
          }
          for (BasicBlock *Succ : successors(I))
            if (Seen.insert(Succ).second)
              Work.push_back(&Succ->front());
          break;
        }
      }
    }
    if (Ps.empty() && !Died) {
      Why = "no partner store";
      return false;
    }
    return true;
  }

  // The latest load of (Root, G) on the unique-predecessor path to St with
  // no write to the class between.
  LoadInst *oldValue(StoreInst *St, Value *Root, int64_t G) {
    Instruction *I = St->getPrevNode();
    BasicBlock *BB = St->getParent();
    for (unsigned Hops = 0; Hops < 4;) {
      for (; I; I = I->getPrevNode()) {
        if (auto *L = dyn_cast<LoadInst>(I)) {
          int64_t G2;
          if (L->isSimple() && stripRoot(L->getPointerOperand(), DL, G2) == Root &&
              G2 == G)
            return L;
        }
        if (I->mayWriteToMemory())
          return nullptr;
      }
      BB = BB->getUniquePredecessor();
      if (!BB)
        return nullptr;
      I = BB->getTerminator();
      ++Hops;
    }
    return nullptr;
  }

  // [LLM-generated] RC-55: the value field (Root, G) holds just before St:
  // the latest store to it or load of it on the unique-predecessor path,
  // with in between only writes to other fields of the same Root that do
  // not overlap it, writes whose target is outside class C.Cls, fresh
  // allocations and lifetime/assume-like intrinsics on other objects. See
  // -cheri-contract-end-after-begin.
  Value *curValue(const FCand &C, StoreInst *St, Value *Root, int64_t G) {
    if (!ContractEndAfterBegin)
      return nullptr;
    auto OtherCls = [&](Value *Ptr) {
      int Cl = P.cls(Ptr);
      return Cl >= 0 && P.find(Cl) != C.Cls;
    };
    Instruction *I = St->getPrevNode();
    BasicBlock *BB = St->getParent();
    for (unsigned Hops = 0, Steps = 0; Hops < 4;) {
      for (; I; I = I->getPrevNode()) {
        if (++Steps > 256)
          return nullptr;
        if (auto *L = dyn_cast<LoadInst>(I)) {
          int64_t G2;
          if (L->isSimple() && stripRoot(L->getPointerOperand(), DL, G2) == Root &&
              G2 == G)
            return L;
          continue;
        }
        if (auto *S2 = dyn_cast<StoreInst>(I)) {
          if (!S2->isSimple())
            return nullptr;
          int64_t G2;
          if (stripRoot(S2->getPointerOperand(), DL, G2) == Root) {
            if (G2 == G && DL.getTypeStoreSize(S2->getValueOperand()->getType()) ==
                               DL.getTypeStoreSize(St->getValueOperand()->getType()))
              return S2->getValueOperand();
            uint64_t Sz = DL.getTypeStoreSize(S2->getValueOperand()->getType());
            uint64_t SzG = DL.getTypeStoreSize(St->getValueOperand()->getType());
            if (G2 + int64_t(Sz) <= G || G + int64_t(SzG) <= G2)
              continue; // another field of the same object
            return nullptr;
          }
          if (OtherCls(S2->getPointerOperand()))
            continue;
          return nullptr;
        }
        if (!I->mayWriteToMemory())
          continue;
        if (auto *MI = dyn_cast<AnyMemIntrinsic>(I)) {
          if (OtherCls(MI->getRawDest()) &&
              getUnderlyingObject(MI->getRawDest()) != Root)
            continue;
          return nullptr;
        }
        if (auto *CB = dyn_cast<CallBase>(I))
          if (isAllocLike(CB))
            continue;
        return nullptr;
      }
      BB = BB->getUniquePredecessor();
      if (!BB)
        return nullptr;
      I = BB->getTerminator();
      ++Hops;
    }
    return nullptr;
  }

  bool provePair(const FCand &C, Value *VB, Value *VL, Instruction *Ctx) {
    FnInfer &FI = fi(*Ctx->getFunction());
    bool Ok = C.End ? FI.endPairAt(VB, VL, C.Esz, Ctx)
                    : FI.countPairAt(VB, VL, C.Esz, Ctx);
    if (!Ok)
      Ok = C.End ? FI.endContract(VB, VL, C.Esz) : FI.contractLoaded(VB, VL, C.Esz);
    if (!Ok && ContractInv && C.End)
      Ok = allocPair(VB, VL, C.Esz);
    return Ok;
  }
  // [LLM-generated] RC-66 step 5: a linear form of an integer (Scale * V)
  // or of a pointer (Base + sum), over inbounds GEPs and no-wrap add / sub /
  // shl / mul by a constant; an exact right shift or exact division by 2^k
  // under a scale that 2^k divides cancels exactly (x >>exact k) * 2^k == x.
  // Anything else is a leaf term.
  using Lin = std::map<Value *, int64_t>;
  bool linInt(Value *V, int64_t Scale, Lin &T, int64_t &K, unsigned D = 0) {
    if (auto *CI = dyn_cast<ConstantInt>(V)) {
      if (CI->getBitWidth() > 64)
        return false;
      K += Scale * CI->getSExtValue();
      return true;
    }
    auto *BO = dyn_cast<BinaryOperator>(V);
    if (BO && D < 8) {
      Value *A = BO->getOperand(0), *B = BO->getOperand(1);
      auto *CB = dyn_cast<ConstantInt>(B);
      bool NW = isa<OverflowingBinaryOperator>(BO) &&
                (BO->hasNoSignedWrap() || BO->hasNoUnsignedWrap());
      switch (BO->getOpcode()) {
      case Instruction::Add:
        if (NW)
          return linInt(A, Scale, T, K, D + 1) && linInt(B, Scale, T, K, D + 1);
        break;
      case Instruction::Sub:
        if (NW)
          return linInt(A, Scale, T, K, D + 1) && linInt(B, -Scale, T, K, D + 1);
        break;
      case Instruction::Shl:
        if (NW && CB && CB->getZExtValue() < 32)
          return linInt(A, Scale << CB->getZExtValue(), T, K, D + 1);
        break;
      case Instruction::Mul:
        if (NW && CB && std::abs(CB->getSExtValue()) < (1 << 20))
          return linInt(A, Scale * CB->getSExtValue(), T, K, D + 1);
        break;
      case Instruction::AShr:
      case Instruction::LShr:
        if (BO->isExact() && CB && CB->getZExtValue() < 32 &&
            Scale % (int64_t(1) << CB->getZExtValue()) == 0)
          return linInt(A, Scale >> CB->getZExtValue(), T, K, D + 1);
        break;
      default:
        break;
      }
    }
    T[V] += Scale;
    return true;
  }
  bool linPtr(Value *P, Value *&Base, Lin &T, int64_t &K, unsigned D = 0) {
    P = P->stripPointerCasts();
    auto *G = dyn_cast<GEPOperator>(P);
    if (!G || !G->isInBounds() || D > 8) {
      Base = P;
      return true;
    }
    gep_type_iterator GTI = gep_type_begin(G);
    for (auto I = G->idx_begin(); I != G->idx_end(); ++I, ++GTI) {
      if (GTI.getStructTypeOrNull())
        return false;
      int64_t Sz = GTI.getSequentialElementStride(DL).getFixedValue();
      if (!linInt(*I, Sz, T, K))
        return false;
    }
    return linPtr(G->getPointerOperand(), Base, T, K, D + 1);
  }
  // (B, L) = (A, A + size) of a fresh allocation A = alloc(size): begin is
  // exactly the allocation and end/cap exactly its end, by linear forms that
  // cancel; size (hence L - B) a multiple of Esz term by term.
  bool allocPair(Value *VB, Value *VL, uint64_t Esz) {
    Value *BB, *BL;
    Lin TB, TL, TS;
    int64_t KB = 0, KL = 0, KS = 0;
    if (!linPtr(VB, BB, TB, KB) || !linPtr(VL, BL, TL, KL) || BB != BL)
      return false;
    auto *CB = dyn_cast<CallBase>(BB);
    if (!CB || !isAllocLike(CB))
      return false;
    // the allocation size: allocsize(N) or operator new / malloc's argument
    Value *Sz = nullptr;
    if (Function *F = CB->getCalledFunction()) {
      LibFunc LF;
      if (tli(*CB->getFunction()).getLibFunc(*F, LF) &&
          (LF == LibFunc_Znwm || LF == LibFunc_Znam || LF == LibFunc_malloc ||
           LF == LibFunc_ZnwmSt11align_val_t || LF == LibFunc_ZnamSt11align_val_t))
        Sz = CB->getArgOperand(0);
    }
    if (!Sz) {
      Attribute A = CB->getFnAttr(Attribute::AllocSize);
      if (!A.isValid() || A.getAllocSizeArgs().second)
        return false;
      Sz = CB->getArgOperand(A.getAllocSizeArgs().first);
    }
    if (!linInt(Sz, 1, TS, KS))
      return false;
    auto Clean = [](Lin &T) {
      for (auto It = T.begin(); It != T.end();)
        It = It->second ? std::next(It) : T.erase(It);
    };
    Clean(TB);
    Clean(TL);
    Clean(TS);
    if (!TB.empty() || KB != 0 || TL != TS || KL != KS)
      return false;
    if (KS % int64_t(Esz))
      return false;
    for (auto &[V, Co] : TS)
      if (Co % int64_t(Esz))
        return false;
    pnote("pair = (allocation, allocation + size)");
    return true;
  }

  // A dominating condition at St: A != X (or A <u X) holds, possibly as the
  // capability-difference form cap.diff(A, B) != cap.diff(X, B).
  bool guardLess(Instruction *St, Value *A, Value *&X,
                 SmallVectorImpl<Value *> *All = nullptr) {
    FnInfer &FI = fi(*St->getFunction());
    for (BasicBlock *BB = St->getParent(); BB;) {
      auto *N = FI.DT.getNode(BB);
      if (!N || !N->getIDom())
        break;
      BasicBlock *D = N->getIDom()->getBlock();
      if (auto *Br = dyn_cast<CondBrInst>(D->getTerminator()))
        if (auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
            IC && Br->getSuccessor(0) != Br->getSuccessor(1)) {
          for (bool TrueSide : {true, false}) {
            BasicBlock *S = Br->getSuccessor(TrueSide ? 0 : 1);
            if (!FI.DT.dominates(BasicBlockEdge(D, S), St->getParent()))
              continue;
            ICmpInst::Predicate Pr =
                TrueSide ? IC->getPredicate() : IC->getInversePredicate();
            Value *L0 = IC->getOperand(0), *L1 = IC->getOperand(1);
            if (Pr == ICmpInst::ICMP_UGT || Pr == ICmpInst::ICMP_SGT) {
              std::swap(L0, L1);
              Pr = ICmpInst::getSwappedPredicate(Pr);
            }
            if (Pr != ICmpInst::ICMP_NE && Pr != ICmpInst::ICMP_ULT)
              continue;
            auto Diff = [](Value *V, Value *&P0, Value *&P1) {
              auto *II = dyn_cast<IntrinsicInst>(V);
              if (!II || II->getIntrinsicID() != Intrinsic::cheri_cap_diff)
                return false;
              P0 = II->getArgOperand(0);
              P1 = II->getArgOperand(1);
              return true;
            };
            Value *A0, *A1, *X0, *X1;
            if (Pr == ICmpInst::ICMP_NE && Diff(L0, A0, A1) && Diff(L1, X0, X1) &&
                A1 == X1) {
              if (A0 == A) { X = X0; if (!All) return true; All->push_back(X); }
              if (X0 == A) { X = A0; if (!All) return true; All->push_back(X); }
            }
            if (L0 == A && L1->getType()->isPointerTy()) { X = L1; if (!All) return true; All->push_back(X); }
            if (Pr == ICmpInst::ICMP_NE && L1 == A && L0->getType()->isPointerTy()) {
              X = L0;
              if (!All)
                return true;
              All->push_back(X);
            }
          }
        }
      BB = D;
    }
    return All && !All->empty();
  }

  // [LLM-generated] RC-66: a short printable name of a stored value (trace).
  static std::string valName(const Value *V) {
    std::string S;
    raw_string_ostream OS(S);
    V->printAsOperand(OS, false);
    return S.size() > 60 ? S.substr(0, 60) : S;
  }
  // ---- [LLM-generated] RC-66 step 5: end-store rules (-cheri-contract-inv)
  // I may write field B or L (or the cap field) of a T object of the class.
  bool mayClobber(const FCand &C, Instruction *I) {
    if (!I->mayWriteToMemory())
      return false;
    if (auto *II = dyn_cast<IntrinsicInst>(I))
      if (ignorableIntrinsic(II->getIntrinsicID()))
        return false;
    auto OtherCls = [&](Value *Ptr) {
      int Cl = P.cls(Ptr);
      return Cl >= 0 && P.find(Cl) != C.Cls;
    };
    if (auto *S2 = dyn_cast<StoreInst>(I)) {
      // any store into the class is a clobber (the rules also read cap)
      return !(OtherCls(S2->getPointerOperand()) || fsApart(C, S2));
    }
    if (auto *MI = dyn_cast<AnyMemIntrinsic>(I))
      return !OtherCls(MI->getRawDest()) &&
             !(isa<AnyMemSetInst>(MI) && fsApart(C, MI));
    if (auto *CB = dyn_cast<CallBase>(I))
      if (isAllocLike(CB) || getFreedOperand(CB, &tli(*CB->getFunction())))
        return false;
    return true;
  }
  // Nothing in St's block before St may clobber the fields.
  bool noClobberBefore(const FCand &C, Value *Root, StoreInst *St) {
    for (Instruction &I : *St->getParent()) {
      if (&I == St)
        return true;
      if (mayClobber(C, &I))
        return false;
    }
    return true;
  }
  // Nothing strictly between A and At may clobber the fields, on any path:
  // a backward walk from At that stops at A (A must dominate At).
  bool noClobberBetween(const FCand &C, Instruction *A, Instruction *At) {
    if (A->getFunction() != At->getFunction() ||
        !fi(*At->getFunction()).DT.dominates(A, At))
      return false;
    // (block, instruction to scan backwards from, exclusive; null = the end)
    SmallVector<std::pair<BasicBlock *, Instruction *>, 16> Work{
        {At->getParent(), At}};
    SmallPtrSet<BasicBlock *, 32> Seen;
    unsigned Steps = 0;
    while (!Work.empty()) {
      auto [BB, From] = Work.pop_back_val();
      Instruction *I = From ? From->getPrevNode() : BB->getTerminator();
      bool Hit = false;
      for (; I; I = I->getPrevNode()) {
        if (I == A) {
          Hit = true;
          break;
        }
        if (++Steps > 4096 || mayClobber(C, I))
          return false;
      }
      if (Hit)
        continue;
      for (BasicBlock *Pr : predecessors(BB))
        if (Seen.insert(Pr).second)
          Work.push_back({Pr, nullptr});
    }
    return true;
  }
  // V is the value field (Root, G) holds just before At: a load of it or a
  // store of V to it with nothing clobbering between, or a phi each of whose
  // incoming values is the field's value at the end of its block (a phi
  // seen again on a cycle is assumed: induction over the iterations, the
  // base case being the other incoming edges).
  bool curField(const FCand &C, Value *V, Value *Root, int64_t G,
                Instruction *At, SmallPtrSetImpl<PHINode *> &Seen,
                unsigned Depth = 0) {
    if (Depth > 6)
      return false;
    V = V->stripPointerCasts();
    if (auto *L = dyn_cast<LoadInst>(V)) {
      int64_t G2;
      if (L->isSimple() && stripRoot(L->getPointerOperand(), DL, G2) == Root &&
          G2 == G && noClobberBetween(C, L, At))
        return true;
    }
    if (auto *CV = dyn_cast<Constant>(V)) {
      // a constant: a store of it (or a zeroing memset when it is null)
      for (Instruction &I : instructions(*At->getFunction())) {
        int64_t G2;
        if (auto *S2 = dyn_cast<StoreInst>(&I)) {
          if (S2->isSimple() && S2->getValueOperand() == CV &&
              stripRoot(S2->getPointerOperand(), DL, G2) == Root && G2 == G &&
              accSize(S2) == 16 && noClobberBetween(C, S2, At))
            return true;
        } else if (auto *MS = dyn_cast<MemSetInst>(&I)) {
          auto *Len = dyn_cast<ConstantInt>(MS->getLength());
          auto *Val = dyn_cast<ConstantInt>(MS->getValue());
          if (CV->isNullValue() && Len && Val && Val->isZero() &&
              stripRoot(MS->getRawDest(), DL, G2) == Root && G2 <= G &&
              G + 16 <= G2 + int64_t(Len->getZExtValue()) &&
              noClobberBetween(C, MS, At))
            return true;
        }
      }
      return false;
    }
    for (User *U : V->users())
      if (auto *S2 = dyn_cast<StoreInst>(U)) {
        int64_t G2;
        if (S2->isSimple() && S2->getValueOperand() == V &&
            stripRoot(S2->getPointerOperand(), DL, G2) == Root && G2 == G &&
            accSize(S2) == 16 && noClobberBetween(C, S2, At))
          return true;
      }
    auto *PN = dyn_cast<PHINode>(V);
    if (!PN || PN->getFunction() != At->getFunction())
      return false;
    if (!Seen.insert(PN).second)
      return true;
    for (unsigned K = 0; K < PN->getNumIncomingValues(); ++K)
      if (!curField(C, PN->getIncomingValue(K), Root, G,
                    PN->getIncomingBlock(K)->getTerminator(), Seen, Depth + 1))
        return false;
    // and nothing clobbers from the phi's block start to At
    return noClobberBetween(C, PN, At);
  }
  // Load L reads field Fld (offset in T) of the T object at Root + Base.
  bool fieldLoadAt(Value *V, Value *Root, int64_t G, LoadInst *&L) {
    L = dyn_cast<LoadInst>(V->stripPointerCasts());
    int64_t G2;
    return L && L->isSimple() && stripRoot(L->getPointerOperand(), DL, G2) == Root &&
           G2 == G;
  }
  bool endIncomingOK(const FCand &C, StoreInst *St, Value *Root, int64_t Base,
                     Value *Vi, BasicBlock *Bi) {
    int64_t GL = Base + C.Lo;
    // the value must hold at the end of the incoming block (phi) or just
    // before St; St's own block prefix is checked by the caller
    Instruction *At = Bi ? Bi->getTerminator() : St;
    SmallPtrSet<PHINode *, 8> Seen;
    // (iii) the current end
    if (curField(C, Vi, Root, GL, At, Seen)) {
      pnote("end rewritten with its current value");
      return true;
    }
    // (i) current end + esz, guarded by end != cap (or end < cap) where cap
    // is the current value of a field F with (begin, F) an alive end item
    if (auto *G = dyn_cast<GEPOperator>(Vi->stripPointerCasts())) {
      APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
      Value *OE = G->getPointerOperand()->stripPointerCasts();
      Value *X0;
      SmallVector<Value *, 4> Xs;
      Seen.clear();
      if (G->accumulateConstantOffset(DL, Off) &&
          Off.getSExtValue() == int64_t(C.Esz) &&
          curField(C, OE, Root, GL, At, Seen) && guardLess(At, OE, X0, &Xs)) {
        for (Value *X : Xs)
        for (const FCand &Cap : FCands) {
          X = X->stripPointerCasts();
          if (Cap.Cls != C.Cls || Cap.T != C.T || !Cap.End || Cap.Bo != C.Bo ||
              Cap.Esz != C.Esz || Cap.Lo == C.Bo || Cap.Lo == C.Lo ||
              FDead.count(Cap))
            continue;
          SmallPtrSet<PHINode *, 8> Seen2;
          if (curField(C, X, Root, Base + Cap.Lo, At, Seen2)) {
            pnote("edge: end grown by esz below the cap field at offset " +
                  std::to_string(Cap.Lo));
            return true;
          }
        }
      }
    }
    // (ii) the slot an out-of-line helper wrote with the end it stored
    if (auto *Ld = dyn_cast<LoadInst>(Vi->stripPointerCasts()))
      if (slotEnd(C, Ld, Root, GL) && noClobberBetween(C, Ld, At)) {
        pnote("edge: end read back from the helper's slot");
        return true;
      }
    return false;
  }
  // Value last stored to closure Agg + Off before CB, walking back in CB's
  // block and unique predecessors; Agg a local alloca used only by stores
  // into it, GEPs of it, lifetime markers and calls (so no other pointer
  // reaches it). nullptr if unknown.
  Value *closureVal(CallBase *CB, AllocaInst *Agg, int64_t Off) {
    for (User *U : Agg->users()) {
      if (isa<GetElementPtrInst>(U)) {
        for (User *U2 : U->users())
          if (auto *S2 = dyn_cast<StoreInst>(U2); !S2 || S2->getValueOperand() == U)
            return nullptr;
        continue;
      }
      if (auto *S2 = dyn_cast<StoreInst>(U); S2 && S2->getPointerOperand() == Agg &&
                                             S2->getValueOperand() != Agg)
        continue;
      if (auto *II = dyn_cast<IntrinsicInst>(U);
          II && ignorableIntrinsic(II->getIntrinsicID()))
        continue;
      if (U == CB)
        continue;
      return nullptr;
    }
    Instruction *I = CB->getPrevNode();
    BasicBlock *BB = CB->getParent();
    for (unsigned Hops = 0; Hops < 4;) {
      for (; I; I = I->getPrevNode()) {
        if (auto *S2 = dyn_cast<StoreInst>(I)) {
          int64_t G2;
          if (stripRoot(S2->getPointerOperand(), DL, G2) == Agg) {
            uint64_t Sz = accSize(S2);
            if (G2 == Off && Sz == 16)
              return S2->getValueOperand();
            if (G2 + int64_t(Sz) <= Off || Off + 16 <= G2)
              continue;
            return nullptr;
          }
          continue; // Agg is reachable only through its own name
        }
        if (auto *CB2 = dyn_cast<CallBase>(I))
          if (llvm::is_contained(CB2->args(), Agg))
            return nullptr;
      }
      BB = BB->getUniquePredecessor();
      if (!BB)
        return nullptr;
      I = BB->getTerminator();
      ++Hops;
    }
    return nullptr;
  }
  // In helper G, a pointer a load of (argument K + Off) (or argument K
  // itself, Off = -1), read from a closure G never writes.
  static bool argSlot(Value *Ptr, unsigned &K, int64_t &Off, const DataLayout &DL) {
    Ptr = Ptr->stripPointerCasts();
    if (auto *A = dyn_cast<Argument>(Ptr)) {
      K = A->getArgNo();
      Off = -1;
      return true;
    }
    auto *L = dyn_cast<LoadInst>(Ptr);
    if (!L || !L->isSimple())
      return false;
    int64_t G;
    auto *A = dyn_cast<Argument>(stripRoot(L->getPointerOperand(), DL, G));
    if (!A)
      return false;
    K = A->getArgNo();
    Off = G;
    return true;
  }
  // (ii) Ld reads local slot A right after a call CB to a defined helper G
  // (single target, closed world) such that, in G: a store SE of a value W
  // to the end field (Root + GL in the caller) dominates a store SS of the
  // same W to A, SS dominates every return, nothing after SE writes memory
  // except SS and deallocations, and G never writes the closure it reads
  // the two pointers from. Then at the return the end field holds W and A
  // holds W; with no write between CB and Ld, Ld == the current end. Sound
  // without trusting G's other behaviour: G's own field stores are judged
  // by storeOK like every other writer of the class.
  bool slotEnd(const FCand &C, LoadInst *Ld, Value *Root, int64_t GL) {
    auto *A = dyn_cast<AllocaInst>(Ld->getPointerOperand()->stripPointerCasts());
    if (!A || !Ld->isSimple() || getUnderlyingObject(Root) == A)
      return false;
    CallBase *CB = nullptr;
    for (Instruction *I = Ld->getPrevNode(); I; I = I->getPrevNode()) {
      if ((CB = dyn_cast<CallBase>(I)) && !isa<IntrinsicInst>(I))
        break;
      CB = nullptr;
      if (auto *II = dyn_cast<IntrinsicInst>(I);
          II && ignorableIntrinsic(II->getIntrinsicID()))
        continue;
      if (I->mayWriteToMemory())
        return false;
    }
    if (!CB)
      return false;
    // the single defined callee (a direct call, or a resolved indirect one)
    Function *G = CB->getCalledFunction();
    if (!G) {
      auto TIt = Targets.find(CB);
      if (TIt == Targets.end() || TIt->second.size() != 1)
        return false;
      G = TIt->second[0];
    }
    if (xunseen(G) || G->isDeclaration())
      return false;
    // the caller-side pointer an argument slot stands for
    auto Caller = [&](unsigned K, int64_t Off) -> Value * {
      if (K >= CB->arg_size())
        return nullptr;
      Value *Ar = CB->getArgOperand(K);
      if (Off < 0)
        return Ar;
      auto *Agg = dyn_cast<AllocaInst>(Ar->stripPointerCasts());
      return Agg ? closureVal(CB, Agg, Off) : nullptr;
    };
    // G writes no closure (no store/call through its pointer arguments)
    for (Instruction &I : instructions(*G)) {
      if (auto *S2 = dyn_cast<StoreInst>(&I)) {
        int64_t G2;
        if (isa<Argument>(stripRoot(S2->getPointerOperand(), DL, G2)) &&
            !isa<LoadInst>(S2->getPointerOperand()->stripPointerCasts()))
          return false;
      } else if (isa<CallBase>(I) && !isa<IntrinsicInst>(I)) {
        for (Value *Op : cast<CallBase>(I).args())
          if (isa<Argument>(Op->stripPointerCasts()))
            return false;
      } else if (isa<AnyMemIntrinsic>(I))
        return false;
    }
    DominatorTree DT(*G);
    for (Instruction &I : instructions(*G)) {
      auto *SS = dyn_cast<StoreInst>(&I);
      if (!SS || !SS->isSimple())
        continue;
      unsigned KS;
      int64_t OS;
      if (!argSlot(SS->getPointerOperand(), KS, OS, DL) ||
          Caller(KS, OS) == nullptr ||
          Caller(KS, OS)->stripPointerCasts() != A)
        continue;
      Value *W = SS->getValueOperand();
      if (isa<Constant>(W))
        continue;
      for (User *U : W->users()) {
        auto *SE = dyn_cast<StoreInst>(U);
        if (!SE || SE == SS || SE->getValueOperand() != W || !DT.dominates(SE, SS))
          continue;
        int64_t GE;
        Value *RE = stripRoot(SE->getPointerOperand(), DL, GE);
        unsigned KE;
        int64_t OE2;
        if (!argSlot(RE, KE, OE2, DL))
          continue;
        Value *CR = Caller(KE, OE2);
        int64_t GC;
        if (!CR || stripRoot(CR, DL, GC) != Root || GC + GE != GL)
          continue;
        // SS dominates every return; after SE only SS / deallocations write
        bool Ok = true;
        for (BasicBlock &BB : *G)
          if (isa<ReturnInst>(BB.getTerminator()) && !DT.dominates(SS, BB.getTerminator()))
            Ok = false;
        SmallVector<Instruction *, 8> Work{SE->getNextNode()};
        SmallPtrSet<BasicBlock *, 16> Seen;
        while (Ok && !Work.empty()) {
          for (Instruction *J = Work.pop_back_val(); J && Ok; J = J->getNextNode()) {
            if (J != SS && J->mayWriteToMemory()) {
              auto *CJ = dyn_cast<CallBase>(J);
              auto *IJ = dyn_cast<IntrinsicInst>(J);
              // another field of the same object (bytes apart from the end
              // field; the slot is a different object, see above)
              auto *SJ = dyn_cast<StoreInst>(J);
              int64_t GJ;
              bool OtherField =
                  SJ && SJ->isSimple() &&
                  stripRoot(SJ->getPointerOperand(), DL, GJ) == RE &&
                  (GJ + int64_t(accSize(SJ)) <= GE || GE + 16 <= GJ);
              if (!(IJ && ignorableIntrinsic(IJ->getIntrinsicID())) &&
                  !(CJ && getFreedOperand(CJ, &tli(*G))) && !OtherField)
                Ok = false;
            }
            if (J->isTerminator()) {
              for (BasicBlock *Sx : successors(J))
                if (Seen.insert(Sx).second)
                  Work.push_back(&Sx->front());
              break;
            }
          }
        }
        if (Ok)
          return true;
      }
    }
    return false;
  }

  // A store to field Fld (B or L) of a T object in the class.
  std::string storeOK(const FCand &C, StoreInst *St, int64_t Fld) {
    Value *Root;
    int64_t G, Fd;
    if (!fieldAt(St, C.T, Root, G, Fd))
      return "store: field not identified";
    int64_t Base = G - Fld;
    bool IsB = Fld == C.Bo;
    int64_t Other = IsB ? C.Lo : C.Bo;
    // (a) the first store of a pair: the window closes on every path.
    SmallVector<StoreInst *, 4> Ps;
    std::string WWhy;
    if (windowOK(C, St, Root, Base, Fld, Other, Ps, WWhy)) {
      for (StoreInst *P2 : Ps) {
        Value *VB = IsB ? St->getValueOperand() : P2->getValueOperand();
        Value *VL = IsB ? P2->getValueOperand() : St->getValueOperand();
        if (!provePair(C, VB, VL, P2))
          return std::string("pair store: values not a proven pair") +
                 (ContractInv ? " (" + valName(VB) + ", " + valName(VL) + ")"
                              : "");
      }
      pnote("pair window closed on all " + std::to_string(Ps.size()) +
            " path(s)");
      return "";
    }
    // (b) the second store of a pair whose first store dominates it and whose
    // window closes here (that pair is judged with the first store).
    FnInfer &FI = fi(*St->getFunction());
    for (Instruction &I : instructions(*St->getFunction())) {
      auto *S0 = dyn_cast<StoreInst>(&I);
      if (!S0 || S0 == St || !FI.DT.dominates(S0, St))
        continue;
      Value *R0;
      int64_t G0, F0;
      if (!fieldAt(S0, C.T, R0, G0, F0) || R0 != Root || G0 - F0 != Base ||
          F0 != Other)
        continue;
      SmallVector<StoreInst *, 4> Ps0;
      std::string W0;
      if (windowOK(C, S0, Root, Base, Other, Fld, Ps0, W0) &&
          llvm::is_contained(Ps0, St)) {
        pnote("closes the torn window opened at " + locOf(S0));
        return "";
      }
    }
    // (c) one field alone, keeping the pair.
    Value *V = St->getValueOperand();
    int64_t GB = Base + C.Bo, GL = Base + C.Lo;
    if (IsB) {
      if (auto *L = dyn_cast<LoadInst>(V->stripPointerCasts()))
        if (L == oldValue(St, Root, GB)) {
          pnote("begin rewritten with its own value");
          return "";
        }
      return "begin stored alone (" + WWhy + ")";
    }
    if (!C.End) {
      if (auto *CI = dyn_cast<ConstantInt>(V); CI && CI->isZero()) {
        pnote("count cleared to 0");
        return "";
      }
      LoadInst *Old = oldValue(St, Root, GL);
      if (Old && V->getType() == Old->getType()) {
        const SCEV *VS = FI.SE.getSCEV(V), *OS = FI.SE.getSCEV(Old);
        if (FI.SE.isKnownPredicateAt(ICmpInst::ICMP_ULE, VS, OS, St)) {
          pnote("count lowered (<= old count)");
          return "";
        }
      }
      return "count stored alone (" + WWhy + ")";
    }
    LoadInst *OB = oldValue(St, Root, GB);
    if (OB && V->stripPointerCasts() == OB) {
      pnote("end reset to begin");
      return "";
    }
    LoadInst *OE = oldValue(St, Root, GL);
    if (OE && OB) {
      const SCEV *D = FI.SE.getMinusSCEV(FI.SE.getSCEV(V), FI.SE.getSCEV(OE));
      auto *DC = dyn_cast<SCEVConstant>(D);
      int64_t K = DC ? DC->getAPInt().getSExtValue() : 0;
      if (K == -int64_t(C.Esz)) {
        Value *X;
        if (guardLess(St, OB, X) && X == OE) {
          pnote("end lowered by esz after begin != end");
          return "";
        }
        // the old rule: a dominating end != begin
        if (guardLess(St, OE, X) && X == OB) {
          pnote("end lowered by esz after end != begin");
          return "";
        }
      }
      // growth by one element inside the capacity: end != cap (or end < cap)
      // with (begin, cap) itself a proven end pair of the class.
      if (K == int64_t(C.Esz)) {
        Value *X;
        if (guardLess(St, OE, X)) {
          auto *LX = dyn_cast<LoadInst>(X->stripPointerCasts());
          int64_t GX;
          if (LX && stripRoot(LX->getPointerOperand(), DL, GX) == Root &&
              LX == oldValue(St, Root, GX)) {
            FCand Cap = C;
            Cap.Lo = GX - Base;
            if (Cap.Lo != C.Bo && Cap.Lo != C.Lo && FCands.count(Cap) &&
                !FDead.count(Cap)) {
              pnote("end grown by esz below the capacity field (begin, cap) "
                    "fact at offset " + std::to_string(Cap.Lo));
              return "";
            }
          }
        }
      }
    }
    // [LLM-generated] RC-66 step 5 (-cheri-contract-inv): an end stored
    // alone whose value is, on every incoming edge of a phi (or alone), one
    // of: (i) the old end + esz under end != cap (push_back fast path), (ii)
    // the current end read back through a local slot an out-of-line helper
    // wrote together with the end (push_back slow path), (iii) the current
    // end itself. See endIncomingOK.
    if (ContractInv && C.End) {
      SmallVector<std::pair<Value *, BasicBlock *>, 4> Ins;
      auto *PN = dyn_cast<PHINode>(V->stripPointerCasts());
      if (PN && PN->getParent() != St->getParent())
        PN = nullptr;
      if (PN) {
        for (unsigned K = 0; K < PN->getNumIncomingValues(); ++K)
          Ins.push_back({PN->getIncomingValue(K), PN->getIncomingBlock(K)});
      } else
        Ins.push_back({V, nullptr});
      // (with a phi: nothing in St's block before St may clobber; alone, the
      // per-value checks run up to St itself)
      bool All = !Ins.empty() && (!PN || noClobberBefore(C, Root, St));
      for (auto &[Vi, Bi] : Ins)
        if (All && !endIncomingOK(C, St, Root, Base, Vi, Bi))
          All = false;
      if (All) {
        pnote("end stored as old end + esz below cap / current end on every edge");
        return "";
      }
    }
    // [LLM-generated] RC-55: end = a proven end of the current begin.
    if (Value *CurB = curValue(C, St, Root, GB))
      if (provePair(C, CurB, V, St)) {
        pnote("end stored as a proven end of the current begin");
        return "";
      }
    return "end stored alone (" + WWhy + ")";
  }

  // A T object at offset Off of Ptr's root: some T-field access in the
  // function uses the same root with matching offsets, or the root+Off is
  // passed to a (resolved) callee parameter that is such a T root there.
  bool tRootAt(Value *Ptr, const MDNode *T, Value *&Root, int64_t &Off) {
    APInt O(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
    Root = Ptr->stripAndAccumulateConstantOffsets(DL, O, false);
    Off = O.getSExtValue();
    Instruction *Ctx = dyn_cast<Instruction>(Ptr);
    Function *F = Ctx ? Ctx->getFunction()
                      : (isa<Argument>(Root) ? cast<Argument>(Root)->getParent()
                                             : nullptr);
    if (!F)
      return false;
    return tRootIn(F, Root, Off, T, 0);
  }
  bool tRootIn(Function *F, Value *Root, int64_t Off, const MDNode *T,
               unsigned Depth) {
    FnInfer &FI = fi(*F);
    for (Instruction &I : instructions(*F)) {
      FnInfer::FieldRef R;
      if ((isa<LoadInst>(I) || isa<StoreInst>(I)) && FI.fieldOf(&I, R) &&
          R.Root == Root && R.T == T && R.GOff - R.Off == Off)
        return true;
    }
    if (Depth >= 3)
      return false;
    for (Instruction &I : instructions(*F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      auto It = Targets.find(CB);
      if (It == Targets.end())
        continue;
      for (unsigned K = 0; K < CB->arg_size(); ++K) {
        Value *A = CB->getArgOperand(K);
        if (!A->getType()->isPointerTy())
          continue;
        APInt O(DL.getIndexTypeSizeInBits(A->getType()), 0);
        if (A->stripAndAccumulateConstantOffsets(DL, O, false) != Root ||
            O.getSExtValue() != Off)
          continue;
        for (Function *G : It->second)
          if (K < G->arg_size() && tRootIn(G, G->getArg(K), 0, T, Depth + 1))
            return true;
      }
    }
    return false;
  }
  // memcpy into the class: a copy of one whole T object from a T object of
  // a class with the same fact, touching no other T object's fields.
  std::string copyOK(const FCand &C, AnyMemTransferInst *MT) {
    auto *Len = dyn_cast<ConstantInt>(MT->getLength());
    if (!Len)
      return "memcpy of unknown length";
    uint64_t N = Len->getZExtValue();
    if (N < C.Need)
      return "partial memcpy (does not cover both fields)";
    // The T object extends at least to Need and its size is a multiple of
    // the capability alignment (the begin field holds a capability), so a
    // copy up to alignTo(Need, capability alignment) stays inside it.
    uint64_t CapAl = M.getDataLayout()
                         .getPointerABIAlignment(
                             MT->getRawDest()->getType()->getPointerAddressSpace())
                         .value();
    if (N > std::max<uint64_t>(C.Need + uint64_t(std::min(C.Bo, C.Lo)),
                               alignTo(C.Need, CapAl)))
      return "memcpy wider than one object";
    Value *RD, *RS;
    int64_t OD, OS;
    if (!tRootAt(MT->getRawDest(), C.T, RD, OD) ||
        !tRootAt(MT->getRawSource(), C.T, RS, OS))
      return "memcpy not between two T objects";
    int Sc = P.cls(MT->getRawSource());
    if (Sc < 0)
      return "memcpy source unknown";
    FCand Src = C;
    Src.Cls = P.find(Sc);
    if (!FCands.count(Src) || FDead.count(Src))
      return "memcpy from a class without the fact";
    pnote("whole-object copy from a class with the fact");
    return "";
  }

  // Globals in the class read as T: initializer must give a null/zero pair.
  std::string initOK(const FCand &C) {
    for (LoadInst *L : FieldLoads) {
      const MDNode *T, *Acc;
      int64_t Off;
      fieldTag(L, T, Off, Acc);
      if (T != C.T || (Off != C.Bo && Off != C.Lo))
        continue;
      int Cl = P.cls(L->getPointerOperand());
      if (Cl < 0 || P.find(Cl) != C.Cls)
        continue;
      APInt O(DL.getIndexTypeSizeInBits(L->getPointerOperandType()), 0);
      Value *Rt = L->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, O, false);
      auto *GV = dyn_cast<GlobalVariable>(getUnderlyingObject(Rt));
      if (!GV || !GV->hasInitializer() || GV->getInitializer()->isNullValue())
        continue;
      if (GV != Rt || !GV->hasDefinitiveInitializer())
        return "initialized global";
      int64_t Start = O.getSExtValue() - Off;
      Constant *Init = GV->getInitializer();
      for (int64_t F : {C.Bo, C.Lo}) {
        if (Start + F < 0)
          return "initialized global";
        Type *Ty = nullptr;
        for (LoadInst *L2 : FieldLoads) {
          const MDNode *T2, *A2;
          int64_t O2;
          fieldTag(L2, T2, O2, A2);
          if (T2 == C.T && O2 == F) {
            Ty = L2->getType();
            break;
          }
        }
        Constant *V = Ty ? ConstantFoldLoadFromConst(Init, Ty,
                                                     APInt(64, Start + F), DL)
                         : nullptr;
        if (!V || !V->isNullValue())
          return "initialized global";
      }
    }
    return "";
  }

  // Writes that may touch the class (from reachable functions).
  DenseMap<unsigned, std::vector<const WRec *>> ByCls;
  std::vector<const WRec *> ExtAnyRecs;
  void indexWrites() {
    for (auto &[F, Ws] : LocalW) {
      if (!Reach.count(F))
        continue;
      for (const WRec &W : Ws) {
        if (W.K == W_ExtAny)
          ExtAnyRecs.push_back(&W);
        else if (W.Cls >= 0)
          ByCls[P.find(W.Cls)].push_back(&W);
      }
    }
    // [LLM-generated] RC-66: module order (functions, then instructions), so
    // the first blocker reported for a candidate does not depend on pointer
    // values (LocalW is keyed by Function *).
    DenseMap<const Instruction *, unsigned> Ord;
    unsigned N = 0;
    for (Function &F : M)
      for (Instruction &I : instructions(F))
        Ord[&I] = N++;
    auto ByOrd = [&](const WRec *A, const WRec *B) {
      return Ord.lookup(A->I) < Ord.lookup(B->I);
    };
    for (auto &[Cl, Ws] : ByCls)
      llvm::stable_sort(Ws, ByOrd);
    llvm::stable_sort(ExtAnyRecs, ByOrd);
  }
  // [LLM-generated] RC-66 (-cheri-contract-inv): field-sensitive points-to
  // separation of a write from the fields of the class's T objects, for
  // writes TBAA does not separate (scalar "any pointer" tags, untagged).
  // The T objects of the class are located by the points-to sets of its
  // T-tagged field loads and identified field stores (object, start); the
  // write is apart when every location it may touch is a named,
  // non-escaped object at a known offset and its bytes miss both field
  // ranges of every T start in that object. Anything unknown (empty set,
  // the unknown object, an unknown offset on either side) keeps the write
  // a blocker, so unions and punning are judged by bytes, not types.
  std::map<std::pair<unsigned, const MDNode *>,
           std::optional<std::vector<std::pair<unsigned, int64_t>>>>
      TStarts;
  // [LLM-generated] RC-66 step 8: why tStarts failed (trace): reason, access
  std::map<std::pair<unsigned, const MDNode *>,
           std::pair<const char *, Instruction *>>
      TStartsWhy;
  const std::optional<std::vector<std::pair<unsigned, int64_t>>> &
  tStarts(unsigned Cls, const MDNode *T) {
    auto Key = std::make_pair(Cls, T);
    auto It = TStarts.find(Key);
    if (It != TStarts.end())
      return It->second;
    std::vector<std::pair<unsigned, int64_t>> R;
    bool Ok = true;
    auto Add = [&](Instruction *I, int64_t Fld) {
      FSet S = fget(getLoadStorePointerOperand(I));
      if (S.empty()) {
        Ok = false;
        TStartsWhy[Key] = {"no location", I};
        return;
      }
      for (FLoc L : S) {
        MLoc C = mcanon(L);
        if (!C.O || C.Esc || C.K == UnkOffM) {
          Ok = false;
          TStartsWhy[Key] = {!C.O    ? "unknown object"
                             : C.Esc ? "escaped object"
                                     : "unknown offset",
                             I};
          return;
        }
        R.push_back({C.O, C.K - Fld});
      }
    };
    for (LoadInst *L : FieldLoads) {
      const MDNode *T2, *Acc;
      int64_t Off;
      fieldTag(L, T2, Off, Acc);
      int Cl = P.cls(L->getPointerOperand());
      if (T2 != T || Cl < 0 || P.find(Cl) != Cls)
        continue;
      Add(L, Off);
      if (!Ok)
        break;
    }
    for (const WRec *W : ByCls[Cls]) {
      Value *Rt;
      int64_t G, Fld;
      if (!Ok || W->K != W_Store || !fieldAt(W->I, T, Rt, G, Fld))
        continue;
      Add(W->I, Fld);
    }
    if (Ok) {
      llvm::sort(R);
      R.erase(std::unique(R.begin(), R.end()), R.end());
    }
    return TStarts[Key] = Ok ? std::optional(R) : std::nullopt;
  }
  bool fsApart(const FCand &C, Instruction *I) {
    if (!ContractInv || !ContractDevirt)
      return false;
    Value *Ptr;
    uint64_t Sz;
    if (auto *MS = dyn_cast<AnyMemSetInst>(I)) {
      auto *Len = dyn_cast<ConstantInt>(MS->getLength());
      Ptr = MS->getRawDest();
      // [LLM-generated] RC-66 step 7: a run-time length may cover the rest
      // of every object it starts in: apart only from other objects
      Sz = Len && Len->getValue().getActiveBits() <= 40 ? Len->getZExtValue()
                                                        : (uint64_t(1) << 40);
    } else if (isa<StoreInst>(I) || isa<LoadInst>(I)) {
      Ptr = getLoadStorePointerOperand(I);
      Sz = accSize(I);
    } else
      return false;
    const auto &Ts = tStarts(C.Cls, C.T);
    if (!Ts || Ts->empty())
      return false;
    FSet S = fget(Ptr);
    if (S.empty())
      return false;
    for (FLoc L : S) {
      MLoc W = mcanon(L);
      if (!W.O || W.Esc || W.K == UnkOffM)
        return false;
      for (auto &[O, B] : *Ts) {
        if (O != W.O)
          continue;
        for (int64_t F : {C.Bo, C.Lo})
          if (std::max(W.K, B + F) < std::min<int64_t>(W.K + Sz, B + F + 16))
            return false;
      }
    }
    return true;
  }
  struct Pres {
    unsigned FieldStores = 0, TbaaApart = 0, Small = 0, Copies = 0;
    std::set<std::string> Writers;
  };
  // Hypothesis-independent part; FieldSt / Copies get the stores and copies
  // whose verdict depends on other facts.
  std::string classBlock(const FCand &C, Pres *Pr) {
    if (P.isU(C.Cls)) {
      // [LLM-generated] RC-66 step 6 (-cheri-contract-inv): the class is
      // unified with the unknown class, but the field-sensitive points-to
      // places every T field access of the class (loads and tagged stores)
      // in named objects that it does not consider escaped (no unknown code
      // can reach them): outside code cannot write them. The class's own
      // writers (all of the unknown class's visible writes) are still checked
      // below.
      bool Priv = false;
      if (OutsideWrites && ContractInv && ContractDevirt) {
        const auto &Ts = tStarts(C.Cls, C.T);
        Priv = Ts && !Ts->empty();
      }
      if (OutsideWrites && !Priv)
        return std::string("escaped: reachable by outside code, which may "
                           "write it (first outside call: ") +
               (FirstOutside ? locOf(FirstOutside) : "exported entry") + ")" +
               (ContractInv ? "; cause: " + escWhy(C) + fsWhy(C) : std::string());
    }
    for (const WRec *W : ByCls[C.Cls]) {
      if (Pr)
        Pr->Writers.insert(std::string(W->I->getFunction()->getName()));
      switch (W->K) {
      case W_Store:
      case W_Atomic: {
        bool Hits = false;
        Value *Rt;
        int64_t G, Fld;
        if (W->K == W_Store && fieldAt(W->I, C.T, Rt, G, Fld)) {
          Hits = Fld == C.Bo || Fld == C.Lo;
          if (!Hits && !overlapsFields(C, Fld, accSize(W->I))) {
            if (Pr)
              ++Pr->TbaaApart; // other bytes of a known T object
            continue;
          }
          if (!Hits)
            return "store overlapping a field: " + locOf(W->I);
        }
        if (Hits) {
          if (W->K == W_Atomic)
            return "atomic write to a field: " + locOf(W->I);
          if (Pr)
            ++Pr->FieldStores;
          continue; // judged by storeOK
        }
        if (tbaaApart(W->I, C.T, C.AccB, C.Bo) &&
            tbaaApart(W->I, C.T, C.AccL, C.Lo)) {
          if (Pr)
            ++Pr->TbaaApart;
          continue;
        }
        if (tooSmall(getLoadStorePointerOperand(W->I) ? getLoadStorePointerOperand(W->I)
                                                      : W->I->getOperand(0),
                     C.Need)) {
          if (Pr)
            ++Pr->Small;
          continue;
        }
        if (fsApart(C, W->I)) {
          if (Pr)
            ++Pr->TbaaApart; // separated by field-sensitive points-to
          continue;
        }
        return std::string(W->I->getMetadata(LLVMContext::MD_tbaa)
                               ? "store that may alias a field (TBAA does not separate): "
                               : "untagged store into the class: ") +
               locOf(W->I);
      }
      case W_MemSet:
        if (tooSmall(cast<AnyMemSetInst>(W->I)->getRawDest(), C.Need)) {
          if (Pr)
            ++Pr->Small;
          continue;
        }
        if (fsApart(C, W->I)) {
          if (Pr)
            ++Pr->TbaaApart;
          continue;
        }
        return "memset into the class: " + locOf(W->I);
      case W_MemCpy:
        if (tooSmall(cast<AnyMemTransferInst>(W->I)->getRawDest(), C.Need)) {
          if (Pr)
            ++Pr->Small;
          continue;
        }
        if (Pr)
          ++Pr->Copies;
        continue; // judged by copyOK
      case W_ExtArg:
        return "external call writes its argument memory: " + locOf(W->I);
      case W_ExtAny:
        break;
      }
    }
    return initOK(C);
  }
  std::string classCheck(const FCand &C) {
    for (const WRec *W : ByCls[C.Cls]) {
      if (W->K == W_MemCpy) {
        auto *MT = cast<AnyMemTransferInst>(W->I);
        if (tooSmall(MT->getRawDest(), C.Need))
          continue;
        std::string Why = copyOK(C, MT);
        if (!Why.empty())
          return Why + ": " + locOf(W->I);
        continue;
      }
      if (W->K != W_Store)
        continue;
      auto *St = cast<StoreInst>(W->I);
      Value *Rt;
      int64_t G, F;
      if (!fieldAt(St, C.T, Rt, G, F) || (F != C.Bo && F != C.Lo))
        continue;
      std::string Why = storeOK(C, St, F);
      if (!Why.empty())
        return Why + ": " + locOf(St);
    }
    return "";
  }

  void sync() {
    Hyp.LFact.clear();
    std::map<std::tuple<unsigned, const MDNode *, int64_t>,
             SmallVector<const FCand *, 4>>
        Alive;
    for (const FCand &C : FCands)
      if (!FDead.count(C))
        Alive[{C.Cls, C.T, C.Bo}].push_back(&C);
    if (Alive.empty())
      return;
    for (LoadInst *L : FieldLoads) {
      const MDNode *T, *Acc;
      int64_t Off;
      fieldTag(L, T, Off, Acc);
      int Cl = P.cls(L->getPointerOperand());
      if (Cl < 0)
        continue;
      auto It = Alive.find({P.find(Cl), T, Off});
      if (It == Alive.end())
        continue;
      for (const FCand *C : It->second)
        Hyp.LFact.insert({L, C->End, C->T, C->Bo, C->Lo, C->Esz});
    }
  }

  std::function<bool(Instruction *, LoadInst *)> Oracle;
  std::function<bool(Instruction *, const Value *, uint64_t)> ModOracle;
  // ==== [LLM-generated] Round 12: demand-driven pair proofs ==================
  // A (begin, len|end) pair read by two loads is proven consistent AT THAT READ
  // by walking the reaching writes backward: MemorySSA def chains with an own
  // alias oracle (no AA walker, so no noalias/restrict assumptions), callees
  // entered at their exits with the call as context (post-condition), callers
  // entered at the call site (context popped, or every caller when none).
  using CStack = std::vector<CallBase *>;
  static constexpr int64_t UnkOff = INT64_MIN;
  struct DObj {
    const Value *Site;
    int64_t Off;
    bool operator<(const DObj &O) const {
      return std::tie(Site, Off) < std::tie(O.Site, O.Off);
    }
    bool operator==(const DObj &O) const { return Site == O.Site && Off == O.Off; }
  };
  using DObjs = std::vector<DObj>;
  DenseSet<const Function *> RecFns;
  bool uniqueSite(const Value *S) {
    if (isa<GlobalVariable>(S))
      return true;
    if (auto *AI = dyn_cast<AllocaInst>(S))
      return AI->isStaticAlloca() && !RecFns.count(AI->getFunction());
    return false;
  }

  // ---- memory accesses without the AA-optimised use chains -----------------
  MemoryAccess *blockExitAccess(BasicBlock *BB) {
    MemorySSA &MS = fi(*BB->getParent()).mssa();
    if (auto *L = MS.getBlockDefs(BB))
      return const_cast<MemoryAccess *>(&*L->rbegin());
    return blockEntryAccess(BB);
  }
  MemoryAccess *blockEntryAccess(BasicBlock *BB) {
    FnInfer &FI = fi(*BB->getParent());
    MemorySSA &MS = FI.mssa();
    if (MemoryPhi *Ph = MS.getMemoryAccess(BB))
      return Ph;
    DomTreeNode *N = FI.DT.getNode(BB);
    if (!N || !N->getIDom())
      return MS.getLiveOnEntryDef();
    return blockExitAccess(N->getIDom()->getBlock());
  }
  MemoryAccess *accessBefore(Instruction *I) {
    MemorySSA &MS = fi(*I->getFunction()).mssa();
    for (Instruction *J = I->getPrevNode(); J; J = J->getPrevNode())
      if (auto *MA = MS.getMemoryAccess(J))
        if (isa<MemoryDef>(MA))
          return MA;
    return blockEntryAccess(I->getParent());
  }

  // ---- context-sensitive, field-sensitive pointer resolution ---------------
  std::map<std::pair<const Value *, CStack>, std::optional<DObjs>> RCache;
  std::set<std::pair<const Value *, CStack>> RInProg;
  unsigned RCycles = 0;
  // failures caused by a search limit (depth, nesting, step budget, a cycle)
  // rather than by the program: never cached, so the outcome of one query
  // does not depend on which queries ran before it
  unsigned DIncomplete = 0;
  bool resolvePtr(Value *V, const CStack &St, unsigned D, DObjs &Out) {
    if (!V->getType()->isPointerTy())
      return false;
    if (D > 12)
      return ++DIncomplete, false;
    APInt O(DL.getIndexTypeSizeInBits(V->getType()), 0);
    Value *B = V->stripAndAccumulateConstantOffsets(DL, O, true);
    int64_t Off = O.getSExtValue();
    auto Key = std::make_pair((const Value *)B, St);
    auto Fin = [&](const DObjs &Xs) {
      for (DObj X : Xs)
        Out.push_back({X.Site, X.Off == UnkOff ? UnkOff : X.Off + Off});
      return true;
    };
    auto It = RCache.find(Key);
    if (It != RCache.end())
      return It->second ? Fin(*It->second) : false;
    if (!RInProg.insert(Key).second) {
      ++RCycles;
      return true; // a cycle adds nothing new (results below are partial)
    }
    unsigned Cyc0 = RCycles, Inc0 = DIncomplete;
    DObjs R;
    bool Ok = true;
    auto Sub = [&](Value *W, const CStack &S2, bool Unk) {
      DObjs X;
      if (!resolvePtr(W, S2, D + 1, X))
        return Ok = false;
      for (DObj Y : X)
        R.push_back({Y.Site, Unk ? UnkOff : Y.Off});
      return true;
    };
    if (isa<ConstantPointerNull>(B) || isa<UndefValue>(B) || isa<Function>(B))
      ;
    else if (isa<GlobalVariable>(B) || isa<AllocaInst>(B))
      R.push_back({B, 0});
    else if (auto *CE = dyn_cast<ConstantExpr>(B)) {
      if (!(CE->getOpcode() == Instruction::IntToPtr && isa<ConstantInt>(CE->getOperand(0))))
        Ok = false; // CHERI: an integer constant carries no authority
    } else if (auto *G = dyn_cast<GEPOperator>(B))
      Sub(G->getPointerOperand(), St, true);
    else if (auto *CB = dyn_cast<CallBase>(B)) {
      auto TIt = Targets.find(CB);
      if (isAllocLike(CB))
        R.push_back({CB, 0});
      else if (TIt != Targets.end() && !CallsOutside.count(CB)) {
        CStack S2 = St;
        S2.push_back(CB);
        for (Function *T : TIt->second)
          for (Instruction &I : instructions(*T))
            if (auto *Ret = dyn_cast<ReturnInst>(&I))
              if (Ret->getReturnValue() && !Sub(Ret->getReturnValue(), S2, false))
                break;
      } else
        Ok = false;
    } else if (auto *PN = dyn_cast<PHINode>(B)) {
      for (Value *In : PN->incoming_values())
        if (!Sub(In, St, false))
          break;
    } else if (auto *SI = dyn_cast<SelectInst>(B)) {
      Sub(SI->getTrueValue(), St, false) && Sub(SI->getFalseValue(), St, false);
    } else if (auto *A = dyn_cast<Argument>(B)) {
      Function *F = A->getParent();
      if (!St.empty()) {
        CallBase *CB = St.back();
        CStack S2(St.begin(), St.end() - 1);
        if (A->getArgNo() < CB->arg_size())
          Sub(CB->getArgOperand(A->getArgNo()), S2, false);
        else
          Ok = false;
      } else if (Roots.count(F))
        Ok = false;
      else
        for (CallBase *CB : CallersOf[F])
          if (A->getArgNo() >= CB->arg_size() || !Sub(CB->getArgOperand(A->getArgNo()), {}, false))
            break;
    } else if (auto *L = dyn_cast<LoadInst>(B)) {
      std::vector<std::pair<Value *, CStack>> Vs;
      if (!loadValues(L, St, D + 1, Vs))
        Ok = false;
      else
        for (auto &[W, S2] : Vs)
          if (!Sub(W, S2, false))
            break;
    } else
      Ok = false;
    RInProg.erase(Key);
    bool Partial = RCycles != Cyc0 && !RInProg.empty();
    if (!Ok) {
      if (!Partial && DIncomplete == Inc0)
        RCache[Key] = std::nullopt;
      return false;
    }
    llvm::sort(R);
    R.erase(std::unique(R.begin(), R.end()), R.end());
    if (R.size() > 32) // too imprecise to help; keep it bounded
      for (DObj &Y : R)
        Y.Off = UnkOff;
    llvm::sort(R);
    R.erase(std::unique(R.begin(), R.end()), R.end());
    if (!Partial)
      RCache[Key] = R;
    return Fin(R);
  }

  // ---- the walk state -------------------------------------------------------
  struct Frame {
    Function *F;
    CStack St;    // calls that entered F (context); empty: any caller
    Value *Root;  // F-local SSA pointer to the object's base, or null
  };
  struct Fld {
    int64_t Off; // from the object base
    uint64_t Size;
    MDNode *Tag;
  };
  struct WObj {
    DObjs X;      // possible object bases (site, offset)
    bool XKnown;
  };
  enum AK { AK_No, AK_Must, AK_May };
  std::string DWhy;  // first blocker of the current query
  std::vector<std::string> *DLog = nullptr; // proof steps (trace)
  unsigned DSteps = 0;
  std::map<std::string, unsigned> DNoAlias; // reasons used (trace/stats)
  void dlog(const std::string &S) {
    if (DLog && DLog->size() < 24)
      DLog->push_back(S);
  }
  bool dfail(const std::string &S) {
    if (DWhy.empty())
      DWhy = S;
    return false;
  }
  static AK overlap(int64_t A, uint64_t SA, int64_t B, uint64_t SB) {
    if (A == B && SA == SB)
      return AK_Must;
    if (A + (int64_t)SA <= B || B + (int64_t)SB <= A)
      return AK_No;
    return AK_May;
  }
  bool tbaaNo(Instruction *I, const Fld &Fl) {
    if (!ContractTBAA || !Fl.Tag || !I->getMetadata(LLVMContext::MD_tbaa))
      return false;
    AAMDNodes A, B;
    A.TBAA = I->getMetadata(LLVMContext::MD_tbaa);
    B.TBAA = Fl.Tag;
    Value *Ptr = getLoadStorePointerOperand(I);
    if (!Ptr)
      return false;
    MemoryLocation LA(Ptr, LocationSize::beforeOrAfterPointer(), A);
    MemoryLocation LB(Ptr, LocationSize::beforeOrAfterPointer(), B);
    SimpleAAQueryInfo AAQI(*TBAAWrap);
    return TBAA->alias(LA, LB, AAQI, nullptr) == AliasResult::NoAlias;
  }
  int objCls(const WObj &O, const Frame &Fr) {
    if (Fr.Root)
      return P.cls(Fr.Root);
    for (DObj X : O.X)
      if (int C = P.cls(const_cast<Value *>(X.Site)); C >= 0)
        return C;
    return -1;
  }
  // Can the access through Q (size QSz) in frame Fr touch field Fl?
  AK classify(Instruction *I, Value *Q, uint64_t QSz, const Frame &Fr,
              const WObj &O, const Fld &Fl,
              const std::vector<Frame> *Fs = nullptr) {
    APInt AO(DL.getIndexTypeSizeInBits(Q->getType()), 0);
    Value *QB = Q->stripAndAccumulateConstantOffsets(DL, AO, true);
    int64_t QO = AO.getSExtValue();
    if (Fr.Root && QB == Fr.Root) {
      AK K = overlap(QO, QSz, Fl.Off, Fl.Size);
      if (K == AK_No)
        ++DNoAlias["field-offsets"];
      return K;
    }
    DObjs QX;
    if (resolvePtr(QB, Fr.St, 0, QX) && O.XKnown) {
      bool Hit = false, Exact = false;
      for (DObj Y : QX)
        for (DObj X : O.X) {
          if (Y.Site != X.Site)
            continue;
          if (Y.Off == UnkOff || X.Off == UnkOff) {
            Hit = true;
            continue;
          }
          AK K = overlap(Y.Off + QO, QSz, X.Off + Fl.Off, Fl.Size);
          if (K != AK_No)
            Hit = true;
          if (K == AK_Must)
            Exact = true;
        }
      if (!Hit) {
        ++DNoAlias["distinct-objects"];
        return AK_No;
      }
      if (Exact && QX.size() == 1 && O.X.size() == 1 && uniqueSite(O.X[0].Site))
        return AK_Must;
    } else {
      int QC = P.cls(QB), OC = objCls(O, Fr);
      if (QC >= 0 && OC >= 0 && P.find(QC) != P.find(OC)) {
        ++DNoAlias["points-to-class"];
        return AK_No;
      }
    }
    if (modRefOn() && I && modNo(I, Q, QSz, Fr, O, Fl, Fs))
      return AK_No;
    if (I && tbaaNo(I, Fl)) {
      ++DNoAlias["tbaa"];
      return AK_No;
    }
    return AK_May;
  }
  // [LLM-generated] RC-42 mod/ref: field Fl of the walked object as points-to
  // locations (false: unknown)
  // An entered callee that was not passed the object has no root of its
  // own; the nearest caller frame's root names the same object, and the
  // points-to sets are context-insensitive, so its locations hold here too.
  bool fieldLocs(const Frame &Fr, const WObj &O, const Fld &Fl,
                 SmallVectorImpl<MLoc> &T, const std::vector<Frame> *Fs = nullptr) {
    if (Fr.Root)
      return mlocs(Fr.Root, Fl.Off, T);
    if (Fs && !Fs->empty() && &Fs->back() == &Fr)
      for (unsigned K = Fs->size() - 1; K-- > 0;)
        if ((*Fs)[K].Root)
          return mlocs((*Fs)[K].Root, Fl.Off, T);
    if (!O.XKnown || O.X.empty())
      return false;
    for (DObj X : O.X) {
      unsigned N = T.size();
      if (!mlocs(X.Site, X.Off == UnkOff ? 0 : X.Off + Fl.Off, T))
        return false;
      if (X.Off == UnkOff)
        for (unsigned K = N; K < T.size(); ++K)
          T[K].K = UnkOffM;
    }
    return true;
  }
  // The write I through Q (size QSz) leaves field Fl alone: LLVM alias
  // analysis in one activation (Q and the object's base in the same
  // function), else the points-to sets of the write and the field.
  bool modNo(Instruction *I, Value *Q, uint64_t QSz, const Frame &Fr,
             const WObj &O, const Fld &Fl, const std::vector<Frame> *Fs) {
    // (a call reaches more than its pointer argument: points-to only; a
    // noalias argument promises nothing about memory F does not access
    // through it, and the field may be read only after F returns)
    auto NoAliasArg = [](const Value *V) {
      SmallVector<const Value *, 4> Us;
      getUnderlyingObjects(V, Us);
      return any_of(Us, [](const Value *U) {
        auto *A = dyn_cast<Argument>(U);
        return A && A->hasNoAliasAttr();
      });
    };
    if (Fr.Root && I->getFunction() == Fr.F && Q && Q->getType()->isPointerTy() &&
        (!isa<CallBase>(I) || isa<AnyMemIntrinsic>(I)) && !NoAliasArg(Q) &&
        !NoAliasArg(Fr.Root)) {
      MemoryLocation LQ(Q, QSz && QSz < (1ull << 40) ? LocationSize::precise(QSz)
                                                     : LocationSize::beforeOrAfterPointer());
      MemoryLocation LB = MemoryLocation::getBeforeOrAfter(Fr.Root);
      if (fi(*Fr.F).AA.alias(LQ, LB) == AliasResult::NoAlias) {
        ++DNoAlias["llvm-aa"];
        return true;
      }
    }
    if (!ContractDevirt)
      return false;
    SmallVector<MLoc, 4> T;
    if (!fieldLocs(Fr, O, Fl, T, Fs))
      return false;
    if (mayModObj(I, T, Fl.Size))
      return false;
    ++DNoAlias["fs-modref"];
    return true;
  }
  // trace detail: why the points-to sets did not separate the write
  std::string modWhy(const Frame &Fr, const WObj &O, const Fld &Fl,
                     const std::vector<Frame> &Fs) {
    if (!modRefOn())
      return "";
    SmallVector<MLoc, 4> T;
    if (!fieldLocs(Fr, O, Fl, T, &Fs))
      return !Fr.Root && (!O.XKnown || O.X.empty())
                 ? " [modref: object unknown]"
                 : " [modref: object without points-to]";
    if (any_of(T, [](MLoc L) { return L.O == 0; }))
      return " [modref: field in an unknown escaped object]";
    if (any_of(T, [](MLoc L) { return L.Esc; }))
      return " [modref: field escaped]";
    return " [modref: overlapping points-to]";
  }
  bool objEscaped(const WObj &O, const Frame &Fr) {
    if (ContractDevirt) {
      if (O.XKnown && !O.X.empty())
        return any_of(O.X, [&](DObj X) { return fescapedSite(X.Site); });
      return !Fr.Root || fescapedPtr(Fr.Root);
    }
    int C = objCls(O, Fr);
    return C < 0 || P.isU(P.find(C));
  }

  // ---- generic backward walk over K = 1 or 2 fields ------------------------
  struct WS {
    MemoryAccess *MA;
    std::vector<Frame> Fs;
    WObj O;
    SmallVector<Fld, 2> Fl;
    SmallVector<Value *, 2> V;          // found value per field (null: not yet)
    SmallVector<CStack, 2> VSt;         // frame stack of the found value
    SmallVector<Instruction *, 2> VI;   // the store that wrote it
    int FirstFound = -1;
  };
  // K == 1: collect values; K == 2: prove the pair (callback).
  std::function<bool(WS &)> *OnDone = nullptr;
  std::function<int(WS &, unsigned)> *OnOne = nullptr; // 1 ok, 0 fail, -1 continue
  std::vector<std::pair<Value *, CStack>> *Collect = nullptr;
  std::map<std::string, unsigned> WInProg;

  static std::string fkey(const WS &S) {
    std::string K;
    raw_string_ostream OS(K);
    OS << (const void *)S.MA;
    for (auto &F : S.Fs) {
      OS << "|" << (const void *)F.F << ":" << (const void *)F.Root;
      for (CallBase *C : F.St)
        OS << "," << (const void *)C;
    }
    for (DObj X : S.O.X)
      OS << "#" << (const void *)X.Site << "+" << X.Off;
    for (unsigned K2 = 0; K2 < S.Fl.size(); ++K2)
      OS << "@" << S.Fl[K2].Off << "=" << (const void *)S.V[K2];
    return K;
  }
  // nesting of walk() (phis, calls, loads): bounded to keep the stack safe
  unsigned WNest = 0;
  bool walk(WS S) {
    if (WNest >= 1000)
      return ++DIncomplete, dfail("search nesting limit");
    ++WNest;
    bool R = walkBody(std::move(S));
    --WNest;
    return R;
  }
  bool walkBody(WS S) {
    for (;;) {
      if (++DSteps > 60000)
        return ++DIncomplete, dfail("search budget exhausted");
      Frame &Fr = S.Fs.back();
      MemorySSA &MS = fi(*Fr.F).mssa();
      if (MS.isLiveOnEntryDef(S.MA))
        return atEntry(S);
      if (auto *Ph = dyn_cast<MemoryPhi>(S.MA)) {
        std::string Key = fkey(S);
        auto It = WInProg.find(Key);
        if (It != WInProg.end()) {
          return true; // coinductive: an inductive invariant over finite paths
        }
        unsigned Me = WInProg.size();
        WInProg[Key] = Me;
        bool Ok = true;
        for (unsigned K = 0; K < Ph->getNumIncomingValues() && Ok; ++K) {
          WS T = S;
          T.MA = Ph->getIncomingValue(K);
          Ok = walk(T);
        }
        WInProg.erase(Key);
        return Ok;
      }
      auto *Def = cast<MemoryDef>(S.MA);
      Instruction *I = Def->getMemoryInst();
      int R = step(S, I);
      if (R == 0)
        return false;
      if (R == 1)
        return true;
      if (R == 2)
        continue; // step replaced S (descended into a callee)
      S.MA = Def->getDefiningAccess();
    }
  }
  unsigned missing(const WS &S) {
    unsigned N = 0;
    for (Value *V : S.V)
      N += !V;
    return N;
  }
  // 0 fail, 1 this path done (proven), 2 state replaced, 3 continue upward.
  int step(WS &S, Instruction *I) {
    Frame &Fr = S.Fs.back();
    auto Touch = [&](Value *Q, uint64_t Sz, SmallVectorImpl<AK> &Ks) {
      bool Any = false;
      for (unsigned K = 0; K < S.Fl.size(); ++K) {
        AK A = S.V[K] ? AK_No : classify(I, Q, Sz, Fr, S.O, S.Fl[K], &S.Fs);
        Ks.push_back(A);
        Any |= A != AK_No;
      }
      return Any;
    };
    if (auto *St = dyn_cast<StoreInst>(I)) {
      SmallVector<AK, 2> Ks;
      uint64_t Sz = DL.getTypeStoreSize(St->getValueOperand()->getType()).getFixedValue();
      if (!Touch(St->getPointerOperand(), Sz, Ks))
        return 3;
      for (unsigned K = 0; K < Ks.size(); ++K) {
        if (Ks[K] == AK_May)
          return dfail("store that may alias a field: " + locOf(St) + modWhy(Fr, S.O, S.Fl[K], S.Fs)), 0;
        if (Ks[K] != AK_Must)
          continue;
        S.V[K] = St->getValueOperand();
        S.VSt[K] = Fr.St;
        S.VI[K] = St;
        if (S.FirstFound < 0)
          S.FirstFound = K;
        dlog("store " + std::string(K ? "field2" : "field1") + " in " + locOf(St));
        if (Collect) {
          Collect->push_back({St->getValueOperand(), Fr.St});
          return 1;
        }
        if (!missing(S))
          return (*OnDone)(S) ? 1 : 0;
        int R = (*OnOne)(S, K);
        if (R >= 0)
          return R;
      }
      return 3;
    }
    if (auto *MI = dyn_cast<AnyMemIntrinsic>(I)) {
      SmallVector<AK, 2> Ks;
      auto *Len = dyn_cast<ConstantInt>(MI->getLength());
      uint64_t Sz = Len ? Len->getZExtValue() : ~0ull >> 2;
      if (!Touch(MI->getRawDest(), Sz, Ks))
        return 3;
      // covers every remaining field of the one object exactly
      APInt AO(DL.getIndexTypeSizeInBits(MI->getRawDest()->getType()), 0);
      Value *DB = MI->getRawDest()->stripAndAccumulateConstantOffsets(DL, AO, true);
      int64_t DO = AO.getSExtValue();
      bool Cover = Len && Fr.Root && DB == Fr.Root && missing(S) == S.Fl.size();
      for (const Fld &F2 : S.Fl)
        Cover &= DO <= F2.Off && F2.Off + (int64_t)F2.Size <= DO + (int64_t)Sz;
      if (!Cover)
        return dfail("memset/memcpy over part of the object: " + locOf(I) +
                     modWhy(Fr, S.O, S.Fl[0], S.Fs)),
               0;
      if (auto *MS = dyn_cast<AnyMemSetInst>(MI)) {
        auto *C = dyn_cast<ConstantInt>(MS->getValue());
        if (!C || !C->isZero())
          return dfail("non-zero memset over the object: " + locOf(I)), 0;
        dlog("zero memset " + locOf(I) + " (null/zero pair)");
        if (Collect) {
          Collect->push_back({Constant::getNullValue(PointerType::get(M.getContext(), 200)), Fr.St});
          return 1;
        }
        return 1;
      }
      auto *MT = cast<AnyMemTransferInst>(MI);
      if (Collect)
        return dfail("value through memcpy"), 0;
      // the same pair at the source, before the copy
      dlog("whole-object copy " + locOf(I));
      WS T = S;
      T.MA = accessBefore(MT);
      APInt SO(DL.getIndexTypeSizeInBits(MT->getRawSource()->getType()), 0);
      Value *SB = MT->getRawSource()->stripAndAccumulateConstantOffsets(DL, SO, true);
      T.Fs.back().Root = SB;
      // [LLM-generated] the callers' roots name the copy's destination, not
      // the source now walked: back in a caller the object is known by its
      // sites (or the argument it was passed as, see atEntry)
      for (unsigned K = 0; K + 1 < T.Fs.size(); ++K)
        T.Fs[K].Root = nullptr;
      for (Fld &F2 : T.Fl)
        F2.Off += SO.getSExtValue() - DO;
      T.O.X.clear();
      T.O.XKnown = resolvePtr(SB, Fr.St, 0, T.O.X);
      return walk(T) ? 1 : 0;
    }
    if (isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I)) {
      SmallVector<AK, 2> Ks;
      Value *Q = getLoadStorePointerOperand(I) ? getLoadStorePointerOperand(I)
                 : isa<AtomicRMWInst>(I) ? cast<AtomicRMWInst>(I)->getPointerOperand()
                                         : cast<AtomicCmpXchgInst>(I)->getPointerOperand();
      if (Touch(Q, 16, Ks))
        return dfail("atomic write may alias a field: " + locOf(I)), 0;
      return 3;
    }
    auto *CB = dyn_cast<CallBase>(I);
    if (!CB)
      // fences and ordered (atomic) loads only order memory: no data races
      // is trusted, so they write nothing the walk tracks
      return isa<FenceInst>(I) || isa<LoadInst>(I)
                 ? 3
                 : (dfail("unknown memory write: " + locOf(I)), 0);
    if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
      if (II->getIntrinsicID() == Intrinsic::lifetime_start)
        if (dropSite(S, II->getArgOperand(II->arg_size() - 1)))
          return 1; // the object begins here: older state is never read
      if (ignorableIntrinsic(II->getIntrinsicID()) || !CB->mayWriteToMemory())
        return 3;
    }
    if (isAllocLike(CB)) {
      if (dropSite(S, CB))
        return 1;
      return 3;
    }
    if (getFreedOperand(CB, &tli(*CB->getFunction())))
      return 3; // freeing ends the lifetime (use after free is trusted away)
    if (modRefOn()) {
      // [LLM-generated] RC-42 mod/ref: nothing the call (its callees'
      // summaries, or unseen code) may write overlaps a missing field
      bool No = true;
      for (unsigned K = 0; K < S.Fl.size() && No; ++K) {
        if (S.V[K])
          continue;
        SmallVector<MLoc, 4> T;
        No = fieldLocs(Fr, S.O, S.Fl[K], T, &S.Fs) && !mayModObj(CB, T, S.Fl[K].Size);
      }
      if (No) {
        ++DNoAlias["fs-modref"];
        return 3;
      }
    }
    auto TIt = Targets.find(CB);
    bool Outside = CB->isInlineAsm() || CallsOutside.count(CB);
    Function *Callee = dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
    bool Decl = Outside || (Callee && xunseen(Callee)) || // RC-52
                (!Callee && TIt == Targets.end());
    if (Decl) {
      Eff E = effOf(CB);
      if (CB->isInlineAsm() || E.WOther) {
        if (objEscaped(S.O, Fr) &&
            !(Fr.Root && isa<AllocaInst>(getUnderlyingObject(Fr.Root)) &&
              !PointerMayBeCapturedBefore(getUnderlyingObject(Fr.Root), true, CB,
                                          &fi(*Fr.F).DT, true)))
          return dfail("bodyless call may write the escaped object: " +
                       (Callee ? Callee->getName().str()
                               : CB->isInlineAsm() ? std::string("asm")
                                                   : std::string("indirect")) +
                       " in " + locOf(CB)),
                 0;
        ++DNoAlias["not-reachable-by-outside-code"];
      }
      if (E.WArg)
        for (Value *A : CB->args())
          if (A->getType()->isPointerTy()) {
            SmallVector<AK, 2> Ks;
            if (Touch(A, ~0ull >> 2, Ks))
              return dfail("bodyless call may write the object through an argument: " +
                           (Callee ? Callee->getName().str() : std::string("indirect")) +
                           " in " + locOf(CB)),
                     0;
          }
      if (TIt == Targets.end())
        return 3;
    }
    if (TIt == Targets.end())
      return dfail("call with unresolved targets: " + locOf(CB)), 0;
    // defined targets: skip those whose summary cannot write the object,
    // enter the others at their exits with this call as context
    int OC = objCls(S.O, Fr);
    SmallVector<Function *, 4> Enter;
    for (Function *T : TIt->second) {
      bool May = OC < 0 || SumCls[T].test(P.find(OC)) ||
                 (SumAny[T] && objEscaped(S.O, Fr));
      if (May)
        Enter.push_back(T);
    }
    if (Enter.empty()) {
      ++DNoAlias["callee-summary"];
      return 3;
    }
    if (S.Fs.size() > 6)
      return dfail("call depth limit at " + locOf(CB)), 0;
    for (Function *T : Enter) {
      Frame NF{T, Fr.St, nullptr};
      NF.St.push_back(CB);
      if (Fr.Root)
        for (unsigned K = 0; K < CB->arg_size() && K < T->arg_size(); ++K)
          if (CB->getArgOperand(K)->stripPointerCasts() == Fr.Root)
            NF.Root = T->getArg(K);
      bool AnyExit = false;
      for (Instruction &X : instructions(*T))
        if (isa<ReturnInst>(X) || isa<ResumeInst>(X)) {
          AnyExit = true;
          WS T2 = S;
          T2.Fs.push_back(NF);
          T2.MA = accessBefore(&X);
          dlog("enter " + T->getName().str() + " at exit " + locOf(&X));
          if (!walk(T2))
            return 0;
        }
      (void)AnyExit;
    }
    return 1; // every path through the callees was walked to completion
  }
  // The object's allocation (or lifetime start) for site V: the paths that
  // reach it read no older state of that object.
  bool dropSite(WS &S, Value *V) {
    const Value *Site = getUnderlyingObject(V);
    auto It = llvm::find_if(S.O.X, [&](DObj X) { return X.Site == Site; });
    if (!S.O.XKnown || It == S.O.X.end())
      return false;
    S.O.X.erase(It);
    if (S.Fs.back().Root && getUnderlyingObject(S.Fs.back().Root) == Site) {
      dlog("object begins at " + std::string(isa<Instruction>(V) ? locOf(cast<Instruction>(V)) : "?"));
      return true;
    }
    return S.O.X.empty();
  }
  bool atEntry(WS &S) {
    Frame &Fr = S.Fs.back();
    if (S.Fs.size() > 1) {
      CallBase *CB = Fr.St.back();
      Value *R = Fr.Root;
      S.Fs.pop_back();
      if (!S.Fs.back().Root)
        if (auto *A = dyn_cast_or_null<Argument>(R))
          S.Fs.back().Root = CB->getArgOperand(A->getArgNo())->stripPointerCasts();
      S.MA = accessBefore(CB);
      return walk(S);
    }
    // the object is a local of this function: never-initialised fields are
    // not read (trusted)
    if (S.O.XKnown && !S.O.X.empty() &&
        all_of(S.O.X, [&](DObj X) {
          auto *AI = dyn_cast<AllocaInst>(X.Site);
          return AI && AI->getFunction() == Fr.F;
        })) {
      dlog("uninitialised local at entry of " + Fr.F->getName().str() + " (trusted)");
      return true;
    }
    if (!Fr.St.empty()) {
      CallBase *CB = Fr.St.back();
      Frame NF{CB->getFunction(), CStack(Fr.St.begin(), Fr.St.end() - 1), nullptr};
      if (auto *A = dyn_cast_or_null<Argument>(Fr.Root))
        NF.Root = CB->getArgOperand(A->getArgNo())->stripPointerCasts();
      WS T = S;
      T.Fs.back() = NF;
      T.MA = accessBefore(CB);
      return walk(T);
    }
    if (Roots.count(Fr.F)) {
      if (Fr.F->getName() == "main" && S.O.XKnown && !S.O.X.empty() &&
          all_of(S.O.X, [](DObj X) {
            auto *G = dyn_cast<GlobalVariable>(X.Site);
            return G && G->hasInitializer() && G->getInitializer()->isNullValue();
          })) {
        dlog("zero-initialised global at program start");
        if (Collect) {
          Collect->push_back({Constant::getNullValue(PointerType::get(M.getContext(), 200)), {}});
          return true;
        }
        return true;
      }
      return dfail("reached the entry of exported/escaped " + Fr.F->getName().str());
    }
    auto &Cs = CallersOf[Fr.F];
    if (Cs.empty())
      return true; // unreachable function
    for (CallBase *CB : Cs) {
      WS T = S;
      Frame NF{CB->getFunction(), {}, nullptr};
      if (auto *A = dyn_cast_or_null<Argument>(Fr.Root)) {
        if (A->getArgNo() >= CB->arg_size())
          return dfail("argument mismatch at " + locOf(CB));
        NF.Root = CB->getArgOperand(A->getArgNo())->stripPointerCasts();
        T.O.X.clear();
        T.O.XKnown = resolvePtr(NF.Root, {}, 0, T.O.X);
      }
      for (unsigned K = 0; K < T.V.size(); ++K)
        if (T.V[K] && T.VSt[K].empty())
          ; // values found in a frame without context keep that frame
      T.Fs.back() = NF;
      T.MA = accessBefore(CB);
      if (!walk(T))
        return false;
    }
    return true;
  }

  // ---- K = 1: the values a load can read ------------------------------------
  std::map<std::pair<const LoadInst *, CStack>,
           std::optional<std::vector<std::pair<Value *, CStack>>>>
      LCache;
  std::set<std::pair<const LoadInst *, CStack>> LInProg;
  bool loadValues(LoadInst *L, const CStack &St, unsigned D,
                  std::vector<std::pair<Value *, CStack>> &Out) {
    if (!L->isSimple())
      return false;
    if (D > 10)
      return ++DIncomplete, false;
    auto Key = std::make_pair((const LoadInst *)L, St);
    auto It = LCache.find(Key);
    if (It != LCache.end()) {
      if (!It->second)
        return false;
      Out.insert(Out.end(), It->second->begin(), It->second->end());
      return true;
    }
    if (!LInProg.insert(Key).second)
      return ++DIncomplete, false; // a cycle through memory: give up (sound)
    WS S;
    S.MA = accessBefore(L);
    APInt AO(DL.getIndexTypeSizeInBits(L->getPointerOperand()->getType()), 0);
    Value *Rt = L->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, AO, true);
    S.Fs.push_back({L->getFunction(), St, Rt});
    S.O.XKnown = resolvePtr(Rt, St, D + 1, S.O.X);
    S.Fl.push_back({AO.getSExtValue(),
                    DL.getTypeStoreSize(L->getType()).getFixedValue(), nullptr});
    S.V.push_back(nullptr);
    S.VSt.push_back({});
    S.VI.push_back(nullptr);
    std::vector<std::pair<Value *, CStack>> Vs;
    auto *SaveC = Collect;
    Collect = &Vs;
    std::string SaveWhy = DWhy;
    auto *SaveLog = DLog;
    DLog = nullptr;
    unsigned Inc0 = DIncomplete;
    bool Ok = walk(S);
    DLog = SaveLog;
    DWhy = SaveWhy;
    Collect = SaveC;
    LInProg.erase(Key);
    if (!Ok || Vs.size() > 16) {
      if (Ok || DIncomplete == Inc0)
        LCache[Key] = std::nullopt;
      return false;
    }
    LCache[Key] = Vs;
    Out.insert(Out.end(), Vs.begin(), Vs.end());
    return true;
  }

  // ---- K = 2: the pair at a read ---------------------------------------------
  struct DQuery {
    bool End;
    uint64_t Esz;
  };
  DQuery CurQ;
  unsigned DDepth = 0;
  std::map<std::string, bool> DMemo;
  // values found in different frames: follow loads of locals back to the
  // store that wrote them (the lambda that wrote __end, say)
  static Function *fnOf(Value *V) {
    if (auto *I = dyn_cast<Instruction>(V))
      return I->getFunction();
    if (auto *A = dyn_cast<Argument>(V))
      return A->getParent();
    return nullptr;
  }
  bool sameFrame(WS &S) {
    for (unsigned R = 0; R < 4; ++R) {
      Function *FA = fnOf(S.V[0]), *FB = fnOf(S.V[1]);
      if (!FA || !FB)
        return true; // a constant: no frame to match
      if (FA == FB && S.VSt[0] == S.VSt[1])
        return true;
      unsigned K = isa<LoadInst>(S.V[1]) ? 1 : isa<LoadInst>(S.V[0]) ? 0 : 2;
      if (K == 2)
        return false;
      std::vector<std::pair<Value *, CStack>> Vs;
      if (!loadValues(cast<LoadInst>(S.V[K]), S.VSt[K], 0, Vs) || Vs.size() != 1)
        return false;
      dlog("value of " + locOf(cast<Instruction>(S.V[K])) + " forwarded through memory");
      S.V[K] = Vs[0].first;
      S.VSt[K] = Vs[0].second;
      S.VI[K] = dyn_cast<Instruction>(Vs[0].first);
    }
    return false;
  }
  bool checkPair(WS &S) {
    if (!sameFrame(S))
      return dfail("pair values from different activations");
    Value *VA = S.V[0], *VB = S.V[1];
    Instruction *Ctx = S.VI[S.FirstFound];
    Function *F = Ctx ? Ctx->getFunction() : nullptr;
    if (auto *IA = dyn_cast<Instruction>(VA))
      F = IA->getFunction();
    else if (auto *IB = dyn_cast<Instruction>(VB))
      F = IB->getFunction();
    if (!F)
      F = S.Fs.back().F;
    if (!Ctx || Ctx->getFunction() != F) {
      Instruction *IA = dyn_cast<Instruction>(VA), *IB = dyn_cast<Instruction>(VB);
      Ctx = IB && IB->getFunction() == F ? IB->getNextNode()
            : IA && IA->getFunction() == F ? IA->getNextNode()
                                           : &*F->getEntryBlock().getFirstInsertionPt();
    }
    FnInfer &FI = fi(*F);
    std::vector<std::string> N;
    auto *SaveN = PNotes;
    PNotes = &N;
    bool Ok = CurQ.End ? FI.endPairAt(VA, VB, CurQ.Esz, Ctx)
                       : FI.countPairAt(VA, VB, CurQ.Esz, Ctx);
    PNotes = SaveN;
    std::string J;
    for (auto &X : N)
      J += (J.empty() ? "" : ",") + X;
    if (!Ok) {
      if (DLog) {
        std::string VS;
        raw_string_ostream VO(VS);
        VO << " begin=";
        VA->printAsOperand(VO, false);
        VO << " end/len=";
        VB->printAsOperand(VO, false);
        dlog("pair not proven at " + locOf(Ctx) + ":" + VS + (J.empty() ? "" : " notes: " + J));
      }
      return dfail("stored values not a proven pair at " + locOf(Ctx));
    }
    dlog("pair established at " + locOf(Ctx) + ": " + J);
    return true;
  }
  // one field rewritten alone: relate the new value to the old one
  int oneField(WS &S, unsigned K) {
    Value *V = S.V[K];
    auto *St = cast<StoreInst>(S.VI[K]);
    Frame &Fr = S.Fs.back();
    unsigned O = 1 - K;
    // the other field's state where the old value was read must be the one
    // reaching the store
    auto OldLoad = [&](Value *W) -> LoadInst * {
      auto *L = dyn_cast<LoadInst>(W->stripPointerCasts());
      if (!L || L->getFunction() != Fr.F || !Fr.Root)
        return nullptr;
      APInt AO(DL.getIndexTypeSizeInBits(L->getPointerOperand()->getType()), 0);
      if (L->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, AO, true) != Fr.Root ||
          AO.getSExtValue() != S.Fl[K].Off)
        return nullptr;
      return L;
    };
    auto Unchanged = [&](unsigned F2, Instruction *From, Instruction *To) {
      // no write to field F2 between From and To (To dominated by From)
      if (!fi(*Fr.F).DT.dominates(From, To))
        return false;
      WS T;
      T.Fs.push_back(Fr);
      T.O = S.O;
      T.Fl.push_back(S.Fl[F2]);
      MemoryAccess *Stop = accessBefore(From);
      MemoryAccess *MA = accessBefore(To);
      for (unsigned N = 0; N < 4096 && MA != Stop; ++N) {
        auto *D = dyn_cast<MemoryDef>(MA);
        if (!D || !D->getMemoryInst())
          return false; // a phi between: be conservative
        Instruction *I = D->getMemoryInst();
        if (auto *S2 = dyn_cast<StoreInst>(I)) {
          uint64_t Sz = DL.getTypeStoreSize(S2->getValueOperand()->getType()).getFixedValue();
          if (classify(I, S2->getPointerOperand(), Sz, Fr, S.O, S.Fl[F2]) != AK_No)
            return false;
        } else if (I->mayWriteToMemory() && !isa<LoadInst>(I)) {
          auto *C2 = dyn_cast<CallBase>(I);
          auto *II = dyn_cast_or_null<IntrinsicInst>(C2);
          if (!(II && ignorableIntrinsic(II->getIntrinsicID()))) {
            if (!C2 || C2->isInlineAsm() || CallsOutside.count(C2))
              return false;
            auto TIt = Targets.find(C2);
            Function *Cf = dyn_cast<Function>(C2->getCalledOperand()->stripPointerCasts());
            if (Cf && !Cf->isDeclaration() && !xbody(Cf)) { // RC-52: another copy
              Eff E2 = effOf(C2);
              if (E2.WOther || E2.WArg)
                return false;
            }
            if (Cf && Cf->isDeclaration()) {
              Eff E = effOf(C2);
              if (E.WOther || E.WArg)
                return false;
            } else if (TIt == Targets.end())
              return false;
            else {
              int OC = objCls(S.O, Fr);
              for (Function *T2 : TIt->second)
                if (OC < 0 || SumCls[T2].test(P.find(OC)) || SumAny[T2])
                  return false;
            }
          }
        }
        MA = D->getDefiningAccess();
      }
      return MA == Stop;
    };
    auto PairAt = [&](LoadInst *At, unsigned FA, unsigned FB, bool End) {
      WS T;
      T.MA = accessBefore(At);
      T.Fs.push_back(Fr);
      T.O = S.O;
      T.Fl.push_back(S.Fl[FA]);
      T.Fl.push_back(S.Fl[FB]);
      T.V = {nullptr, nullptr};
      T.VSt = {{}, {}};
      T.VI = {nullptr, nullptr};
      DQuery Save = CurQ;
      CurQ.End = End;
      bool Ok = walk(T);
      CurQ = Save;
      return Ok;
    };
    // count: zero, lowered (umin / sub nuw) or unchanged
    if (!CurQ.End && K == 1) {
      if (auto *C = dyn_cast<ConstantInt>(V); C && C->isZero()) {
        dlog("count set to 0 alone at " + locOf(St));
        return 1;
      }
      Value *X = nullptr;
      if (auto *MM = dyn_cast<MinMaxIntrinsic>(V);
          MM && MM->getIntrinsicID() == Intrinsic::umin)
        X = OldLoad(MM->getLHS()) ? MM->getLHS() : MM->getRHS();
      else if (auto *BO = dyn_cast<BinaryOperator>(V);
               BO && BO->getOpcode() == Instruction::Sub && BO->hasNoUnsignedWrap())
        X = BO->getOperand(0);
      if (LoadInst *L = X ? OldLoad(X) : nullptr)
        if (Unchanged(O, L, St)) {
          dlog("count lowered at " + locOf(St) + " from the value read at " + locOf(L));
          return PairAt(L, 0, 1, false) ? 1 : 0;
        }
      // no lemma: keep walking for the begin value that reaches this store
      dlog("count stored alone at " + locOf(St) + ": pair checked there");
      return -1;
    }
    if (CurQ.End && K == 1) {
      // end = begin (empty)
      if (auto *LA = dyn_cast<LoadInst>(V->stripPointerCasts())) {
        APInt AO(DL.getIndexTypeSizeInBits(LA->getPointerOperand()->getType()), 0);
        if (Fr.Root &&
            LA->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, AO, true) == Fr.Root &&
            AO.getSExtValue() == S.Fl[0].Off && Unchanged(0, LA, St)) {
          dlog("end set to begin at " + locOf(St));
          return 1;
        }
      }
      auto *G = dyn_cast<GEPOperator>(V);
      LoadInst *L = G ? OldLoad(G->getPointerOperand()) : nullptr;
      APInt Off(64, 0);
      if (L && G->accumulateConstantOffset(DL, Off) && Unchanged(0, L, St)) {
        int64_t D = Off.getSExtValue();
        Value *X = nullptr;
        if (D < 0 && (-D) % (int64_t)CurQ.Esz == 0 && guardLess(St, L, X)) {
          // end -= k*esz after begin != end
          if (auto *LB = dyn_cast<LoadInst>(X->stripPointerCasts()))
            if (OldLoad(LB) == nullptr && -D == (int64_t)CurQ.Esz) {
              APInt BO2(64, 0);
              if (LB->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, BO2, true) ==
                      Fr.Root && BO2.getSExtValue() == S.Fl[0].Off &&
                  (FnInfer::sameState(LB, L) || Unchanged(0, LB, St))) {
                dlog("end lowered by esz after begin != end at " + locOf(St));
                return PairAt(L, 0, 1, true) ? 1 : 0;
              }
            }
        }
        if (D == (int64_t)CurQ.Esz && guardLess(St, L, X))
          if (auto *LC = dyn_cast<LoadInst>(X->stripPointerCasts())) {
            APInt CO(64, 0);
            if (LC->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, CO, true) ==
                    Fr.Root &&
                (FnInfer::sameState(L, LC) || Unchanged(1, L, LC))) {
              // [begin, end) and [end, cap) in the object, end != cap
              Fld Cap{CO.getSExtValue(),
                      DL.getTypeStoreSize(LC->getType()).getFixedValue(), nullptr};
              WS T;
              T.MA = accessBefore(LC);
              T.Fs.push_back(Fr);
              T.O = S.O;
              T.Fl = {S.Fl[1], Cap};
              T.V = {nullptr, nullptr};
              T.VSt = {{}, {}};
              T.VI = {nullptr, nullptr};
              DQuery Save = CurQ;
              CurQ.End = true;
              bool Ok2 = walk(T);
              CurQ = Save;
              dlog("end grown by esz under end != cap at " + locOf(St));
              return Ok2 && PairAt(L, 0, 1, true) ? 1 : 0;
            }
          }
      }
      dlog("end stored alone at " + locOf(St) + ": pair checked there");
      return -1;
    }
    return -1; // begin found first: keep looking for the other field
  }

  // Entry: LB (begin) and LL (len / end) read one memory state of one object.
  bool provePairAt(LoadInst *LB, LoadInst *LL, bool End, uint64_t Esz,
                   std::string *Why = nullptr, std::vector<std::string> *Log = nullptr) {
    if (!LB->isSimple() || !LL->isSimple() || !LB->getType()->isPointerTy())
      return false;
    APInt OB(DL.getIndexTypeSizeInBits(LB->getPointerOperand()->getType()), 0),
        OL(DL.getIndexTypeSizeInBits(LL->getPointerOperand()->getType()), 0);
    Value *RB = LB->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OB, true);
    Value *RL = LL->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OL, true);
    if (RB != RL || OB == OL || !FnInfer::sameState(LB, LL))
      return false;
    std::string Key;
    raw_string_ostream KS(Key);
    KS << (const void *)LB << "/" << (const void *)LL << "/" << End << "/" << Esz;
    auto It = DMemo.find(Key);
    if (It != DMemo.end() && !Log)
      return It->second;
    if (DDepth > 3)
      return ++DIncomplete, false;
    // a fresh step budget for a top-level query, taken before the object is
    // resolved: resolvePtr may walk memory too (loadValues), and must not run
    // on what the previous query left over
    unsigned SSteps = DSteps;
    if (DDepth == 0)
      DSteps = 0;
    WS S;
    S.MA = accessBefore(LB->comesBefore(LL) ? LB : LL);
    S.Fs.push_back({LB->getFunction(), {}, RB});
    S.O.XKnown = resolvePtr(RB, {}, 0, S.O.X);
    S.Fl.push_back({OB.getSExtValue(), DL.getTypeStoreSize(LB->getType()).getFixedValue(),
                    LB->getMetadata(LLVMContext::MD_tbaa)});
    S.Fl.push_back({OL.getSExtValue(), DL.getTypeStoreSize(LL->getType()).getFixedValue(),
                    LL->getMetadata(LLVMContext::MD_tbaa)});
    S.V = {nullptr, nullptr};
    S.VSt = {{}, {}};
    S.VI = {nullptr, nullptr};
    std::function<bool(WS &)> Done = [this](WS &W) { return checkPair(W); };
    std::function<int(WS &, unsigned)> One = [this](WS &W, unsigned K) { return oneField(W, K); };
    auto *SD = OnDone;
    auto *SO = OnOne;
    auto *SC = Collect;
    DQuery SQ = CurQ;
    std::string SW = DWhy;
    auto *SL = DLog;
    auto SIP = std::move(WInProg);
    WInProg.clear();
    OnDone = &Done;
    OnOne = &One;
    Collect = nullptr;
    CurQ = {End, Esz};
    DWhy.clear();
    DLog = Log;
    ++DDepth;
    bool Ok = walk(S);
    --DDepth;
    if (Why)
      *Why = DWhy;
    OnDone = SD;
    OnOne = SO;
    Collect = SC;
    CurQ = SQ;
    DWhy = SW;
    DLog = SL;
    WInProg = std::move(SIP);
    if (DDepth == 0)
      DSteps = SSteps;
    if (Ok || DDepth == 0)
      DMemo[Key] = Ok;
    return Ok;
  }
  // forwarding for the per-function provers: the one must-alias store that
  // reaches L in its own function, every write between shown not to touch it
  StoreInst *demandForward(LoadInst *L) {
    if (!L->isSimple())
      return nullptr;
    APInt AO(DL.getIndexTypeSizeInBits(L->getPointerOperand()->getType()), 0);
    Value *Rt = L->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, AO, true);
    Frame Fr{L->getFunction(), {}, Rt};
    WObj O;
    unsigned SSteps = DSteps; // a fresh budget here too (see provePairAt)
    if (DDepth == 0)
      DSteps = 0;
    O.XKnown = resolvePtr(Rt, {}, 0, O.X);
    if (DDepth == 0)
      DSteps = SSteps;
    Fld Fl{AO.getSExtValue(), DL.getTypeStoreSize(L->getType()).getFixedValue(),
           L->getMetadata(LLVMContext::MD_tbaa)};
    MemoryAccess *MA = accessBefore(L);
    MemorySSA &MS = fi(*L->getFunction()).mssa();
    for (unsigned N = 0; N < 4096; ++N) {
      auto *D = dyn_cast<MemoryDef>(MA);
      if (!D || MS.isLiveOnEntryDef(MA) || !D->getMemoryInst())
        return nullptr;
      Instruction *I = D->getMemoryInst();
      if (auto *St = dyn_cast<StoreInst>(I)) {
        uint64_t Sz = DL.getTypeStoreSize(St->getValueOperand()->getType()).getFixedValue();
        AK K = classify(I, St->getPointerOperand(), Sz, Fr, O, Fl);
        if (K == AK_Must)
          return St->getValueOperand()->getType() == L->getType() ? St : nullptr;
        if (K == AK_May)
          return nullptr;
      } else if (auto *CB = dyn_cast<CallBase>(I)) {
        auto *II = dyn_cast<IntrinsicInst>(CB);
        if (!(II && ignorableIntrinsic(II->getIntrinsicID())) && !isAllocLike(CB)) {
          if (isa<AnyMemIntrinsic>(CB) || CB->isInlineAsm() || CallsOutside.count(CB))
            return nullptr;
          Function *Cf = dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
          if (Cf && !Cf->isDeclaration() && !xbody(Cf)) { // RC-52: another copy
            Eff E2 = effOf(CB);
            if (E2.WArg || (E2.WOther && objEscaped(O, Fr)))
              return nullptr;
          }
          if (Cf && Cf->isDeclaration()) {
            Eff E = effOf(CB);
            if (E.WArg || (E.WOther && objEscaped(O, Fr)))
              return nullptr;
          } else {
            auto TIt = Targets.find(CB);
            if (TIt == Targets.end())
              return nullptr;
            int OC = objCls(O, Fr);
            for (Function *T2 : TIt->second)
              if (OC < 0 || SumCls[T2].test(P.find(OC)) ||
                  (SumAny[T2] && objEscaped(O, Fr)))
                return nullptr;
          }
        }
      } else if (I->mayWriteToMemory() && !isa<LoadInst>(I))
        return nullptr;
      MA = D->getDefiningAccess();
    }
    return nullptr;
  }

  // ---- candidate reads, proofs, trace ---------------------------------------
  struct DCand {
    LoadInst *LB, *LL;
    bool End;
    uint64_t Esz;
  };
  std::vector<DCand> DCands;
  std::vector<std::pair<DCand, std::string>> DRefused;
  std::vector<std::pair<DCand, std::vector<std::string>>> DProved;
  unsigned DQueries = 0;
  static bool feedsCheck(Value *V, unsigned D = 0) {
    if (D > 3)
      return false;
    for (User *U : V->users()) {
      if (isa<ICmpInst>(U) || isa<CallBase>(U))
        return true;
      if (isa<CastInst>(U) || isa<BinaryOperator>(U) || isa<GEPOperator>(U) ||
          isa<PHINode>(U) || isa<SelectInst>(U) || isa<PtrToIntInst>(U))
        if (feedsCheck(U, D + 1))
          return true;
    }
    return false;
  }
  void demandCandidates() {
    for (Function &F : M) {
      if (F.isDeclaration() || !Reach.count(&F))
        continue;
      for (BasicBlock &BB : F) {
        SmallVector<LoadInst *, 8> Ls;
        for (Instruction &I : BB)
          if (auto *L = dyn_cast<LoadInst>(&I))
            if (L->isSimple() && (L->getType()->isPointerTy() || L->getType()->isIntegerTy()))
              Ls.push_back(L);
        for (LoadInst *A : Ls)
          for (LoadInst *B : Ls) {
            if (A == B || !A->getType()->isPointerTy())
              continue;
            APInt OA(DL.getIndexTypeSizeInBits(A->getPointerOperand()->getType()), 0),
                OB(DL.getIndexTypeSizeInBits(B->getPointerOperand()->getType()), 0);
            if (A->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OA, true) !=
                    B->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OB, true) ||
                OA == OB || !FnInfer::sameState(A, B))
              continue;
            if (!feedsCheck(A) && !feedsCheck(B))
              continue;
            bool End = B->getType()->isPointerTy();
            std::set<uint64_t> Es;
            eszOf(A, Es);
            if (End) {
              eszOf(B, Es);
              for (uint64_t E : {2, 4, 8, 16})
                Es.insert(E);
            }
            for (uint64_t E : Es)
              DCands.push_back({A, B, End, E});
          }
      }
    }
  }
  void demandRun() {
    for (const DCand &C : DCands) {
      ++DQueries;
      std::string Why;
      if (provePairAt(C.LB, C.LL, C.End, C.Esz, &Why)) {
        Hyp.DFact.insert({C.LB, C.End,
                          offDiff(C.LB, C.LL), C.Esz});
        if (ContractTrace) {
          std::vector<std::string> Log;
          DMemo.erase(dkey(C));
          provePairAt(C.LB, C.LL, C.End, C.Esz, nullptr, &Log);
          DProved.push_back({C, Log});
        }
      } else if (ContractTrace) {
        DRefused.push_back({C, Why.empty() ? "no proof" : Why});
        if (!ContractDemandLog.empty() &&
            locOf(C.LB).find(ContractDemandLog) != std::string::npos) {
          std::vector<std::string> Log;
          DMemo.erase(dkey(C));
          provePairAt(C.LB, C.LL, C.End, C.Esz, nullptr, &Log);
          errs() << "cheri-contract-demand-log: " << (C.End ? "end" : "count") << " esz="
                 << C.Esz << " at " << locOf(C.LB) << " (+" << offDiff(C.LB, C.LL) << ")\n";
          for (auto &L : Log)
            errs() << "  " << L << "\n";
        }
      }
    }
  }
  std::string dkey(const DCand &C) {
    std::string Key;
    raw_string_ostream KS(Key);
    KS << (const void *)C.LB << "/" << (const void *)C.LL << "/" << C.End << "/" << C.Esz;
    return Key;
  }
  int64_t offDiff(LoadInst *A, LoadInst *B) {
    APInt OA(DL.getIndexTypeSizeInBits(A->getPointerOperand()->getType()), 0),
        OB(DL.getIndexTypeSizeInBits(B->getPointerOperand()->getType()), 0);
    A->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OA, true);
    B->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OB, true);
    return OB.getSExtValue() - OA.getSExtValue();
  }
  void demandTrace() {
    raw_ostream &OS = errs();
    for (auto &[C, Log] : DProved) {
      OS << "cheri-contract-trace: PROVED read " << (C.End ? "end" : "count")
         << " pair esz=" << C.Esz << " at " << locOf(C.LB) << " (+" << offDiff(C.LB, C.LL)
         << ")\n";
      for (auto &L : Log)
        OS << "  " << L << "\n";
    }
    std::set<std::tuple<LoadInst *, LoadInst *, bool>> Seen;
    for (auto &[C, W] : DRefused)
      if (Seen.insert({C.LB, C.LL, C.End}).second)
        OS << "cheri-contract-trace: REFUSED read " << (C.End ? "end" : "count")
           << " pair esz=" << C.Esz << " at " << locOf(C.LB) << " (+"
           << offDiff(C.LB, C.LL) << "): " << W << "\n";
    OS << "cheri-contract-trace: no-alias arguments used:";
    for (auto &[K, N] : DNoAlias)
      OS << " " << K << "=" << N;
    OS << "\n";
  }

  std::function<bool(LoadInst *, LoadInst *, bool, uint64_t)> DemandHookFn;
  std::function<StoreInst *(LoadInst *)> DemandFwdFn;
  std::set<std::string> HookLogged;
  void run() {
    auto T0 = std::chrono::steady_clock::now();
    auto Lap = [&](const char *N) {
      auto T1 = std::chrono::steady_clock::now();
      if (ContractTrace)
        errs() << "cheri-contract-time: " << N << " "
               << std::chrono::duration<double>(T1 - T0).count() << "s\n";
      T0 = T1;
    };
    if (ContractCFI) {
      readCFIEnforcedCalls(M, CFICallees);
      // [LLM-generated] RC-41: unlimited by default with the vtable-slot
      // narrowing; an explicit -cheri-contract-cfi-max-targets still wins
      unsigned Cap = ContractCFIMaxTargets;
      // (RC-51: by default only with -cheri-contract-devirt, as the slots)
      if (ContractVCallSlots &&
          (ContractDevirt || ContractVCallSlots.getNumOccurrences()) &&
          !ContractCFIMaxTargets.getNumOccurrences())
        Cap = 0;
      if (Cap) {
        SmallVector<CallBase *, 8> Big;
        for (auto &[CB, Ts] : CFICallees)
          if (Ts.size() > Cap)
            Big.push_back(CB);
        for (CallBase *CB : Big)
          CFICallees.erase(CB);
        CFICapped = Big.size();
      }
      Lap("cfi");
    }
    if (ContractDevirt) {
      fsolve();
      Lap("fs-points-to");
      if (modRefOn()) {
        buildFMod();
        Lap("modref");
      }
    }
    solve();
    Lap("solve");
    collectWrites();
    Lap("collect");
    summarize();
    Lap("summarize");
    indexWrites();
    Lap("writes+summaries");
    TBAA = std::make_unique<TypeBasedAAResult>(false);
    TBAATLI = std::make_unique<TargetLibraryInfo>(TLII);
    TBAAWrap = std::make_unique<AAResults>(*TBAATLI);
    Oracle = [this](Instruction *W, LoadInst *L) { return skipClobber(W, L); };
    ClobberSkip = &Oracle;
    ModOracle = [this](Instruction *W, const Value *Ptr, uint64_t Sz) {
      return !mayMod(W, Ptr, 0, Sz);
    };
    if (modRefOn())
      ModSkip = &ModOracle;
    ProvingContracts = true;
    CurContracts = &Hyp;
    if (ContractDemand) {
      DemandHookFn = [this](LoadInst *A, LoadInst *B, bool End, uint64_t E) {
        std::string Why;
        bool Ok = provePairAt(A, B, End, E, &Why);
        if (!ContractDemandLog.empty() &&
            (locOf(A) + " " + locOf(B)).find(ContractDemandLog) != std::string::npos &&
            HookLogged.insert(dkey({A, B, End, E})).second) {
          std::vector<std::string> Log;
          DMemo.erase(dkey({A, B, End, E}));
          bool Ok2 = provePairAt(A, B, End, E, nullptr, &Log);
          errs() << "cheri-contract-demand-log(hook): " << (End ? "end" : "count") << " esz="
                 << E << " at " << locOf(A) << " / " << locOf(B) << " -> "
                 << (Ok2 ? "proved" : "refused: " + Why) << "\n";
          for (auto &L : Log)
            errs() << "  " << L << "\n";
        }
        return Ok;
      };
      DemandFwdFn = [this](LoadInst *L) { return demandForward(L); };
      DemandHook = &DemandHookFn;
      DemandForward = &DemandFwdFn;
    }
    paramCandidates();
    Lap("param-candidates");
    if (CurSpec)
      specSeed();
    if (!ContractDemand || ContractInv)
      fieldCandidates();
    Lap("field-candidates");
    for (const FCand &C : FCands) {
      std::string W = classBlock(C, nullptr);
      if (!W.empty())
        FDead[C] = W;
    }
    sync();
    Lap("class-blockers");
    for (bool Changed = true; Changed;) {
      Changed = false;
      DMemo.clear(); // demand proofs may use the caller contracts in Hyp
      for (auto It = Hyp.Count.begin(); It != Hyp.Count.end();) {
        auto [F, A, N, E] = *It;
        bool Ok = all_of(CallsOf[const_cast<Function *>(F)],
                         [&, A = A, N = N, E = E](CallBase *CB) {
                           return siteCount(CB, A, N, E);
                         });
        if (!Ok) {
          It = Hyp.Count.erase(It);
          Changed = true;
        } else
          ++It;
      }
      for (auto It = Hyp.End.begin(); It != Hyp.End.end();) {
        auto [F, A, Q, E] = *It;
        bool Ok = specKept(CurSpec ? &CurSpec->Pair : nullptr, *It) ||
                  all_of(CallsOf[const_cast<Function *>(F)],
                         [&, A = A, Q = Q, E = E](CallBase *CB) {
                           return siteEnd(CB, A, Q, E);
                         });
        if (!Ok) {
          It = Hyp.End.erase(It);
          Changed = true;
        } else
          ++It;
      }
      for (auto It = Hyp.RetEnd.begin(); It != Hyp.RetEnd.end();) {
        auto [F, Q, E] = *It;
        if (!retEnd(F, Q, E)) {
          It = Hyp.RetEnd.erase(It);
          Changed = true;
        } else
          ++It;
      }
      for (auto It = Hyp.SlotEnd.begin(); It != Hyp.SlotEnd.end();) {
        auto [F, Si, Q, E] = *It;
        if (!specKept(CurSpec ? &CurSpec->Slot : nullptr, *It) &&
            !fi(*const_cast<Function *>(F)).slotReturnPair(Si, Q, E)) {
          It = Hyp.SlotEnd.erase(It);
          Changed = true;
        } else
          ++It;
      }
      for (auto It = Hyp.Ext.begin(); It != Hyp.Ext.end();) {
        auto [F, A, K] = *It;
        bool Ok = all_of(CallsOf[const_cast<Function *>(F)],
                         [&, A = A, K = K](CallBase *CB) {
                           return siteExt(CB, A, K);
                         });
        if (!Ok) {
          It = Hyp.Ext.erase(It);
          Changed = true;
        } else
          ++It;
      }
      for (auto It = Hyp.NonNeg.begin(); It != Hyp.NonNeg.end();) {
        const Function *F = It->first;
        unsigned N = It->second;
        bool Ok = all_of(CallsOf[const_cast<Function *>(F)],
                         [&](CallBase *CB) { return siteNN(CB, N); });
        if (!Ok) {
          It = Hyp.NonNeg.erase(It);
          Changed = true;
        } else
          ++It;
      }
      for (const FCand &C : FCands) {
        if (FDead.count(C))
          continue;
        std::string W = classCheck(C);
        if (!W.empty()) {
          FDead[C] = W;
          Changed = true;
        }
      }
      sync();
    }
    Lap("fixpoint");
    if (CurSpec) {
      specCheck();
      Lap("spec");
    }
    if (ContractDemand) {
      DMemo.clear();
      demandCandidates();
      demandRun();
      Lap("demand");
    }
    if (ContractTrace) {
      trace();
      if (ContractDemand)
        demandTrace();
      if (ContractVCallSlots) { // RC-40
        if (FVSBuilt && !FVSOk)
          errs() << "cheri-contract-trace: vslots off: " << FVSWhy << "\n";
        std::vector<std::string> Ls;
        for (const CallBase *CB : FVSCalls) {
          auto TIt = FResolved.find(CB);
          std::string L = "cheri-contract-trace: vslots " + locOf(CB) + " in " +
                          CB->getFunction()->getName().str() + " -> ";
          if (TIt == FResolved.end())
            L += "<open>";
          else {
            L += std::to_string(TIt->second.size()) + " targets:";
            unsigned N = 0;
            for (Function *T : TIt->second)
              if (N++ < 12)
                L += " " + T->getName().str();
          }
          Ls.push_back(L);
        }
        llvm::sort(Ls);
        for (auto &L : Ls)
          errs() << L << "\n";
      }
      if (ContractCFI) {
        std::vector<std::string> Ls;
        for (auto &[CB, Ts] : CFICallees) {
          std::string L = "cheri-contract-trace: cfi " + locOf(CB) + " in " +
                          CB->getFunction()->getName().str() + " ->";
          for (Function *T : Ts)
            L += " " + T->getName().str();
          Ls.push_back(L);
          // [LLM-generated] RC-36: the targets used: the set above
          // intersected with the points-to answer
          std::string U = "cheri-contract-trace: cfi-used " + locOf(CB) + " in " +
                          CB->getFunction()->getName().str() + " ->";
          if (CallsOutside.count(CB))
            U += " <open>";
          else if (auto TIt = Targets.find(CB); TIt != Targets.end())
            for (Function *T : TIt->second)
              U += " " + T->getName().str();
          Ls.push_back(U);
        }
        llvm::sort(Ls);
        for (auto &L : Ls)
          errs() << L << "\n";
      }
      if (ContractDevirt) {
        std::map<std::string, unsigned> Why;
        for (CallBase *CB : FUnresolved) {
          ++Why[FWhy[CB]];
          // syntactic root of the callee value (loads, GEPs, casts)
          const Value *V = CB->getCalledOperand();
          std::string Chain;
          for (int D = 0; D < 8; ++D) {
            V = V->stripPointerCasts();
            if (auto *LI = dyn_cast<LoadInst>(V)) {
              Chain += "load<";
              V = LI->getPointerOperand();
            } else if (auto *G = dyn_cast<GetElementPtrInst>(V)) {
              V = G->getPointerOperand();
            } else
              break;
          }
          std::string R;
          if (auto *A = dyn_cast<Argument>(V))
            R = "arg" + std::to_string(A->getArgNo()) + " of " + A->getParent()->getName().str();
          else if (auto *GV = dyn_cast<GlobalValue>(V))
            R = "@" + GV->getName().str();
          else if (auto *I = dyn_cast<Instruction>(V))
            R = std::string(I->getOpcodeName()) +
                (isa<CallBase>(I) && cast<CallBase>(I)->getCalledFunction()
                     ? " " + cast<CallBase>(I)->getCalledFunction()->getName().str()
                     : "");
          else
            R = "other";
          if (auto *A = dyn_cast<Argument>(V))
            R += FEsc[fobjOf(A->getParent())] ? " [fn escaped: " + FEscWhy.lookup(fobjOf(A->getParent())) + "]" : "";
          errs() << "cheri-contract-trace: open icall r" << FOpenRound.lookup(CB) << " at " << locOf(CB) << " in "
                 << CB->getFunction()->getName() << ": " << Chain << R << "\n";
          errs() << "cheri-contract-trace:   why:" << fexplain2(CB->getCalledOperand()) << "\n";
          { // RC-39: the chain can be long (the unknown location feeds itself
            // through open calls); print its length and its last steps
            std::string Rt = froot(CB->getCalledOperand());
            size_t N = 0, Pos = 0;
            while ((Pos = Rt.find(" <- ", Pos)) != std::string::npos)
              ++N, Pos += 4;
            errs() << "cheri-contract-trace:   root: steps=" << N << " "
                   << (Rt.size() > 900 ? Rt.substr(0, 900) + "..." : Rt) << "\n";
          }
          {
            errs() << "cheri-contract-trace:   first: " << FWhy[CB] << "; set:";
            unsigned NS = 0;
            for (FLoc L : fget(CB->getCalledOperand()))
              if (NS++ < 6)
                errs() << " " << fname(fobj(L)) << "+" << foff(L);
            errs() << "\n";
          }
          errs() << "cheri-contract-trace:   cov: " << fcoverage(CB) << "\n";
        }
        {
          // RC-39: where unknown entered the points-to sets for a reason that
          // is not just a copy of another unknown: the terminal notes of the
          // first-time records, oldest first
          std::vector<std::pair<unsigned, std::string>> Prim;
          for (auto &[V, W] : FUV)
            if (!W.ViaV && !W.HasM && !W.ViaRet) {
              std::string D;
              if (auto *I = dyn_cast<Instruction>(V))
                D = I->getFunction()->getName().str();
              else if (auto *A = dyn_cast<Argument>(V))
                D = A->getParent()->getName().str();
              Prim.push_back({W.Seq, W.Note + (W.ParamEscO ? " <- " + fescRoot(W.ParamEscO, 1000) : "") + " | in " + D});
            }
          for (auto &[K, W] : FUM)
            if (!W.ViaV && !W.HasM && !W.ViaRet)
              Prim.push_back({W.Seq, "cell: " + W.Note});
          llvm::sort(Prim);
          for (auto &[Sq, N] : Prim)
            errs() << "cheri-contract-trace: fu-source seq=" << Sq << " " << N << "\n";
        }
        for (unsigned O : FEscList) {
          errs() << "cheri-contract-trace: escaped " << fname(O) << ": " << FEscWhy.lookup(O) << "\n";
          // RC-39: the kind of the escape that started it (shallow)
          const Value *OV = FObj[O];
          errs() << "cheri-contract-trace:   escape-kind: "
                 << (isa<Function>(OV) ? "function" : FConst[O] ? "const" : isa<GlobalVariable>(OV) ? "global" : "stack/heap")
                 << " " << fescRoot(O, 1000) << "\n";
          // the address of the store that made it escape, when that was unknown
          for (unsigned H = O, N = 0; H && N < 64; ++N) {
            auto It = FEscByMap.find(H);
            if (It == FEscByMap.end())
              break;
            if (It->second.Holder) {
              H = It->second.Holder;
              continue;
            }
            if (auto *SI = dyn_cast_or_null<StoreInst>(It->second.I); SI && It->second.ViaDst && !It->second.Dst) {
              errs() << "cheri-contract-trace:   escape-store " << locOf(SI) << " in " << SI->getFunction()->getName()
                     << " ptr: " << froot(SI->getPointerOperand()) << "\n";
              errs() << "cheri-contract-trace:   escape-store-why:" << fexplain2(SI->getPointerOperand()) << "\n";
            }
            break;
          }
        }
        for (auto &[W, N] : Why)
          errs() << "cheri-contract-trace: open indirect calls: " << N << " " << W << "\n";
        for (auto &[CB, Ts] : FResolved) {
          errs() << "cheri-contract-trace: resolved " << locOf(CB) << " ->";
          for (Function *T : Ts)
            errs() << " " << T->getName();
          errs() << "\n";
        }
      }
    }
    DemandHook = nullptr;
    DemandForward = nullptr;
    ProvingContracts = false;
    CurContracts = nullptr;
    ClobberSkip = nullptr;
    ModSkip = nullptr;
    for (auto &[C, W] : FDead) {
      std::string K = W.substr(0, W.find(':'));
      ++FieldBlock[K];
    }
  }

  // ---- proof trace ----------------------------------------------------------
  std::string tname(const MDNode *T) {
    if (T && T->getNumOperands())
      if (auto *S = dyn_cast<MDString>(T->getOperand(0)))
        return S->getString().str();
    return "?";
  }
  std::string clsDesc(unsigned C) {
    std::string S;
    raw_string_ostream OS(S);
    OS << "class#" << C;
    if (P.isU(C))
      OS << " (escaped)";
    if (const Value *V = P.Site[C]) {
      OS << " e.g. ";
      if (auto *I = dyn_cast<Instruction>(V))
        OS << (isa<AllocaInst>(I) ? "alloca %" : "heap ")
           << I->getName() << " in " << locOf(I);
      else
        OS << "@" << V->getName();
    }
    return S;
  }
  std::string notes(const std::vector<std::string> &N) {
    std::string S;
    for (const std::string &X : N)
      S += (S.empty() ? "" : " <- ") + X;
    return S.empty() ? "direct" : S;
  }
  void trace() {
    raw_ostream &OS = errs();
    OS << "cheri-contract-trace: points-to classes=" << P.Par.size()
       << " roots=" << Roots.size() << " reachable_fns=" << Reach.size()
       << " escaped_fns=" << P.Fns[P.find(P.U)].size()
       << " outside_writes=" << OutsideWrites;
    if (FirstOutside)
      OS << " first_outside_writer=" << locOf(FirstOutside);
    OS << "\n";
    std::vector<std::string> N;
    PNotes = &N;
    auto Site = [&](CallBase *CB, auto Fn) {
      N.clear();
      bool R = Fn();
      return std::make_pair(R, notes(N));
    };
    for (auto &[F, A, Q, E] : Hyp.End) {
      OS << "cheri-contract-trace: PROVED arg-end " << F->getName() << "(p=" << A
         << ", e=" << Q << ", esz=" << E << "); establish at every call:\n";
      for (CallBase *CB : CallsOf[const_cast<Function *>(F)]) {
        auto [R, W] = Site(CB, [&, A = A, Q = Q, E = E] { return siteEnd(CB, A, Q, E); });
        OS << "  call in " << locOf(CB) << ": " << W << "\n";
      }
      OS << "  preserve: p and e are SSA arguments (immutable in the callee); "
            "the object's extent cannot shrink while it lives\n";
    }
    for (auto &[F, A, Nn, E] : Hyp.Count) {
      OS << "cheri-contract-trace: PROVED arg-count " << F->getName() << "(p=" << A
         << ", n=" << Nn << ", esz=" << E << "); establish at every call:\n";
      for (CallBase *CB : CallsOf[const_cast<Function *>(F)]) {
        auto [R, W] = Site(CB, [&, A = A, Nn = Nn, E = E] { return siteCount(CB, A, Nn, E); });
        OS << "  call in " << locOf(CB) << ": " << W << "\n";
      }
      OS << "  preserve: SSA arguments\n";
    }
    for (auto &[F, Nn] : Hyp.NonNeg)
      OS << "cheri-contract-trace: PROVED arg-nonneg " << F->getName() << "(n="
         << Nn << ") at " << CallsOf[const_cast<Function *>(F)].size() << " call(s)\n";
    for (const FCand &C : FCands) {
      if (FDead.count(C))
        continue;
      Pres Pr;
      classBlock(C, &Pr);
      OS << "cheri-contract-trace: PROVED field-" << (C.End ? "end " : "count ")
         << tname(C.T) << " B=" << C.Bo << (C.End ? " E=" : " L=") << C.Lo
         << " esz=" << C.Esz << " in " << clsDesc(C.Cls) << "\n";
      for (const WRec *W : ByCls[C.Cls]) {
        N.clear();
        std::string Why;
        if (W->K == W_Store) {
          Value *Rt;
          int64_t G, F;
          if (!fieldAt(W->I, C.T, Rt, G, F) || (F != C.Bo && F != C.Lo))
            continue;
          Why = storeOK(C, cast<StoreInst>(W->I), F);
          OS << "  establish/update: store in " << locOf(W->I) << ": "
             << notes(N) << "\n";
        } else if (W->K == W_MemCpy &&
                   !tooSmall(cast<AnyMemTransferInst>(W->I)->getRawDest(), C.Need)) {
          copyOK(C, cast<AnyMemTransferInst>(W->I));
          OS << "  establish: memcpy in " << locOf(W->I) << ": " << notes(N) << "\n";
        }
      }
      OS << "  preserve: " << (P.isU(C.Cls) ? "escaped but no outside writer; "
                                             : "not reachable by outside code; ")
         << Pr.FieldStores << " field store(s) checked above, " << Pr.TbaaApart
         << " other write(s) separated by TBAA, " << Pr.Small
         << " too small, " << Pr.Copies << " whole-object copies; writers:";
      unsigned K = 0;
      for (const std::string &W : Pr.Writers)
        if (K++ < 8)
          OS << " " << W;
      OS << (Pr.Writers.size() > 8 ? " ..." : "") << "\n";
    }
    // refused: one line per (class, T, B, L), the first blocker
    for (auto &[C, W] : FDead)
      OS << "cheri-contract-trace: REFUSED field-" << (C.End ? "end " : "count ")
         << tname(C.T) << " B=" << C.Bo << (C.End ? " E=" : " L=") << C.Lo
         << " esz=" << C.Esz << " in " << clsDesc(C.Cls) << ": " << W << "\n";
    PNotes = nullptr;
  }

  void emit() {
    LLVMContext &Ctx = M.getContext();
    auto I32 = [&](uint64_t V) {
      return ConstantAsMetadata::get(ConstantInt::get(Type::getInt32Ty(Ctx), V));
    };
    auto I64 = [&](uint64_t V) {
      return ConstantAsMetadata::get(ConstantInt::get(Type::getInt64Ty(Ctx), V));
    };
    DenseMap<const Function *, SmallVector<Metadata *, 4>> Per;
    for (auto &[F, A, N, E] : Hyp.Count)
      Per[F].push_back(MDNode::get(Ctx, {MDString::get(Ctx, "count"), I32(A), I32(N), I64(E)}));
    for (auto &[F, A, N, E] : Hyp.End)
      Per[F].push_back(MDNode::get(Ctx, {MDString::get(Ctx, "end"), I32(A), I32(N), I64(E)}));
    for (auto &[F, N] : Hyp.NonNeg)
      Per[F].push_back(MDNode::get(Ctx, {MDString::get(Ctx, "nonneg"), I32(N)}));
    for (auto &[F, A, K] : Hyp.Ext)
      Per[F].push_back(MDNode::get(Ctx, {MDString::get(Ctx, "extent"), I32(A), I64(K)}));
    for (auto &[F, Q, E] : Hyp.RetEnd)
      Per[F].push_back(MDNode::get(Ctx, {MDString::get(Ctx, "ret_end"), I32(Q), I64(E)}));
    for (auto &[F, Si, Q, E] : Hyp.SlotEnd)
      Per[F].push_back(
          MDNode::get(Ctx, {MDString::get(Ctx, "slot_end"), I32(Si), I32(Q), I64(E)}));
    for (auto &[F, L] : Per)
      const_cast<Function *>(F)->setMetadata("cheri.contracts", MDNode::get(Ctx, L));
    if (ContractInv)
      emitInv();
    DenseMap<const Instruction *, SmallVector<Metadata *, 2>> PerL;
    for (auto &[L, End, T, Bo, Lo, E] : ContractInv ? decltype(Hyp.LFact)()
                                                    : Hyp.LFact)
      PerL[L].push_back(MDNode::get(
          Ctx, {MDString::get(Ctx, End ? "end" : "count"), const_cast<MDNode *>(T),
                I64(Bo), I64(Lo), I64(E)}));
    for (auto &[L, Ms] : PerL)
      const_cast<Instruction *>(L)->setMetadata("cheri.ffact", MDNode::get(Ctx, Ms));
    DenseMap<const Instruction *, SmallVector<Metadata *, 2>> PerD;
    for (auto &[L, End, D, E] : Hyp.DFact)
      PerD[L].push_back(MDNode::get(
          Ctx, {MDString::get(Ctx, End ? "end" : "count"), I64(D), I64(E)}));
    for (auto &[L, Ms] : PerD)
      const_cast<Instruction *>(L)->setMetadata("cheri.dfact", MDNode::get(Ctx, Ms));
  }

  // [LLM-generated] RC-66: s0.4 draft 2.5'/2.8: one !cheri.inv record per
  // struct type (TBAA base type node) with the field pairs proved for every
  // object of the type (an item refused for any points-to class of the type
  // is not an item; status per type). Items in the "mem.fields" grammar.
  unsigned InvTypes = 0, InvItems = 0, InvTypesRefused = 0, InvUpgraded = 0;
  void emitInv() {
    LLVMContext &Ctx = M.getContext();
    std::map<std::tuple<const MDNode *, bool, int64_t, int64_t, uint64_t>, bool>
        Items; // -> proved in every class
    for (const FCand &C : FCands) {
      auto [It, New] = Items.insert({{C.T, C.End, C.Bo, C.Lo, C.Esz}, true});
      It->second &= !FDead.count(C);
    }
    // records in type-name order (stable output across runs)
    std::map<std::pair<StringRef, const MDNode *>, std::vector<std::string>> PerT;
    std::set<const MDNode *> AnyT;
    for (auto &[K, Ok] : Items) {
      auto [T, End, Bo, Lo, E] = K;
      AnyT.insert(T);
      if (!Ok)
        continue;
      PerT[{FCand::tkey(T), T}].push_back("p=" + std::to_string(Bo) + (End ? ",e=@" : ",n=@") +
                        std::to_string(Lo) + ",esz=" + std::to_string(E) +
                        ",acc=rw,ornull");
    }
    InvTypesRefused = AnyT.size() - PerT.size();
    NamedMDNode *NM = M.getOrInsertNamedMetadata("cheri.inv");
    Type *I64 = Type::getInt64Ty(Ctx);
    // [LLM-generated] RC-66 step 8 (draft 2.8, 4.3): an assumed record
    // (clang cheri_span_fields, org=src/spec) is a hypothesis. It is
    // upgraded to st=proved,org=infer when every one of its items is a plain
    // span item (p=,e=@|n=@ (64-bit),esz=; no b=, r=, if=, widths or other
    // keys) that this run proved for every class of the record's TBAA type
    // (the same per-type rule, D1, as the records below; an item with no
    // candidate is not proved). The items are rewritten in the proved form
    // (",acc=rw,ornull": the proof allows a null pair) and the TID
    // recomputed; anything else leaves the record assumed (still checked).
    for (unsigned RI = 0, RN = NM->getNumOperands(); RI < RN; ++RI) {
      MDNode *R = NM->getOperand(RI);
      if (R->getNumOperands() != 6)
        continue;
      auto *T = dyn_cast_or_null<MDNode>(R->getOperand(3).get());
      auto *Nm = dyn_cast<MDString>(R->getOperand(1));
      auto *Its = dyn_cast<MDString>(R->getOperand(4));
      auto *St = dyn_cast<MDString>(R->getOperand(5));
      if (!T || !Nm || !Its || !St || !St->getString().contains("st=assumed"))
        continue;
      SmallVector<StringRef, 4> Is;
      Its->getString().split(Is, ';');
      std::vector<std::string> Out;
      bool Up = !Is.empty();
      for (StringRef I : Is) {
        int64_t Bo = -1, Lo = -1;
        uint64_t E = 0;
        bool End = false, Kn = false;
        SmallVector<StringRef, 6> Ks;
        I.split(Ks, ',');
        for (StringRef K : Ks) {
          K = K.trim();
          if (K.consume_front("p="))
            Up &= !K.getAsInteger(10, Bo);
          else if (K.consume_front("e=@")) {
            Up &= !K.getAsInteger(10, Lo) && !Kn;
            End = Kn = true;
          } else if (K.consume_front("n=@")) {
            Up &= !K.getAsInteger(10, Lo) && !Kn;
            Kn = true;
          } else if (K.consume_front("esz="))
            Up &= !K.getAsInteger(10, E);
          else
            Up = false;
        }
        auto It = Items.find({T, End, Bo, Lo, E});
        Up &= Kn && Bo >= 0 && Lo >= 0 && E && It != Items.end() && It->second;
        if (!Up)
          break;
        Out.push_back("p=" + std::to_string(Bo) + (End ? ",e=@" : ",n=@") +
                      std::to_string(Lo) + ",esz=" + std::to_string(E) +
                      ",acc=rw,ornull");
      }
      if (!Up)
        continue;
      std::string NIts = join(Out, ";");
      uint64_t Size = 0;
      if (auto *CI = mdconst::dyn_extract<ConstantInt>(R->getOperand(2)))
        Size = CI->getZExtValue();
      uint64_t Tid = xxh3_64bits(Nm->getString().str() + "|" +
                                 std::to_string(Size) + "|" + NIts);
      NM->setOperand(RI, MDNode::get(
          Ctx, {ConstantAsMetadata::get(ConstantInt::get(I64, Tid)), Nm,
                R->getOperand(2), T, MDString::get(Ctx, NIts),
                MDString::get(Ctx, "st=proved,org=infer")}));
      ++InvUpgraded;
    }
    for (auto &[TK, Ls] : PerT) {
      const MDNode *T = TK.second;
      std::string Name;
      if (T->getNumOperands() && isa<MDString>(T->getOperand(0)))
        Name = cast<MDString>(T->getOperand(0))->getString().str();
      std::string Its = join(Ls, ";");
      // the type id: the name and the offsets the items use (s0.4 2.5')
      uint64_t Tid = xxh3_64bits(Name + "|" + Its);
      NM->addOperand(MDNode::get(
          Ctx, {ConstantAsMetadata::get(ConstantInt::get(I64, Tid)),
                MDString::get(Ctx, Name),
                ConstantAsMetadata::get(ConstantInt::get(I64, 0)),
                const_cast<MDNode *>(T), MDString::get(Ctx, Its),
                MDString::get(Ctx, "st=proved,org=infer")}));
      ++InvTypes;
      InvItems += Ls.size();
    }
  }

  unsigned provenFields(bool End) {
    unsigned N = 0;
    for (const FCand &C : FCands)
      if (C.End == End && !FDead.count(C))
        ++N;
    return N;
  }
  void report() {
    if (!InferStats && InferStatsOut.empty())
      return;
    std::string Line;
    raw_string_ostream OS(Line);
    unsigned FC = provenFields(false), FE = provenFields(true);
    OS << "cheri-contract-facts: " << M.getModuleIdentifier()
       << " fns_internal=" << FnsInternal << " fns_blocked=" << FnsBlocked
       << " cand_count=" << CandCount << " count=" << Hyp.Count.size()
       << " cand_end=" << CandEnd << " end=" << Hyp.End.size()
       << " cand_nonneg=" << CandNN << " nonneg=" << Hyp.NonNeg.size()
       << " cand_field_count=" << CandFC << " field_count=" << FC
       << " cand_field_end=" << CandFE << " field_end=" << FE
       << " fact_loads=" << Hyp.LFact.size() << " pt_nodes=" << P.Par.size()
       << " reach_fns=" << Reach.size() << " outside_writes=" << OutsideWrites;
    if (ContractInv)
      OS << " inv_types=" << InvTypes << " inv_items=" << InvItems
         << " inv_types_refused=" << InvTypesRefused
         << " inv_upgraded=" << InvUpgraded;
    if (ContractParamPairs)
      OS << " cand_extent=" << CandExt << " extent=" << Hyp.Ext.size()
             << " cand_ret_end=" << CandRet << " ret_end=" << Hyp.RetEnd.size();
    if (modRefOn())
      OS << " modref_queries=" << ModQueries << " modref_no=" << ModNo
         << " cand_slot_end=" << CandSlot << " slot_end=" << Hyp.SlotEnd.size();
    if (ContractDemand)
      OS << " demand_reads=" << DCands.size() << " demand_proved=" << Hyp.DFact.size();
    if (ContractDevirt) {
      unsigned NE = 0;
      for (unsigned O = 1; O < FObj.size(); ++O)
        NE += FEsc[O];
      OS << " fs_objects=" << FObj.size() - 1 << " fs_escaped=" << NE << " fs_rounds=" << FRounds
         << " icalls_resolved=" << FResolved.size() << " icalls_open=" << FUnresolved.size();
      if (ContractHeapContext) // RC-37
        OS << " fs_alloc_wrappers=" << FWrapSite.size() << " fs_heap_copies=" << FCloneOf.size();
      if (ContractEscNarrow) // RC-43
        OS << " fs_recv_narrowed=" << FRecvCalls.size()
           << " icalls_guarded=" << FGuardCallees.size();
      if (ContractFSCap && ContractFSCap.getNumOccurrences()) // RC-37; RC-38: when given
        OS << " fs_cap_sets=" << FCapSets << " fs_cap_escaped=" << FCapEsc;
    }
    if (CurSpec) { // RC-44
      unsigned PC = 0, SC = 0, Sites = 0, SFail = 0, SMay = 0, ArSkip = 0, Unseen = 0;
      std::set<const Function *> Fs;
      for (const SpecUse &U : SpecUses) {
        Fs.insert(U.F);
        (U.Slot ? SC : PC) += U.checked();
        Sites += U.Sites;
        for (char K : U.Kind)
          (K == 'm' ? SMay : SFail) += 1;
        ArSkip += U.ArSkip;
        Unseen += !U.Unseen.empty();
      }
      OS << " spec_records=" << CurSpec->Records << " spec_fns=" << Fs.size()
         << " spec_pairs=" << CurSpec->Pair.size() << " spec_pairs_checked=" << PC
         << " spec_slots=" << CurSpec->Slot.size() << " spec_slots_checked=" << SC
         << " spec_sites=" << Sites << " spec_site_fail=" << SFail
         << " spec_site_fail_may=" << SMay << " spec_site_arity_skip=" << ArSkip
         << " spec_unseen_callers=" << Unseen << " spec_sso=" << CurSpec->SSO.size()
         << " spec_sso_stores=" << SpecStores << " spec_sso_stores_checked=" << SpecStoresOk
         << " spec_sso_cap_stores=" << SpecStoresCap
         << " spec_bad=" << CurSpec->BadLines + CurSpec->FnBadArgs;
      if (ContractSpecChecks) { // [LLM-generated] RC-45
        unsigned PR = 0, SR = 0, St = 0;
        for (const SpecUse &U : SpecUses) {
          (U.Slot ? SR : PR) += U.RtChecked;
          St += U.Stores;
        }
        OS << " spec_pairs_rt=" << PR << " spec_slots_rt=" << SR
           << " spec_slot_stores_rt=" << St
           << " spec_dropped=" << SpecRtDropped.size();
      }
    }
    // RC-40 (RC-51: with -cheri-contract-devirt=false the slots, on by
    // default, never run: no stats, as before)
    if (ContractVCallSlots &&
        (ContractDevirt || ContractVCallSlots.getNumOccurrences()))
      OS << " icalls_vslots=" << FVSCalls.size() << " vslots_aps=" << FVSAPs.size()
         << " vslots_ok=" << (FVSBuilt ? (FVSOk ? 1 : 0) : 2);
    if (ContractCFI)
      OS << " icalls_cfi=" << CFICallees.size() << " icalls_cfi_used=" << CFIUsed
         << " icalls_cfi_capped=" << CFICapped
         << " icalls_cfi_narrowed=" << CFINarrowed;
    for (auto &[W, N] : FieldBlock) {
      std::string K = W;
      for (char &Ch : K)
        if (!isalnum(Ch))
          Ch = '_';
      OS << " fblock_" << K << "=" << N;
    }
    OS << "\n";
    if (InferStats)
      errs() << Line;
    if (CurSpec && (InferStats || ContractTrace)) // RC-44
      specPrint(errs());
    if (!InferStatsOut.empty()) {
      std::error_code EC;
      raw_fd_ostream F(InferStatsOut, EC, sys::fs::OF_Append | sys::fs::OF_Text);
      if (!EC)
        F << Line;
    }
  }
};

// Read proven contracts back from metadata (the recognizer's view).
ContractSet readContracts(Module &M) {
  ContractSet C;
  for (Function &F : M) {
    MDNode *N = F.getMetadata("cheri.contracts");
    if (!N)
      continue;
    for (const MDOperand &Op : N->operands()) {
      auto *E = dyn_cast<MDNode>(Op);
      if (!E || E->getNumOperands() < 2)
        continue;
      auto *K = dyn_cast<MDString>(E->getOperand(0));
      auto Int = [&](unsigned I) {
        return mdconst::extract<ConstantInt>(E->getOperand(I))->getZExtValue();
      };
      if (!K)
        continue;
      if (K->getString() == "nonneg")
        C.NonNeg.insert({&F, unsigned(Int(1))});
      else if (E->getNumOperands() == 4 && K->getString() == "count")
        C.Count.insert({&F, unsigned(Int(1)), unsigned(Int(2)), Int(3)});
      else if (E->getNumOperands() == 4 && K->getString() == "end")
        C.End.insert({&F, unsigned(Int(1)), unsigned(Int(2)), Int(3)});
      else if (E->getNumOperands() == 3 && K->getString() == "extent")
        C.Ext.insert({&F, unsigned(Int(1)), Int(2)});
      else if (E->getNumOperands() == 3 && K->getString() == "ret_end")
        C.RetEnd.insert({&F, unsigned(Int(1)), Int(2)});
      else if (E->getNumOperands() == 4 && K->getString() == "slot_end")
        C.SlotEnd.insert({&F, unsigned(Int(1)), unsigned(Int(2)), Int(3)});
    }
  }
  // [LLM-generated] Round 12: pairs proven at a read.
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (MDNode *N = I.getMetadata("cheri.dfact"))
        for (const MDOperand &Op : N->operands()) {
          auto *E = dyn_cast<MDNode>(Op);
          if (!E || E->getNumOperands() != 3)
            continue;
          auto *K = dyn_cast<MDString>(E->getOperand(0));
          if (!K)
            continue;
          auto Int = [&](unsigned J) {
            return mdconst::extract<ConstantInt>(E->getOperand(J))->getSExtValue();
          };
          C.DFact.insert({&I, K->getString() == "end", Int(1), uint64_t(Int(2))});
        }
  // [LLM-generated] Round 11: field facts on the loads where they hold.
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (MDNode *N = I.getMetadata("cheri.ffact"))
        for (const MDOperand &Op : N->operands()) {
          auto *E = dyn_cast<MDNode>(Op);
          if (!E || E->getNumOperands() != 5)
            continue;
          auto *K = dyn_cast<MDString>(E->getOperand(0));
          auto *T = dyn_cast<MDNode>(E->getOperand(1));
          if (!K || !T)
            continue;
          auto Int = [&](unsigned J) {
            return mdconst::extract<ConstantInt>(E->getOperand(J))->getSExtValue();
          };
          C.LFact.insert({&I, K->getString() == "end", T, Int(2), Int(3),
                          uint64_t(Int(4))});
        }
  // [LLM-generated] RC-66: s0.4 draft object invariants. Proved records give
  // items; assumed ones (and old !cheri.layout entries, one assumed span
  // each) are only counted: an assumed record never pairs.
  if (ContractInv) {
    if (NamedMDNode *NM = M.getNamedMetadata("cheri.inv"))
      for (MDNode *R : NM->operands()) {
        if (R->getNumOperands() != 6)
          continue;
        auto *T = dyn_cast_or_null<MDNode>(R->getOperand(3).get());
        auto *Its = dyn_cast<MDString>(R->getOperand(4));
        auto *St = dyn_cast<MDString>(R->getOperand(5));
        if (!T || !Its || !St)
          continue;
        if (!St->getString().contains("st=proved")) {
          ++C.InvAssumed;
          continue;
        }
        SmallVector<StringRef, 4> Is;
        Its->getString().split(Is, ';');
        for (StringRef I : Is) {
          int64_t Bo = -1, Lo = -1;
          uint64_t E = 0;
          bool End = false, Rel = false;
          SmallVector<StringRef, 6> Ks;
          I.split(Ks, ',');
          for (StringRef K : Ks) {
            if (K.consume_front("p="))
              K.getAsInteger(10, Bo);
            else if (K.consume_front("n=@"))
              K.getAsInteger(10, Lo);
            else if (K.consume_front("e=@")) {
              K.getAsInteger(10, Lo);
              End = true;
            } else if (K.consume_front("esz="))
              K.getAsInteger(10, E);
            else if (K.starts_with("r=") || K.starts_with("if="))
              Rel = true; // relations and guarded items: not used yet
          }
          if (!Rel && Bo >= 0 && Lo >= 0 && E)
            C.Inv.insert({T, End, Bo, Lo, E});
        }
      }
    if (NamedMDNode *NM = M.getNamedMetadata("cheri.layout"))
      C.InvAssumed += NM->getNumOperands();
  }
  if (NamedMDNode *NM = M.getNamedMetadata("cheri.field.contracts"))
    for (MDNode *E : NM->operands()) {
      if (E->getNumOperands() != 5)
        continue;
      auto *K = dyn_cast<MDString>(E->getOperand(0));
      auto *T = dyn_cast<MDNode>(E->getOperand(1));
      if (!K || !T)
        continue;
      auto Int = [&](unsigned I) {
        return mdconst::extract<ConstantInt>(E->getOperand(I))->getSExtValue();
      };
      (K->getString() == "end" ? C.FEnd : C.FCount)
          .insert({T, Int(2), Int(3), uint64_t(Int(4))});
    }
  return C;
}
} // namespace

// [LLM-generated] RC-58: the recorded run-time checks are handed to the
// CHERI lowering (CheriSpecLowering, which CheriBoundsLowering runs first)
// as facts, after the prover and the recognizer, which so never see the
// checks; the capability reads, traps, narrows and slot store proofs are
// its decisions. In recording order (seq, per batch: !cheri.spec.rt's node
// count before this one, in bits 32..):
//  - each check but an entry check: llvm.mem.fact ["mem.span"(B, E, i64 esz,
//    i64 info, i64 seq[, X, S])] just before its instruction (info: the
//    kind, EndOk << 8, CHKO_Spec << CHKF_OriginShift; RC-58 vector
//    candidates: the candidate << 32, IfFail << 9);
//  - !cheri.spec.span: !{"entry", F, arg, end arg, esz, seq} per entry
//    check, and F's spec pairs ("pair": the entry pairs kept, checked at
//    every caller or at entry) and slots ("slot") as !{kind, F, arg, end
//    arg, esz} (all functions, also bodiless callees);
//  - !cheri.spec.rt: one node per batch ("vec" with -cheri-contract-spec-vec);
//  - RC-58 vector candidates (specVec): !cheri.spec.use !{cand...} on each
//    candidate's use (the check's branch), and !cheri.spec.vec !{site, cand,
//    kind without it} per check labeled by one (from apply).
static bool emitSpecFacts(Module &M) {
  LLVMContext &Ctx = M.getContext();
  Type *I64 = Type::getInt64Ty(Ctx);
  auto MI = [&](uint64_t V) {
    return ConstantAsMetadata::get(ConstantInt::get(I64, V));
  };
  NamedMDNode *RT = M.getOrInsertNamedMetadata("cheri.spec.rt");
  NamedMDNode *Sp = M.getOrInsertNamedMetadata("cheri.spec.span");
  uint64_t Batch = uint64_t(RT->getNumOperands()) << 32;
  RT->addOperand(
      MDNode::get(Ctx, {MDString::get(
                           Ctx, ContractSpecVec || (CurSpec && CurSpec->InvVec)
                                    ? "vec"
                                    : "")}));
  Function *FactF = Intrinsic::getOrInsertDeclaration(&M, Intrinsic::mem_fact);
  for (unsigned I = 0, N = SpecRtChecks.size(); I < N; ++I) {
    const SpecRt &C = SpecRtChecks[I];
    if (C.Kind == 'e') {
      Sp->addOperand(MDNode::get(
          Ctx, {MDString::get(Ctx, "entry"),
                ConstantAsMetadata::get(C.At->getFunction()),
                MI(cast<Argument>(C.B)->getArgNo()),
                MI(cast<Argument>(C.E)->getArgNo()), MI(C.Esz),
                MI(Batch | I)}));
      continue;
    }
    SmallVector<Value *, 7> In{
        C.B, C.E, ConstantInt::get(I64, C.Esz),
        ConstantInt::get(I64, uint64_t(uint8_t(C.Kind)) |
                                  (C.EndOk ? 0x100 : 0) |
                                  (C.IfFail ? 0x200 : 0) |
                                  (memannot::CHKO_Spec
                                   << memannot::CHKF_OriginShift) |
                                  (C.Cand << 32)),
        ConstantInt::get(I64, Batch | I)};
    if (C.X) {
      In.push_back(C.X);
      In.push_back(C.S);
    }
    CallInst::Create(FactF, {}, {OperandBundleDef(memannot::TagSpan.str(), In)},
                     "", C.At->getIterator());
  }
  for (bool Slot : {false, true})
    for (auto &[Fc, A, Q, E] : Slot ? CurSpec->Slot : CurSpec->Pair)
      Sp->addOperand(MDNode::get(
          Ctx, {MDString::get(Ctx, Slot ? "slot" : "pair"),
                ConstantAsMetadata::get(const_cast<Function *>(Fc)), MI(A),
                MI(Q), MI(E)}));
  SpecRtChecks.clear();
  SpecRtSeen.clear();
  return true;
}

void memannot::emitInferStatsLine(StringRef Line) {
  if (InferStats)
    errs() << Line;
  if (!InferStatsOut.empty()) {
    std::error_code EC;
    raw_fd_ostream F(InferStatsOut, EC, sys::fs::OF_Append | sys::fs::OF_Text);
    if (!EC)
      F << Line;
  }
}

bool memannot::moduleHasContractSpec(Module &M) {
  // [LLM-generated] RC-64 item 3: any "cheri.spec v1" record at all
  for (GlobalVariable &GV : M.globals())
    if (GV.getSection() == "llvm.metadata" && GV.hasInitializer())
      if (auto *CD = dyn_cast<ConstantDataSequential>(GV.getInitializer()))
        if (CD->isCString() &&
            CD->getAsCString().starts_with("cheri.spec v1\n"))
          return true;
  return false;
}

bool memannot::runCheriContractFacts(Module &M) {
  // [LLM-generated] RC-44: the spec records (when not loaded by the caller)
  std::unique_ptr<SpecDB> OwnSpec;
  if (ContractSpec && !CurSpec) {
    OwnSpec = loadSpec(M);
    CurSpec = OwnSpec.get();
    SpecRtChecks.clear();
    SpecRtSeen.clear();
    SpecSSOStatic = false;
  }
  if (NamedMDNode *NM = M.getNamedMetadata("cheri.field.contracts"))
    M.eraseNamedMetadata(NM);
  // [LLM-generated] RC-66: the inferred records are rewritten (a record from
  // another producer is kept)
  if (NamedMDNode *NM = M.getNamedMetadata("cheri.inv")) {
    SmallVector<MDNode *, 8> Keep;
    for (MDNode *R : NM->operands())
      if (R->getNumOperands() != 6 || !isa<MDString>(R->getOperand(5)) ||
          !cast<MDString>(R->getOperand(5))->getString().contains("org=infer"))
        Keep.push_back(R);
    NM->clearOperands();
    for (MDNode *R : Keep)
      NM->addOperand(R);
  }
  for (Function &F : M) {
    F.setMetadata("cheri.contracts", nullptr);
    for (Instruction &I : instructions(F)) {
      I.setMetadata("cheri.ffact", nullptr);
      I.setMetadata("cheri.dfact", nullptr);
    }
  }
  ContractProver P(M);
  P.run();
  P.emit();
  P.report();
  if (OwnSpec) {
    // [LLM-generated] RC-45: on its own, the pass emits its checks
    if (ContractSpecChecks)
      emitSpecFacts(M);
    CurSpec = nullptr;
  }
  return true;
}

bool memannot::cheriContractInvEnabled() { return ContractInv; }

// [LLM-generated] RC-67 (temporal ABI t0.2 3.1, 5.1, 8.1): ownership transfer
// inferred from C/C++ bodies and written on signatures as "mem.own" facts
// with st=proved,org=infer, so they cross function boundaries (callers'
// proofs read the callees' facts; per-file facts reach LTO with the
// definition). IR-level only: nothing here decides a CHERI action (the late
// stage reads the facts, rule T1).
//  - k=consume on a pointer parameter A of an exact definition when every
//    path from entry to a ret or resume ends A's allocation first: a call
//    that frees A (getFreedOperand / an allocptr argument / a "mem.free"
//    bundle with st=proved), or passes A to a direct callee's parameter that
//    is k=consume,st=proved; an edge on which A is null (br on A ==/!= null)
//    counts (consuming null is vacuous). An instruction that may unwind
//    before the free refuses (the unwind path keeps the block). fam= when
//    every free names one allocator family.
//  - k=own,uniq on a pointer return of an exact definition when every
//    returned value (through phi/select/casts) is null, a fresh allocation
//    (isAllocLikeFn) or the k=own,st=proved return of a direct callee, and no
//    such allocation is captured (stored, passed to a capturing parameter;
//    returning is not a capture), freed, or passed to an allocptr/consume
//    parameter in this function: the caller then holds the only copy.
// RC-67 t0.3 (Rust semantics, ABI-TEMPORAL t0.3 3.1/5.1): consume is
// ownership transfer: besides a free or a move to a consume parameter, a
// path may end A by storing it into an object the function owns (a consume parameter, or an allocation that is
// returned as own).
// [LLM-generated] RC-78: returning A no longer ends A and a returned
// parameter is no longer an own return: in C/C++ (and for a borrow in Rust)
// it is a borrow of A returned to the caller (k=borrowed,from=aN).
// New kinds:
//  - k=borrow (shared, &T) on a pointer parameter that is never ended
//    (freed / moved), never captured (RC-78: returning it is not a capture), and
//    only read: its uses are loads, address arithmetic, compares, and calls
//    whose parameter is a proved borrow, a memory intrinsic's source, or
//    captures(none) + readonly.
//    [LLM-generated] RC-78: writes through the parameter are allowed too
//    when exclusivity is not proved (see k=borrow,mut); an unused pointer
//    parameter gets k=borrow.
//  - k=borrow,mut (exclusive, &mut T): the same but writes are allowed
//    (stores into it, memory intrinsic destinations, proved borrow,mut or
//    captures(none) + readonly/writeonly callee parameters), and every caller
//    is a direct call in this module (local linkage, no other use) passing an
//    identified object (alloca or noalias call) that no other argument of the
//    call is based on and that is not captured before the call.
//  - k=borrowed,from=aN on a pointer return when every returned value is null
//    or address arithmetic (GEP/casts, phi/select) on argument N, and N is
//    not ended (freed / moved) in the function.
// An existing assumed fact of the same kind is upgraded (st=proved,
// org=infer, its fam kept unless it conflicts); a proved one is kept; any
// other existing kind refuses. Facts are computed to a fixpoint from none
// (an inferred callee fact can only add proofs). Off by default; off leaves
// the module untouched.
static cl::opt<bool> TemporalOwn(
    "cheri-temporal-own", cl::init(false), cl::Hidden,
    cl::desc("RC-67: infer proved \"mem.own\" k=consume parameters and "
             "k=own,uniq returns from C/C++ bodies (temporal ABI t0.2 5.1)"));

namespace {
struct TemporalOwnInfer {
  Module &M;
  TargetLibraryInfoImpl TLII;
  TargetLibraryInfo TLI;
  std::map<std::string, unsigned> Refused;
  unsigned Consume = 0, Own = 0, Upgraded = 0, AssumedOwn = 0, ProvedOwn = 0,
           Frees = 0, ConsumeSites = 0, OwnSites = 0;
  // proved by this run (keys: function, arg index; ~0u is the return)
  std::set<std::pair<const Function *, unsigned>> PCons;
  DenseMap<const Function *, std::string> POwn; // -> family ("" = none)
  // RC-67 t0.3: proved borrows (true: mut) and borrowed-from returns
  std::map<std::pair<const Function *, unsigned>, bool> PBorrow;
  DenseMap<const Function *, unsigned> PFrom;
  DenseMap<const Function *, SmallPtrSet<const Value *, 4>> OwnLeaves;
  unsigned Borrow = 0, BorrowMut = 0, From = 0;
  std::string BadLeaf; // trace: the first returned value that is not fresh
  std::map<std::pair<const Function *, unsigned>, std::string> PConsFam;

  TemporalOwnInfer(Module &M)
      : M(M), TLII(M.getTargetTriple()), TLI(TLII) {}

  static const Value *strip(const Value *V) { return V->stripPointerCasts(); }
  // t0.3 (decision c, 2026-12-11): an ODR definition (linkonce_odr /
  // weak_odr, C++ inline functions) may be replaced only by a definition of
  // the same source, so ownership facts of its source meaning hold per file.
  static bool nonReplaceable(const Function &F) {
    return F.hasExactDefinition() || F.hasLinkOnceODRLinkage() ||
           F.hasWeakODRLinkage();
  }
  // ---- RC-67 step 3: libc ownership spec (assumed, org=spec) ----
  // Kinds per parameter ('b' borrow, 'm' borrow,mut, 'c' consume, '-' none)
  // and for the return ('o' own, 'f' borrowed,from=a0, 's' borrowed from a
  // static, '-' none). Written only on declarations that carry no "mem.own"
  // yet; never on call sites (the late FFI narrow reads call sites) and never
  // read as proved (t0.3 2.1/T1: a library spec is assumed). FILE* is a
  // shared borrow (stdio locks it: interior mutability, like &Mutex). No
  // fam= is written (see applyLibcSpec).
  // Excluded on purpose: regfree/globfree (free the internals of a caller-
  // owned struct: borrow,mut), realpath (returns its second argument when
  // non-null), strtok/strtok_r/basename/dirname (static or saved state),
  // getline/asprintf/getaddrinfo (ownership through an out parameter: not
  // expressible in t0.3), strtol & co. (store a pointer derived from arg 0).
  // t0.4 (RC-67 step 4): getline/getdelim, asprintf/vasprintf,
  // posix_memalign, getaddrinfo and the strtol family are now listed: their
  // output slots get entries in applyLibcOutSpec, their parameters the
  // borrows below (the slot pointer an exclusive borrow, 'm').
  struct LibcSpec {
    const char *Name, *Params, Ret;
  };
  static ArrayRef<LibcSpec> libcSpec() {
    static const LibcSpec T[] = {
        {"strlen", "b", '-'},     {"strnlen", "b-", '-'},
        {"strcmp", "bb", '-'},    {"strncmp", "bb-", '-'},
        {"strcasecmp", "bb", '-'}, {"strncasecmp", "bb-", '-'},
        {"strcoll", "bb", '-'},   {"memcmp", "bb-", '-'},
        {"bcmp", "bb-", '-'},     {"strspn", "bb", '-'},
        {"strcspn", "bb", '-'},   {"atoi", "b", '-'},
        {"atol", "b", '-'},       {"atoll", "b", '-'},
        {"atof", "b", '-'},       {"puts", "b", '-'},
        {"fputs", "bb", '-'},     {"printf", "b", '-'},
        {"fprintf", "bb", '-'},   {"vprintf", "b-", '-'},
        {"vfprintf", "bb-", '-'}, {"sprintf", "mb", '-'},
        {"snprintf", "m-b", '-'}, {"vsnprintf", "m-b-", '-'},
        {"vsprintf", "mb-", '-'}, {"fwrite", "b--b", '-'},
        {"fread", "m--b", '-'},   {"fflush", "b", '-'},
        {"fputc", "-b", '-'},     {"putc", "-b", '-'},
        {"fgetc", "b", '-'},      {"getc", "b", '-'},
        {"fgets", "m-b", 'f'},    {"ferror", "b", '-'},
        {"feof", "b", '-'},       {"fileno", "b", '-'},
        {"perror", "b", '-'},     {"write", "-b-", '-'},
        {"read", "-m-", '-'},     {"memcpy", "mb-", 'f'},
        {"memmove", "mb-", 'f'},  {"memset", "m--", 'f'},
        {"strcpy", "mb", 'f'},    {"strncpy", "mb-", 'f'},
        {"strcat", "mb", 'f'},    {"strncat", "mb-", 'f'},
        {"stpcpy", "mb", 'f'},    {"strchr", "b-", 'f'},
        {"strrchr", "b-", 'f'},   {"strstr", "bb", 'f'},
        {"strpbrk", "bb", 'f'},   {"memchr", "b--", 'f'},
        {"memrchr", "b--", 'f'},  {"stat", "bm", '-'},
        {"lstat", "bm", '-'},     {"fstat", "-m", '-'},
        {"open", "b-", '-'},      {"access", "b-", '-'},
        {"unlink", "b", '-'},     {"getenv", "b", 's'},
        {"strerror", "-", 's'},   {"qsort", "m---", '-'},
        {"fclose", "c", '-'},     {"pclose", "c", '-'},
        {"closedir", "c", '-'},   {"freeaddrinfo", "c", '-'},
        {"freeifaddrs", "c", '-'}, {"regfree", "m", '-'},
        {"globfree", "m", '-'},   {"free", "c", '-'},
        {"malloc", "-", 'o'},     {"calloc", "--", 'o'},
        {"realloc", "c-", 'o'},   {"reallocf", "c-", 'o'},
        {"strdup", "b", 'o'},     {"strndup", "b-", 'o'},
        {"fopen", "bb", 'o'},     {"fdopen", "-b", 'o'},
        {"popen", "bb", 'o'},     {"opendir", "b", 'o'},
        {"getline", "mmb", '-'},  {"getdelim", "mm-b", '-'},
        {"asprintf", "mb", '-'},  {"vasprintf", "mb-", '-'},
        {"posix_memalign", "m--", '-'}, {"getaddrinfo", "bbbm", '-'},
        {"strtol", "bm-", '-'},   {"strtoll", "bm-", '-'},
        {"strtoul", "bm-", '-'},  {"strtoull", "bm-", '-'},
        {"strtoimax", "bm-", '-'}, {"strtoumax", "bm-", '-'},
        {"strtod", "bm", '-'},    {"strtof", "bm", '-'},
        {"strtold", "bm", '-'},
        // [LLM-generated] ABI u0.2 5.3: C++ operator new / delete (Itanium,
        // 64-bit size_t), plain, nothrow, aligned and sized forms. Family from
        // memannot::libraryAllocFamily (aligned and array forms are their own
        // families, as in LLVM's MemoryBuiltins). The placement forms
        // (_ZnwmPv, _ZdlPvS_) allocate and free nothing and are not listed.
        {"_Znwm", "", 'o'},       {"_Znam", "", 'o'},
        {"_ZnwmRKSt9nothrow_t", "-", 'o'},
        {"_ZnamRKSt9nothrow_t", "-", 'o'},
        {"_ZnwmSt11align_val_t", "", 'o'},
        {"_ZnamSt11align_val_t", "", 'o'},
        {"_ZnwmSt11align_val_tRKSt9nothrow_t", "--", 'o'},
        {"_ZnamSt11align_val_tRKSt9nothrow_t", "--", 'o'},
        {"_ZdlPv", "c", '-'},     {"_ZdaPv", "c", '-'},
        {"_ZdlPvm", "c-", '-'},   {"_ZdaPvm", "c-", '-'},
        {"_ZdlPvRKSt9nothrow_t", "c-", '-'},
        {"_ZdaPvRKSt9nothrow_t", "c-", '-'},
        {"_ZdlPvSt11align_val_t", "c-", '-'},
        {"_ZdaPvSt11align_val_t", "c-", '-'},
        {"_ZdlPvmSt11align_val_t", "c--", '-'},
        {"_ZdaPvmSt11align_val_t", "c--", '-'},
        {"_ZdlPvSt11align_val_tRKSt9nothrow_t", "c--", '-'},
        {"_ZdaPvSt11align_val_tRKSt9nothrow_t", "c--", '-'},
        {"aligned_alloc", "--", 'o'},
    };
    return T;
  }
  unsigned SpecFacts = 0;
  std::set<std::string> SpecWouldClear; // per argument, not per iteration
  void applyLibcSpec() {
    StringMap<const LibcSpec *> Idx;
    for (const LibcSpec &E : libcSpec())
      Idx[E.Name] = &E;
    auto Put = [&](Function &F, std::optional<unsigned> ArgNo,
                   memannot::OwnFact::Kind K, bool Mut,
                   std::optional<unsigned> From, StringRef Fam) {
      AttributeSet AS = ArgNo ? F.getAttributes().getParamAttrs(*ArgNo)
                              : F.getAttributes().getRetAttrs();
      if (AS.hasAttribute(memannot::OwnAttr))
        return;
      memannot::OwnFact O;
      O.K = K;
      O.Mut = Mut;
      O.FromArg = From;
      O.Family = Fam.str();
      O.Status = memannot::FS_Assumed;
      O.Origin = memannot::FO_Spec;
      Attribute NA = Attribute::get(M.getContext(), memannot::OwnAttr,
                                    memannot::printOwn(O));
      if (ArgNo)
        F.addParamAttr(*ArgNo, NA);
      else
        F.addRetAttr(NA);
      ++SpecFacts;
    };
    for (Function &F : M) {
      if (!F.isDeclaration() || F.isIntrinsic())
        continue;
      auto It = Idx.find(F.getName());
      if (It == Idx.end())
        continue;
      const LibcSpec &E = *It->second;
      // [LLM-generated] ABI u0.2 5.2/5.5: allocator entries name their family
      // (malloc, _Znwm, _Znam and the aligned forms; realloc consumes and owns
      // in the same family). Other consume/own entries (fclose, fopen, ...)
      // free through no allocator and keep no fam=. A family on a consume
      // parameter makes the late passes treat the call as a may-free call:
      // only more clears, which an assumed fact may add.
      StringRef Fam = memannot::libraryAllocFamily(F.getName()).value_or("");
      for (unsigned I = 0; E.Params[I] && I < F.arg_size(); ++I) {
        if (!F.getArg(I)->getType()->isPointerTy())
          continue;
        switch (E.Params[I]) {
        case 'b':
          Put(F, I, memannot::OwnFact::K_Borrow, false, {}, "");
          break;
        case 'm':
          Put(F, I, memannot::OwnFact::K_Borrow, true, {}, "");
          break;
        case 'c':
          Put(F, I, memannot::OwnFact::K_Consume, false, {}, Fam);
          break;
        default:
          break;
        }
      }
      if (!F.getReturnType()->isPointerTy())
        continue;
      if (E.Ret == 'o')
        Put(F, std::nullopt, memannot::OwnFact::K_Own, false, {}, Fam);
      else if (E.Ret == 'f' && F.arg_size())
        Put(F, std::nullopt, memannot::OwnFact::K_Borrowed, false, 0u, "");
      else if (E.Ret == 's')
        Put(F, std::nullopt, memannot::OwnFact::K_Borrowed, false, {}, "");
    }
  }
  bool TrustSpec = false; // counterfactual only (SpecWouldClear)
  bool provedConsume(const Function *F, unsigned I) {
    if (PCons.count({F, I}))
      return true;
    if (I >= F->arg_size())
      return false;
    auto O = memannot::getOwn(F->getAttributes().getParamAttrs(I));
    return O && O->K == memannot::OwnFact::K_Consume &&
           O->Status == memannot::FS_Proved;
  }
  std::optional<bool> provedBorrow(const Function *F, unsigned I) {
    if (auto It = PBorrow.find({F, I}); It != PBorrow.end())
      return It->second;
    if (Optimistic && !F->isDeclaration() && OptCand.count({F, I}))
      return false; // treated as a shared borrow for this round
    if (I >= F->arg_size())
      return std::nullopt;
    auto O = memannot::getOwn(F->getAttributes().getParamAttrs(I));
    if (O && O->K == memannot::OwnFact::K_Borrow &&
        O->Status == memannot::FS_Proved)
      return O->Mut;
    return std::nullopt;
  }
  std::optional<std::string> provedOwn(const Function *F) {
    if (auto It = POwn.find(F); It != POwn.end())
      return It->second;
    auto O = memannot::getOwn(F->getAttributes().getRetAttrs());
    if (O && O->K == memannot::OwnFact::K_Own && O->Uniq &&
        O->Status == memannot::FS_Proved)
      return O->Family;
    return std::nullopt;
  }
  // Does CB end V's allocation (V stripped)? Family in Fam ("?" unknown).
  bool ends(const CallBase &CB, const Value *V, std::string &Fam) {
    if (auto B = CB.getOperandBundle(memannot::TagFree)) {
      if (!B->Inputs.empty() && strip(B->Inputs[0]) == V) {
        uint64_t Info = 0;
        if (B->Inputs.size() > 1)
          if (auto *CI = dyn_cast<ConstantInt>(B->Inputs[1]))
            Info = CI->getZExtValue();
        if (memannot::factStatus(Info) == memannot::FS_Proved) {
          Fam = "?";
          return true;
        }
      }
    }
    // [LLM-generated] ABI u0.2 5.2: when TLI does not name the family (no
    // alloc-family attribute, a module without a target triple), use the
    // library family table (memannot::callAllocFamily).
    // family from the library name only (no "alloc-family" attribute)
    auto FamOf = [&](const CallBase &C) -> std::string {
      if (const Function *CF = C.getCalledFunction())
        if (auto F = memannot::libraryAllocFamily(CF->getName()))
          return F->str();
      if (auto F = getAllocationFamily(&C, &TLI))
        if (!C.getFnAttr("alloc-family").isValid())
          return F->str();
      return "?";
    };
    if (const Value *FO = getFreedOperand(&CB, &TLI); FO && strip(FO) == V) {
      Fam = FamOf(CB);
      return true;
    }
    // Library deallocators by name (our library family table), so that a
    // module without a target triple is handled without the "allocptr"
    // parameter attribute.
    if (const Function *CF = CB.getCalledFunction();
        CF && !CB.isIndirectCall() && CB.arg_size() >= 1 &&
        strip(CB.getArgOperand(0)) == V) {
      StringRef N = CF->getName();
      if (N == "free" || N == "realloc" || N == "reallocf" ||
          ((N.starts_with("_ZdlPv") || N.starts_with("_ZdaPv")) &&
           !N.ends_with("S_"))) {
        if (auto F = memannot::libraryAllocFamily(N))
          Fam = F->str();
        else
          Fam = "?";
        return true;
      }
    }
    const Function *Callee = CB.getCalledFunction();
    for (unsigned I = 0, E = CB.arg_size(); I < E; ++I) {
      if (strip(CB.getArgOperand(I)) != V)
        continue;
      // "allockind(free)" / "allocptr" are front-end attributes and are not
      // premises; a user deallocator is recognised only through its proved
      // k=consume summary.
      if (Callee && !CB.isIndirectCall() && provedConsume(Callee, I)) {
        auto It = PConsFam.find({Callee, I});
        if (It != PConsFam.end())
          Fam = It->second;
        else if (auto O = memannot::getOwn(
                     Callee->getAttributes().getParamAttrs(I)))
          Fam = O->Family.empty() ? "?" : O->Family;
        else
          Fam = "?";
        return true;
      }
    }
    return false;
  }
  // must-end analysis for argument A; "" on success (Fam set), else a cause.
  // Candidate (some call ends A) reported through IsCand.
  std::string consumeOf(Function &F, Argument &A, std::string &Fam,
                        bool &IsCand) {
    std::set<std::string> Fams;
    IsCand = false;
    for (BasicBlock &BB : F)
      for (Instruction &I : BB)
        if (auto *CB = dyn_cast<CallBase>(&I)) {
          std::string Fm;
          if (ends(*CB, &A, Fm))
            IsCand = true;
        }
    for (BasicBlock &BB : F)
      for (Instruction &I : BB) {
        if (auto *St = dyn_cast<StoreInst>(&I);
            St && strip(St->getValueOperand()) == &A && ownedDest(F, St))
          IsCand = true;
      }
    if (!IsCand)
      return "no free";
    // Out[BB]: A ended at the end of BB on every path (optimistic init).
    DenseMap<const BasicBlock *, bool> Out;
    for (BasicBlock &BB : F)
      Out[&BB] = true;
    auto NullEdge = [&](const BasicBlock *P, const BasicBlock *S) {
      auto *Br = dyn_cast<CondBrInst>(P->getTerminator());
      if (!Br)
        return false;
      auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
      if (!IC || !IC->isEquality())
        return false;
      const Value *L = strip(IC->getOperand(0)), *R = strip(IC->getOperand(1));
      if (!(L == &A && isa<ConstantPointerNull>(R)) &&
          !(R == &A && isa<ConstantPointerNull>(L)))
        return false;
      const BasicBlock *NullSucc =
          IC->getPredicate() == ICmpInst::ICMP_EQ ? Br->getSuccessor(0)
                                                 : Br->getSuccessor(1);
      return NullSucc == S && Br->getSuccessor(0) != Br->getSuccessor(1);
    };
    std::string Cause;
    bool Changed = true;
    for (unsigned Round = 0; Changed && Round < 1000; ++Round) {
      Changed = false;
      Cause.clear();
      Fams.clear();
      for (BasicBlock &BB : F) {
        bool In = !BB.isEntryBlock();
        if (In)
          for (const BasicBlock *P : predecessors(&BB))
            In &= Out[P] || NullEdge(P, &BB);
        if (BB.isEntryBlock() && !pred_empty(&BB))
          In = false;
        bool Ended = In;
        for (Instruction &I : BB) {
          if (auto *St = dyn_cast<StoreInst>(&I);
              St && strip(St->getValueOperand()) == &A && ownedDest(F, St)) {
            Fams.insert("?");
            Ended = true; // moved into an object the function owns
            continue;
          }
          if (auto *CB = dyn_cast<CallBase>(&I)) {
            std::string Fm;
            if (ends(*CB, &A, Fm)) {
              Fams.insert(Fm);
              Ended = true;
              continue;
            }
          }
          if (!Ended && I.mayThrow() && Cause.empty())
            Cause = "may unwind before the free";
          if (!Ended && (isa<ReturnInst>(I) || isa<ResumeInst>(I)) &&
              Cause.empty())
            Cause = "not freed on every path";
        }
        if (Ended != Out[&BB]) {
          Out[&BB] = Ended;
          Changed = true;
        }
      }
    }
    if (!Cause.empty())
      return Cause;
    Fam = Fams.size() == 1 && *Fams.begin() != "?" ? *Fams.begin() : "";
    return "";
  }
  // the store's destination is inside an object F owns: a proved consume
  // parameter of F, or an allocation F returns as own
  bool ownedDest(Function &F, const StoreInst *St) {
    const Value *O = getUnderlyingObject(St->getPointerOperand());
    if (auto *PA = dyn_cast<Argument>(O))
      return PA->getParent() == &F && PCons.count({&F, PA->getArgNo()}) &&
             PA != strip(St->getValueOperand());
    auto It = OwnLeaves.find(&F);
    return POwn.count(&F) && It != OwnLeaves.end() && It->second.count(O);
  }
  // ---- IR-only premises for temporal roles ----
  // No front-end attribute (captures(...), readonly, writeonly, nocapture,
  // noalias, memory(...)) is read here. Whether a call keeps or frees a
  // pointer argument is decided by our own proved "mem.own" roles of the
  // callee (provedBorrow / provedConsume / ends), by the semantics of LLVM
  // intrinsics, or by looking through local stack slots in the IR.

  // CHERI capability inspection intrinsics that read the capability and
  // return a scalar (or a capability derived from it, bounds set): they keep
  // no copy that outlives the call.
  static bool isCapInspectIntrinsic(const CallBase &CB) {
    const auto *II = dyn_cast<IntrinsicInst>(&CB);
    if (!II)
      return false;
    switch (II->getIntrinsicID()) {
    case Intrinsic::cheri_cap_address_get:
    case Intrinsic::cheri_cap_base_get:
    case Intrinsic::cheri_cap_length_get:
    case Intrinsic::cheri_cap_offset_get:
    case Intrinsic::cheri_cap_perms_get:
    case Intrinsic::cheri_cap_type_get:
    case Intrinsic::cheri_cap_flags_get:
    case Intrinsic::cheri_cap_tag_get:
    case Intrinsic::cheri_cap_sealed_get:
    case Intrinsic::cheri_cap_diff:
    case Intrinsic::cheri_cap_bounds_set:
    case Intrinsic::cheri_cap_bounds_set_exact:
    case Intrinsic::cheri_cap_address_set:
    case Intrinsic::cheri_cap_offset_set:
    case Intrinsic::cheri_cap_equal_exact:
    // [LLM-generated] RC-78 v3: ptrmask, perms.and and tag.clear return a
    // capability derived from their pointer operand (same provenance), so
    // the result is followed like a bounds_set result.
    case Intrinsic::ptrmask:
    case Intrinsic::cheri_cap_perms_and:
    case Intrinsic::cheri_cap_tag_clear:
      return true;
    default:
      return false;
    }
  }
  static bool isLifetimeOrAssume(const CallBase &CB) {
    const auto *II = dyn_cast<IntrinsicInst>(&CB);
    return II && (II->isAssumeLikeIntrinsic() ||
                  II->getIntrinsicID() == Intrinsic::lifetime_start ||
                  II->getIntrinsicID() == Intrinsic::lifetime_end);
  }
  std::string libFamOf(const CallBase &CB) {
    if (const Function *CF = CB.getCalledFunction()) {
      if (auto F = memannot::libraryAllocFamily(CF->getName()))
        return F->str();
      if (CB.getType()->isPointerTy())
        if (auto F = provedOwn(CF); F && !F->empty())
          return *F;
    }
    return "?";
  }
  // a fresh allocation of this module's libraries, by callee name (our
  // library family table), never by a return attribute such as noalias
  bool isFreshAllocCall(const Value *O) {
    const auto *CB = dyn_cast<CallBase>(O);
    if (!CB || CB->isIndirectCall())
      return false;
    const Function *C = CB->getCalledFunction();
    if (!C)
      return false;
    StringRef N = C->getName();
    // realloc / reallocf return an allocation owned by the caller (the old
    // block is ended by the call)
    if (N == "malloc" || N == "calloc" || N == "aligned_alloc" ||
        N == "realloc" || N == "reallocf" ||
        N == "memalign" || N == "valloc" || N == "strdup" || N == "strndup" ||
        ((N.starts_with("_Znwm") || N.starts_with("_Znwj") ||
          N.starts_with("_Znam") || N.starts_with("_Znaj")) &&
         !N.ends_with("Pv")))
      return true;
    return CB->getType()->isPointerTy() && provedOwn(C).has_value();
  }
  // Greatest-fixpoint candidates: pointer parameters of defined functions in
  // this module that are still borrow candidates (not consume, not refused
  // for a reason other than a call). While set, a direct call to such a
  // parameter counts as a borrow, so mutually recursive or cyclic callers
  // can be proved together; candidates whose walk fails are removed until
  // stable.
  bool Optimistic = false;
  std::set<std::pair<const Function *, unsigned>> OptCand;
  // Local stack slots. A pointer stored into an alloca (a spill slot, or a
  // local variable whose address is taken) is not captured when the slot
  // itself never escapes: every use of the slot (through GEP/casts) is a
  // load, a store into it, a lifetime marker, a memory intrinsic that only
  // reads or writes it, or a direct call whose parameter is a proved borrow.
  // Then the loads of the slot carry the stored pointer and are followed
  // like derived values. 0: the slot escapes (a capture), 1: local slot,
  // writes recorded in SlotWrites, 2: local slot, no writes through it.
  DenseMap<const Value *, int> SlotCache;
  bool DeepSlots = false;
  int localSlot(const Value *Slot, SmallVectorImpl<const Value *> &Loaded,
                bool &SlotWritten) {
    const Value *Base = getUnderlyingObject(Slot);
    const auto *AI = dyn_cast<AllocaInst>(Base);
    if (!AI)
      return 0;
    SmallVector<const Value *, 8> W{AI};
    SmallPtrSet<const Value *, 16> S;
    bool Wr = false;
    SmallVector<const Value *, 4> L;
    while (!W.empty()) {
      const Value *V = W.pop_back_val();
      if (!S.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Us = U.getUser();
        if (auto *Ld = dyn_cast<LoadInst>(Us)) {
          if (U.getOperandNo() == 0 && Ld->getType()->isPointerTy())
            L.push_back(Ld);
          continue;
        }
        if (isa<ICmpInst, PtrToIntInst>(Us))
          continue;
        if (auto *St = dyn_cast<StoreInst>(Us)) {
          if (U.getOperandNo() == 1)
            continue;
          // [LLM-generated] RC-78 v3: the slot's address stored into another
          // local alloca (a pointer field of a local struct): that alloca
          // joins the local region and its uses are checked the same way.
          if (DeepSlots)
            if (const auto *DA = dyn_cast<AllocaInst>(
                    getUnderlyingObject(St->getPointerOperand())))
              if (DA->getFunction() == AI->getFunction()) {
                W.push_back(DA);
                continue;
              }
          return 0; // the slot's address is stored
        }
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst>(Us)) {
          W.push_back(Us);
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(Us)) {
          if (CB->isBundleOperand(&U))
            continue;
          if (isLifetimeOrAssume(*CB) || isCapInspectIntrinsic(*CB))
            continue;
          if (!CB->isArgOperand(&U))
            return 0;
          unsigned I = CB->getArgOperandNo(&U);
          if (isa<MemSetInst>(CB)) {
            if (I == 0)
              Wr = true;
            continue;
          }
          if (isa<MemSetPatternInst>(CB)) {
            if (I == 0)
              Wr = true;
            continue;
          }
          // Any other call receiving the slot address (a callee borrowing
          // the slot included) may load the stored pointer and keep it, and
          // memcpy/memmove copies the slot's contents elsewhere: escape.
          // [LLM-generated] RC-78 v3: except a direct call to a callee whose
          // parameter is proved deep (mem.deep): it neither keeps nor frees
          // pointers loaded from the slot, directly or through pointers
          // stored in it. A memcpy/memmove into a local alloca moves the
          // contents to that alloca, which joins the region.
          if (DeepSlots) {
            if (auto *MT = dyn_cast<MemTransferInst>(CB)) {
              if (I == 1)
                if (const auto *DA = dyn_cast<AllocaInst>(
                        getUnderlyingObject(MT->getDest())))
                  if (DA->getFunction() == AI->getFunction()) {
                    W.push_back(DA);
                    continue;
                  }
              return 0;
            }
            const Function *Callee = CB->getCalledFunction();
            if (Callee && !CB->isIndirectCall() && isDeep(Callee, I))
              continue;
          }
          return 0;
        }
        return 0;
      }
    }
    Loaded.append(L.begin(), L.end());
    SlotWritten = Wr;
    return Wr ? 1 : 2;
  }

  // [LLM-generated] RC-78 v3: deep non-escape of a pointer parameter P.
  // P is "deep" when no pointer that is in the memory of the object P points
  // to when the function is entered (or in memory reached from it by loading
  // such pointers) is, during the call,
  //  - stored into memory outside that object and outside the function's own
  //    local slots / allocas (unless those stay local, see below),
  //  - returned, passed to a call that is not a proved borrow of it, used as
  //    an indirect callee, or freed / moved by the call,
  //  - and the object itself (P or an interior pointer of it) is not stored,
  //    returned or passed on in a way that lets someone load its contents
  //    later (a proved shallow borrow of the receiver is enough for that).
  // Loads from local allocas are followed only while every alloca of the
  // local region stays local: its address is not stored outside the region,
  // not returned, and only passed to callees that are deep for it.
  // A shallow proved k=borrow says nothing about this: a callee that borrows
  // a struct pointer may load a pointer field and keep or free it.
  // The deep summaries are computed after the borrow roles, to a greatest
  // fixpoint, and written as module-level named metadata !cheri.mem.deep;
  // cross-TU propagation carries it like proved mem.own entries.
  std::set<std::pair<const Function *, unsigned>> PDeep;
  bool DeepOpt = false;
  std::set<std::pair<const Function *, unsigned>> DeepCand;
  // [LLM-generated] RC-78 v3: deep summaries travel in the module-level
  // named metadata !cheri.mem.deep (one !{!"function", i32 arg} per proved
  // deep parameter), not as a parameter attribute, so that the printed
  // mem.own roles and existing attribute positions are unchanged.
  static constexpr StringLiteral DeepMD = "cheri.mem.deep";
  std::set<std::pair<const Function *, unsigned>> DeepImported;
  bool isDeep(const Function *F, unsigned I) {
    if (PDeep.count({F, I}))
      return true;
    if (DeepOpt && !F->isDeclaration() && DeepCand.count({F, I}))
      return true;
    if (I >= F->arg_size())
      return false;
    // a summary on a declaration: only a non-interposable definition's
    // proved summary (the cross-TU propagation writes it there)
    return F->isDeclaration() && DeepImported.count({F, I});
  }
  // a defined function whose deep summaries other functions of this module
  // may rely on: internal / private, or non-interposable
  bool deepVisible(const Function &F) {
    return F.hasLocalLinkage() || nonReplaceable(F);
  }
  // Where does the address X point? 0: into the parameter object P (P or an
  // interior pointer, or a pointer loaded from the object that stays inside
  // it), 2: into a local alloca of F, -1: anywhere else (heap, globals,
  // other arguments, pointers loaded from untracked memory).
  int deepBase(const Value *X, const Argument *P, const Function &F) {
    SmallVector<const Value *, 8> W{X};
    SmallPtrSet<const Value *, 16> S;
    int R = -2;
    auto meet = [&](int B) {
      if (R == -2)
        R = B;
      else if (R != B)
        R = -1;
    };
    while (!W.empty()) {
      const Value *V = W.pop_back_val();
      if (!S.insert(V).second)
        continue;
      if (V == P) {
        meet(0);
        continue;
      }
      if (isa<AllocaInst>(V)) {
        meet(cast<AllocaInst>(V)->getFunction() == &F ? 2 : -1);
        continue;
      }
      if (auto *G = dyn_cast<GEPOperator>(V)) {
        W.push_back(G->getPointerOperand());
        continue;
      }
      if (auto *Op = dyn_cast<Operator>(V);
          Op && (Op->getOpcode() == Instruction::BitCast ||
                 Op->getOpcode() == Instruction::AddrSpaceCast ||
                 Op->getOpcode() == Instruction::Freeze))
      {
        W.push_back(Op->getOperand(0));
        continue;
      }
      if (auto *Ph = dyn_cast<PHINode>(V)) {
        for (const Value *In : Ph->incoming_values())
          W.push_back(In);
        continue;
      }
      if (auto *Se = dyn_cast<SelectInst>(V)) {
        W.push_back(Se->getTrueValue());
        W.push_back(Se->getFalseValue());
        continue;
      }
      if (auto *CB = dyn_cast<CallBase>(V);
          CB && isCapInspectIntrinsic(*CB) && CB->getType()->isPointerTy() &&
          CB->arg_size() >= 1 && CB->getArgOperand(0)->getType()->isPointerTy()) {
        W.push_back(CB->getArgOperand(0));
        continue;
      }
      meet(-1);
    }
    return R;
  }
  // deep non-escape of parameter AI of F (see above)
  bool deepOf(Function &F, unsigned AI) {
    const Argument *P = F.getArg(AI);
    // 0: address in the parameter object
    // 1: content (pointer loaded from tracked memory, or derived from it)
    // 2: address in a local alloca of F
    SmallVector<std::pair<const Value *, int>, 16> W{{P, 0}};
    DenseMap<const Value *, int> Kind;
    auto isTrackedAddr = [&](const Value *D) {
      int B = deepBase(D, P, F);
      return B == 0 || B == 2;
    };
    while (!W.empty()) {
      auto [V, K] = W.pop_back_val();
      auto It = Kind.find(V);
      if (It != Kind.end() && It->second == K)
        continue;
      Kind[V] = K;
      bool Obj = K != 1; // an address of tracked memory
      for (const Use &U : V->uses()) {
        const User *Us = U.getUser();
        if (isa<ICmpInst, PtrToIntInst>(Us))
          continue;
        if (auto *Ld = dyn_cast<LoadInst>(Us)) {
          if (U.getOperandNo() != 0 || !Ld->getType()->isPointerTy())
            continue;
          W.push_back({Ld, 1});
          continue;
        }
        if (auto *St = dyn_cast<StoreInst>(Us)) {
          if (U.getOperandNo() == 1) {
            // V is the destination of a store
            if (Obj)
              continue; // written into tracked memory
            // written through a content pointer: untracked memory unless
            // the content pointer points into tracked memory
            const Value *SV = St->getValueOperand();
            if (SV->getType()->isPointerTy() && !isTrackedAddr(V))
              DeepStores.push_back(St);
            continue;
          }
          // V is stored as a value
          const Value *D = St->getPointerOperand();
          if (isTrackedAddr(D)) {
            // stored into tracked memory (object or local slot); a local
            // slot joins the region, so that its own uses (loads, calls
            // receiving its address, stores of its address) are checked
            if (deepBase(D, P, F) == 2)
              W.push_back({getUnderlyingObject(D), 2});
            continue;
          }
          if (Obj && K == 0) {
            // address of the parameter object stored elsewhere: someone
            // could load its contents later
            return false;
          }
          if (Obj)
            return false; // local address stored outside tracked memory
          return false;   // content pointer stored outside tracked memory
        }
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst, PHINode,
                SelectInst, FreezeInst>(Us)) {
          W.push_back({Us, K});
          continue;
        }
        if (isa<ReturnInst>(Us)) {
          if (K == 0)
            continue; // the caller already has the object
          return false;
        }
        if (auto *CB = dyn_cast<CallBase>(Us)) {
          std::string Fm;
          if (CB->isBundleOperand(&U))
            continue;
          if (isLifetimeOrAssume(*CB))
            continue;
          if (isCapInspectIntrinsic(*CB)) {
            if (CB->getType()->isPointerTy())
              W.push_back({CB, K});
            continue;
          }
          if (!CB->isArgOperand(&U))
            return false; // indirect callee, inline asm operand, ...
          unsigned I = CB->getArgOperandNo(&U);
          if (auto *MI = dyn_cast<AnyMemIntrinsic>(CB)) {
            if (auto *MT = dyn_cast<MemTransferInst>(MI)) {
              if (I == 1 && !isTrackedAddr(MT->getDest()))
                return false; // tracked bytes copied to untracked memory
              if (I == 1 && deepBase(MT->getDest(), P, F) == 2)
                W.push_back({getUnderlyingObject(MT->getDest()), 2});
              continue;
            }
            if (isa<MemSetInst, MemSetPatternInst>(MI))
              continue;
            return false;
          }
          if (!Obj && ends(*CB, V, Fm))
            return false; // a content pointer is freed / moved
          const Function *Callee = CB->getCalledFunction();
          if (!Callee || CB->isIndirectCall())
            return false;
          if (Obj) {
            // an address of tracked memory passed on: only a callee that is
            // deep for it does not keep or free pointers loaded from it
            if (isDeep(Callee, I))
              continue;
            return false;
          }
          if (provedBorrow(Callee, I))
            continue;
          return false;
        }
        return false;
      }
    }
    for (const StoreInst *St : DeepStores) {
      const Value *SV = St->getValueOperand();
      if (Kind.count(SV))
        return false; // tracked pointer stored through untracked memory
    }
    DeepStores.clear();
    return true;
  }
  SmallVector<const StoreInst *, 4> DeepStores;


  // shared / exclusive borrow of A: "" + Mut on success, else a cause
  std::string borrowOf(Function &F, Argument &A, bool &Mut) {
    Mut = false;
    bool Writes = false;
    SmallVector<const Value *, 8> W{&A};
    SmallPtrSet<const Value *, 16> S;
    while (!W.empty()) {
      const Value *V = W.pop_back_val();
      if (!S.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Us = U.getUser();
        // ptrtoint keeps no usable copy on purecap (an integer has no tag;
        // an integer rebuilt into a pointer is untagged); hybrid-ABI integer
        // escapes are mem.escape_unknown's business
        if (isa<LoadInst>(Us) || isa<ICmpInst>(Us) || isa<PtrToIntInst>(Us))
          continue;
        if (auto *St = dyn_cast<StoreInst>(Us)) {
          if (U.getOperandNo() == 1) {
            Writes = true;
            continue;
          }
          // stored into a local stack slot that does not escape: the loads
          // of the slot carry the pointer and are followed
          SmallVector<const Value *, 4> Loaded;
          bool SW = false;
          if (localSlot(St->getPointerOperand(), Loaded, SW)) {
            for (const Value *L : Loaded)
              W.push_back(L);
            continue;
          }
          return "captured";
        }
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst, PHINode,
                SelectInst>(Us)) {
          W.push_back(Us);
          continue;
        }
        // [LLM-generated] RC-78: returning the parameter (or a value
        // derived from it) hands the caller a pointer into the same object
        // the caller passed; it keeps no copy in the callee, so it is not a
        // capture. The return's origin is fromOf's business.
        if (isa<ReturnInst>(Us))
          continue;
        if (auto *CB = dyn_cast<CallBase>(Us)) {
          std::string Fm;
          if (ends(*CB, V, Fm) || ends(*CB, strip(V), Fm))
            return "freed or moved";
          if (CB->isBundleOperand(&U))
            continue;
          if (!CB->isArgOperand(&U))
            return "captured";
          unsigned I = CB->getArgOperandNo(&U);
          if (isa<AnyMemIntrinsic>(CB)) {
            if (I == 0)
              Writes = true;
            continue;
          }
          if (isLifetimeOrAssume(*CB))
            continue;
          // capability inspection returns a scalar (or a re-bounded copy
          // that is followed as a derived value)
          if (isCapInspectIntrinsic(*CB)) {
            if (CB->getType()->isPointerTy())
              W.push_back(CB);
            continue;
          }
          const Function *Callee = CB->getCalledFunction();
          if (Callee && !CB->isIndirectCall())
            if (auto B = provedBorrow(Callee, I)) {
              Writes |= *B;
              continue;
            }
          // No front-end attribute (captures, readonly, writeonly) is a
          // premise: without a proved borrow of the callee parameter the
          // call may keep or free the pointer.
          // a libc-spec borrow is assumed: it never proves (t0.3 2.1, T1);
          // TrustSpec only measures what trusting it would clear
          if (Callee && !CB->isIndirectCall() && Callee->isDeclaration())
            if (auto O = memannot::getOwn(
                    Callee->getAttributes().getParamAttrs(I));
                O && O->K == memannot::OwnFact::K_Borrow &&
                O->Status == memannot::FS_Assumed &&
                O->Origin == memannot::FO_Spec) {
              if (TrustSpec) {
                Writes |= O->Mut;
                continue;
              }
              return "passed to a libc-spec borrow (assumed)";
            }
          return "passed to a call that may free or keep it";
        }
        return "captured";
      }
    }
    if (!Writes) {
      NoWriteBorrow.insert({&F, A.getArgNo()});
      return "";
    }
    // t0.4 3.4: an exclusive parameter for the duration of the call.
    // [LLM-generated] RC-71 (unified u0.2 3.1 P5/P7): LLVM noalias is a
    // front-end assertion (C restrict) and is never a premise. Exclusive are:
    // sret (the caller's fresh return slot, made by the ABI lowering) and a
    // trusted producer's proved k=borrow,mut (rustc's &mut T, org=type).
    if (A.hasStructRetAttr()) {
      Mut = true;
      return "";
    }
    if (auto O = memannot::getOwn(F.getAttributes().getParamAttrs(A.getArgNo()));
        O && O->K == memannot::OwnFact::K_Borrow && O->Mut &&
        O->Status == memannot::FS_Proved && O->Origin == memannot::FO_Type) {
      Mut = true;
      return "";
    }
    // exclusive: every use of F is a direct call in this module that passes
    // an identified, not yet captured object no other argument is based on
    // [LLM-generated] RC-78: exclusivity is only needed for the exclusive
    // borrow,mut. A written parameter that is neither captured nor freed /
    // moved (the walk above found no such use) is still live for the whole
    // call, so without the exclusivity proof it gets the shared k=borrow.
    if (exclusiveWrite(F, A.getArgNo())) {
      Mut = true;
      return "";
    }
    return "";
  }
  // A call that cannot write through argument J, decided from IR semantics
  // and our proved roles only: memory intrinsic source operands, capability
  // inspection, lifetime markers, and callee parameters proved k=borrow
  // (shared) by a walk that saw no write through them.
  bool callKnownNotToWriteArg(const CallBase &CB, unsigned J) {
    if (isLifetimeOrAssume(CB) || isCapInspectIntrinsic(CB))
      return true;
    if (auto *MI = dyn_cast<AnyMemIntrinsic>(&CB)) {
      if (isa<MemSetInst>(MI) || isa<MemSetPatternInst>(MI))
        return false;
      return J != 0; // memcpy/memmove destination is argument 0
    }
    const Function *Callee = CB.getCalledFunction();
    if (Callee && !CB.isIndirectCall())
      if (auto B = provedBorrow(Callee, J))
        return !*B && NoWriteBorrow.count({Callee, J});
    return false;
  }
  // callee parameters whose proved shared borrow comes from a walk that saw
  // no write through them
  // callee parameters proved k=borrow (shared) by a walk that saw no write
  // through them
  std::set<std::pair<const Function *, unsigned>> NoWriteBorrow;

  // Does the address of object O (an alloca or a fresh allocation) escape
  // anywhere in its function, ignoring order (conservative replacement of
  // PointerMayBeCapturedBefore, without capture attributes)? Escapes: stored
  // as a value, returned, passed to a call unless that parameter is a proved
  // borrow, a memory intrinsic operand, or a lifetime/inspection intrinsic.
  bool objectAddressEscapes(const Value *O, const Function *Self = nullptr,
                            unsigned SelfArg = 0) {
    SmallVector<const Value *, 8> W{O};
    SmallPtrSet<const Value *, 16> S;
    while (!W.empty()) {
      const Value *V = W.pop_back_val();
      if (!S.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Us = U.getUser();
        if (isa<LoadInst, ICmpInst, PtrToIntInst>(Us))
          continue;
        if (isa<StoreInst>(Us)) {
          if (U.getOperandNo() == 1)
            continue;
          return true;
        }
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst, PHINode,
                SelectInst>(Us)) {
          W.push_back(Us);
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(Us)) {
          if (CB == O)
            continue; // the allocation itself
          std::string Fm;
          if (ends(*CB, V, Fm) || ends(*CB, strip(V), Fm))
            continue; // freed: nothing kept
          if (CB->isBundleOperand(&U))
            continue;
          if (isLifetimeOrAssume(*CB) || isCapInspectIntrinsic(*CB)) {
            if (isCapInspectIntrinsic(*CB) && CB->getType()->isPointerTy())
              W.push_back(CB);
            continue;
          }
          if (!CB->isArgOperand(&U))
            return true;
          unsigned I = CB->getArgOperandNo(&U);
          if (isa<AnyMemIntrinsic>(CB))
            continue;
          const Function *Callee = CB->getCalledFunction();
          if (Callee && !CB->isIndirectCall() && provedBorrow(Callee, I))
            continue;
          // a call of the local function whose exclusivity is being proved,
          // passing the object as the parameter under analysis: that
          // parameter's borrow walk already showed the callee keeps no copy
          if (Self && Callee == Self && !CB->isIndirectCall() && I == SelfArg)
            continue;
          return true;
        }
        return true;
      }
    }
    return false;
  }
  // Does a copy of the provenance of L escape (a second copy kept somewhere)
  // other than by returning it? IR-only replacement of PointerMayBeCaptured
  // (provenance, WithoutRet).
  bool provenanceEscapes(const Value *L) {
    SmallVector<const Value *, 8> W{L};
    SmallPtrSet<const Value *, 16> S;
    while (!W.empty()) {
      const Value *V = W.pop_back_val();
      if (!S.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Us = U.getUser();
        if (isa<LoadInst, ICmpInst, PtrToIntInst, ReturnInst>(Us))
          continue;
        if (isa<StoreInst>(Us)) {
          if (U.getOperandNo() == 1)
            continue;
          SmallVector<const Value *, 4> Loaded;
          bool SW = false;
          if (localSlot(cast<StoreInst>(Us)->getPointerOperand(), Loaded, SW)) {
            for (const Value *X : Loaded)
              W.push_back(X);
            continue;
          }
          return true;
        }
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst, PHINode,
                SelectInst>(Us)) {
          W.push_back(Us);
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(Us)) {
          if (CB == L)
            continue;
          if (CB->isBundleOperand(&U))
            continue;
          if (isLifetimeOrAssume(*CB) || isCapInspectIntrinsic(*CB)) {
            if (isCapInspectIntrinsic(*CB) && CB->getType()->isPointerTy())
              W.push_back(CB);
            continue;
          }
          if (!CB->isArgOperand(&U))
            return true;
          unsigned I = CB->getArgOperandNo(&U);
          if (isa<AnyMemIntrinsic>(CB)) {
            // memcpy/memmove of the bytes of an allocation do not copy the
            // capability unless the allocation itself is copied; the memory
            // operands are addresses inside it. Treat as non-capturing.
            continue;
          }
          const Function *Callee = CB->getCalledFunction();
          if (Callee && !CB->isIndirectCall() && provedBorrow(Callee, I))
            continue;
          std::string Fm;
          if (ends(*CB, V, Fm) || ends(*CB, strip(V), Fm))
            continue; // checked separately (freed before return)
          return true;
        }
        return true;
      }
    }
    return false;
  }
  // the exclusivity proof for a written parameter of F: local linkage, every
  // use a direct call in this module passing an identified, not yet captured
  // object that no other argument of the call is based on
  bool exclusiveWrite(Function &F, unsigned ExclArg) {
    if (!F.hasLocalLinkage())
      return false;
    for (const Use &U : F.uses()) {
      auto *CB = dyn_cast<CallBase>(U.getUser());
      if (!CB || !CB->isCallee(&U))
        return false;
      const Value *O = getUnderlyingObject(CB->getArgOperand(ExclArg));
      // identified object: an alloca, or a fresh allocation recognised by
      // the callee name / a proved own return (not by a noalias return attr)
      if (!isa<AllocaInst>(O) && !isFreshAllocCall(O))
        return false;
      for (unsigned J = 0; J < CB->arg_size(); ++J)
        if (J != ExclArg &&
            CB->getArgOperand(J)->getType()->isPointerTy() &&
            getUnderlyingObject(CB->getArgOperand(J)) == O)
          return false;
      if (objectAddressEscapes(O, &F, ExclArg))
        return false;
    }
    return true;
  }
  // borrowed,from=aN: "" + N on success, else a cause
  std::string fromOf(Function &F, unsigned &N, bool &IsCand) {
    IsCand = false;
    std::optional<unsigned> Arg;
    SmallVector<const Value *, 8> Work;
    SmallPtrSet<const Value *, 16> Seen;
    for (BasicBlock &BB : F)
      if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator()))
        if (R->getReturnValue())
          Work.push_back(R->getReturnValue());
    bool Other = false;
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      if (auto *GEP = dyn_cast<GEPOperator>(V)) {
        Work.push_back(GEP->getPointerOperand());
      } else if (auto *Op = dyn_cast<Operator>(V);
                 Op && (Op->getOpcode() == Instruction::BitCast ||
                        Op->getOpcode() == Instruction::AddrSpaceCast)) {
        Work.push_back(Op->getOperand(0));
      } else if (auto *Ph = dyn_cast<PHINode>(V)) {
        for (const Value *In : Ph->incoming_values())
          Work.push_back(In);
      } else if (auto *Se = dyn_cast<SelectInst>(V)) {
        Work.push_back(Se->getTrueValue());
        Work.push_back(Se->getFalseValue());
      } else if (isa<ConstantPointerNull>(V)) {
      } else if (auto *AA = dyn_cast<Argument>(V)) {
        if (Arg && *Arg != AA->getArgNo())
          Other = true;
        Arg = AA->getArgNo();
      } else
        Other = true;
    }
    if (!Arg)
      return "no argument returned";
    IsCand = true;
    if (Other)
      return "return not derived only from one argument";
    std::string Fm;
    for (BasicBlock &BB : F)
      for (Instruction &I : BB)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (ends(*CB, F.getArg(*Arg), Fm))
            return "argument freed or moved";
    if (PCons.count({&F, *Arg}))
      return "argument consumed";
    // A proved k=consume on the argument (for example rustc's org=type fact
    // on Box::into_raw) means the argument's ownership moves to the callee;
    // the returned pointer is not a borrow of a live caller argument.
    if (provedConsume(&F, *Arg))
      return "argument consumed";
    N = *Arg;
    return "";
  }
  // own,uniq return; "" on success, else a cause; IsCand: some leaf is an
  // allocation or an own call.
  std::string ownOf(Function &F, std::string &Fam, bool &IsCand) {
    SmallVector<const Value *, 8> Leaves, Work;
    SmallPtrSet<const Value *, 16> Seen;
    for (BasicBlock &BB : F)
      if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator()))
        if (R->getReturnValue())
          Work.push_back(R->getReturnValue());
    bool Bad = false;
    while (!Work.empty()) {
      const Value *V = strip(Work.pop_back_val());
      if (!Seen.insert(V).second)
        continue;
      if (auto *Ph = dyn_cast<PHINode>(V)) {
        for (const Value *In : Ph->incoming_values())
          Work.push_back(In);
      } else if (auto *Se = dyn_cast<SelectInst>(V)) {
        Work.push_back(Se->getTrueValue());
        Work.push_back(Se->getFalseValue());
      } else if (isa<ConstantPointerNull>(V)) {
      } else
        Leaves.push_back(V);
    }
    IsCand = false;
    std::set<std::string> Fams;
    for (const Value *L : Leaves) {
      auto *CB = dyn_cast<CallBase>(L);
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      // library allocators by name, or a proved own return; "allockind"
      // attributes are not premises
      if (CB && isFreshAllocCall(CB)) {
        Fams.insert(libFamOf(*CB));
        IsCand = true;
      } else if (Callee && !CB->isIndirectCall() && provedOwn(Callee)) {
        std::string Fm = *provedOwn(Callee);
        Fams.insert(Fm.empty() ? "?" : Fm);
        IsCand = true;
      } else if (std::string Fm; callerOwn(L, Fm)) {
        // t0.4 3.4, 3.5: a proved output of a call (field or local slot)
        Fams.insert(Fm.empty() ? "?" : Fm);
        IsCand = true;
      } else if (!Bad) {
        Bad = true;
        BadLeaf.clear();
        raw_string_ostream OS(BadLeaf);
        if (CB && CB->getCalledFunction())
          OS << "call @" << CB->getCalledFunction()->getName();
        else
          L->printAsOperand(OS, false);
      }
    }
    if (!IsCand)
      return "no allocation returned";
    if (Bad)
      return "not every return is a fresh allocation";
    for (const Value *L : Leaves) {
      // [LLM-generated] ABI u0.2 5.7: only a capture of the provenance makes a
      // second copy of the capability. The usual C null test (icmp p, null)
      // captures the address only (address_is_null) and refused own on the
      // malloc-then-null-test shape before.
      if (provenanceEscapes(L))
        return "allocation captured before return";
      // a free / allocptr / consume use of L or a value derived from it
      SmallVector<const Value *, 8> W{L};
      SmallPtrSet<const Value *, 16> S;
      while (!W.empty()) {
        const Value *V = W.pop_back_val();
        if (!S.insert(V).second)
          continue;
        for (const User *U : V->users()) {
          if (auto *CB = dyn_cast<CallBase>(U)) {
            std::string Fm;
            if (ends(*CB, V, Fm) || ends(*CB, strip(V), Fm))
              return "freed before return";
            continue;
          }
          if (isa<BitCastInst, AddrSpaceCastInst, GetElementPtrInst, PHINode,
                  SelectInst>(U))
            W.push_back(U);
        }
      }
    }
    Fam = Fams.size() == 1 && *Fams.begin() != "?" ? *Fams.begin() : "";
    OwnLeaves[&F].clear();
    for (const Value *L : Leaves)
      OwnLeaves[&F].insert(L);
    return "";
  }
  // write (or upgrade) the fact; false: refused because of an existing fact
  bool write(Function &F, std::optional<unsigned> ArgNo,
             memannot::OwnFact::Kind K, const std::string &Fam,
             bool Mut = false, std::optional<unsigned> FromArg = {}) {
    AttributeSet AS = ArgNo ? F.getAttributes().getParamAttrs(*ArgNo)
                            : F.getAttributes().getRetAttrs();
    memannot::OwnFact O;
    O.K = K;
    O.Family = Fam;
    O.Uniq = K == memannot::OwnFact::K_Own;
    O.Mut = Mut;
    O.FromArg = FromArg;
    O.Status = memannot::FS_Proved;
    O.Origin = memannot::FO_Infer;
    Attribute At = AS.getAttribute(memannot::OwnAttr);
    if (At.isValid()) {
      auto E = memannot::parseOwn(At.getValueAsString());
      if (!E || E->K != K || E->Mut != Mut || E->FromArg != FromArg ||
          (!E->Family.empty() && !Fam.empty() && E->Family != Fam)) {
        ++Refused["conflicts with an existing mem.own"];
        return false;
      }
      if (E->Status == memannot::FS_Proved)
        return true; // already proved by its producer
      if (O.Family.empty())
        O.Family = E->Family;
      O.Once = false; // once is not proved here
      ++Upgraded;
    }
    Attribute NA =
        Attribute::get(M.getContext(), memannot::OwnAttr, memannot::printOwn(O));
    if (ArgNo)
      F.addParamAttr(*ArgNo, NA);
    else
      F.addRetAttr(NA);
    return true;
  }
  // ---- RC-67 t0.4: output slots (3.4) and direct aggregate return fields
  // (3.5). Entries "at=out@OFF" on a pointer parameter and "at=@OFF" on the
  // return, keyed by DataLayout byte offset. The callee proves, per return
  // point (a ret, or one incoming edge of a ret block that does not touch
  // the place), what the place holds when the call returns; a point where
  // it does not hold is excluded by a "when=" guard on a constant integer
  // (the direct return, a field of it, or a slot of the same parameter),
  // else the entry is refused. A plain (not noalias) C slot is proved under
  // the caller's discharge (t0.4 3.4: the caller passes an exclusive local
  // slot); the caller reads such an entry only for a local alloca slot that
  // nothing else sees. Proved entries are written; library specs stay
  // assumed (applyLibcOutSpec) and never prove anything.
  unsigned OutSlot = 0, OutWhen = 0, OutInOut = 0, RetField = 0,
           RetFieldWhen = 0, OutSpec = 0;
  std::map<std::pair<const Function *, unsigned>,
           SmallVector<memannot::OwnFact, 2>>
      PAt; // (F, arg) -> out entries; (F, ~0u) -> return field entries
  std::set<std::pair<const Function *, unsigned>> PAtOurs; // proved here
  std::set<const Value *> CallerFieldSeen, CallerSlotSeen;
  // the value is the same block as its operand (a cast, CHERI bounds,
  // llvm.mem.claim): rustc returns claim(bounds.set.exact(alloc))
  static const Value *stripOwn(const Value *V) {
    for (;;) {
      V = V->stripPointerCasts();
      auto *II = dyn_cast<IntrinsicInst>(V);
      if (II && (II->getIntrinsicID() == Intrinsic::mem_claim ||
                 II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
                 II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact))
        V = II->getArgOperand(0);
      else
        return V;
    }
  }
  // a proved entry of Callee at a place (Arg ~0u: a return field)
  const memannot::OwnFact *provedAt(const Function *Callee, unsigned Arg,
                                    uint64_t Off) {
    auto It = PAt.find({Callee, Arg});
    if (It == PAt.end()) {
      AttributeSet AS = Arg == ~0u ? Callee->getAttributes().getRetAttrs()
                                   : Callee->getAttributes().getParamAttrs(Arg);
      Attribute At = AS.getAttribute(memannot::OwnAttr);
      if (!At.isValid())
        return nullptr;
      SmallVector<memannot::OwnFact, 2> Es;
      if (!memannot::parseOwnEntries(At.getValueAsString(), Es))
        return nullptr;
      SmallVector<memannot::OwnFact, 2> P;
      for (auto &E : Es)
        if (E.At && E.AtOut == (Arg != ~0u) && E.Status == memannot::FS_Proved)
          P.push_back(E);
      It = PAt.insert({{Callee, Arg}, P}).first;
    }
    for (const memannot::OwnFact &E : It->second)
      if (*E.At == Off)
        return &E;
    return nullptr;
  }
  // caller side: the value is an "own" result of a call through a proved
  // unguarded entry (extractvalue of a return field, or the one load of an
  // exclusive local slot after the call). Family through Fam.
  // ---- RC-67 step 5: a when= guard discharged at a caller program point ----
  // The constants a defined callee returns at the guard place on every
  // return point (direct return or a field of it); nullopt if unknown (a
  // declaration, or a non-constant at some point). Read only to discharge a
  // "trunc to i1" test of the guard, which sees one bit.
  std::optional<std::set<int64_t>>
  calleeGuardValues(const Function *Callee, const memannot::OwnFact::Cond &C,
                    unsigned SlotArg = ~0u) {
    if (!Callee || Callee->isDeclaration() || !nonReplaceable(*Callee))
      return std::nullopt; // step 6: a declaration or replaceable definition
    // (direct returns of a declaration are covered by the caller's !range,
    // when rustc puts one there)
    Function &F0 = *const_cast<Function *>(Callee);
    if (C.W == memannot::OwnFact::Cond::W_OutAt)
      return slotGuardValues(F0, SlotArg, C);
    Function &F = *const_cast<Function *>(Callee);
    std::optional<unsigned> Idx;
    if (C.W == memannot::OwnFact::Cond::W_RetAt) {
      auto *ST = dyn_cast<StructType>(F.getReturnType());
      if (!ST)
        return std::nullopt;
      const StructLayout *SL = M.getDataLayout().getStructLayout(ST);
      for (unsigned I = 0; I < ST->getNumElements(); ++I)
        if (SL->getElementOffset(I) == C.Off)
          Idx = I;
      if (!Idx)
        return std::nullopt;
    }
    std::set<int64_t> Vals;
    for (const RetPt &P : retPoints(F, [](BasicBlock &) { return true; })) {
      const Value *V = Idx ? fieldAt(P.R->getReturnValue(), *Idx, P)
                           : atPt(P.R->getReturnValue(), P);
      auto *CI = dyn_cast_or_null<ConstantInt>(V);
      if (!CI || CI->getValue().getSignificantBits() > 64)
        return std::nullopt;
      Vals.insert(CI->getSExtValue());
    }
    return Vals;
  }
  // RC-67 step 6 (owner: trust a fact only if rustc checks and verifies it;
  // !range on a tag load is a type-level claim, not a check): the constants
  // a defined callee leaves in the slot out@OFF of its parameter SlotArg on
  // every return point. Reaching stores of the guard's width at OFF, per
  // return point (ret blocks split per incoming edge, phis resolved per
  // edge); a return point where nothing was stored, a partial write, or a
  // store of a non-constant makes the set unknown. Any other write through
  // the slot pointer (memcpy, a call) or an escape of it: unknown.
  std::optional<std::set<int64_t>>
  slotGuardValues(Function &F, unsigned SlotArg,
                  const memannot::OwnFact::Cond &C) {
    if (SlotArg >= F.arg_size() || !F.getArg(SlotArg)->getType()->isPointerTy())
      return std::nullopt;
    Argument *A = F.getArg(SlotArg);
    const DataLayout &DL = M.getDataLayout();
    uint64_t Sz = C.Bits / 8;
    struct St {
      const Instruction *I;
      int64_t Off;
      uint64_t Size;
    };
    SmallVector<St, 8> Sts;
    SmallVector<const Value *, 8> W{A};
    SmallPtrSet<const Value *, 16> S;
    while (!W.empty()) {
      const Value *X = W.pop_back_val();
      if (!S.insert(X).second)
        continue;
      for (const Use &U : X->uses()) {
        const User *Us = U.getUser();
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst>(Us)) {
          W.push_back(Us);
          continue;
        }
        if (isa<LoadInst>(Us) || isa<ICmpInst>(Us))
          continue;
        if (auto *II = dyn_cast<IntrinsicInst>(Us);
            II && (II->getIntrinsicID() == Intrinsic::lifetime_start ||
                   II->getIntrinsicID() == Intrinsic::lifetime_end ||
                   II->isAssumeLikeIntrinsic() ||
                   II->getIntrinsicID() == Intrinsic::mem_fact))
          continue;
        if (auto *SI = dyn_cast<StoreInst>(Us); SI && U.getOperandNo() == 1) {
          APInt O(DL.getIndexTypeSizeInBits(SI->getPointerOperandType()), 0);
          if (SI->getPointerOperand()->stripAndAccumulateConstantOffsets(
                  DL, O, true) != A ||
              O.isNegative())
            return std::nullopt;
          Sts.push_back({SI, O.getSExtValue(),
                         DL.getTypeStoreSize(SI->getValueOperand()->getType())
                             .getFixedValue()});
          continue;
        }
        return std::nullopt; // any other use may write or keep the slot
      }
    }
    // constants of a stored value (phi / select of constants)
    auto Consts = [&](const Value *V, const RetPt &P,
                      SmallVectorImpl<int64_t> &OutV) {
      SmallVector<const Value *, 4> WW{atPt(V, P)};
      SmallPtrSet<const Value *, 8> SS;
      while (!WW.empty()) {
        const Value *Y = atPt(WW.pop_back_val(), P);
        if (!SS.insert(Y).second)
          continue;
        if (auto *CI = dyn_cast<ConstantInt>(Y)) {
          if (CI->getValue().getSignificantBits() > 64)
            return false;
          OutV.push_back(CI->getSExtValue());
        } else if (auto *Ph = dyn_cast<PHINode>(Y)) {
          for (const Value *In : Ph->incoming_values())
            WW.push_back(In);
        } else if (auto *Se = dyn_cast<SelectInst>(Y)) {
          WW.push_back(Se->getTrueValue());
          WW.push_back(Se->getFalseValue());
        } else
          return false;
      }
      return true;
    };
    using Defs = std::set<const Instruction *>; // nullptr: nothing stored
    DenseMap<const BasicBlock *, Defs> Out;
    auto Transfer = [&](const Instruction &I, Defs &D) {
      for (const St &T : Sts) {
        if (T.I != &I)
          continue;
        if (T.Off == (int64_t)C.Off && T.Size == Sz)
          D = {&I};
        else if (T.Off < (int64_t)(C.Off + Sz) && (int64_t)C.Off < T.Off + (int64_t)T.Size)
          D = {}; // a partial or overlapping write
      }
    };
    auto Merge = [&](Defs &To, const Defs &From) {
      To.insert(From.begin(), From.end());
    };
    for (unsigned Round = 0, Ch = 1; Ch && Round < 1000; ++Round) {
      Ch = 0;
      for (BasicBlock &BB : F) {
        Defs D;
        if (BB.isEntryBlock())
          D = {nullptr};
        else {
          bool Any = false;
          for (const BasicBlock *P : predecessors(&BB)) {
            auto It = Out.find(P);
            if (It == Out.end())
              continue;
            Merge(D, It->second);
            Any = true;
          }
          if (!Any)
            continue;
        }
        for (Instruction &I : BB)
          Transfer(I, D);
        auto It = Out.find(&BB);
        if (It == Out.end() || It->second != D) {
          Out[&BB] = D;
          Ch = 1;
        }
      }
    }
    auto Pts = retPoints(
        F, [](BasicBlock &BB) { return !llvm::is_contained(predecessors(&BB), &BB); });
    std::set<int64_t> Vals;
    for (const RetPt &P : Pts) {
      BasicBlock *BB = P.R->getParent();
      Defs D;
      if (P.Pred) {
        if (Out.count(P.Pred))
          D = Out[P.Pred];
      } else if (BB->isEntryBlock())
        D = {nullptr};
      else
        for (const BasicBlock *Pr : predecessors(BB))
          if (Out.count(Pr))
            Merge(D, Out[Pr]);
      for (Instruction &I : *BB) {
        if (&I == P.R)
          break;
        Transfer(I, D);
      }
      if (D.empty() || D.count(nullptr))
        return std::nullopt;
      for (const Instruction *I : D) {
        SmallVector<int64_t, 2> CV;
        if (!Consts(cast<StoreInst>(I)->getValueOperand(), P, CV))
          return std::nullopt;
        Vals.insert(CV.begin(), CV.end());
      }
    }
    return Vals;
  }
  // the guard C of an entry of the call Call holds at At: At is dominated by
  // the edge of a conditional branch on the guard value (icmp against a
  // constant, or trunc to i1 when the callee's guard values are 0 and 1)
  // that implies C. Slot: the caller's slot alloca (for out@ guards).
  bool guardHolds(const memannot::OwnFact::Cond &C, const CallBase *Call,
                  const AllocaInst *Slot, const Instruction *At) {
    if (!At || At->getFunction() != Call->getFunction())
      return false;
    const DataLayout &DL = M.getDataLayout();
    SmallVector<const Value *, 2> GVs;
    if (C.W == memannot::OwnFact::Cond::W_Ret) {
      GVs.push_back(Call);
    } else if (C.W == memannot::OwnFact::Cond::W_RetAt) {
      auto *ST = dyn_cast<StructType>(Call->getType());
      if (!ST)
        return false;
      const StructLayout *SL = DL.getStructLayout(ST);
      for (const User *U : Call->users())
        if (auto *EV = dyn_cast<ExtractValueInst>(U);
            EV && EV->getNumIndices() == 1 &&
            SL->getElementOffset(EV->getIndices()[0]) == C.Off)
          GVs.push_back(EV);
    } else if (Slot) {
      // loads of the slot's guard place (callerOwn: no store after the call)
      SmallVector<const Value *, 4> W{Slot};
      SmallPtrSet<const Value *, 8> S;
      while (!W.empty()) {
        const Value *X = W.pop_back_val();
        if (!S.insert(X).second)
          continue;
        for (const User *U : X->users()) {
          if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst>(U))
            W.push_back(U);
          else if (auto *Ld = dyn_cast<LoadInst>(U)) {
            APInt O(DL.getIndexTypeSizeInBits(Ld->getPointerOperandType()), 0);
            if (Ld->getPointerOperand()->stripAndAccumulateConstantOffsets(
                    DL, O, true) == Slot &&
                O == C.Off && Ld->getType()->isIntegerTy(C.Bits))
              GVs.push_back(Ld);
          }
        }
      }
    }
    if (GVs.empty())
      return false;
    DominatorTree DT(*const_cast<Function *>(At->getFunction()));
    APInt K(C.Bits, (uint64_t)C.Val, /*isSigned=*/true);
    ConstantRange G = C.Eq ? ConstantRange(K) : ConstantRange(K).inverse();
    std::optional<std::set<int64_t>> TagVals;
    bool TagValsRead = false;
    for (const Value *GV : GVs) {
      if (!GV->getType()->isIntegerTy(C.Bits))
        continue;
      if (auto *I = dyn_cast<Instruction>(GV); I && I != Call &&
                                               !DT.dominates(Call, I))
        continue;
      for (const User *U : GV->users()) {
        // the condition and, per successor, the guard values it allows
        const Value *Cnd = U;
        std::optional<ConstantRange> R0, R1; // successor 0 / 1
        if (auto *IC = dyn_cast<ICmpInst>(U)) {
          CmpInst::Predicate Pr = IC->getPredicate();
          const ConstantInt *CI = dyn_cast<ConstantInt>(IC->getOperand(1));
          if (IC->getOperand(1) == GV) {
            CI = dyn_cast<ConstantInt>(IC->getOperand(0));
            Pr = CmpInst::getSwappedPredicate(Pr);
          }
          if (!CI)
            continue;
          R0 = ConstantRange::makeExactICmpRegion(Pr, CI->getValue());
          R1 = ConstantRange::makeExactICmpRegion(
              CmpInst::getInversePredicate(Pr), CI->getValue());
        } else if (auto *Tr = dyn_cast<TruncInst>(U);
                   Tr && Tr->getType()->isIntegerTy(1)) {
          if (!TagValsRead) {
            unsigned SA = ~0u;
            if (Slot)
              for (unsigned J = 0; J < Call->arg_size(); ++J)
                if (Call->getArgOperand(J) == Slot)
                  SA = J;
            TagVals = calleeGuardValues(Call->getCalledFunction(), C, SA);
            TagValsRead = true;
          }
          // a slot tag load: rustc's !range on the discriminant load, a
          // rustc static guarantee (an out-of-range enum tag is UB; user
          // decision 2026-12-12), so the one bit decides.
          // [LLM-generated] RC-71 (u0.2 3.1 P5): only with rustc's mirror
          // !mem.valid; a bare !range (clang _Bool) is a front-end assertion
          if (auto *Ld = dyn_cast<LoadInst>(GV);
              Ld && !TagVals && Ld->getMetadata(memannot::ValidMD))
            if (MDNode *RM = Ld->getMetadata(LLVMContext::MD_range)) {
              ConstantRange CR = getConstantRangeFromMetadata(*RM);
              if (CR.getUnsignedMax().ule(1))
                TagVals = std::set<int64_t>{0, 1};
            }
          if (!TagVals || llvm::any_of(*TagVals, [](int64_t X) {
                return X != 0 && X != 1;
              }))
            continue; // one bit decides only a 0/1 guard
          R0 = ConstantRange(APInt(C.Bits, 1));
          R1 = ConstantRange(APInt(C.Bits, 0));
        } else
          continue;
        for (const User *BU : Cnd->users()) {
          auto *Br = dyn_cast<CondBrInst>(BU);
          if (!Br || Br->getCondition() != Cnd ||
              Br->getSuccessor(0) == Br->getSuccessor(1))
            continue;
          for (unsigned SI = 0; SI < 2; ++SI) {
            const ConstantRange &R = SI == 0 ? *R0 : *R1;
            if (!G.contains(R))
              continue;
            BasicBlockEdge E(Br->getParent(), Br->getSuccessor(SI));
            if (DT.dominates(E, At->getParent()))
              return true;
          }
        }
      }
    }
    return false;
  }
  unsigned GuardDischarged = 0;
  bool callerOwn(const Value *V, std::string &Fam,
                 const Instruction *At = nullptr) {
    const DataLayout &DL = M.getDataLayout();
    if (auto *EV = dyn_cast<ExtractValueInst>(V)) {
      auto *CB = dyn_cast<CallBase>(EV->getAggregateOperand());
      auto *ST = CB ? dyn_cast<StructType>(CB->getType()) : nullptr;
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      if (!ST || !Callee || CB->isIndirectCall() || EV->getNumIndices() != 1)
        return false;
      unsigned Idx = EV->getIndices()[0];
      for (const User *U : CB->users())
        if (auto *E2 = dyn_cast<ExtractValueInst>(U);
            !E2 || (E2 != EV && E2->getIndices() == EV->getIndices()))
          return false; // the field is read twice or the value escapes whole
      uint64_t Off = DL.getStructLayout(ST)->getElementOffset(Idx);
      const memannot::OwnFact *E = provedAt(Callee, ~0u, Off);
      if (!E || E->K != memannot::OwnFact::K_Own)
        return false;
      if (E->When) {
        if (!guardHolds(*E->When, CB, nullptr, At))
          return false;
        ++GuardDischarged;
      }
      Fam = E->Family;
      CallerFieldSeen.insert(EV);
      return true;
    }
    auto *Ld = dyn_cast<LoadInst>(V);
    if (!Ld || !Ld->getType()->isPointerTy())
      return false;
    APInt OffA(DL.getIndexTypeSizeInBits(Ld->getPointerOperandType()), 0);
    const Value *Base =
        Ld->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, OffA,
                                                                   true);
    auto *AI = dyn_cast<AllocaInst>(Base);
    if (!AI)
      return false;
    uint64_t Off = OffA.getZExtValue();
    // the slot: used by one call (an out entry at Off), stores of null before
    // it, loads, lifetime markers; exactly one load at Off, after the call
    const CallBase *Call = nullptr;
    unsigned ArgNo = 0, Loads = 0;
    SmallVector<const StoreInst *, 2> Stores;
    SmallVector<const Value *, 4> W{AI};
    SmallPtrSet<const Value *, 8> S;
    while (!W.empty()) {
      const Value *X = W.pop_back_val();
      if (!S.insert(X).second)
        continue;
      for (const Use &U : X->uses()) {
        const User *Us = U.getUser();
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst>(Us)) {
          W.push_back(Us);
          continue;
        }
        if (auto *L2 = dyn_cast<LoadInst>(Us)) {
          APInt O2(OffA.getBitWidth(), 0);
          L2->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, O2,
                                                                     true);
          Loads += O2 == OffA;
          continue;
        }
        if (auto *St = dyn_cast<StoreInst>(Us);
            St && U.getOperandNo() == 1 &&
            isa<ConstantPointerNull>(St->getValueOperand())) {
          Stores.push_back(St);
          continue;
        }
        if (auto *II = dyn_cast<IntrinsicInst>(Us);
            II && (II->getIntrinsicID() == Intrinsic::lifetime_start ||
                   II->getIntrinsicID() == Intrinsic::lifetime_end))
          continue;
        // any bundle on llvm.mem.fact (rustc's "mem.move"(slot) after the
        // value is moved out, call_res_u32): llvm.mem.fact writes only
        // inaccessible memory and its bundle operands are captures(none)
        // (Intrinsics.td), so it neither reads nor writes the slot
        if (auto *II = dyn_cast<IntrinsicInst>(Us);
            II && II->getIntrinsicID() == Intrinsic::mem_fact &&
            II->isBundleOperand(&U))
          continue;
        auto *CB = dyn_cast<CallBase>(Us);
        if (!CB || Call || !CB->isArgOperand(&U) || X != AI)
          return false;
        Call = CB;
        ArgNo = CB->getArgOperandNo(&U);
      }
    }
    const Function *Callee = Call ? Call->getCalledFunction() : nullptr;
    if (!Callee || Call->isIndirectCall() || Loads != 1 ||
        Ld->getParent()->getParent() != Call->getFunction())
      return false;
    const memannot::OwnFact *E = provedAt(Callee, ArgNo, Off);
    if (!E || E->K != memannot::OwnFact::K_Own)
      return false;
    if (E->When) {
      if (!guardHolds(*E->When, Call, AI, At))
        return false;
      ++GuardDischarged;
    }
    DominatorTree DT(*const_cast<Function *>(Ld->getFunction()));
    if (!DT.dominates(Call, Ld))
      return false;
    for (const StoreInst *St : Stores)
      if (!DT.dominates(St, Call))
        return false; // a store after the call would replace the output
    if (E->InOut && Stores.empty())
      return false; // inout: the entry value must be null (or an owner)
    Fam = E->Family;
    CallerSlotSeen.insert(Ld);
    return true;
  }
  // classify the value stored into a slot or inserted into a field:
  // 'n' null, 'o' own (Fam), 'a' derived from argument N, 'x' other
  char leafKind(Function &F, const Value *V, std::string &Fam, unsigned &N,
                SmallVectorImpl<const Value *> &OwnLeavesOut) {
    SmallVector<const Value *, 8> Work{V};
    SmallPtrSet<const Value *, 16> Seen;
    char K = 'n';
    std::set<std::string> Fams;
    auto Join = [&](char C) {
      if (K == 'n' || K == C)
        K = C;
      else
        K = 'x';
    };
    while (!Work.empty() && K != 'x') {
      const Value *X = stripOwn(Work.pop_back_val());
      if (!Seen.insert(X).second)
        continue;
      if (auto *Ph = dyn_cast<PHINode>(X)) {
        for (const Value *In : Ph->incoming_values())
          Work.push_back(In);
      } else if (auto *Se = dyn_cast<SelectInst>(X)) {
        Work.push_back(Se->getTrueValue());
        Work.push_back(Se->getFalseValue());
      } else if (isa<ConstantPointerNull>(X)) {
      } else if (auto *GEP = dyn_cast<GEPOperator>(X)) {
        // only a borrowed value may point inside its block
        const Value *B = getUnderlyingObject(GEP);
        if (auto *PA = dyn_cast<Argument>(B)) {
          if (K == 'a' && PA->getArgNo() != N)
            K = 'x';
          N = PA->getArgNo();
          Join('a');
        } else
          K = 'x';
      } else if (auto *PA = dyn_cast<Argument>(X)) {
        if (K == 'a' && PA->getArgNo() != N)
          K = 'x';
        N = PA->getArgNo();
        Join('a');
      } else {
        auto *CB = dyn_cast<CallBase>(X);
        const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
        std::string Fm;
        if (CB && isFreshAllocCall(CB)) {
          Fams.insert(libFamOf(*CB));
        } else if (Callee && !CB->isIndirectCall() && provedOwn(Callee)) {
          std::string PF = *provedOwn(Callee);
          Fams.insert(PF.empty() ? "?" : PF);
        } else if (callerOwn(X, Fm)) {
          Fams.insert(Fm.empty() ? "?" : Fm);
        } else {
          K = 'x';
          break;
        }
        OwnLeavesOut.push_back(X);
        Join('o');
      }
    }
    Fam = Fams.size() == 1 && *Fams.begin() != "?" ? *Fams.begin() : "";
    return K;
  }
  // the own leaf L (or a value derived from it) is kept or ended in F other
  // than through Allowed (the slot stores / the returned aggregate)
  bool keptOrEnded(const Value *L, const SmallPtrSetImpl<const Value *> &Allowed,
                   bool AllowInsert) {
    SmallVector<const Value *, 8> W{L};
    SmallPtrSet<const Value *, 16> S;
    while (!W.empty()) {
      const Value *V = W.pop_back_val();
      if (!S.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Us = U.getUser();
        if (Allowed.count(Us))
          continue;
        if (isa<LoadInst, ICmpInst, PtrToIntInst>(Us))
          continue;
        if (isa<InsertValueInst>(Us) && AllowInsert)
          continue;
        if (isa<StoreInst>(Us)) {
          if (U.getOperandNo() == 1)
            continue;
          return true;
        }
        if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst, PHINode,
                SelectInst>(Us)) {
          W.push_back(Us);
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(Us)) {
          std::string Fm;
          if (ends(*CB, V, Fm) || ends(*CB, strip(V), Fm))
            return true;
          auto *II = dyn_cast<IntrinsicInst>(CB);
          if (II && (II->getIntrinsicID() == Intrinsic::mem_claim ||
                     II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
                     II->getIntrinsicID() ==
                         Intrinsic::cheri_cap_bounds_set_exact)) {
            W.push_back(II);
            continue;
          }
          if (II && (II->isAssumeLikeIntrinsic() ||
                     II->getIntrinsicID() == Intrinsic::lifetime_start ||
                     II->getIntrinsicID() == Intrinsic::lifetime_end))
            continue;
          if (CB->isBundleOperand(&U))
            continue;
          if (CB->isArgOperand(&U)) {
            unsigned I = CB->getArgOperandNo(&U);
            const Function *Callee = CB->getCalledFunction();
            if (Callee && !CB->isIndirectCall() && provedBorrow(Callee, I))
              continue;
            if (isa<AnyMemIntrinsic>(CB) || isCapInspectIntrinsic(*CB))
              continue;
          }
          return true;
        }
        return true; // ret, insertvalue (not allowed), anything else
      }
    }
    return false;
  }
  // a return point: the ret, and the predecessor when the ret block is
  // split per incoming edge (Pred null: the ret itself)
  struct RetPt {
    ReturnInst *R;
    BasicBlock *Pred;
  };
  static const Value *atPt(const Value *V, const RetPt &P) {
    if (auto *Ph = dyn_cast<PHINode>(V);
        Ph && P.Pred && Ph->getParent() == P.R->getParent())
      return Ph->getIncomingValueForBlock(P.Pred);
    return V;
  }
  // field Idx of the aggregate returned at P (through insertvalue chains);
  // nullptr: unknown, UndefValue: never set
  static const Value *fieldAt(const Value *Agg, unsigned Idx, const RetPt &P) {
    for (unsigned Steps = 0; Steps < 64; ++Steps) {
      Agg = atPt(Agg, P);
      if (auto *IV = dyn_cast<InsertValueInst>(Agg)) {
        if (IV->getNumIndices() != 1)
          return nullptr;
        if (IV->getIndices()[0] == Idx)
          return atPt(IV->getInsertedValueOperand(), P);
        Agg = IV->getAggregateOperand();
        continue;
      }
      if (isa<UndefValue>(Agg)) // poison too
        return Agg;
      return nullptr;
    }
    return nullptr;
  }
  // choose a guard: points (good?, guard value at the point); "" + When on
  // success
  std::string pickGuard(ArrayRef<std::pair<bool, std::optional<APInt>>> Pts,
                        memannot::OwnFact::Cond &C) {
    std::set<int64_t> G, B;
    for (auto &[Good, V] : Pts) {
      if (!V || V->getSignificantBits() > 64)
        return "undecidable";
      (Good ? G : B).insert(V->getSExtValue());
    }
    for (int64_t X : G)
      if (B.count(X))
        return "undecidable";
    if (G.size() == 1) {
      C.Eq = true;
      C.Val = *G.begin();
      return "";
    }
    if (B.size() == 1) {
      C.Eq = false;
      C.Val = *B.begin();
      return "";
    }
    return "undecidable";
  }
  static bool intBitsOk(Type *T) {
    return T->isIntegerTy(8) || T->isIntegerTy(16) || T->isIntegerTy(32) ||
           T->isIntegerTy(64) || T->isIntegerTy(128);
  }
  SmallVector<RetPt, 4> retPoints(Function &F,
                                  function_ref<bool(BasicBlock &)> Clean) {
    SmallVector<RetPt, 4> Pts;
    for (BasicBlock &BB : F)
      if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator())) {
        if (!pred_empty(&BB) && Clean(BB)) {
          SmallPtrSet<BasicBlock *, 4> Done;
          for (BasicBlock *P : predecessors(&BB))
            if (Done.insert(P).second)
              Pts.push_back({R, P});
        } else
          Pts.push_back({R, nullptr});
      }
    return Pts;
  }
  // entry for one place from its points; Ok: the entry (no guard yet)
  struct PlaceRes {
    char K = 'n';
    unsigned From = 0;
    std::string Fam;
    SmallVector<const Value *, 4> Leaves;
  };

  // ---- direct aggregate return fields (3.5) ----
  std::string fieldsOf(Function &F, SmallVectorImpl<memannot::OwnFact> &Es,
                       bool &IsCand) {
    IsCand = false;
    auto *ST = dyn_cast<StructType>(F.getReturnType());
    if (!ST)
      return "not a direct aggregate";
    const StructLayout *SL = M.getDataLayout().getStructLayout(ST);
    auto Pts = retPoints(F, [](BasicBlock &BB) { return true; });
    std::string Cause;
    SmallPtrSet<const Value *, 8> Used; // own leaves already in an entry
    for (unsigned Idx = 0; Idx < ST->getNumElements(); ++Idx) {
      if (!ST->getElementType(Idx)->isPointerTy())
        continue;
      PlaceRes PR;
      SmallVector<std::pair<bool, const Value *>, 4> PV; // good?, value
      bool AnyUnknown = false;
      for (const RetPt &P : Pts) {
        const Value *V = fieldAt(P.R->getReturnValue(), Idx, P);
        if (!V) {
          AnyUnknown = true;
          break;
        }
        PV.push_back({false, V});
      }
      if (AnyUnknown) {
        Cause = "field not built by insertvalue";
        continue;
      }
      // per point: classify; the entry kind is the join of the good points
      char Kind = 'n';
      unsigned N = 0;
      std::set<std::string> Fams;
      SmallVector<const Value *, 4> Leaves;
      for (auto &[Good, V] : PV) {
        std::string Fm;
        unsigned N2 = 0;
        SmallVector<const Value *, 2> Lv;
        char K = isa<UndefValue>(V) ? 'x' : leafKind(F, V, Fm, N2, Lv);
        if (K == 'n') {
          Good = true;
          continue;
        }
        if (K == 'x' || (Kind != 'n' && Kind != K) ||
            (K == 'a' && Kind == 'a' && N2 != N))
          continue; // a bad point (a guard may exclude it)
        Kind = K;
        N = N2;
        Good = true;
        Fams.insert(Fm.empty() ? "?" : Fm);
        Leaves.append(Lv.begin(), Lv.end());
      }
      if (Kind == 'n')
        continue; // null or never a candidate
      IsCand = true;
      memannot::OwnFact E;
      E.K = Kind == 'o' ? memannot::OwnFact::K_Own
                        : memannot::OwnFact::K_Borrowed;
      if (Kind == 'a') {
        if (PCons.count({&F, N})) {
          Cause = "field borrowed from a consumed argument";
          continue;
        }
        std::string Fm;
        bool Ended = false;
        for (BasicBlock &BB : F)
          for (Instruction &I : BB)
            if (auto *CB = dyn_cast<CallBase>(&I))
              Ended |= ends(*CB, F.getArg(N), Fm);
        if (Ended) {
          Cause = "field borrowed from an argument freed or moved";
          continue;
        }
        E.FromArg = N;
      } else {
        bool Bad = false;
        SmallPtrSet<const Value *, 1> None;
        for (const Value *L : Leaves)
          Bad |= Used.count(L) || keptOrEnded(L, None, /*AllowInsert=*/true);
        if (Bad) {
          Cause = "field kept, freed or in another own field";
          continue;
        }
        Used.insert(Leaves.begin(), Leaves.end());
        E.Uniq = true;
        E.Family =
            Fams.size() == 1 && *Fams.begin() != "?" ? *Fams.begin() : "";
      }
      E.At = SL->getElementOffset(Idx);
      bool AllGood = true;
      for (auto &PVi : PV)
        AllGood &= PVi.first;
      if (!AllGood) {
        // guard: a constant integer field at every point
        std::string GC = "undecidable";
        for (unsigned G = 0; G < ST->getNumElements() && !GC.empty(); ++G) {
          if (G == Idx || !intBitsOk(ST->getElementType(G)))
            continue;
          SmallVector<std::pair<bool, std::optional<APInt>>, 4> GP;
          for (unsigned I = 0; I < Pts.size(); ++I) {
            const Value *GV = fieldAt(Pts[I].R->getReturnValue(), G, Pts[I]);
            std::optional<APInt> CV;
            if (auto *CI = dyn_cast_or_null<ConstantInt>(GV))
              CV = CI->getValue();
            GP.push_back({PV[I].first, CV});
          }
          memannot::OwnFact::Cond C;
          C.W = memannot::OwnFact::Cond::W_RetAt;
          C.Off = SL->getElementOffset(G);
          C.Bits = ST->getElementType(G)->getIntegerBitWidth();
          GC = pickGuard(GP, C);
          if (GC.empty())
            E.When = C;
        }
        if (!GC.empty()) {
          Cause = "field not an output on every path (no guard)";
          continue;
        }
      }
      E.Status = memannot::FS_Proved;
      E.Origin = memannot::FO_Infer;
      Es.push_back(E);
    }
    if (Es.empty())
      return Cause.empty() ? "no field entry" : Cause;
    return "";
  }

  // ---- output slots of a pointer parameter (3.4) ----
  std::string outOf(Function &F, Argument &A,
                    SmallVectorImpl<memannot::OwnFact> &Es, bool &IsCand) {
    IsCand = false;
    const DataLayout &DL = M.getDataLayout();
    // the slots: constant-offset stores through A of a pointer (outputs)
    // or of an integer (possible guards)
    struct Acc {
      const Instruction *I;
      uint64_t Off, Size;
      bool Store;
    };
    SmallVector<Acc, 8> Accs;
    std::map<uint64_t, Type *> Slots;
    bool Unknown = false;
    for (BasicBlock &BB : F)
      for (Instruction &I : BB) {
        const Value *Ptr = nullptr;
        Type *Ty = nullptr;
        bool IsStore = false;
        if (auto *St = dyn_cast<StoreInst>(&I)) {
          Ptr = St->getPointerOperand();
          Ty = St->getValueOperand()->getType();
          IsStore = true;
        } else if (auto *Ld = dyn_cast<LoadInst>(&I)) {
          Ptr = Ld->getPointerOperand();
          Ty = Ld->getType();
        } else if (auto *CB = dyn_cast<CallBase>(&I)) {
          for (unsigned J = 0; J < CB->arg_size(); ++J)
            if (CB->getArgOperand(J)->getType()->isPointerTy() &&
                getUnderlyingObject(CB->getArgOperand(J)) == &A &&
                !callKnownNotToWriteArg(*CB, J))
              Unknown = true; // a call may write the slot
          continue;
        }
        if (!Ptr || getUnderlyingObject(Ptr) != &A)
          continue;
        APInt Off(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
        if (Ptr->stripAndAccumulateConstantOffsets(DL, Off, true) != &A ||
            Off.isNegative()) {
          if (IsStore)
            Unknown = true;
          continue;
        }
        uint64_t O = Off.getZExtValue();
        Accs.push_back({&I, O, DL.getTypeStoreSize(Ty).getFixedValue(),
                        IsStore});
        if (IsStore && (Ty->isPointerTy() || intBitsOk(Ty)) && !Slots.count(O))
          Slots[O] = Ty;
      }
    bool AnyPtr = false;
    for (auto &[O, T] : Slots)
      AnyPtr |= T->isPointerTy();
    if (!AnyPtr)
      return "no output slot";
    IsCand = true;
    if (Unknown)
      return "slot written by an unknown write";
    bool Mut;
    std::string BC = borrowOf(F, A, Mut);
    if (!BC.empty() && !StringRef(BC).starts_with("writes without exclusivity"))
      return "out pointer not a borrow: " + BC;
    // Defs per slot (the reaching definitions): Entry (nullptr), Stale (the
    // value was freed or moved), Mixed (a partial or unknown write), or the
    // store
    static const char StaleTag = 0, MixedTag = 0;
    const void *const Stale = &StaleTag, *const Mixed = &MixedTag;
    using Defs = std::set<const void *>;
    using State = std::map<uint64_t, Defs>;
    DenseMap<const BasicBlock *, State> Out;
    std::map<const Instruction *, const Acc *> AccIdx;
    for (const Acc &X : Accs)
      AccIdx[X.I] = &X;
    DenseMap<const Value *, std::pair<uint64_t, Defs>> DefAtLoad;
    std::set<uint64_t> Loaded;
    for (const Acc &X : Accs)
      if (!X.Store && Slots.count(X.Off))
        Loaded.insert(X.Off);
    auto Transfer = [&](const Instruction &I, State &S) {
      auto It = AccIdx.find(&I);
      if (It != AccIdx.end()) {
        const Acc &X = *It->second;
        if (!X.Store) {
          if (Slots.count(X.Off)) {
            auto &D = DefAtLoad[&I];
            D.first = X.Off;
            D.second.insert(S[X.Off].begin(), S[X.Off].end());
          }
          return;
        }
        for (auto &[O, T] : Slots) {
          uint64_t Sz = DL.getTypeStoreSize(T).getFixedValue();
          if (X.Off == O && X.Size == Sz)
            S[O] = {&I};
          else if (X.Off < O + Sz && O < X.Off + X.Size)
            S[O] = {Mixed}; // a partial or overlapping write
        }
        return;
      }
      if (auto *CB = dyn_cast<CallBase>(&I))
        for (auto &[L, D] : DefAtLoad) {
          std::string Fm;
          if (!ends(*CB, L, Fm) && !ends(*CB, strip(L), Fm))
            continue;
          // the slot's value as loaded was freed or moved
          Defs &Cur = S[D.first];
          bool Hit = false;
          for (const void *X : D.second)
            Hit |= Cur.erase(X) > 0;
          if (Hit || D.second.count(Mixed))
            Cur.insert(Stale);
        }
    };
    auto Merge = [&](State &To, const State &From) {
      for (auto &[O, D] : From)
        To[O].insert(D.begin(), D.end());
    };
    auto EntryState = [&] {
      State S;
      for (auto &[O, T] : Slots)
        S[O] = {nullptr};
      return S;
    };
    for (unsigned Round = 0, Ch = 1; Ch && Round < 1000; ++Round) {
      Ch = 0;
      for (BasicBlock &BB : F) {
        State S;
        if (BB.isEntryBlock()) {
          S = EntryState();
        } else {
          bool Any = false;
          for (const BasicBlock *P : predecessors(&BB)) {
            auto It = Out.find(P);
            if (It == Out.end())
              continue; // not reached yet (optimistic)
            Merge(S, It->second);
            Any = true;
          }
          if (!Any)
            continue;
        }
        for (Instruction &I : BB)
          Transfer(I, S);
        auto It = Out.find(&BB);
        if (It == Out.end() || It->second != S) {
          Out[&BB] = S;
          Ch = 1;
        }
      }
    }
    // the state at each return point: a ret block is split per incoming
    // edge (its own instructions replayed) unless it is its own predecessor
    auto Splittable = [&](BasicBlock &BB) {
      return !llvm::is_contained(predecessors(&BB), &BB);
    };
    auto Pts = retPoints(F, Splittable);
    SmallVector<State, 4> PS;
    for (const RetPt &P : Pts) {
      BasicBlock *BB = P.R->getParent();
      State S;
      if (P.Pred) {
        if (Out.count(P.Pred))
          S = Out[P.Pred];
      } else if (BB->isEntryBlock()) {
        S = EntryState();
      } else {
        for (const BasicBlock *Pr : predecessors(BB))
          if (Out.count(Pr))
            Merge(S, Out[Pr]);
      }
      for (Instruction &I : *BB) {
        if (&I == P.R)
          break;
        Transfer(I, S);
      }
      PS.push_back(S);
    }
    std::string Cause;
    SmallPtrSet<const Value *, 8> Used;
    for (auto &[O, T] : Slots) {
      if (!T->isPointerTy())
        continue;
      bool InOut = Loaded.count(O);
      if (InOut && A.hasStructRetAttr())
        InOut = false; // t0.4: never on sret (a load reads this call's store)
      // the stores into the slot (the allowed escape of their leaves)
      SmallPtrSet<const Value *, 4> SlotStores;
      for (const Acc &X : Accs)
        if (X.Store && X.Off == O)
          SlotStores.insert(X.I);
      // loaded old values (inout) must not be kept elsewhere
      bool Kept = false;
      for (auto &[L, D] : DefAtLoad)
        if (D.first == O)
          Kept |= keptOrEnded(L, SlotStores, false) &&
                  [&, L = L] {
                    // ended is fine (Stale in the dataflow); kept is not:
                    // rerun without ends
                    SmallVector<const Value *, 8> W{L};
                    SmallPtrSet<const Value *, 16> S;
                    while (!W.empty()) {
                      const Value *V = W.pop_back_val();
                      if (!S.insert(V).second)
                        continue;
                      for (const Use &U : V->uses()) {
                        const User *Us = U.getUser();
                        if (SlotStores.count(Us) ||
                            isa<LoadInst, ICmpInst, PtrToIntInst>(Us))
                          continue;
                        if (isa<StoreInst>(Us)) {
                          if (U.getOperandNo() == 1)
                            continue;
                          return true;
                        }
                        if (isa<GetElementPtrInst, BitCastInst,
                                AddrSpaceCastInst, PHINode, SelectInst>(Us)) {
                          W.push_back(Us);
                          continue;
                        }
                        if (auto *CB = dyn_cast<CallBase>(Us)) {
                          std::string Fm;
                          if (ends(*CB, V, Fm) || ends(*CB, strip(V), Fm))
                            continue;
                          if (CB->isArgOperand(&U)) {
                            unsigned I = CB->getArgOperandNo(&U);
                            const Function *Callee = CB->getCalledFunction();
                            if (Callee && !CB->isIndirectCall() &&
                                provedBorrow(Callee, I))
                              continue;
                            if (isa<AnyMemIntrinsic>(CB) ||
                                isCapInspectIntrinsic(*CB))
                              continue;
                          }
                          if (auto *II = dyn_cast<IntrinsicInst>(CB);
                              II && II->isAssumeLikeIntrinsic())
                            continue;
                          return true;
                        }
                        return true;
                      }
                    }
                    return false;
                  }();
      if (Kept) {
        Cause = "old slot value kept";
        continue;
      }
      char Kind = 'n';
      unsigned N = 0;
      std::set<std::string> Fams;
      SmallVector<const Value *, 4> Leaves;
      SmallVector<bool, 4> Good;
      for (unsigned PI = 0; PI < PS.size(); ++PI) {
        State &S = PS[PI];
        Defs D = S.count(O) ? S[O] : Defs{Mixed};
        bool G = !D.empty();
        for (const void *X : D) {
          if (X == nullptr) {
            G &= InOut;
            continue;
          }
          if (X == Stale || X == Mixed) {
            G = false;
            continue;
          }
          auto *St = static_cast<const StoreInst *>(X);
          std::string Fm;
          unsigned N2 = 0;
          SmallVector<const Value *, 2> Lv;
          char K = leafKind(F, atPt(St->getValueOperand(), Pts[PI]), Fm, N2,
                            Lv);
          if (K == 'n')
            continue;
          if (K == 'x' || (Kind != 'n' && Kind != K) ||
              (K == 'a' && Kind == 'a' && N2 != N) ||
              (K == 'a' && N2 == A.getArgNo())) {
            G = false;
            continue;
          }
          Kind = K;
          N = N2;
          Fams.insert(Fm.empty() ? "?" : Fm);
          Leaves.append(Lv.begin(), Lv.end());
        }
        Good.push_back(G);
      }
      if (Kind == 'n')
        continue;
      memannot::OwnFact E;
      if (Kind == 'o') {
        E.K = memannot::OwnFact::K_Own;
        E.Uniq = true;
        bool Bad = false;
        for (const Value *L : Leaves)
          Bad |= Used.count(L) || keptOrEnded(L, SlotStores, false);
        if (Bad) {
          Cause = "slot value kept, freed or in another slot";
          continue;
        }
        Used.insert(Leaves.begin(), Leaves.end());
        E.Family =
            Fams.size() == 1 && *Fams.begin() != "?" ? *Fams.begin() : "";
      } else {
        E.K = memannot::OwnFact::K_Borrowed;
        std::string Fm;
        bool Ended = PCons.count({&F, N});
        for (BasicBlock &BB : F)
          for (Instruction &I : BB)
            if (auto *CB = dyn_cast<CallBase>(&I))
              Ended |= ends(*CB, F.getArg(N), Fm);
        if (Ended) {
          Cause = "slot borrowed from an argument freed or moved";
          continue;
        }
        E.FromArg = N;
      }
      E.At = O;
      E.AtOut = true;
      E.InOut = InOut;
      bool AllGood = llvm::all_of(Good, [](bool B) { return B; });
      if (!AllGood) {
        std::string GC = "undecidable";
        // the direct return
        if (intBitsOk(F.getReturnType())) {
          SmallVector<std::pair<bool, std::optional<APInt>>, 4> GP;
          for (unsigned I = 0; I < Pts.size(); ++I) {
            std::optional<APInt> CV;
            if (auto *CI = dyn_cast<ConstantInt>(
                    atPt(Pts[I].R->getReturnValue(), Pts[I])))
              CV = CI->getValue();
            GP.push_back({Good[I], CV});
          }
          memannot::OwnFact::Cond C;
          C.W = memannot::OwnFact::Cond::W_Ret;
          C.Bits = F.getReturnType()->getIntegerBitWidth();
          GC = pickGuard(GP, C);
          if (GC.empty())
            E.When = C;
        }
        // an integer slot of the same parameter (a Rust tag)
        for (auto &[G, GT] : Slots) {
          if (GC.empty())
            break;
          if (!GT->isIntegerTy())
            continue;
          SmallVector<std::pair<bool, std::optional<APInt>>, 4> GP;
          for (unsigned I = 0; I < Pts.size(); ++I) {
            std::optional<APInt> CV;
            Defs D = PS[I].count(G) ? PS[I][G] : Defs{Mixed};
            // one store of one constant (a phi resolved at the point)
            if (D.size() == 1 && *D.begin() && *D.begin() != Stale &&
                *D.begin() != Mixed)
              if (auto *CI = dyn_cast<ConstantInt>(atPt(
                      static_cast<const StoreInst *>(*D.begin())
                          ->getValueOperand(),
                      Pts[I])))
                CV = CI->getValue();
            GP.push_back({Good[I], CV});
          }
          memannot::OwnFact::Cond C;
          C.W = memannot::OwnFact::Cond::W_OutAt;
          C.Off = G;
          C.Bits = GT->getIntegerBitWidth();
          GC = pickGuard(GP, C);
          if (GC.empty())
            E.When = C;
        }
        if (!GC.empty()) {
          Cause = "slot not an output on every path (no guard)";
          continue;
        }
      }
      E.Status = memannot::FS_Proved;
      E.Origin = memannot::FO_Infer;
      Es.push_back(E);
    }
    if (Es.empty())
      return Cause.empty() ? "no slot entry" : Cause;
    return "";
  }
  // merge entries into a carrier's "mem.own"; false on a conflict
  bool writeAt(Function &F, std::optional<unsigned> ArgNo,
               ArrayRef<memannot::OwnFact> New) {
    AttributeSet AS = ArgNo ? F.getAttributes().getParamAttrs(*ArgNo)
                            : F.getAttributes().getRetAttrs();
    SmallVector<memannot::OwnFact, 4> Es;
    if (Attribute At = AS.getAttribute(memannot::OwnAttr); At.isValid())
      if (!memannot::parseOwnEntries(At.getValueAsString(), Es)) {
        ++Refused["conflicts with an existing mem.own"];
        return false;
      }
    for (const memannot::OwnFact &N : New) {
      bool Found = false;
      for (memannot::OwnFact &E : Es) {
        if (!E.At || *E.At != *N.At || E.AtOut != N.AtOut ||
            !(E.When == N.When))
          continue;
        Found = true;
        if (E.K != N.K || E.FromArg != N.FromArg || E.InOut != N.InOut ||
            (!E.Family.empty() && !N.Family.empty() &&
             E.Family != N.Family)) {
          ++Refused["conflicts with an existing mem.own"];
          return false;
        }
        if (E.Status != memannot::FS_Proved) {
          std::string Fam = N.Family.empty() ? E.Family : N.Family;
          E = N;
          E.Family = Fam;
          ++Upgraded;
        }
      }
      if (!Found)
        Es.push_back(N);
    }
    // the carrier's own entry stays first
    std::stable_partition(Es.begin(), Es.end(),
                          [](const memannot::OwnFact &E) { return !E.At; });
    Attribute NA = Attribute::get(M.getContext(), memannot::OwnAttr,
                                  memannot::printOwnEntries(Es));
    if (ArgNo)
      F.addParamAttr(*ArgNo, NA);
    else
      F.addRetAttr(NA);
    return true;
  }
  // library output parameters (assumed, org=spec; declarations only, and
  // only where the parameter has no output entry yet). getline/getdelim:
  // the slot's old value is moved in (inout); asprintf/vasprintf fill it
  // unless they return -1; posix_memalign / getaddrinfo when they return 0;
  // the strtol family stores a pointer into its first argument.
  void applyLibcOutSpec() {
    struct OutSpecRow {
      const char *Name;
      unsigned Arg;
      char Kind; // 'o' own, 'f' borrowed,from=a0
      const char *Fam;
      bool InOut;
      std::optional<std::pair<bool, int64_t>> When; // ret:i32 (==, value)
    };
    static const OutSpecRow T[] = {
        {"getline", 0, 'o', "malloc", true, std::nullopt},
        {"getdelim", 0, 'o', "malloc", true, std::nullopt},
        {"asprintf", 0, 'o', "malloc", false, std::make_pair(false, -1)},
        {"vasprintf", 0, 'o', "malloc", false, std::make_pair(false, -1)},
        {"posix_memalign", 0, 'o', "malloc", false, std::make_pair(true, 0)},
        {"getaddrinfo", 3, 'o', "", false, std::make_pair(true, 0)},
        {"strtol", 1, 'f', "", false, std::nullopt},
        {"strtoll", 1, 'f', "", false, std::nullopt},
        {"strtoul", 1, 'f', "", false, std::nullopt},
        {"strtoull", 1, 'f', "", false, std::nullopt},
        {"strtoimax", 1, 'f', "", false, std::nullopt},
        {"strtoumax", 1, 'f', "", false, std::nullopt},
        {"strtod", 1, 'f', "", false, std::nullopt},
        {"strtof", 1, 'f', "", false, std::nullopt},
        {"strtold", 1, 'f', "", false, std::nullopt},
    };
    for (const OutSpecRow &S : T) {
      Function *F = M.getFunction(S.Name);
      if (!F || !F->isDeclaration() || S.Arg >= F->arg_size() ||
          !F->getArg(S.Arg)->getType()->isPointerTy())
        continue;
      if (S.When && !F->getReturnType()->isIntegerTy(32))
        continue;
      memannot::OwnFact E;
      E.K = S.Kind == 'o' ? memannot::OwnFact::K_Own
                          : memannot::OwnFact::K_Borrowed;
      if (S.Kind == 'f')
        E.FromArg = 0;
      E.Family = S.Fam;
      E.At = 0;
      E.AtOut = true;
      E.InOut = S.InOut;
      if (S.When) {
        memannot::OwnFact::Cond C;
        C.W = memannot::OwnFact::Cond::W_Ret;
        C.Bits = 32;
        C.Eq = S.When->first;
        C.Val = S.When->second;
        E.When = C;
      }
      E.Status = memannot::FS_Assumed;
      E.Origin = memannot::FO_Spec;
      SmallVector<memannot::OwnFact, 2> Es;
      Attribute At = F->getAttributes().getParamAttrs(S.Arg).getAttribute(
          memannot::OwnAttr);
      if (At.isValid() &&
          (!memannot::parseOwnEntries(At.getValueAsString(), Es) ||
           llvm::any_of(Es, [](auto &X) { return X.At.has_value(); })))
        continue;
      Es.push_back(E);
      F->addParamAttr(S.Arg,
                      Attribute::get(M.getContext(), memannot::OwnAttr,
                                     memannot::printOwnEntries(Es)));
      ++OutSpec;
    }
  }
  void runOutputs(std::map<std::string, std::string> &LastCause) {
    for (bool Ch = true; Ch;) {
      Ch = false;
      for (Function &F : M) {
        if (F.isDeclaration())
          continue;
        if (!PAtOurs.count({&F, ~0u}) && isa<StructType>(F.getReturnType())) {
          SmallVector<memannot::OwnFact, 2> Es;
          bool Cand;
          std::string C = fieldsOf(F, Es, Cand);
          std::string Key = F.getName().str() + "#fields";
          if (Cand) {
            if (C.empty() && !nonReplaceable(F))
              C = "interposable definition";
            if (C.empty()) {
              LastCause.erase(Key);
              PAt[{&F, ~0u}] = Es;
              PAtOurs.insert({&F, ~0u});
              Ch = true;
            } else
              LastCause[Key] = "field: " + C;
          }
        }
        for (Argument &A : F.args()) {
          if (!A.getType()->isPointerTy() ||
              PAtOurs.count({&F, A.getArgNo()}) ||
              PCons.count({&F, A.getArgNo()}))
            continue;
          SmallVector<memannot::OwnFact, 2> Es;
          bool Cand;
          std::string C = outOf(F, A, Es, Cand);
          std::string Key = F.getName().str() + "#" + utostr(A.getArgNo()) +
                            "#out";
          if (!Cand)
            continue;
          if (C.empty() && !nonReplaceable(F))
            C = "interposable definition";
          if (!C.empty()) {
            LastCause[Key] = "out: " + C;
            continue;
          }
          LastCause.erase(Key);
          PAt[{&F, A.getArgNo()}] = Es;
          PAtOurs.insert({&F, A.getArgNo()});
          Ch = true;
        }
        // an own return through a caller-side output (3.4, 3.5)
        if (F.getReturnType()->isPointerTy() && !POwn.count(&F) &&
            nonReplaceable(F)) {
          std::string Fam;
          bool Cand;
          if (ownOf(F, Fam, Cand).empty()) {
            POwn[&F] = Fam;
            LastCause.erase(F.getName().str() + "#ret");
            Ch = true;
          }
        }
      }
    }
    // PAt also caches facts read from attributes (empty or not ours): only
    // entries proved by this run are written
  }
  // ---- RC-67 step 3: the caller's last use at a proved consume call ----
  // At a direct call passing V to a proved consume parameter, the call is
  // the last use of V's root R (stripped casts) in this frame when no use of
  // R or of a value derived from it (GEP, casts, phi, select) other than the
  // call is reachable from the call. Then "mem.dead"(R, proved|infer) goes
  // on llvm.mem.fact right after the call: the caller's register copy of R
  // is dead (t0.3 4: the caller-side clear needs this). Copies of R in
  // memory are not covered. Invokes are skipped. A path that re-enters the
  // block defining R (a loop) sees a new instance of R, so that block is
  // excluded from the search; R's old instance can only cross it through a
  // phi, whose use is checked at the incoming edge.
  unsigned LastUse = 0;
  // the kind of ownership this frame has of R at At: 'a' allocation, 'c'
  // proved own call, 'f' own field, 's' own out-slot (a guarded entry counts
  // only when its guard holds at At), 0 none. Assumed facts never count.
  std::map<char, unsigned> FreeOwned;
  char ownedAt(const Value *R, const Instruction *At) {
    const Value *X = stripOwn(R);
    auto *CB = dyn_cast<CallBase>(X);
    const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
    if (Callee && !CB->isIndirectCall() && provedOwn(Callee))
      return 'c';
    if (CB && isFreshAllocCall(CB))
      return 'a';
    std::string Fm;
    if (callerOwn(X, Fm, At))
      return isa<ExtractValueInst>(X) ? 'f' : 's';
    return 0;
  }
  void lastUses() {
    Function *Fact = nullptr;
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      std::unique_ptr<DominatorTree> DT;
      std::unique_ptr<LoopInfo> LI;
      SmallVector<std::pair<CallInst *, const Value *>, 4> Sites;
      for (BasicBlock &BB : F)
        for (Instruction &I : BB) {
          auto *CB = dyn_cast<CallInst>(&I);
          const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
          if (!Callee || CB->isIndirectCall() || Callee->isIntrinsic())
            continue;
          // RC-67 step 5: a library free (proved by library contract, t0.4
          // 3.2) of a value this frame provably owns: an allocation, a
          // proved own call result, an unguarded own field or the one load
          // of an own out-slot, or a when= entry whose guard holds here
          if (const Value *FO = getFreedOperand(CB, &TLI)) {
            const Value *R = strip(FO);
            if (!isa<Constant>(R)) {
              char K = ownedAt(R, CB);
              if (K) {
                ++FreeOwned[K];
                Sites.push_back({CB, R});
              } else
                ++Refused["free: value not provably owned by the caller"];
            }
            continue;
          }
          for (unsigned J = 0; J < CB->arg_size(); ++J) {
            if (!CB->getArgOperand(J)->getType()->isPointerTy() ||
                !provedConsume(Callee, J))
              continue;
            const Value *R = strip(CB->getArgOperand(J));
            if (isa<Constant>(R))
              continue;
            Sites.push_back({CB, R});
          }
        }
      for (auto &[CB, R] : Sites) {
        if (!DT) {
          DT = std::make_unique<DominatorTree>(F);
          LI = std::make_unique<LoopInfo>(*DT);
        }
        bool Later = false;
        SmallPtrSet<BasicBlock *, 1> Excl;
        if (auto *RI = dyn_cast<Instruction>(R))
          Excl.insert(const_cast<BasicBlock *>(RI->getParent()));
        SmallVector<const Value *, 8> W{R};
        SmallPtrSet<const Value *, 16> S;
        while (!W.empty() && !Later) {
          const Value *V = W.pop_back_val();
          if (!S.insert(V).second)
            continue;
          for (const Use &U : V->uses()) {
            auto *UI = dyn_cast<Instruction>(U.getUser());
            if (!UI || UI == CB)
              continue;
            if (isa<GetElementPtrInst, BitCastInst, AddrSpaceCastInst,
                    PHINode, SelectInst>(UI))
              W.push_back(UI);
            const Instruction *At = UI;
            if (auto *Ph = dyn_cast<PHINode>(UI))
              At = Ph->getIncomingBlock(U)->getTerminator();
            // a use in R's own block is reached later only by re-entering
            // that block (a new instance) unless it follows the call there
            if (Excl.count(const_cast<BasicBlock *>(At->getParent())) &&
                !(At->getParent() == CB->getParent() && CB->comesBefore(At)))
              continue;
            if (isPotentiallyReachable(CB, At, &Excl, DT.get(), LI.get())) {
              Later = true;
              break;
            }
          }
        }
        if (Later) {
          ++Refused["last use: the caller uses the pointer after the call"];
          continue;
        }
        if (!Fact)
          Fact = Intrinsic::getOrInsertDeclaration(&M, Intrinsic::mem_fact);
        Type *I64 = Type::getInt64Ty(M.getContext());
        OperandBundleDef OB(
            memannot::TagDead.str(),
            std::vector<Value *>{
                const_cast<Value *>(R),
                ConstantInt::get(I64, memannot::factInfo(memannot::FS_Proved,
                                                         memannot::FO_Infer))});
        CallInst::Create(Fact, {}, {OB}, "",
                         std::next(CB->getIterator()));
        ++LastUse;
      }
    }
  }
  unsigned FreeFacts = 0;
  memannot::AllocFamilyCounts FamC;
  void run() {
    // [LLM-generated] ABI u0.2 5.1: assumed "mem.free" (org=spec) on every
    // deallocation call under -cheri-free-facts. Assumed: ends() does not
    // read it as a proof; it only adds the late clears.
    if (memannot::freeFactsEnabled())
      FreeFacts = memannot::addLibraryFreeFacts(M);
    applyLibcSpec();
    applyLibcOutSpec();
    bool Changed = true;
    std::map<std::string, std::string> LastCause; // key -> cause
    std::map<std::string, std::string> BorrowCause;
    for (unsigned Round = 0; Changed && Round < 64; ++Round) {
      Changed = false;
      for (Function &F : M) {
        if (F.isDeclaration())
          continue;
        for (Argument &A : F.args()) {
          if (!A.getType()->isPointerTy() || PCons.count({&F, A.getArgNo()}))
            continue;
          std::string Fam;
          bool Cand;
          std::string C = consumeOf(F, A, Fam, Cand);
          std::string Key = F.getName().str() + "#" + utostr(A.getArgNo());
          if (!Cand) {
            LastCause.erase(Key);
            continue;
          }
          if (!nonReplaceable(F))
            C = "interposable definition";
          if (!C.empty()) {
            LastCause[Key] = "consume: " + C;
            continue;
          }
          LastCause.erase(Key);
          PCons.insert({&F, A.getArgNo()});
          PConsFam[{&F, A.getArgNo()}] = Fam.empty() ? "?" : Fam;
          Changed = true;
        }
        if (F.getReturnType()->isPointerTy() && !POwn.count(&F)) {
          std::string Fam;
          bool Cand;
          std::string C = ownOf(F, Fam, Cand);
          std::string Key = F.getName().str() + "#ret";
          if (!Cand) {
            LastCause.erase(Key);
            continue;
          }
          if (!nonReplaceable(F))
            C = "interposable definition";
          if (!C.empty()) {
            LastCause[Key] = "own: " + C;
            if (ContractTrace && C == "not every return is a fresh allocation")
              LastCause[Key] += " [" + BadLeaf + "]";
            continue;
          }
          LastCause.erase(Key);
          POwn[&F] = Fam;
          Changed = true;
        }
      }
    }
    // borrows and borrowed-from returns (after ownership; borrows to a
    // fixpoint over callees' proved borrows)
    for (bool Ch = true; Ch;) {
      Ch = false;
      for (Function &F : M) {
        if (F.isDeclaration())
          continue;
        for (Argument &A : F.args()) {
          if (!A.getType()->isPointerTy() || PCons.count({&F, A.getArgNo()}) ||
              PBorrow.count({&F, A.getArgNo()}))
            continue;
          // [LLM-generated] RC-78: an unused pointer parameter is never
          // captured, freed or written by F, so borrowOf proves k=borrow.
          std::string Key = F.getName().str() + "#" + utostr(A.getArgNo());
          if (LastCause.count(Key))
            continue; // a consume candidate (it is ended somewhere)
          bool Mut;
          std::string C = borrowOf(F, A, Mut);
          if (C.empty() && !nonReplaceable(F))
            C = "interposable definition";
          if (!C.empty()) {
            BorrowCause[Key] = "borrow: " + C;
            if (C == "passed to a libc-spec borrow (assumed)") {
              TrustSpec = true;
              bool M2;
              if (borrowOf(F, A, M2).empty())
                SpecWouldClear.insert(Key);
              TrustSpec = false;
            }
            continue;
          }
          BorrowCause.erase(Key);
          PBorrow[{&F, A.getArgNo()}] = Mut;
          Ch = true;
        }
      }
    }
    // Greatest fixpoint over cyclic calls between defined functions: every
    // remaining candidate is assumed to be a shared borrow, and candidates
    // whose walk then fails are dropped, until no candidate is dropped.
    {
      for (Function &F : M) {
        if (F.isDeclaration() || !nonReplaceable(F))
          continue;
        for (Argument &A : F.args()) {
          if (!A.getType()->isPointerTy() || PCons.count({&F, A.getArgNo()}) ||
              PBorrow.count({&F, A.getArgNo()}))
            continue;
          std::string Key = F.getName().str() + "#" + utostr(A.getArgNo());
          if (LastCause.count(Key))
            continue;
          OptCand.insert({&F, A.getArgNo()});
        }
      }
      Optimistic = true;
      for (bool Ch = true; Ch;) {
        Ch = false;
        for (Function &F : M) {
          if (F.isDeclaration())
            continue;
          for (Argument &A : F.args()) {
            if (!OptCand.count({&F, A.getArgNo()}))
              continue;
            bool Mut;
            if (!borrowOf(F, A, Mut).empty()) {
              OptCand.erase({&F, A.getArgNo()});
              Ch = true;
            }
          }
        }
      }
      for (auto &K : OptCand) {
        bool Mut = false;
        borrowOf(*const_cast<Function *>(K.first),
                 *K.first->getArg(K.second), Mut);
        PBorrow[K] = Mut;
        BorrowCause.erase(K.first->getName().str() + "#" + utostr(K.second));
      }
      Optimistic = false;
      OptCand.clear();
    }
    // [LLM-generated] RC-78 v3: deep non-escape summaries, then a second
    // borrow inference in which local slots passed to deep callees are
    // followed (DeepSlots). Deep candidates are pointer parameters of
    // defined, non-interposable (or internal) functions that are proved
    // borrows or still borrow candidates; greatest fixpoint.
    {
      if (NamedMDNode *MD = M.getNamedMetadata(DeepMD))
        for (const MDNode *N : MD->operands()) {
          if (N->getNumOperands() != 2)
            continue;
          auto *S = dyn_cast<MDString>(N->getOperand(0));
          auto *C = mdconst::dyn_extract<ConstantInt>(N->getOperand(1));
          if (!S || !C)
            continue;
          const Function *DF = M.getFunction(S->getString());
          // only declarations carry imported summaries; a definition is
          // re-analysed here
          if (DF && DF->isDeclaration() && C->getZExtValue() < DF->arg_size())
            DeepImported.insert({DF, C->getZExtValue()});
        }
      for (Function &F : M) {
        if (F.isDeclaration() || !deepVisible(F))
          continue;
        for (Argument &A : F.args())
          if (A.getType()->isPointerTy() &&
              !PCons.count({&F, A.getArgNo()}))
            DeepCand.insert({&F, A.getArgNo()});
      }
      DeepOpt = true;
      for (bool Ch = true; Ch;) {
        Ch = false;
        for (auto It = DeepCand.begin(); It != DeepCand.end();) {
          Function &F = *const_cast<Function *>(It->first);
          if (!deepOf(F, It->second)) {
            It = DeepCand.erase(It);
            Ch = true;
          } else
            ++It;
        }
      }
      DeepOpt = false;
      PDeep.insert(DeepCand.begin(), DeepCand.end());
      DeepCand.clear();
      DeepSlots = true;
      // re-run the borrow inference for parameters not yet proved
      for (bool Ch = true; Ch;) {
        Ch = false;
        for (Function &F : M) {
          if (F.isDeclaration())
            continue;
          for (Argument &A : F.args()) {
            if (!A.getType()->isPointerTy() ||
                PCons.count({&F, A.getArgNo()}) ||
                PBorrow.count({&F, A.getArgNo()}))
              continue;
            std::string Key = F.getName().str() + "#" + utostr(A.getArgNo());
            if (LastCause.count(Key))
              continue;
            bool Mut;
            std::string C = borrowOf(F, A, Mut);
            if (C.empty() && !nonReplaceable(F))
              C = "interposable definition";
            if (!C.empty()) {
              BorrowCause[Key] = "borrow: " + C;
              continue;
            }
            BorrowCause.erase(Key);
            PBorrow[{&F, A.getArgNo()}] = Mut;
            Ch = true;
          }
        }
      }
      for (Function &F : M) {
        if (F.isDeclaration() || !nonReplaceable(F))
          continue;
        for (Argument &A : F.args()) {
          if (!A.getType()->isPointerTy() ||
              PCons.count({&F, A.getArgNo()}) ||
              PBorrow.count({&F, A.getArgNo()}))
            continue;
          std::string Key = F.getName().str() + "#" + utostr(A.getArgNo());
          if (LastCause.count(Key))
            continue;
          OptCand.insert({&F, A.getArgNo()});
        }
      }
      Optimistic = true;
      for (bool Ch = true; Ch;) {
        Ch = false;
        for (Function &F : M) {
          if (F.isDeclaration())
            continue;
          for (Argument &A : F.args()) {
            if (!OptCand.count({&F, A.getArgNo()}))
              continue;
            bool Mut;
            if (!borrowOf(F, A, Mut).empty()) {
              OptCand.erase({&F, A.getArgNo()});
              Ch = true;
            }
          }
        }
      }
      for (auto &K : OptCand) {
        bool Mut = false;
        borrowOf(*const_cast<Function *>(K.first),
                 *K.first->getArg(K.second), Mut);
        PBorrow[K] = Mut;
        BorrowCause.erase(K.first->getName().str() + "#" + utostr(K.second));
      }
      Optimistic = false;
      OptCand.clear();
    }
    for (Function &F : M) {
      if (F.isDeclaration() || !F.getReturnType()->isPointerTy() ||
          POwn.count(&F))
        continue;
      unsigned N;
      bool Cand;
      std::string C = fromOf(F, N, Cand);
      if (!Cand)
        continue;
      if (C.empty() && !nonReplaceable(F))
        C = "interposable definition";
      if (!C.empty()) {
        LastCause[F.getName().str() + "#from"] = "borrowed: " + C;
        continue;
      }
      PFrom[&F] = N;
    }
    runOutputs(LastCause);
    for (auto &[K, C] : BorrowCause)
      LastCause[K + "#b"] = C;
    for (auto &[K, C] : LastCause) {
      ++Refused[C];
      if (ContractTrace)
        errs() << "cheri-temporal-trace: REFUSED " << K << ": " << C << "\n";
    }
    for (Function &F : M) {
      for (Argument &A : F.args())
        if (PCons.count({&F, A.getArgNo()})) {
          std::string Fam = PConsFam[{&F, A.getArgNo()}];
          if (write(F, A.getArgNo(), memannot::OwnFact::K_Consume,
                    Fam == "?" ? "" : Fam))
            ++Consume;
        }
      if (POwn.count(&F) &&
          write(F, std::nullopt, memannot::OwnFact::K_Own, POwn[&F]))
        ++Own;
      for (Argument &A : F.args())
        if (auto It = PBorrow.find({&F, A.getArgNo()}); It != PBorrow.end() &&
            write(F, A.getArgNo(), memannot::OwnFact::K_Borrow, "",
                  It->second))
          ++(It->second ? BorrowMut : Borrow);
      if (PFrom.count(&F) &&
          write(F, std::nullopt, memannot::OwnFact::K_Borrowed, "", false,
                PFrom[&F]))
        ++From;
    }
    for (auto &[Key, Es] : PAt) {
      if (!PAtOurs.count(Key) || Es.empty())
        continue;
      Function &F = *const_cast<Function *>(Key.first);
      std::optional<unsigned> ArgNo;
      if (Key.second != ~0u)
        ArgNo = Key.second;
      if (!writeAt(F, ArgNo, Es))
        continue;
      for (const memannot::OwnFact &E : Es) {
        if (ArgNo) {
          ++OutSlot;
          OutWhen += E.When.has_value();
          OutInOut += E.InOut;
        } else {
          ++RetField;
          RetFieldWhen += E.When.has_value();
        }
      }
    }
    // [LLM-generated] RC-78 v3: write the proved deep summaries
    {
      NamedMDNode *MD = M.getOrInsertNamedMetadata(DeepMD);
      std::set<std::pair<std::string, unsigned>> Have;
      for (const MDNode *N : MD->operands())
        if (N->getNumOperands() == 2)
          if (auto *S = dyn_cast<MDString>(N->getOperand(0)))
            if (auto *C = mdconst::dyn_extract<ConstantInt>(N->getOperand(1)))
              Have.insert({S->getString().str(), C->getZExtValue()});
      auto addMD = [&](const Function *F, unsigned I) {
        if (!Have.insert({F->getName().str(), I}).second)
          return;
        Metadata *Ops[] = {MDString::get(M.getContext(), F->getName()),
                           ConstantAsMetadata::get(ConstantInt::get(
                               Type::getInt32Ty(M.getContext()), I))};
        MD->addOperand(MDNode::get(M.getContext(), Ops));
      };
      // imported summaries on declarations are kept for re-runs
      for (auto &[DF, DI] : DeepImported)
        addMD(DF, DI);
    for (auto &[DF, DI] : PDeep) {
      Function &F = *const_cast<Function *>(DF);
      if (F.isDeclaration() || !deepVisible(F))
        continue;
      addMD(&F, DI);
      if (ContractTrace)
        errs() << "cheri-temporal-trace: DEEP " << F.getName() << "#" << DI
               << "\n";
    }
    }
    lastUses();
    // [LLM-generated] ABI u0.2 5.5: allocator family check (counts always;
    // warning / trap under -cheri-alloc-family-check).
    {
      unsigned FM = memannot::allocFamilyCheckMode();
      FamC = memannot::checkAllocFamilies(M, FM >= 1, FM >= 2);
    }
    // census of the module's "mem.own" facts after the run
    auto Count = [&](AttributeSet AS) {
      Attribute At = AS.getAttribute(memannot::OwnAttr);
      if (!At.isValid())
        return;
      // t0.4: every entry (the carrier's and the output entries)
      SmallVector<memannot::OwnFact, 2> Es;
      if (memannot::parseOwnEntries(At.getValueAsString(), Es))
        for (const memannot::OwnFact &O : Es)
          ++(O.Status == memannot::FS_Proved ? ProvedOwn : AssumedOwn);
    };
    for (Function &F : M) {
      AttributeList AL = F.getAttributes();
      Count(AL.getRetAttrs());
      for (unsigned I = 0; I < F.arg_size(); ++I)
        Count(AL.getParamAttrs(I));
      for (BasicBlock &BB : F)
        for (Instruction &I : BB)
          if (auto *CB = dyn_cast<CallBase>(&I)) {
            if (getFreedOperand(CB, &TLI))
              ++Frees;
            // call sites whose callee carries a proved fact of this run
            // (the facts crossing a function boundary)
            if (const Function *CF = CB->getCalledFunction()) {
              if (POwn.count(CF))
                ++OwnSites;
              for (unsigned J = 0; J < CB->arg_size(); ++J)
                if (PCons.count({CF, J})) {
                  ++ConsumeSites;
                  break;
                }
            }
            for (unsigned J = 0; J < CB->arg_size(); ++J)
              Count(CB->getAttributes().getParamAttrs(J));
          }
    }
    if (!InferStats && InferStatsOut.empty())
      return;
    std::string Line;
    raw_string_ostream OS(Line);
    OS << "cheri-temporal-own: " << M.getModuleIdentifier()
       << " own_consume=" << Consume << " own_ret=" << Own
       << " own_borrow=" << Borrow << " own_borrow_mut=" << BorrowMut
       << " own_borrowed_from=" << From << " own_libc_spec_facts=" << SpecFacts
       << " own_libc_spec_would_clear=" << SpecWouldClear.size()
       << " own_last_use=" << LastUse
       << " own_upgraded=" << Upgraded << " own_proved_all=" << ProvedOwn
       << " own_assumed_all=" << AssumedOwn << " frees=" << Frees
       << " own_consume_sites=" << ConsumeSites << " own_ret_sites=" << OwnSites
       << " own_out_slot=" << OutSlot << " own_out_when=" << OutWhen
       << " own_out_inout=" << OutInOut << " own_ret_field=" << RetField
       << " own_ret_field_when=" << RetFieldWhen
       << " own_out_spec=" << OutSpec
       << " own_caller_field=" << CallerFieldSeen.size()
       << " own_caller_slot=" << CallerSlotSeen.size()
       << " own_free_owned_alloc=" << FreeOwned['a']
       << " own_free_owned_call=" << FreeOwned['c']
       << " own_free_owned_field=" << FreeOwned['f']
       << " own_free_owned_slot=" << FreeOwned['s']
       << " own_guard_discharged=" << GuardDischarged
       << " own_free_facts=" << FreeFacts
       << " own_fam_checked=" << FamC.Checked
       << " own_fam_mismatch=" << FamC.Mismatch
       << " own_fam_trapped=" << FamC.Trapped
       << " own_nofam_site=" << FamC.NoFamSite
       << " own_nofam_sig=" << FamC.NoFamSig;
    for (auto &[C, N] : Refused) {
      std::string K = C;
      for (char &Ch : K)
        if (!isAlnum(Ch))
          Ch = '_';
      OS << " own_refused_" << K << "=" << N;
    }
    OS << "\n";
    if (InferStats)
      errs() << Line;
    if (!InferStatsOut.empty()) {
      std::error_code EC;
      raw_fd_ostream Fo(InferStatsOut, EC,
                        sys::fs::OF_Append | sys::fs::OF_Text);
      if (!EC)
        Fo << Line;
    }
  }
};
} // namespace


// [LLM-generated] Bounds-expression prototype: requirement inference for
// C/C++ function parameters and recovery of source checks under them.
static cl::opt<bool> BoundsExpr(
    "cheri-infer-bounds-expr", cl::init(true), cl::Hidden,
    cl::desc("Infer ghost bounds-expression requirements on pointer "
             "parameters of C/C++ definitions from the body, and recover "
             "source checks under them (detection records only)"));

namespace {
struct BXReq {
  memannot::SpanRel Rel;
  std::string Text;
  const char *Why = "";
};

// Recognize CHERI pointer-retargeting: gep i8, B, cap.diff(P, B) (or
// gep i8, B, sub(ptrtoint(P), ptrtoint(B))) which preserves P's address.
static const Value *bxRetargetBase(const GEPOperator *G, const DataLayout &DL) {
  if (G->getNumIndices() != 1)
    return nullptr;
  Type *SrcTy = G->getSourceElementType();
  if (!SrcTy->isSized() || DL.getTypeAllocSize(SrcTy).getFixedValue() != 1)
    return nullptr;
  const Value *B = G->getPointerOperand();
  const Value *Idx = G->idx_begin()->get();
  if (auto *II = dyn_cast<IntrinsicInst>(Idx)) {
    if (II->getIntrinsicID() == Intrinsic::cheri_cap_diff &&
        II->getArgOperand(1) == B)
      return II->getArgOperand(0);
  }
  if (auto *BO = dyn_cast<BinaryOperator>(Idx)) {
    if (BO->getOpcode() == Instruction::Sub) {
      auto *P1 = dyn_cast<PtrToIntInst>(BO->getOperand(0));
      auto *P2 = dyn_cast<PtrToIntInst>(BO->getOperand(1));
      if (P1 && P2 && P2->getPointerOperand() == B)
        return P1->getPointerOperand();
    }
  }
  return nullptr;
}

static const Value *bxStrip(const Value *V, const DataLayout *DL = nullptr) {
  SmallPtrSet<const Value *, 8> Seen;
  for (;;) {
    if (!Seen.insert(V).second)
      return V;
    if (auto *G = dyn_cast<GEPOperator>(V)) {
      if (DL) {
        if (const Value *P = bxRetargetBase(G, *DL)) {
          V = P;
          continue;
        }
      }
      V = G->getPointerOperand();
      continue;
    }
    if (auto *BC = dyn_cast<BitCastInst>(V)) { V = BC->getOperand(0); continue; }
    if (auto *A = dyn_cast<AddrSpaceCastInst>(V)) { V = A->getOperand(0); continue; }
    if (auto *CE = dyn_cast<ConstantExpr>(V)) {
      if (CE->getOpcode() == Instruction::BitCast) { V = CE->getOperand(0); continue; }
    }
    return V;
  }
}

// Collect all pointer Argument roots reachable through casts/GEPs/phis/selects.
// Returns false if any non-cycle leaf is not a pointer Argument.
static bool bxCollectRootsRec(const Value *V, const DataLayout &DL,
                              SmallPtrSetImpl<const Value *> &Seen,
                              SmallVectorImpl<const Argument *> &Roots) {
  V = bxStrip(V, &DL);
  if (!Seen.insert(V).second)
    return true; // cycle edge adds no new root
  if (auto *A = dyn_cast<Argument>(V)) {
    if (!A->getType()->isPointerTy())
      return false;
    if (!llvm::is_contained(Roots, A))
      Roots.push_back(A);
    return true;
  }
  if (auto *P = dyn_cast<PHINode>(V)) {
    for (const Value *In : P->incoming_values())
      if (!bxCollectRootsRec(In, DL, Seen, Roots))
        return false;
    return true;
  }
  if (auto *SI = dyn_cast<SelectInst>(V))
    return bxCollectRootsRec(SI->getTrueValue(), DL, Seen, Roots) &&
           bxCollectRootsRec(SI->getFalseValue(), DL, Seen, Roots);
  if (auto *II = dyn_cast<IntrinsicInst>(V))
    if (II->getIntrinsicID() == Intrinsic::mem_claim ||
        II->getIntrinsicID() == Intrinsic::cheri_cap_build ||
        II->getIntrinsicID() == Intrinsic::cheri_bounded_stack_cap)
      return bxCollectRootsRec(II->getArgOperand(0), DL, Seen, Roots);
  // Follow direct calls to defined callees that return a pointer derived from
  // their pointer arguments (e.g. __partition_with_equals_on_left).
  if (auto *CB = dyn_cast<CallBase>(V)) {
    Function *Callee = CB->getCalledFunction();
    if (Callee && !Callee->isDeclaration() && Callee != CB->getFunction()) {
      SmallVector<const Argument *, 4> CalleeRoots;
      bool AllOk = true, AnyRet = false;
      for (const BasicBlock &BB : *Callee)
        if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator()))
          if (const Value *RV = RI->getReturnValue()) {
            AnyRet = true;
            SmallVector<const Argument *, 4> Tmp;
            SmallPtrSet<const Value *, 16> SubSeen;
            // Shallow non-call root collection inside Callee
            if (!bxCollectRootsRec(RV, DL, SubSeen, Tmp) || Tmp.empty()) { AllOk = false; break; }
            for (const Argument *A : Tmp)
              if (!llvm::is_contained(CalleeRoots, A)) CalleeRoots.push_back(A);
          }
      if (AllOk && AnyRet && !CalleeRoots.empty()) {
        for (const Argument *A : CalleeRoots) {
          unsigned K = A->getArgNo();
          if (K >= CB->arg_size() || !bxCollectRootsRec(CB->getArgOperand(K), DL, Seen, Roots))
            return false;
        }
        return true;
      }
    }
  }
  // Follow loads from an sret alloca filled by a defined callee (e.g. pair<It,bool>
  // returned by __partition_with_equals_on_right / __bitset_partition).
  if (auto *LI = dyn_cast<LoadInst>(V)) {
    if (auto *AI = dyn_cast<AllocaInst>(LI->getPointerOperand())) {
      const CallBase *SretCall = nullptr;
      for (const User *U : AI->users()) {
        if (auto *CB = dyn_cast<CallBase>(U)) {
          if (CB->arg_size() >= 1 && CB->getArgOperand(0) == AI && CB->getCalledFunction() &&
              !CB->getCalledFunction()->isDeclaration() &&
              CB->getCalledFunction() != LI->getFunction() &&
              CB->getCalledFunction()->arg_size() >= 1 &&
              CB->getCalledFunction()->getArg(0)->hasStructRetAttr()) {
            if (SretCall) { SretCall = nullptr; break; }
            SretCall = CB;
          }
        }
      }
      if (SretCall) {
        Function *Callee = SretCall->getCalledFunction();
        const Argument *SretArg = Callee->getArg(0);
        SmallVector<const Argument *, 4> CalleeRoots;
        bool AllOk = true, AnyStore = false;
        for (const BasicBlock &BB : *Callee)
          for (const Instruction &I : BB)
            if (auto *SI = dyn_cast<StoreInst>(&I))
              if (SI->getPointerOperand() == SretArg && SI->getValueOperand()->getType()->isPointerTy()) {
                AnyStore = true;
                SmallVector<const Argument *, 4> Tmp;
                SmallPtrSet<const Value *, 16> SubSeen;
                if (!bxCollectRootsRec(SI->getValueOperand(), DL, SubSeen, Tmp) || Tmp.empty()) { AllOk = false; break; }
                for (const Argument *A : Tmp)
                  if (!llvm::is_contained(CalleeRoots, A)) CalleeRoots.push_back(A);
              }
        if (AllOk && AnyStore && !CalleeRoots.empty()) {
          for (const Argument *A : CalleeRoots) {
            unsigned K = A->getArgNo();
            if (K >= SretCall->arg_size() || !bxCollectRootsRec(SretCall->getArgOperand(K), DL, Seen, Roots))
              return false;
          }
          return true;
        }
      }
    }
  }
  return false;
}

static bool bxCollectRoots(const Value *V, const DataLayout &DL,
                           SmallVectorImpl<const Argument *> &Roots) {
  SmallPtrSet<const Value *, 16> Seen;
  Roots.clear();
  return bxCollectRootsRec(V, DL, Seen, Roots) && !Roots.empty();
}

// Single root argument of a pointer, following phis and selects.
static const Argument *bxRootArg(const Value *V, const DataLayout &DL) {
  SmallVector<const Argument *, 4> Roots;
  if (!bxCollectRoots(V, DL, Roots) || Roots.size() != 1)
    return nullptr;
  return Roots[0];
}

// Check if V is a sub-range end derived from L and P: a phi (or GEP of a phi)
// whose roots are exactly {P, L} and that has an incoming value rooted solely
// at L.
static const Argument *bxSubRangeEndArg(const Value *Y, const Argument *P,
                                        const DataLayout &DL) {
  if (const Argument *L = bxRootArg(Y, DL))
    return L != P ? L : nullptr;
  SmallVector<const Argument *, 4> Roots;
  if (!bxCollectRoots(Y, DL, Roots) || Roots.size() != 2)
    return nullptr;
  const Argument *L = nullptr;
  if (Roots[0] == P) L = Roots[1];
  else if (Roots[1] == P) L = Roots[0];
  else return nullptr;
  const Value *Base = bxStrip(Y, &DL);
  auto *PN = dyn_cast<PHINode>(Base);
  if (!PN)
    return nullptr;
  for (const Value *In : PN->incoming_values())
    if (bxRootArg(In, DL) == L)
      return L;
  return nullptr;
}

// Determine the constant byte stride of a stepping pointer induction variable.
// Returns +step for a forward walk, -step for a backward walk, or nullopt if
// V is not a constant-stride pointer walk.
static std::optional<int64_t> bxWalkStep(const Value *V, const DataLayout &DL) {
  const PHINode *PN = dyn_cast<PHINode>(V);
  if (!PN) {
    if (auto *G = dyn_cast<GEPOperator>(V)) {
      APInt O(64, 0);
      if (G->accumulateConstantOffset(DL, O))
        PN = dyn_cast<PHINode>(G->getPointerOperand());
    }
  }
  if (!PN || !PN->getType()->isPointerTy())
    return std::nullopt;
  // Walk backward from each incoming value of PN to see if it steps from PN by
  // a non-zero constant byte offset.
  std::optional<int64_t> Step;
  for (const Value *In : PN->incoming_values()) {
    const Value *Cur = In;
    int64_t Off = 0;
    bool ReachedPN = false;
    SmallPtrSet<const Value *, 8> Vis;
    for (unsigned Depth = 0; Depth < 8; ++Depth) {
      if (!Vis.insert(Cur).second) break;
      if (Cur == PN) { ReachedPN = true; break; }
      if (auto *G = dyn_cast<GEPOperator>(Cur)) {
        APInt O(64, 0);
        if (!G->accumulateConstantOffset(DL, O)) break;
        Off += O.getSExtValue();
        Cur = G->getPointerOperand();
        continue;
      }
      if (auto *BC = dyn_cast<BitCastInst>(Cur)) { Cur = BC->getOperand(0); continue; }
      if (auto *AC = dyn_cast<AddrSpaceCastInst>(Cur)) { Cur = AC->getOperand(0); continue; }
      break;
    }
    if (ReachedPN && Off != 0) {
      if (Step && *Step != Off)
        return std::nullopt;
      Step = Off;
    }
  }
  return Step;
}

// Check if an integer value is known non-negative from IR alone (no clang attrs).
static bool bxKnownNonNegInt(const Value *V, unsigned Depth = 0) {
  if (Depth > 4) return false;
  if (auto *C = dyn_cast<ConstantInt>(V))
    return !C->isNegative();
  if (isa<ZExtInst>(V))
    return true;
  if (auto *BO = dyn_cast<BinaryOperator>(V)) {
    if (BO->getOpcode() == Instruction::LShr || BO->getOpcode() == Instruction::And) {
      if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)))
        if (!C->isNegative()) return true;
    }
    if (BO->getOpcode() == Instruction::Add && BO->hasNoUnsignedWrap())
      return bxKnownNonNegInt(BO->getOperand(0), Depth + 1) &&
             bxKnownNonNegInt(BO->getOperand(1), Depth + 1);
  }
  if (auto *SI = dyn_cast<SelectInst>(V)) {
    // e.g. select (ult %pos, %len), %pos + 1, %len  (from find_last_not_of)
    if (auto *IC = dyn_cast<ICmpInst>(SI->getCondition())) {
      if (IC->isUnsigned())
        return true;
    }
    return bxKnownNonNegInt(SI->getTrueValue(), Depth + 1) &&
           bxKnownNonNegInt(SI->getFalseValue(), Depth + 1);
  }
  return false;
}

// A declared field read at entry: load of a pointer or integer from
// (argument K) + constant offset, in the entry block.
struct BXField { const Argument *K; uint64_t Off; };
static std::optional<BXField> bxField(const Value *V, const Function &F) {
  auto *L = dyn_cast<LoadInst>(V);
  if (!L) return std::nullopt;
  const Value *P = L->getPointerOperand();
  uint64_t Off = 0;
  if (auto *G = dyn_cast<GetElementPtrInst>(P)) {
    APInt O(64, 0);
    if (!G->accumulateConstantOffset(F.getParent()->getDataLayout(), O)) return std::nullopt;
    Off = O.getZExtValue();
    P = G->getPointerOperand();
  }
  auto *A = dyn_cast<Argument>(P);
  if (!A || !A->getType()->isPointerTy()) return std::nullopt;
  if (L->getParent() != &F.getEntryBlock())
    return std::nullopt;
  return BXField{A, Off};
}

static bool bxRust(const Function &F) {
  if (F.getName().starts_with("_R") || (F.getName().starts_with("_ZN") && F.getName().contains("Cs")))
    return true;
  for (const Argument &A : F.args())
    if (A.hasAttribute(memannot::SpanAttr) && A.getAttributes().getAttribute(memannot::SpanAttr).isStringAttribute() &&
        A.getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().contains("org=type"))
      return true;
  return F.hasFnAttribute("mem.alloc_inbounds");
}

static uint64_t bxAccessSize(const Instruction *I, const DataLayout &DL) {
  Type *T = nullptr;
  if (auto *L = dyn_cast<LoadInst>(I)) T = L->getType();
  else if (auto *S = dyn_cast<StoreInst>(I)) T = S->getValueOperand()->getType();
  if (!T || !T->isSized() || T->isAggregateType()) return 0;
  return DL.getTypeStoreSize(T).getFixedValue();
}

static const Value *bxMemPtr(const Instruction *I) {
  if (auto *L = dyn_cast<LoadInst>(I)) return L->getPointerOperand();
  if (auto *S = dyn_cast<StoreInst>(I)) return S->getPointerOperand();
  return nullptr;
}
} // namespace


namespace {
struct BXInfer {
  Module &M;
  const DataLayout &DL;
  unsigned NReq = 0, NRec = 0, NDis = 0, NDisCaller = 0, NDisFail = 0, NDisUnknown = 0;
  BXInfer(Module &M) : M(M), DL(M.getDataLayout()) {}

  static std::string dbgWhere(const Instruction *I) {
    std::string Str; raw_string_ostream OS(Str);
    const DebugLoc *DL = &I->getDebugLoc();
    if (!*DL && I->hasOneUse())
      if (auto *U = dyn_cast<Instruction>(*I->user_begin()))
        DL = &U->getDebugLoc();
    if (*DL)
      OS << " at " << (*DL)->getFilename() << ":" << DL->getLine();
    return Str;
  }

  // accesses in F whose pointer is derived from P
  void accessesOf(Function &F, const Argument *P, SmallVectorImpl<const Instruction *> &Out) {
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB)
        if (const Value *Ptr = bxMemPtr(&I))
          if (bxRootArg(Ptr, DL) == P)
            Out.push_back(&I);
  }

  // Any call or memory access using a pointer derived from P (for generic
  // algorithms like sort<shared_ptr> whose element accesses are in comparator calls).
  bool hasUseInAccessOrCall(Function &F, const Argument *P) {
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB) {
        if (const Value *Ptr = bxMemPtr(&I))
          if (bxRootArg(Ptr, DL) == P)
            return true;
        if (auto *CB = dyn_cast<CallBase>(&I)) {
          if (isa<IntrinsicInst>(CB)) continue;
          for (const Value *Arg : CB->args())
            if (Arg->getType()->isPointerTy() && bxRootArg(Arg, DL) == P)
              return true;
        }
      }
    return false;
  }

  // Trace an integer value back to an integer Argument through casts,
  // constant add/sub (e.g. n - 1), umin(n, cap), or usub.sat(n, 1).
  static const Argument *traceIntArg(const Value *V, unsigned Depth = 0) {
    if (Depth > 4 || !V || !V->getType()->isIntegerTy()) return nullptr;
    if (auto *A = dyn_cast<Argument>(V)) return A;
    if (auto *C = dyn_cast<CastInst>(V)) {
      if (C->getOpcode() == Instruction::ZExt || C->getOpcode() == Instruction::SExt ||
          C->getOpcode() == Instruction::Trunc)
        return traceIntArg(C->getOperand(0), Depth + 1);
    }
    if (auto *BO = dyn_cast<BinaryOperator>(V)) {
      if (BO->getOpcode() == Instruction::Add || BO->getOpcode() == Instruction::Sub) {
        if (isa<ConstantInt>(BO->getOperand(1)))
          return traceIntArg(BO->getOperand(0), Depth + 1);
      }
    }
    if (auto *II = dyn_cast<IntrinsicInst>(V)) {
      if (II->getIntrinsicID() == Intrinsic::usub_sat &&
          isa<ConstantInt>(II->getArgOperand(1))) {
        if (const Argument *A = traceIntArg(II->getArgOperand(0), Depth + 1)) return A;
      }
    }
    return nullptr;
  }

  // Match byte-count expression: N, N * C, or N << K (peeling constant
  // add/sub offsets such as n + 4 or n - 1 so the paired parameter is still
  // recorded as an assumed span even when the body overruns it).
  // Returns (Arg, ElemScale) where total bytes = Arg * ElemScale.
  static std::pair<const Argument *, uint64_t> matchScaledIntArg(const Value *V) {
    for (unsigned D = 0; D < 4 && V; ++D) {
      if (auto *C = dyn_cast<CastInst>(V)) {
        if (C->getOpcode() == Instruction::ZExt ||
            C->getOpcode() == Instruction::SExt ||
            C->getOpcode() == Instruction::Trunc) {
          V = C->getOperand(0);
          continue;
        }
      }
      if (auto *BO = dyn_cast<BinaryOperator>(V)) {
        if ((BO->getOpcode() == Instruction::Add ||
             BO->getOpcode() == Instruction::Sub) &&
            isa<ConstantInt>(BO->getOperand(1))) {
          V = BO->getOperand(0);
          continue;
        }
      }
      break;
    }
    if (const Argument *A = intArg(V)) return {A, 1};
    if (auto *BO = dyn_cast<BinaryOperator>(V)) {
      if (BO->getOpcode() == Instruction::Mul) {
        if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)))
          if (const Argument *A = intArg(BO->getOperand(0)))
            if (C->getZExtValue() > 0 && C->getZExtValue() <= 4096)
              return {A, C->getZExtValue()};
        if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(0)))
          if (const Argument *A = intArg(BO->getOperand(1)))
            if (C->getZExtValue() > 0 && C->getZExtValue() <= 4096)
              return {A, C->getZExtValue()};
      } else if (BO->getOpcode() == Instruction::Shl) {
        if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)))
          if (C->getZExtValue() < 12)
            if (const Argument *A = intArg(BO->getOperand(0)))
              return {A, uint64_t(1) << C->getZExtValue()};
      }
    }
    return {nullptr, 0};
  }

  // Reject multi-index struct-field GEPs (e.g. ucp->uc_mcontext.gp_a[i]) so we
  // do not mistake an index into a fixed embedded struct array for an array
  // length on the outer struct pointer.
  bool isStructFieldGepChain(const Value *Ptr, const Argument *P) {
    const Value *Cur = Ptr;
    for (unsigned D = 0; D < 8; ++D) {
      if (Cur == P) return false;
      if (auto *G = dyn_cast<GEPOperator>(Cur)) {
        if (G->getNumIndices() > 1 && G->getSourceElementType()->isStructTy())
          return true;
        // Constant non-zero byte offset directly on P (e.g. opaque-pointer
        // struct field access gep i8, %ucp, 160 before indexing embedded array).
        if (G->getPointerOperand() == P) {
          APInt O(64, 0);
          if (G->accumulateConstantOffset(DL, O) && !O.isZero())
            return true;
        }
        Cur = G->getPointerOperand();
        continue;
      }
      if (auto *PN = dyn_cast<PHINode>(Cur)) {
        for (const Value *In : PN->incoming_values()) {
          if (auto *G = dyn_cast<GEPOperator>(In)) {
            if (G->getPointerOperand() == P) {
              APInt O(64, 0);
              if (G->accumulateConstantOffset(DL, O) && !O.isZero())
                return true;
            }
          }
        }
        return false;
      }
      if (auto *BC = dyn_cast<BitCastInst>(Cur)) { Cur = BC->getOperand(0); continue; }
      if (auto *AC = dyn_cast<AddrSpaceCastInst>(Cur)) { Cur = AC->getOperand(0); continue; }
      break;
    }
    return false;
  }

  // Check if integer PHI starts at constant 0 and increments by +1 (provably >= 0).
  static bool isZeroBasedIncPhi(const Value *V) {
    auto *PN = dyn_cast<PHINode>(V);
    if (!PN || PN->getNumIncomingValues() != 2) return false;
    bool HasZero = false, HasInc = false;
    for (const Value *In : PN->incoming_values()) {
      if (auto *C = dyn_cast<ConstantInt>(In); C && C->isZero()) HasZero = true;
      else if (auto *BO = dyn_cast<BinaryOperator>(In);
               BO && BO->getOpcode() == Instruction::Add && BO->getOperand(0) == PN) {
        if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)); C && C->isOne())
          HasInc = true;
      }
    }
    return HasZero && HasInc;
  }

  // Check if F has a signed compare on integer argument N that guards N >= 0
  // (e.g. n < 2, n <= 0, n > 0, n >= 1) so signed index compares against N
  // cannot be trivially satisfied by a negative N.
  static bool hasNonNegEntryGuard(const Function &F, const Argument *N) {
    for (const BasicBlock &BB : F) {
      for (const Instruction &I : BB) {
        auto *IC = dyn_cast<ICmpInst>(&I);
        if (!IC || !IC->isSigned()) continue;
        for (int Swap = 0; Swap < 2; ++Swap) {
          if (intArg(IC->getOperand(Swap)) != N) continue;
          auto *C = dyn_cast<ConstantInt>(IC->getOperand(1 - Swap));
          if (!C) continue;
          int64_t CV = C->getSExtValue();
          ICmpInst::Predicate Pr = Swap ? IC->getSwappedPredicate() : IC->getPredicate();
          if ((Pr == ICmpInst::ICMP_SLT && CV >= 1) ||
              (Pr == ICmpInst::ICMP_SLE && CV >= 0) ||
              (Pr == ICmpInst::ICMP_SGT && CV >= -1) ||
              (Pr == ICmpInst::ICMP_SGE && CV >= 0))
            return true;
        }
      }
    }
    return false;
  }

  // integer value is argument K (possibly zext/sext)
  static const Argument *intArg(const Value *V) {
    if (auto *C = dyn_cast<CastInst>(V))
      if (C->getOpcode() == Instruction::ZExt || C->getOpcode() == Instruction::SExt)
        V = C->getOperand(0);
    auto *A = dyn_cast<Argument>(V);
    return A && A->getType()->isIntegerTy() ? A : nullptr;
  }

  void run() {
    for (Function &F : M) {
      if (F.isDeclaration() || bxRust(F))
        continue;
      inferFunction(F);
      inferStructFieldPairs(F);
    }
    propagateReqs();
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      recover(F);
    }
    discharge(M);
    LLVM_DEBUG(dbgs() << "cheri-bx: requirements=" << NReq << " recovered=" << NRec
                      << " call_discharged=" << NDis
                      << " call_proved_by_caller_req=" << NDisCaller
                      << " call_entry_check=" << NDisFail
                      << " call_unknown=" << NDisUnknown << "\n");
  }

  // [LLM-generated] cheri-infer-init runs before this pass and, for a pointer
  // parameter with no span yet, records the constant bytes read before any
  // write as "n=c1,esz=<hi>,...,init=...,st=assumed,org=infer". That constant
  // prefix is a lower bound on the bytes the caller must supply, not the
  // extent: when the parameter is also read through a loop or at dynamic
  // offsets, lowering it as the extent narrows the capability below the
  // accesses (xz lzma_crc32: n=c1,esz=1, then a 4-byte load traps). Such a
  // placeholder may be replaced by a dynamic span inferred here; its init=
  // requirement is kept (init=all covers the whole dynamic span).
  static bool initPrefixSpan(const Argument &P, memannot::SpanFact &Out) {
    if (!P.hasAttribute(memannot::SpanAttr)) return false;
    Attribute At = P.getAttributes().getAttribute(memannot::SpanAttr);
    if (!At.isStringAttribute()) return false;
    auto S = memannot::parseSpan(At.getValueAsString());
    if (!S || S->Origin != memannot::FO_Infer || S->Status != memannot::FS_Assumed ||
        S->Extent != memannot::SpanFact::EK_Const ||
        S->Init == memannot::SpanFact::IK_None)
      return false;
    Out = *S;
    return true;
  }

  bool addReq(Function &F, Argument &P, const memannot::SpanRel &Rel, const char *Why) {
    memannot::SpanFact Old;
    bool Replace = false;
    if (P.hasAttribute(memannot::SpanAttr)) {
      if (!initPrefixSpan(P, Old))
        return false;
      Replace = true;
    }
    memannot::SpanRel NR = Rel;
    if (Replace)
      NR.Init = memannot::SpanFact::IK_All;
    std::string T = text(NR);
    if (Replace)
      F.removeParamAttr(P.getArgNo(), memannot::SpanAttr);
    P.addAttr(Attribute::get(F.getContext(), memannot::SpanAttr, T));
    ++NReq;
    LLVM_DEBUG(dbgs() << "cheri-bx: req " << F.getName() << " arg" << P.getArgNo()
                      << " \"" << T << "\" why=" << Why << "\n");
    return true;
  }

  void inferFunction(Function &F) {
    for (Argument &P : F.args()) {
      if (!P.getType()->isPointerTy())
        continue;
      memannot::SpanFact OldInit;
      if (P.hasAttribute(memannot::SpanAttr) && !initPrefixSpan(P, OldInit))
        continue; // keep an existing span (written contract or rustc fact)
      SmallVector<const Instruction *, 8> Accs;
      accessesOf(F, &P, Accs);
      std::optional<BXReq> R;
      if (!Accs.empty()) {
        R = inferLen(F, &P, Accs);
        if (!R) R = inferCountLoop(F, &P, Accs);
        if (!R) R = inferRange(F, &P, Accs);
        if (!R) R = inferEndLimit(F, &P, Accs);
        if (!R) R = inferSlicedEnd(F, &P, Accs);
        if (!R) R = inferIntrinsicLen(F, &P);
        if (!R) R = inferCapDiffRange(F, &P, Accs);
        if (!R) R = inferFixed(F, &P, Accs);
      } else {
        R = inferIntrinsicLen(F, &P);
        if (!R && hasUseInAccessOrCall(F, &P)) {
          R = inferCountLoop(F, &P, Accs);
          if (!R) R = inferRange(F, &P, Accs);
          if (!R) R = inferCapDiffRange(F, &P, Accs);
        }
      }
      if (!R) R = inferMembership(F, &P);
      if (!R)
        continue;
      addReq(F, P, R->Rel, R->Why);
    }
  }

  // Interprocedural requirement forwarding: when a caller passes its own
  // parameters (or sub-ranges derived from them) to a callee that has an
  // inferred requirement, propagate the requirement to the caller.
  void propagateReqs() {
    for (unsigned Iter = 0; Iter < 4; ++Iter) {
      bool Changed = false;
      for (Function &F : M) {
        if (F.isDeclaration() || bxRust(F))
          continue;
        for (BasicBlock &BB : F) {
          for (Instruction &I : BB) {
            auto *CB = dyn_cast<CallBase>(&I);
            if (!CB) continue;
            Function *Callee = CB->getCalledFunction();
            if (!Callee || Callee == &F) continue;
            for (Argument &P : Callee->args()) {
              if (!P.getType()->isPointerTy()) continue;
              auto R = reqOf(&P);
              if (!R) continue;
              unsigned K = P.getArgNo();
              if (K >= CB->arg_size()) continue;
              const Value *AP = CB->getArgOperand(K);
              const Argument *CP = bxRootArg(AP, DL);
              memannot::SpanFact CPInit;
              if (!CP || CP->getParent() != &F ||
                  (CP->hasAttribute(memannot::SpanAttr) && !initPrefixSpan(*CP, CPInit)))
                continue;
              for (const memannot::SpanRel &Rel : *R) {
                if (Rel.F == memannot::SpanRel::RF_Range &&
                    Rel.End.K == memannot::SpanPtrExpr::P_Arg &&
                    Rel.End.A < CB->arg_size()) {
                  const Value *AE = CB->getArgOperand(Rel.End.A);
                  const Argument *CE = bxSubRangeEndArg(AE, CP, DL);
                  if (CE && CE->getParent() == &F && CE != CP) {
                    memannot::SpanRel NewR = Rel;
                    NewR.End.A = CE->getArgNo();
                    if (addReq(F, *const_cast<Argument *>(CP), NewR, "forwarded_range_req")) {
                      Changed = true;
                      break;
                    }
                  }
                } else if (Rel.F == memannot::SpanRel::RF_Len &&
                           Rel.Len.O == memannot::SpanExpr::E_Arg &&
                           Rel.Len.K < CB->arg_size()) {
                  const Value *AN = CB->getArgOperand(Rel.Len.K);
                  const Argument *CN = intArg(AN);
                  if (CN && CN->getParent() == &F && bxStrip(AP, &DL) == CP) {
                    memannot::SpanRel NewR = Rel;
                    NewR.Len.K = CN->getArgNo();
                    if (addReq(F, *const_cast<Argument *>(CP), NewR, "forwarded_len_req")) {
                      Changed = true;
                      break;
                    }
                  }
                } else if (Rel.F == memannot::SpanRel::RF_In &&
                           Rel.Lo.K == memannot::SpanPtrExpr::P_Field &&
                           Rel.Hi.K == memannot::SpanPtrExpr::P_Field &&
                           Rel.Lo.A == Rel.Hi.A && Rel.Lo.A < CB->arg_size()) {
                  const Value *AC = CB->getArgOperand(Rel.Lo.A);
                  const Argument *CC = bxRootArg(AC, DL);
                  if (CC && CC->getParent() == &F && CC != CP) {
                    memannot::SpanRel NewR = Rel;
                    NewR.Lo.A = CC->getArgNo();
                    NewR.Hi.A = CC->getArgNo();
                    if (addReq(F, *const_cast<Argument *>(CP), NewR, "forwarded_in_req")) {
                      Changed = true;
                      break;
                    }
                  }
                }
              }
            }
          }
        }
      }
      if (!Changed) break;
    }
  }

  std::string text(const memannot::SpanRel &R) {
    memannot::SpanRel T = R;
    T.Status = memannot::FS_Assumed;
    T.Origin = memannot::FO_Infer;
    return memannot::printSpanRels(ArrayRef<memannot::SpanRel>(T));
  }

  // [LLM-generated] Emit a module-level !cheri.struct.fields entry for
  // "type:<StructName>" without duplicating or downgrading a proved entry.
  void addStructFieldItem(StringRef StructName,
                          const memannot::FieldItem &Item) {
    LLVMContext &Ctx = M.getContext();
    NamedMDNode *NMD = M.getOrInsertNamedMetadata(memannot::StructFieldsNamedMD);
    std::string WantKey = ("type:" + StructName).str();
    for (unsigned I = 0, E = NMD->getNumOperands(); I < E; ++I) {
      MDNode *Op = NMD->getOperand(I);
      if (!Op || Op->getNumOperands() < 2) continue;
      auto *K = dyn_cast<MDString>(Op->getOperand(0));
      auto *V = dyn_cast<MDString>(Op->getOperand(1));
      if (!K || !V || K->getString() != WantKey) continue;
      SmallVector<memannot::FieldItem, 4> Existing;
      memannot::parseFieldItems(V->getString(), Existing);
      for (const memannot::FieldItem &Ex : Existing) {
        if (Ex.K == Item.K && Ex.PtrOff == Item.PtrOff && Ex.Val == Item.Val)
          return;
        if (Ex.Status == memannot::FS_Proved && Ex.K == Item.K &&
            Ex.PtrOff == Item.PtrOff)
          return;
      }
      Existing.push_back(Item);
      NMD->setOperand(I, MDNode::get(Ctx, {MDString::get(Ctx, WantKey),
                                           MDString::get(Ctx, memannot::printFieldItems(Existing))}));
      return;
    }
    NMD->addOperand(MDNode::get(
        Ctx, {MDString::get(Ctx, WantKey),
              MDString::get(Ctx, memannot::printFieldItems({Item}))}));
  }

  // [LLM-generated] Strip casts and constant add/sub offsets to find an
  // underlying LoadInst carrying !mem.struct_field.
  static const LoadInst *traceStructFieldIntLoad(const Value *V, unsigned Depth = 0) {
    if (!V || Depth > 6) return nullptr;
    if (auto *LI = dyn_cast<LoadInst>(V))
      return LI->getMetadata(memannot::StructFieldMD) ? LI : nullptr;
    if (auto *C = dyn_cast<CastInst>(V)) {
      if (C->getOpcode() == Instruction::ZExt || C->getOpcode() == Instruction::SExt ||
          C->getOpcode() == Instruction::Trunc)
        return traceStructFieldIntLoad(C->getOperand(0), Depth + 1);
    }
    if (auto *BO = dyn_cast<BinaryOperator>(V)) {
      if ((BO->getOpcode() == Instruction::Add || BO->getOpcode() == Instruction::Sub) &&
          isa<ConstantInt>(BO->getOperand(1)))
        return traceStructFieldIntLoad(BO->getOperand(0), Depth + 1);
    }
    return nullptr;
  }

  static bool getStructFieldTag(const Instruction *I, StringRef &Name, uint64_t &Off) {
    MDNode *MD = I ? I->getMetadata(memannot::StructFieldMD) : nullptr;
    if (!MD || MD->getNumOperands() < 2) return false;
    auto *MS = dyn_cast<MDString>(MD->getOperand(0));
    auto *CM = dyn_cast<ConstantAsMetadata>(MD->getOperand(1));
    auto *CI = CM ? dyn_cast<ConstantInt>(CM->getValue()) : nullptr;
    if (!MS || !CI || CI->isNegative()) return false;
    Name = MS->getString();
    Off = CI->getZExtValue();
    return true;
  }

  // [LLM-generated] Consumer-side assumed struct field pair inference using
  // pre-InstCombine !mem.struct_field / !mem.arg_struct_type / !cheri.struct.sizes
  // metadata (zero !tbaa). Emits st=assumed,org=infer items into
  // !cheri.struct.fields for FK_LenField, FK_EndField, and FK_TailLen.
  void inferStructFieldPairs(Function &F) {
    // Load !cheri.struct.sizes for FAM detection.
    StringMap<std::pair<uint64_t, bool>> StructSizes; // Name -> (FixedPrefix, HasFAM)
    if (NamedMDNode *SzNMD = M.getNamedMetadata(memannot::StructSizesNamedMD)) {
      for (const MDNode *Op : SzNMD->operands()) {
        if (!Op || Op->getNumOperands() < 4) continue;
        auto *NS = dyn_cast<MDString>(Op->getOperand(0));
        auto *PM = dyn_cast<ConstantAsMetadata>(Op->getOperand(1));
        auto *FM = dyn_cast<ConstantAsMetadata>(Op->getOperand(3));
        auto *PC = PM ? dyn_cast<ConstantInt>(PM->getValue()) : nullptr;
        auto *FC = FM ? dyn_cast<ConstantInt>(FM->getValue()) : nullptr;
        if (NS && PC && FC)
          StructSizes[NS->getString()] = {PC->getZExtValue(), !FC->isZero()};
      }
    }

    auto structBaseOf = [&](const LoadInst *LI, uint64_t FieldOff) -> const Value * {
      const Value *P = LI->getPointerOperand()->stripPointerCasts();
      if (FieldOff == 0) return P;
      if (auto *G = dyn_cast<GEPOperator>(P)) {
        APInt O(64, 0);
        if (G->accumulateConstantOffset(DL, O) && !O.isNegative() &&
            O.getZExtValue() == FieldOff)
          return G->getPointerOperand()->stripPointerCasts();
      }
      return nullptr;
    };

    auto rootLoadOfPtr = [&](const Value *V) -> const LoadInst * {
      SmallPtrSet<const Value *, 8> Seen;
      while (V && Seen.insert(V).second) {
        V = V->stripPointerCasts();
        if (auto *LI = dyn_cast<LoadInst>(V)) return LI;
        if (auto *G = dyn_cast<GEPOperator>(V)) { V = G->getPointerOperand(); continue; }
        if (auto *PN = dyn_cast<PHINode>(V)) {
          const Value *Next = nullptr;
          for (const Value *In : PN->incoming_values()) {
            if (In == PN) continue;
            if (auto *G = dyn_cast<GEPOperator>(In); G && G->getPointerOperand() == PN)
              continue;
            Next = In;
          }
          V = Next;
          continue;
        }
        break;
      }
      return nullptr;
    };

    // 1. FK_EndField & FK_LenField on loaded pointer fields.
    for (const BasicBlock &BB : F) {
      auto *Br = dyn_cast<CondBrInst>(BB.getTerminator());
      auto *IC = Br ? dyn_cast<ICmpInst>(Br->getCondition()) : nullptr;
      if (!IC) continue;
      if (IC->getOperand(0)->getType()->isPointerTy()) {
        ICmpInst::Predicate Pred = IC->getPredicate();
        for (int Swap = 0; Swap < 2; ++Swap) {
          ICmpInst::Predicate P = Swap ? ICmpInst::getSwappedPredicate(Pred) : Pred;
          if (P != ICmpInst::ICMP_ULT && P != ICmpInst::ICMP_ULE &&
              P != ICmpInst::ICMP_NE && P != ICmpInst::ICMP_EQ)
            continue;
          const Value *X = IC->getOperand(Swap), *Y = IC->getOperand(1 - Swap);
          // For NE/EQ, require X to be the loop-advanced pointer (PHI/GEP) so
          // we do not emit a swapped end..begin pair.
          if ((P == ICmpInst::ICMP_NE || P == ICmpInst::ICMP_EQ) &&
              isa<LoadInst>(X->stripPointerCasts()))
            continue;
          const LoadInst *EndLd = nullptr;
          const Value *YC = Y->stripPointerCasts();
          if (auto *LI = dyn_cast<LoadInst>(YC)) {
            if (LI->getMetadata(memannot::StructFieldMD)) EndLd = LI;
          } else if (auto *G = dyn_cast<GEPOperator>(YC)) {
            APInt Off(64, 0);
            if (G->accumulateConstantOffset(DL, Off))
              if (auto *LI = dyn_cast<LoadInst>(G->getPointerOperand()->stripPointerCasts());
                  LI && LI->getMetadata(memannot::StructFieldMD))
                EndLd = LI;
          }
          if (!EndLd) continue;
          const LoadInst *PtrLd = rootLoadOfPtr(X);
          if (!PtrLd || PtrLd == EndLd) continue;
          StringRef SN1, SN2;
          uint64_t PtrOff = 0, EndOff = 0;
          if (!getStructFieldTag(PtrLd, SN1, PtrOff) ||
              !getStructFieldTag(EndLd, SN2, EndOff) ||
              SN1 != SN2 || PtrOff == EndOff)
            continue;
          const Value *B1 = structBaseOf(PtrLd, PtrOff);
          const Value *B2 = structBaseOf(EndLd, EndOff);
          if (!B1 || B1 != B2) continue;
          memannot::FieldItem It;
          It.K = memannot::FieldItem::FK_EndField;
          It.PtrOff = PtrOff;
          It.Val = EndOff;
          It.ElemSize = 1;
          It.OrNull = true;
          It.Status = memannot::FS_Assumed;
          It.Origin = memannot::FO_Infer;
          addStructFieldItem(SN1, It);
        }
      } else if (IC->getOperand(0)->getType()->isIntegerTy()) {
        for (int Swap = 0; Swap < 2; ++Swap) {
          const Value *X = IC->getOperand(Swap), *Y = IC->getOperand(1 - Swap);
          const LoadInst *LenLd = traceStructFieldIntLoad(Y);
          if (!LenLd) continue;
          StringRef SNLen;
          uint64_t LenOff = 0;
          if (!getStructFieldTag(LenLd, SNLen, LenOff)) continue;
          const Value *Base = structBaseOf(LenLd, LenOff);
          if (!Base) continue;
          const Value *Idx = X;
          if (auto *BO = dyn_cast<BinaryOperator>(X))
            if (BO->getOpcode() == Instruction::Add && isa<ConstantInt>(BO->getOperand(1)))
              Idx = BO->getOperand(0);
          // Find a memory access indexed by Idx (or X).
          for (const BasicBlock &ABB : F) {
            for (const Instruction &AI : ABB) {
              const Value *APtr = bxMemPtr(&AI);
              if (!APtr) continue;
              auto *G = dyn_cast<GEPOperator>(APtr);
              if (!G || G->getNumIndices() != 1) continue;
              const Value *IV = G->idx_begin()->get();
              bool MatchIdx = (IV == Idx || IV == X);
              if (auto *PN = dyn_cast<PHINode>(IV))
                for (const Value *In : PN->incoming_values())
                  if (In == Idx || In == X) MatchIdx = true;
              if (!MatchIdx) continue;
              uint64_t Esz = G->getSourceElementType()->isSized()
                                 ? DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue()
                                 : bxAccessSize(&AI, DL);
              if (!Esz) Esz = 1;
              const Value *GPtr = G->getPointerOperand()->stripPointerCasts();
              // Case 1a: FK_LenField (loaded pointer field of same struct).
              if (auto *PtrLd = dyn_cast<LoadInst>(GPtr)) {
                StringRef SNPtr;
                uint64_t PtrOff = 0;
                if (getStructFieldTag(PtrLd, SNPtr, PtrOff) && SNPtr == SNLen &&
                    structBaseOf(PtrLd, PtrOff) == Base) {
                  memannot::FieldItem It;
                  It.K = memannot::FieldItem::FK_LenField;
                  It.PtrOff = PtrOff;
                  It.Val = LenOff;
                  It.ElemSize = Esz;
                  It.OrNull = true;
                  It.Status = memannot::FS_Assumed;
                  It.Origin = memannot::FO_Infer;
                  addStructFieldItem(SNLen, It);
                }
              }
              // Case 1b: FK_TailLen (flexible array at FixedPrefix of Base).
              auto SIt = StructSizes.find(SNLen);
              if (SIt != StructSizes.end() && SIt->second.second &&
                  LenOff < SIt->second.first) {
                uint64_t HdrOff = SIt->second.first;
                if (auto *HG = dyn_cast<GEPOperator>(GPtr)) {
                  APInt HO(64, 0);
                  if (HG->accumulateConstantOffset(DL, HO) && !HO.isNegative() &&
                      HO.getZExtValue() == HdrOff &&
                      HG->getPointerOperand()->stripPointerCasts() == Base) {
                    memannot::FieldItem It;
                    It.K = memannot::FieldItem::FK_TailLen;
                    It.PtrOff = HdrOff;
                    It.Val = LenOff;
                    It.ElemSize = Esz;
                    It.OrNull = true;
                    It.Status = memannot::FS_Assumed;
                    It.Origin = memannot::FO_Infer;
                    addStructFieldItem(SNLen, It);
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  // p[i] reached only under a compare against an integer argument n.
  // First try exact intArg(Y), then allow traceIntArg(Y) (peeling constant
  // add/sub offsets like n + 4 or n - 1) so the paired length parameter is
  // emitted as an assumed span even when the body overruns it.
  std::optional<BXReq> inferLen(Function &F, const Argument *P,
                                ArrayRef<const Instruction *> Accs) {
    for (int Pass = 0; Pass < 2; ++Pass)
    for (const BasicBlock &BB : F) {
      auto *Br = dyn_cast<CondBrInst>(BB.getTerminator());
      if (!Br) continue;
      auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
      if (!IC || !IC->getOperand(0)->getType()->isIntegerTy()) continue;
      for (int Swap = 0; Swap < 2; ++Swap) {
        const Value *X = IC->getOperand(Swap), *Y = IC->getOperand(1 - Swap);
        const Argument *N = (Pass == 0) ? intArg(Y) : traceIntArg(Y);
        if (!N || N == P) continue;
        const Value *Idx = X;
        if (auto *BO = dyn_cast<BinaryOperator>(X))
          if (BO->getOpcode() == Instruction::Add)
            if (isa<ConstantInt>(BO->getOperand(1))) Idx = BO->getOperand(0);
        ICmpInst::Predicate Pr = Swap ? IC->getSwappedPredicate() : IC->getPredicate();
        bool IsLimit = Pr == ICmpInst::ICMP_ULT || Pr == ICmpInst::ICMP_ULE ||
                       Pr == ICmpInst::ICMP_EQ || Pr == ICmpInst::ICMP_NE ||
                       Pr == ICmpInst::ICMP_SLT || Pr == ICmpInst::ICMP_SLE;
        if (!IsLimit) continue;
        uint64_t Esz = 0; bool Found = false;
        for (const Instruction *A : Accs) {
          const Value *Ptr = bxMemPtr(A);
          if (isStructFieldGepChain(Ptr, P)) continue;
          const Value *Base = Ptr;
          SmallVector<const GEPOperator *, 4> Gs;
          while (auto *G = dyn_cast<GEPOperator>(Base)) { Gs.push_back(G); Base = G->getPointerOperand(); }
          if (Gs.empty()) continue;
          bool UsesIdx = false;
          uint64_t GStep = 0;
          for (auto *G : Gs)
            for (auto &Ix : G->indices()) {
              const Value *IV = Ix.get();
              bool Match = (IV == Idx);
              if (auto *PN = dyn_cast<PHINode>(IV))
                for (const Value *In : PN->incoming_values())
                  if (In == Idx || In == X) Match = true;
              if (auto *BO = dyn_cast<BinaryOperator>(IV))
                if (BO->getOperand(0) == Idx || BO->getOperand(1) == Idx) Match = true;
              if (Match) {
                UsesIdx = true;
                if (G->getNumIndices() == 1 && G->getSourceElementType()->isSized())
                  GStep = DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
              }
            }
          if (!UsesIdx) continue;
          const BasicBlock *AB = A->getParent();
          bool Guarded = (AB == &BB);
          for (unsigned s = 0; s < 2 && !Guarded; ++s) {
            const BasicBlock *SB = Br->getSuccessor(s);
            if (SB == AB) Guarded = true;
            for (const BasicBlock *PS : predecessors(AB))
              if (PS == &BB) Guarded = true;
            if (auto *IdxPN = dyn_cast<PHINode>(Idx))
              if (SB == IdxPN->getParent() && isZeroBasedIncPhi(Idx))
                Guarded = true;
          }
          if (!Guarded) continue;
          bool DirectOneIdxGep = (Gs.size() == 1 && Gs[0]->getPointerOperand() == P &&
                                  Gs[0]->getNumIndices() == 1);
          if ((Pr == ICmpInst::ICMP_SLT || Pr == ICmpInst::ICMP_SLE) &&
              !isZeroBasedIncPhi(Idx) &&
              !(DirectOneIdxGep && hasNonNegEntryGuard(F, N)))
            continue;
          Esz = GStep ? GStep : bxAccessSize(A, DL);
          Found = true;
          break;
        }
        if (!Found) continue;
        BXReq Q; Q.Why = "index_vs_len_arg";
        Q.Rel.F = memannot::SpanRel::RF_Len;
        Q.Rel.Len.O = memannot::SpanExpr::E_Arg; Q.Rel.Len.K = N->getArgNo();
        Q.Rel.ElemSize = Esz ? Esz : 1;
        Q.Rel.Access = 3;
        Q.Text = text(Q.Rel);
        return Q;
      }
    }
    return std::nullopt;
  }

  // Co-iterating pointer-stepping loop controlled by an integer count-up
  // (0 -> N, e.g. strnlen), count-down (N -> 0, e.g. strncmp/strncpy/memcmp/
  // strlcpy/memchr/memcpy), or variable-step remaining-space (ptr += k; rem -= k).
  std::optional<BXReq> inferCountLoop(Function &F, const Argument *P,
                                      ArrayRef<const Instruction *> Accs) {
    auto ptrPhiUsed = [&](const PHINode *PN) -> bool {
      for (const Instruction *A : Accs) {
        const Value *APtr = bxMemPtr(A);
        if (APtr == PN) return true;
        if (auto *G = dyn_cast<GEPOperator>(APtr))
          if (G->getPointerOperand() == PN) return true;
      }
      for (const User *U : PN->users()) {
        if (isa<CallBase>(U)) return true;
        if (auto *G = dyn_cast<GEPOperator>(U))
          for (const User *GU : G->users())
            if (isa<CallBase>(GU)) return true;
      }
      return false;
    };

    for (const BasicBlock &BB : F) {
      // Case C: variable-step remaining-space loop (ptr += step; rem -= step).
      for (const PHINode &PN : BB.phis()) {
        if (!PN.getType()->isPointerTy() || PN.getNumIncomingValues() != 2) continue;
        if (bxRootArg(&PN, DL) != P || isStructFieldGepChain(&PN, P)) continue;
        if (!ptrPhiUsed(&PN)) continue;
        const Value *StepV = nullptr;
        uint64_t ElemSz = 1;
        for (const Value *In : PN.incoming_values()) {
          if (auto *G = dyn_cast<GEPOperator>(In)) {
            if (G->getPointerOperand() == &PN && G->getNumIndices() == 1 &&
                G->getSourceElementType()->isSized()) {
              const Value *IdxV = G->idx_begin()->get();
              if (!isa<ConstantInt>(IdxV) && IdxV->getType()->isIntegerTy()) {
                StepV = IdxV;
                ElemSz = DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
              }
            }
          }
        }
        if (!StepV) continue;
        for (const PHINode &RemPhi : BB.phis()) {
          if (!RemPhi.getType()->isIntegerTy() || RemPhi.getNumIncomingValues() != 2) continue;
          const Value *Sub = nullptr, *Init = nullptr;
          for (const Value *In : RemPhi.incoming_values()) {
            if (auto *BO = dyn_cast<BinaryOperator>(In);
                BO && BO->getOpcode() == Instruction::Sub &&
                BO->getOperand(0) == &RemPhi && BO->getOperand(1) == StepV) {
              Sub = BO;
              continue;
            }
            Init = In;
          }
          if (!Sub || !Init) continue;
          const Argument *N = traceIntArg(Init);
          if (!N || N == P) continue;
          bool HasGuard = false;
          for (const Value *V : {static_cast<const Value *>(&RemPhi), Sub}) {
            for (const User *U : V->users())
              if (isa<ICmpInst>(U)) { HasGuard = true; break; }
            if (HasGuard) break;
          }
          if (!HasGuard) continue;
          BXReq Q; Q.Why = "rem_space_ptr_loop";
          Q.Rel.F = memannot::SpanRel::RF_Len;
          Q.Rel.Bytes = (ElemSz == 1);
          Q.Rel.Len.O = memannot::SpanExpr::E_Arg; Q.Rel.Len.K = N->getArgNo();
          Q.Rel.ElemSize = ElemSz ? ElemSz : 1;
          Q.Rel.Access = 3;
          Q.Text = text(Q.Rel);
          return Q;
        }
      }

      // Find a pointer PHI in BB rooted at P with positive constant byte step.
      const PHINode *PtrPhi = nullptr;
      uint64_t Step = 0;
      for (const PHINode &PN : BB.phis()) {
        if (!PN.getType()->isPointerTy()) continue;
        if (bxRootArg(&PN, DL) != P || isStructFieldGepChain(&PN, P)) continue;
        auto S = bxWalkStep(&PN, DL);
        if (!S || *S <= 0) continue;
        if (ptrPhiUsed(&PN)) { PtrPhi = &PN; Step = uint64_t(*S); break; }
      }
      if (!PtrPhi) continue;

      // Look for a co-iterating integer PHI in the same loop header BB.
      for (const PHINode &CntPhi : BB.phis()) {
        if (!CntPhi.getType()->isIntegerTy() || CntPhi.getNumIncomingValues() != 2)
          continue;
        // Case A: count-up 0 -> N (backedge add CntPhi, +1; exit compare vs N)
        if (isZeroBasedIncPhi(&CntPhi)) {
          const Value *Inc = nullptr;
          for (const Value *In : CntPhi.incoming_values())
            if (isa<BinaryOperator>(In)) Inc = In;
          auto checkUsers = [&](const Value *V) -> const Argument * {
            if (!V) return nullptr;
            for (const User *U : V->users()) {
              auto *IC = dyn_cast<ICmpInst>(U);
              if (!IC) continue;
              const Value *Other = (IC->getOperand(0) == V) ? IC->getOperand(1) : IC->getOperand(0);
              if (const Argument *N = traceIntArg(Other))
                if (N != P) return N;
            }
            return nullptr;
          };
          const Argument *N = checkUsers(Inc);
          if (!N) N = checkUsers(&CntPhi);
          if (N) {
            BXReq Q; Q.Why = "count_up_ptr_loop";
            Q.Rel.F = memannot::SpanRel::RF_Len;
            Q.Rel.Bytes = (Step == 1);
            Q.Rel.Len.O = memannot::SpanExpr::E_Arg; Q.Rel.Len.K = N->getArgNo();
            Q.Rel.ElemSize = Step;
            Q.Rel.Access = 3;
            Q.Text = text(Q.Rel);
            return Q;
          }
        }
        // Case B: count-down N -> 0 (backedge add CntPhi, -1 or sub CntPhi, 1;
        // exit compare against 0; init traces to int arg N).
        const Value *Dec = nullptr, *Init = nullptr;
        for (const Value *In : CntPhi.incoming_values()) {
          if (auto *BO = dyn_cast<BinaryOperator>(In)) {
            if (BO->getOperand(0) == &CntPhi) {
              if (BO->getOpcode() == Instruction::Add) {
                if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)); C && C->isMinusOne()) { Dec = BO; continue; }
              } else if (BO->getOpcode() == Instruction::Sub) {
                if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)); C && C->isOne()) { Dec = BO; continue; }
              }
            }
          }
          Init = In;
        }
        if (!Dec || !Init) continue;
        const Argument *N = traceIntArg(Init);
        if (!N || N == P) continue;
        auto hasZeroCmp = [&](const Value *V) {
          for (const User *U : V->users()) {
            if (auto *IC = dyn_cast<ICmpInst>(U)) {
              const Value *O = (IC->getOperand(0) == V) ? IC->getOperand(1) : IC->getOperand(0);
              if (auto *C = dyn_cast<ConstantInt>(O); C && C->isZero())
                return true;
            }
          }
          return false;
        };
        if (!hasZeroCmp(Dec) && !hasZeroCmp(&CntPhi)) continue;
        BXReq Q; Q.Why = "count_down_ptr_loop";
        Q.Rel.F = memannot::SpanRel::RF_Len;
        Q.Rel.Bytes = (Step == 1);
        Q.Rel.Len.O = memannot::SpanExpr::E_Arg; Q.Rel.Len.K = N->getArgNo();
        Q.Rel.ElemSize = Step;
        Q.Rel.Access = 3;
        Q.Text = text(Q.Rel);
        return Q;
      }
    }
    return std::nullopt;
  }

  // Direct LLVM memory intrinsics: llvm.memcpy / llvm.memmove / llvm.memset
  // whose destination or source is P and length is N (or N * C / umin(N, ...)).
  std::optional<BXReq> inferIntrinsicLen(Function &F, const Argument *P) {
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB) {
        auto *MI = dyn_cast<AnyMemIntrinsic>(&I);
        if (!MI) continue;
        bool IsDest = (bxRootArg(MI->getRawDest(), DL) == P && !isStructFieldGepChain(MI->getRawDest(), P));
        bool IsSrc = false;
        if (auto *MT = dyn_cast<AnyMemTransferInst>(MI))
          IsSrc = (bxRootArg(MT->getRawSource(), DL) == P && !isStructFieldGepChain(MT->getRawSource(), P));
        if (!IsDest && !IsSrc) continue;
        auto [N, Scale] = matchScaledIntArg(MI->getLength());
        if (!N || N == P) continue;
        BXReq Q; Q.Why = "mem_intrinsic_len";
        Q.Rel.F = memannot::SpanRel::RF_Len;
        Q.Rel.Bytes = (Scale == 1);
        Q.Rel.Len.O = memannot::SpanExpr::E_Arg; Q.Rel.Len.K = N->getArgNo();
        Q.Rel.ElemSize = Scale;
        Q.Rel.Access = IsDest ? (IsSrc ? 3 : 2) : 1;
        Q.Text = text(Q.Rel);
        return Q;
      }
    return std::nullopt;
  }


  // [LLM-generated] Budget invariant "offset(Ptr - P) + Rem == N": Ptr is P
  // advanced by some prefix and Rem is the length argument N minus that same
  // prefix. Holds at the start (P, N) and is preserved by lockstep loops that
  // advance the pointer by a constant k and decrement the remaining count by k
  // (e.g. the alignment head of a sliced CRC).

  // If V is a lockstep backedge value of the phi PN (PN stepped by a positive
  // constant byte count through GEPs), return that byte step.
  std::optional<uint64_t> backedgeStep(const Value *V, const PHINode *PN) {
    uint64_t Off = 0;
    for (unsigned D = 0; D < 8; ++D) {
      V = V->stripPointerCasts();
      if (V == PN) return Off ? std::optional<uint64_t>(Off) : std::nullopt;
      auto *G = dyn_cast<GEPOperator>(V);
      if (!G) return std::nullopt;
      APInt O(64, 0);
      if (!G->accumulateConstantOffset(DL, O) || O.isNegative()) return std::nullopt;
      Off += O.getZExtValue();
      V = G->getPointerOperand();
    }
    return std::nullopt;
  }

  // If V is RP decremented by a positive constant, return that constant.
  static std::optional<uint64_t> backedgeDec(const Value *V, const PHINode *RP) {
    auto *BO = dyn_cast<BinaryOperator>(V);
    if (!BO || BO->getOperand(0) != RP) return std::nullopt;
    auto *C = dyn_cast<ConstantInt>(BO->getOperand(1));
    if (!C) return std::nullopt;
    if (BO->getOpcode() == Instruction::Add && C->isNegative())
      return (-C->getValue()).getLimitedValue();
    if (BO->getOpcode() == Instruction::Sub && !C->isNegative() && !C->isZero())
      return C->getLimitedValue();
    return std::nullopt;
  }

  static std::optional<uint64_t> decBy(const Value *Rem, const Value *&R0) {
    auto *BO = dyn_cast<BinaryOperator>(Rem);
    if (!BO) return std::nullopt;
    auto *C = dyn_cast<ConstantInt>(BO->getOperand(1));
    if (!C) return std::nullopt;
    if (BO->getOpcode() == Instruction::Add && C->isNegative()) {
      R0 = BO->getOperand(0);
      return (-C->getValue()).getLimitedValue();
    }
    if (BO->getOpcode() == Instruction::Sub && !C->isNegative() && !C->isZero()) {
      R0 = BO->getOperand(0);
      return C->getLimitedValue();
    }
    return std::nullopt;
  }

  bool budgetEq(const Value *Ptr, const Value *Rem, const Argument *P,
                const Argument *N, unsigned Depth = 0) {
    if (!Ptr || !Rem || Depth > 16) return false;
    Ptr = Ptr->stripPointerCasts();
    if (Ptr == P && Rem == N) return true;
    if (auto *G = dyn_cast<GEPOperator>(Ptr)) {
      APInt O(64, 0);
      if (G->getNumIndices() != 1 || !G->accumulateConstantOffset(DL, O) ||
          O.isNegative() || O.isZero())
        return false;
      const Value *R0 = nullptr;
      auto K = decBy(Rem, R0);
      if (!K || *K != O.getZExtValue()) return false;
      return budgetEq(G->getPointerOperand(), R0, P, N, Depth + 1);
    }
    if (auto *PP = dyn_cast<PHINode>(Ptr)) {
      auto *RP = dyn_cast<PHINode>(Rem);
      if (!RP || PP->getParent() != RP->getParent() || PP->getNumIncomingValues() == 0)
        return false;
      bool AnyStart = false;
      for (unsigned I = 0, E = PP->getNumIncomingValues(); I < E; ++I) {
        const BasicBlock *PB = PP->getIncomingBlock(I);
        const Value *RI = nullptr;
        for (unsigned J = 0, JF = RP->getNumIncomingValues(); J < JF; ++J)
          if (RP->getIncomingBlock(J) == PB) { RI = RP->getIncomingValue(J); break; }
        if (!RI) return false;
        const Value *PI = PP->getIncomingValue(I);
        if (auto Step = backedgeStep(PI, PP)) {
          // Lockstep backedge: pointer +k, remaining -k keeps the budget.
          auto Dec = backedgeDec(RI, RP);
          if (!Dec || *Dec != *Step) return false;
          continue;
        }
        AnyStart = true;
        if (!budgetEq(PI, RI, P, N, Depth + 1)) return false;
      }
      return AnyStart;
    }
    return false;
  }

  // [LLM-generated] Sliced traversal: an end pointer B + (R & -M) (or B + R)
  // compared with a cursor derived from P, where B is P advanced by a prefix
  // and R is the length argument N minus that prefix (budget invariant). The
  // masked length is at most R (unsigned), so the end is at most P + N and the
  // span of P is N bytes (xz lzma_crc32 / lzma_crc64: head aligns, body runs to
  // aligned_buf + (remaining & -8), tail counts down the rest).
  std::optional<BXReq> inferSlicedEnd(Function &F, const Argument *P,
                                     ArrayRef<const Instruction *> Accs) {
    if (Accs.empty()) return std::nullopt;
    bool Written = false;
    for (const Instruction *A : Accs) if (isa<StoreInst>(A)) Written = true;
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB) {
        const auto *G = dyn_cast<GetElementPtrInst>(&I);
        if (!G || G->getNumIndices() != 1) continue;
        const Value *B = G->getPointerOperand();
        if (bxRootArg(B, DL) != P) continue;
        if (!G->getSourceElementType()->isSized() ||
            DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue() != 1)
          continue;
        if (isStructFieldGepChain(B, P)) continue;
        const Value *Idx = G->idx_begin()->get();
        const Value *R = Idx;
        if (auto *BO = dyn_cast<BinaryOperator>(Idx);
            BO && BO->getOpcode() == Instruction::And)
          R = isa<ConstantInt>(BO->getOperand(1)) ? BO->getOperand(0)
            : isa<ConstantInt>(BO->getOperand(0)) ? BO->getOperand(1) : nullptr;
        if (!R || !R->getType()->isIntegerTy()) continue;
        // End is compared with a cursor derived from P.
        bool UsedInCmp = false;
        for (const User *U : G->users())
          if (auto *IC = dyn_cast<ICmpInst>(U)) {
            const Value *Other = IC->getOperand(0) == G ? IC->getOperand(1) : IC->getOperand(0);
            if (Other && Other->getType()->isPointerTy() && bxRootArg(Other, DL) == P)
              UsedInCmp = true;
          }
        if (!UsedInCmp) continue;
        for (const Argument &N : F.args()) {
          if (!N.getType()->isIntegerTy() || &N == P) continue;
          if (!budgetEq(B, R, P, &N)) continue;
          BXReq Q; Q.Why = "sliced_end_budget";
          Q.Rel.F = memannot::SpanRel::RF_Len;
          Q.Rel.Bytes = true;
          Q.Rel.Len.O = memannot::SpanExpr::E_Arg; Q.Rel.Len.K = N.getArgNo();
          Q.Rel.ElemSize = 1;
          Q.Rel.Access = Written ? 3 : 1;
          Q.Text = text(Q.Rel);
          return Q;
        }
      }
    return std::nullopt;
  }

  // buffer + size (bytes or elements): gep(P, N) computed and compared with a
  // cursor derived from P.
  std::optional<BXReq> inferEndLimit(Function &F, const Argument *P,
                                     ArrayRef<const Instruction *> Accs) {
    bool Written = false;
    for (const Instruction *A : Accs) if (isa<StoreInst>(A)) Written = true;
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB) {
        const auto *G = dyn_cast<GetElementPtrInst>(&I);
        if (!G || G->getNumIndices() != 1) continue;
        if (bxRootArg(G->getPointerOperand(), DL) != P) continue;
        if (auto *PG = dyn_cast<GEPOperator>(G->getPointerOperand()); PG && bxRetargetBase(PG, DL)) continue;
        if (isStructFieldGepChain(G->getPointerOperand(), P)) continue;
        if (!G->getSourceElementType()->isSized()) continue;
        uint64_t BaseElem = DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
        auto [N, Scale] = matchScaledIntArg(G->idx_begin()->get());
        if (!N || N == P) continue;
        uint64_t Esz = BaseElem * Scale;
        // Check if G (or a PHI/cast of G) is compared with a pointer derived from P.
        bool UsedInCmp = false;
        SmallVector<const Value *, 8> Work{G};
        SmallPtrSet<const Value *, 8> Vis;
        while (!Work.empty() && !UsedInCmp) {
          const Value *V = Work.pop_back_val();
          if (!Vis.insert(V).second) continue;
          for (const User *U : V->users()) {
            if (auto *IC = dyn_cast<ICmpInst>(U)) {
              const Value *Other = (IC->getOperand(0) == V) ? IC->getOperand(1) : IC->getOperand(0);
              if (Other && bxRootArg(Other, DL) == P) { UsedInCmp = true; break; }
            } else if (isa<PHINode>(U) || isa<BitCastInst>(U) || isa<AddrSpaceCastInst>(U)) {
              Work.push_back(U);
            } else if (auto *UG = dyn_cast<GEPOperator>(U)) {
              // Backward walk initialized from gep(P, N) - Esz down to P (e.g. rfind).
              APInt Off(64, 0);
              if (UG->getPointerOperand() == V && UG->accumulateConstantOffset(DL, Off) &&
                  Off.isNegative() && Off.getSExtValue() >= -64)
                Work.push_back(UG);
            }
          }
        }
        if (!UsedInCmp) continue;
        BXReq Q; Q.Why = Written ? "buffer_plus_maxsize_written" : "buffer_plus_size";
        Q.Rel.F = memannot::SpanRel::RF_Len;
        Q.Rel.Bytes = (Esz == 1);
        Q.Rel.Len.O = memannot::SpanExpr::E_Arg; Q.Rel.Len.K = N->getArgNo();
        Q.Rel.ElemSize = Esz ? Esz : 1;
        Q.Rel.Access = Written ? 2 : 1;
        Q.Text = text(Q.Rel);
        return Q;
      }
    return std::nullopt;
  }

  // Range inference from explicit pointer difference cheri.cap.diff(L, P)
  // (e.g. to_chars, __sort, _Floating_to_chars_hex_precision) when P is used
  // in accesses or calls and the difference (or P vs L) is compared.
  std::optional<BXReq> inferCapDiffRange(Function &F, const Argument *P,
                                         ArrayRef<const Instruction *> Accs) {
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB) {
        auto *II = dyn_cast<IntrinsicInst>(&I);
        if (!II || II->getIntrinsicID() != Intrinsic::cheri_cap_diff) continue;
        if (bxRootArg(II->getArgOperand(1), DL) != P) continue;
        const Argument *L = bxSubRangeEndArg(II->getArgOperand(0), P, DL);
        if (!L || L == P || !L->getType()->isPointerTy()) continue;
        // Require the difference to be used in a compare, shift/div, or call
        // (or a pointer compare between P and L) so we don't fire on unused diffs.
        bool Used = false;
        uint64_t Esz = 1;
        bool Whole = false;
        for (const User *U : II->users()) {
          if (isa<ICmpInst>(U) || isa<CallBase>(U)) Used = true;
          if (auto *BO = dyn_cast<BinaryOperator>(U)) {
            if (BO->getOpcode() == Instruction::AShr || BO->getOpcode() == Instruction::LShr) {
              if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)); C && C->getZExtValue() < 12) {
                Esz = uint64_t(1) << C->getZExtValue();
                Whole = BO->isExact();
                Used = true;
              }
            } else if (BO->getOpcode() == Instruction::SDiv || BO->getOpcode() == Instruction::UDiv) {
              if (auto *C = dyn_cast<ConstantInt>(BO->getOperand(1)); C && C->getZExtValue() > 0 && C->getZExtValue() <= 4096) {
                Esz = C->getZExtValue();
                Whole = BO->isExact();
                Used = true;
              }
            } else {
              Used = true;
            }
          }
        }
        if (!Used) continue;
        BXReq Q; Q.Why = "cap_diff_range";
        Q.Rel.F = memannot::SpanRel::RF_Range;
        Q.Rel.End.K = memannot::SpanPtrExpr::P_Arg; Q.Rel.End.A = L->getArgNo();
        Q.Rel.Whole = Whole;
        Q.Rel.ElemSize = Esz;
        Q.Rel.Access = 3;
        Q.Text = text(Q.Rel);
        return Q;
      }
    return std::nullopt;
  }

  // Range walk between two pointer arguments: rng=aL[,whole] anchored on the
  // lower bound P. Handles forward walks (step > 0), backward walks from L
  // down to P (step < 0), and derived/phi sub-range ends like __introsort.
  std::optional<BXReq> inferRange(Function &F, const Argument *P,
                                  ArrayRef<const Instruction *> Accs) {
    auto guardedAccSize = [&](const BasicBlock &BB, const CondBrInst *Br,
                              const Argument *WalkArg) -> std::optional<uint64_t> {
      for (const Instruction *A : Accs) {
        if (WalkArg != P) continue;
        const BasicBlock *AB = A->getParent();
        if (AB == &BB || AB == Br->getSuccessor(0) || AB == Br->getSuccessor(1))
          return bxAccessSize(A, DL);
        for (const BasicBlock *PS : predecessors(AB))
          if (PS == &BB) return bxAccessSize(A, DL);
      }
      if (WalkArg != P) {
        SmallVector<const Instruction *, 8> WAccs;
        accessesOf(F, WalkArg, WAccs);
        for (const Instruction *A : WAccs) {
          const BasicBlock *AB = A->getParent();
          if (AB == &BB || AB == Br->getSuccessor(0) || AB == Br->getSuccessor(1))
            return bxAccessSize(A, DL);
          for (const BasicBlock *PS : predecessors(AB))
            if (PS == &BB) return bxAccessSize(A, DL);
        }
      }
      // Also allow a call using WalkArg in a guarded successor (e.g. sort with comparator).
      for (unsigned s = 0; s < 2; ++s) {
        const BasicBlock *SB = Br->getSuccessor(s);
        for (const Instruction &I : *SB) {
          if (auto *CB = dyn_cast<CallBase>(&I)) {
            if (isa<IntrinsicInst>(CB)) continue;
            for (const Value *Arg : CB->args())
              if (Arg->getType()->isPointerTy() && bxRootArg(Arg, DL) == WalkArg)
                return uint64_t(0);
          }
        }
      }
      return std::nullopt;
    };

    for (const BasicBlock &BB : F) {
      auto *Br = dyn_cast<CondBrInst>(BB.getTerminator());
      if (!Br) continue;
      auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
      if (!IC || !IC->getOperand(0)->getType()->isPointerTy()) continue;
      for (int Swap = 0; Swap < 2; ++Swap) {
        const Value *X = IC->getOperand(Swap), *Y = IC->getOperand(1 - Swap);
        ICmpInst::Predicate Pr = Swap ? IC->getSwappedPredicate() : IC->getPredicate();
        bool Eq = Pr == ICmpInst::ICMP_EQ || Pr == ICmpInst::ICMP_NE;
        bool Lt = Pr == ICmpInst::ICMP_ULT || Pr == ICmpInst::ICMP_UGE;
        if (!Eq && !Lt) continue;

        std::optional<int64_t> Step = bxWalkStep(X, DL);

        // Case 1: Forward walk from P toward L (or sub-range phi of {P, L}).
        if (bxRootArg(X, DL) == P) {
          const Argument *L = bxSubRangeEndArg(Y, P, DL);
          if (!L || L == P || !L->getType()->isPointerTy()) continue;
          if (Eq) {
            // Require either a forward stepping walk (Step > 0) or an advanced
            // cursor X != P paired with an explicit (L - P) pointer difference
            // in F (e.g. ryu __d2exp_buffered_n). This eliminates this==&other
            // and prevents reversed rng= on backward walks.
            bool ForwardOk = (Step && *Step > 0);
            if (!ForwardOk && (!Step || *Step > 0) && X != P) {
              for (const BasicBlock &DBB : F) {
                for (const Instruction &DI : DBB) {
                  if (auto *II = dyn_cast<IntrinsicInst>(&DI)) {
                    if (II->getIntrinsicID() == Intrinsic::cheri_cap_diff &&
                        bxSubRangeEndArg(II->getArgOperand(0), P, DL) == L &&
                        bxRootArg(II->getArgOperand(1), DL) == P) {
                      ForwardOk = true;
                      break;
                    }
                  }
                }
                if (ForwardOk) break;
              }
            }
            if (!ForwardOk) continue;
          } else {
            // For ult/uge, X is the lower side (P) and Y is the upper side (L).
            if (Step && *Step < 0) continue;
          }
          auto GuardedEsz = guardedAccSize(BB, Br, P);
          if (!GuardedEsz) continue;
          uint64_t Esz = (Step && *Step > 0) ? uint64_t(*Step) : *GuardedEsz;
          BXReq Q;
          Q.Why = Eq ? (bxRootArg(Y, DL) == L ? "eq_walk_to_end_arg" : "eq_walk_to_subrange_end")
                     : "ult_walk_to_end_arg";
          Q.Rel.F = memannot::SpanRel::RF_Range;
          Q.Rel.End.K = memannot::SpanPtrExpr::P_Arg; Q.Rel.End.A = L->getArgNo();
          Q.Rel.Whole = Eq;
          Q.Rel.ElemSize = Esz ? Esz : 1;
          Q.Rel.Access = 3;
          Q.Text = text(Q.Rel);
          return Q;
        }

        // Case 2: Backward walk from L down to P (step < 0), anchored on lower bound P!
        if (Eq && Step && *Step < 0) {
          const Argument *L = bxRootArg(X, DL);
          if (!L || L == P || !L->getType()->isPointerTy()) continue;
          if (bxRootArg(Y, DL) != P && bxSubRangeEndArg(Y, L, DL) != P) continue;
          auto GuardedEsz = guardedAccSize(BB, Br, L);
          if (!GuardedEsz) continue;
          uint64_t Esz = uint64_t(-*Step);
          BXReq Q;
          Q.Why = "bwd_eq_walk_to_begin_arg";
          Q.Rel.F = memannot::SpanRel::RF_Range;
          Q.Rel.End.K = memannot::SpanPtrExpr::P_Arg; Q.Rel.End.A = L->getArgNo();
          Q.Rel.Whole = true;
          Q.Rel.ElemSize = Esz ? Esz : 1;
          Q.Rel.Access = 3;
          Q.Text = text(Q.Rel);
          return Q;
        }
      }
    }
    return std::nullopt;
  }

  // one access at p with no index: fixed size
  std::optional<BXReq> inferFixed(Function &F, const Argument *P,
                                  ArrayRef<const Instruction *> Accs) {
    uint64_t Esz = 0;
    for (const Instruction *A : Accs) {
      if (bxStrip(bxMemPtr(A), &DL) != P && bxRootArg(bxMemPtr(A), DL) == P) {
        const Value *Ptr = bxMemPtr(A);
        if (auto *G = dyn_cast<GEPOperator>(Ptr)) {
          APInt O(64, 0);
          if (!G->accumulateConstantOffset(DL, O) || !O.isZero()) return std::nullopt;
        } else if (Ptr != P) return std::nullopt;
      }
      uint64_t S = bxAccessSize(A, DL);
      if (!S) return std::nullopt;
      Esz = std::max(Esz, S);
    }
    if (!Esz) return std::nullopt;
    // only for arguments that are not stored/escaped? keep proposal simple: skip,
    // a fixed size on every single-element pointer would add many requirements.
    return std::nullopt;
  }

  // position compared against a declared field range: in=
  // Require a branching guard (CondBrInst) so non-guarding self-aliasing checks
  // (like vector::insert's __x vs __end_ feeding select) do not emit bogus in=.
  std::optional<BXReq> inferMembership(Function &F, const Argument *P) {
    for (const BasicBlock &BB : F) {
      auto *Br = dyn_cast<CondBrInst>(BB.getTerminator());
      if (!Br) continue;
      auto *IC = dyn_cast<ICmpInst>(Br->getCondition());
      if (!IC || !IC->getOperand(0)->getType()->isPointerTy()) continue;
      if (!IC->isRelational() && !IC->isEquality()) continue;
      for (int Swap = 0; Swap < 2; ++Swap) {
        const Value *X = IC->getOperand(Swap), *Y = IC->getOperand(1 - Swap);
        if (bxRootArg(X, DL) != P) continue;
        std::optional<BXField> Hi = bxField(Y, F);
        if (!Hi || Hi->K == P) continue;
        // find the begin field of the same argument: a pointer field at a
        // lower offset loaded at entry.
        std::optional<BXField> Lo;
        for (const BasicBlock &B2 : F)
          for (const Instruction &J : B2) {
            auto *Lf = dyn_cast<LoadInst>(&J);
            if (!Lf || !Lf->getType()->isPointerTy()) continue;
            auto Fd = bxField(Lf, F);
            if (Fd && Fd->K == Hi->K && Fd->Off < Hi->Off)
              if (!Lo || Fd->Off > Lo->Off) Lo = Fd;
          }
        if (!Lo) continue;
        BXReq Q; Q.Why = "position_vs_field_end";
        Q.Rel.F = memannot::SpanRel::RF_In;
        Q.Rel.Lo.K = memannot::SpanPtrExpr::P_Field; Q.Rel.Lo.A = Lo->K->getArgNo(); Q.Rel.Lo.Off = Lo->Off;
        Q.Rel.Hi.K = memannot::SpanPtrExpr::P_Field; Q.Rel.Hi.A = Hi->K->getArgNo(); Q.Rel.Hi.Off = Hi->Off;
        Q.Rel.Incl = true;
        Q.Rel.ElemSize = 1;
        Q.Text = text(Q.Rel);
        return Q;
      }
    }
    return std::nullopt;
  }

  // ---- recovery ----
  std::optional<std::vector<memannot::SpanRel>> reqOf(const Argument *A) {
    if (!A->hasAttribute(memannot::SpanAttr)) return std::nullopt;
    Attribute At = A->getAttributes().getAttribute(memannot::SpanAttr);
    if (!At.isStringAttribute()) return std::nullopt;
    auto R = memannot::parseSpanRels(At.getValueAsString());
    if (!R) return std::nullopt;
    if (R->front().Origin != memannot::FO_Infer) return std::nullopt;
    return R;
  }

  void recover(Function &F) {
    for (BasicBlock &BB : F) {
      auto *Br = dyn_cast<CondBrInst>(BB.getTerminator());
      ICmpInst *IC = nullptr;
      if (Br) IC = dyn_cast<ICmpInst>(Br->getCondition());
      if (!IC) continue;
      tryRecover(F, IC);
    }
    // compares not used by a branch but used by a select/trap path (asserts)
    for (BasicBlock &BB : F)
      for (Instruction &I : BB) {
        auto *IC = dyn_cast<ICmpInst>(&I);
        if (!IC) continue;
        if (IC->hasOneUse() && isa<CondBrInst>(*IC->user_begin())) continue;
        tryRecover(F, IC);
      }
  }

  void say(Function &F, ICmpInst *IC, const char *Kind, const Argument *P, const std::string &Req) {
    ++NRec;
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC << " -> match req_" << Kind
                      << " arg" << P->getArgNo() << " req=\"" << Req << "\"" << dbgWhere(IC) << "\n");
  }

  void sayLocal(Function &F, ICmpInst *IC, const char *Kind) {
    ++NRec;
    LLVM_DEBUG(dbgs() << "cheri-infer: " << F.getName() << ": " << *IC << " -> match " << Kind
                      << dbgWhere(IC) << "\n");
  }

  void tryRecover(Function &F, ICmpInst *IC) {
    Type *T = IC->getOperand(0)->getType();
    for (int Swap = 0; Swap < 2; ++Swap) {
      const Value *X = IC->getOperand(Swap), *Y = IC->getOperand(1 - Swap);
      if (T->isIntegerTy()) {
        const Argument *N = intArg(Y);
        if (!N) {
          if (auto *BO = dyn_cast<BinaryOperator>(Y))
            N = intArg(BO->getOperand(0));
        }
        const Value *Idx = X;
        if (auto *BO = dyn_cast<BinaryOperator>(X))
          if (BO->getOpcode() == Instruction::Add) Idx = BO->getOperand(0);
        for (Argument &P : F.args()) {
          if (!P.getType()->isPointerTy()) continue;
          auto R = reqOf(&P);
          if (!R) continue;
          for (const memannot::SpanRel &Rel : *R) {
            if (Rel.F != memannot::SpanRel::RF_Len) continue;
            bool NamesN = false;
            if (N && Rel.Len.O == memannot::SpanExpr::E_Arg && Rel.Len.K == N->getArgNo()) NamesN = true;
            if (N && Rel.Len.O == memannot::SpanExpr::E_Mul && Rel.Len.Kids[0].O == memannot::SpanExpr::E_Arg && Rel.Len.Kids[0].K == N->getArgNo()) NamesN = true;
            if (!NamesN) continue;
            bool Uses = false;
            SmallVector<const Instruction *, 8> Accs; accessesOf(F, &P, Accs);
            for (const Instruction *A : Accs) {
              const Value *Ptr = bxMemPtr(A);
              SmallVector<const Value *, 4> Work{Ptr};
              SmallPtrSet<const Value *, 8> Seen;
              while (!Work.empty() && !Uses) {
                const Value *V = Work.pop_back_val();
                if (auto *G = dyn_cast<GEPOperator>(V)) {
                  for (auto &Ix : G->indices()) {
                    const Value *IV = Ix.get();
                    if (IV == Idx || IV == X) Uses = true;
                    if (auto *PN = dyn_cast<PHINode>(IV))
                      for (const Value *In : PN->incoming_values()) if (In == Idx || In == X) Uses = true;
                    if (auto *BO = dyn_cast<BinaryOperator>(IV))
                      if (BO->getOperand(0) == Idx || BO->getOperand(1) == Idx || BO->getOperand(0) == X) Uses = true;
                  }
                  Work.push_back(G->getPointerOperand());
                } else if (auto *PN = dyn_cast<PHINode>(V)) {
                  for (const Value *In : PN->incoming_values())
                    if (Seen.insert(In).second) Work.push_back(In);
                }
              }
              if (Uses) break;
            }
            if (!Uses) {
              if (auto *PN = dyn_cast<PHINode>(Idx)) {
                for (const Instruction *A : Accs) {
                  const Value *Ptr = bxMemPtr(A);
                  if (auto *G = dyn_cast<GEPOperator>(Ptr))
                    for (auto &Ix : G->indices()) if (Ix.get() == PN) Uses = true;
                  if (Ptr == PN) Uses = true;
                }
              }
            }
            if (!Uses) continue;
            say(F, IC, Rel.Bytes ? "len_bytes" : "len", &P, P.getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().str());
            return;
          }
        }
      } else if (T->isPointerTy()) {
        // 1. Check self-contained backward walk: phi(gep(Base, k*step), gep(phi, -step)) == Base
        //    (e.g. basic_string::find_last_not_of char_traits.h:528).
        if (IC->isEquality()) {
          if (auto Step = bxWalkStep(X, DL); Step && *Step < 0) {
            uint64_t AbsStep = uint64_t(-*Step);
            if (auto *PN = dyn_cast<PHINode>(X)) {
              for (const Value *In : PN->incoming_values()) {
                if (auto *G = dyn_cast<GEPOperator>(In)) {
                  if (G->getPointerOperand() == Y && G->getNumIndices() == 1 &&
                      G->getSourceElementType()->isSized()) {
                    uint64_t InitElem = DL.getTypeAllocSize(G->getSourceElementType()).getFixedValue();
                    if (InitElem == AbsStep && bxKnownNonNegInt(G->idx_begin()->get())) {
                      sayLocal(F, IC, "bwd_walk_base");
                      return;
                    }
                  }
                }
              }
            }
          }
        }

        const Argument *P = bxRootArg(X, DL);
        if (!P) continue;
        auto R = reqOf(P);

        // 2. Membership: P is the position, requirement in= on P
        if (R) {
          for (const memannot::SpanRel &Rel : *R) {
            if (Rel.F == memannot::SpanRel::RF_In) {
              auto Fd = bxField(Y, F);
              if (!Fd) continue;
              if ((Rel.Hi.K == memannot::SpanPtrExpr::P_Field && Rel.Hi.A == Fd->K->getArgNo() && Rel.Hi.Off == Fd->Off) ||
                  (Rel.Lo.K == memannot::SpanPtrExpr::P_Field && Rel.Lo.A == Fd->K->getArgNo() && Rel.Lo.Off == Fd->Off)) {
                say(F, IC, "in", P, P->getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().str());
                return;
              }
            }
          }
        }

        // 3. Forward range (or derived/phi sub-range end), self-anchored backward walk,
        //    or byte-limit p + size on P.
        if (R) {
          const Argument *L = bxSubRangeEndArg(Y, P, DL);
          auto Step = bxWalkStep(X, DL);
          for (const memannot::SpanRel &Rel : *R) {
            if (Rel.F == memannot::SpanRel::RF_Range && L &&
                Rel.End.K == memannot::SpanPtrExpr::P_Arg && Rel.End.A == L->getArgNo() && L != P) {
              say(F, IC, "rng", P, P->getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().str());
              return;
            }
            // Self-anchored backward walk down to lower bound P (e.g. d2fixed.cpp:614, sort.h:261)
            if (Rel.F == memannot::SpanRel::RF_Range && IC->isEquality() &&
                Step && *Step < 0 && bxRootArg(Y, DL) == P) {
              say(F, IC, "rng_bwd", P, P->getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().str());
              return;
            }
            if (Rel.F == memannot::SpanRel::RF_Len && Rel.Bytes) {
              if (auto *G = dyn_cast<GEPOperator>(Y)) {
                const Argument *N = G->getNumIndices() == 1 ? intArg(G->idx_begin()->get()) : nullptr;
                if (G->getPointerOperand() == P && N && Rel.Len.O == memannot::SpanExpr::E_Arg && Rel.Len.K == N->getArgNo()) {
                  say(F, IC, "len_bytes", P, P->getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().str());
                  return;
                }
              }
            }
          }
        }

        // 4. Backward walk from P (upper bound) down to L (lower bound carrying rng=aP)
        if (IC->isEquality()) {
          if (auto Step = bxWalkStep(X, DL); Step && *Step < 0) {
            if (const Argument *Lo = bxSubRangeEndArg(Y, P, DL)) {
              if (auto RLo = reqOf(Lo)) {
                for (const memannot::SpanRel &Rel : *RLo) {
                  if (Rel.F == memannot::SpanRel::RF_Range &&
                      Rel.End.K == memannot::SpanPtrExpr::P_Arg && Rel.End.A == P->getArgNo()) {
                    say(F, IC, "rng_bwd", Lo, Lo->getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().str());
                    return;
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  // ---- call-site discharge ----
  static const Value *stripCast(const Value *V) {
    while (auto *C = dyn_cast<CastInst>(V)) V = C->getOperand(0);
    return V;
  }

  // Decompose pointer V into (Base, ConstantByteOffset) relative to an underlying
  // object or base value, without crossing loads/calls.
  std::pair<const Value *, std::optional<int64_t>> decomposePtr(const Value *V) {
    int64_t Off = 0;
    const Value *Cur = V;
    for (unsigned D = 0; D < 8; ++D) {
      if (auto *G = dyn_cast<GEPOperator>(Cur)) {
        if (const Value *RT = bxRetargetBase(G, DL)) { Cur = RT; continue; }
        APInt O(64, 0);
        if (!G->accumulateConstantOffset(DL, O)) return {Cur, std::nullopt};
        Off += O.getSExtValue();
        Cur = G->getPointerOperand();
        continue;
      }
      if (auto *BC = dyn_cast<BitCastInst>(Cur)) { Cur = BC->getOperand(0); continue; }
      if (auto *AC = dyn_cast<AddrSpaceCastInst>(Cur)) { Cur = AC->getOperand(0); continue; }
      break;
    }
    return {Cur, Off};
  }

  // size in bytes of the object a pointer was derived from, if visible
  std::optional<uint64_t> objBytes(const Value *V) {
    const Value *O = getUnderlyingObject(V);
    if (auto *AI = dyn_cast<AllocaInst>(O)) {
      TypeSize S = AI->getAllocationSize(DL).value_or(TypeSize::getFixed(0));
      return S.getFixedValue();
    }
    if (auto *GV = dyn_cast<GlobalVariable>(O))
      if (GV->getValueType()->isSized()) return DL.getTypeAllocSize(GV->getValueType()).getFixedValue();
    if (auto *CB = dyn_cast<CallBase>(O)) {
      if (Function *CF = CB->getCalledFunction()) {
        StringRef N = CF->getName();
        if ((N == "malloc" || N == "_Znwm" || N == "_Znam") && CB->arg_size() >= 1)
          if (auto *C = dyn_cast<ConstantInt>(stripCast(CB->getArgOperand(0))))
            return C->getZExtValue();
      }
    }
    return std::nullopt;
  }

  // Find the most recent stored pointer value to (Obj + Off) before Inst in its
  // basic block (or single-predecessor chain).
  const Value *findFieldStore(const Instruction *Inst, const Value *Obj, uint64_t Off) {
    const BasicBlock *BB = Inst->getParent();
    const Instruction *Cur = Inst->getPrevNode();
    SmallPtrSet<const BasicBlock *, 8> Vis;
    while (BB && Vis.insert(BB).second) {
      while (Cur) {
        if (auto *SI = dyn_cast<StoreInst>(Cur)) {
          if (SI->getValueOperand()->getType()->isPointerTy()) {
            auto [Base, SOff] = decomposePtr(SI->getPointerOperand());
            if (Base == Obj && SOff && uint64_t(*SOff) == Off)
              return SI->getValueOperand();
          }
        }
        // Stop on calls that might mutate Obj (unless intrinsic like lifetime/assume/memset on another ptr)
        if (auto *CB = dyn_cast<CallBase>(Cur)) {
          if (!isa<IntrinsicInst>(CB)) {
            bool PassesObj = false;
            for (const Value *A : CB->args())
              if (getUnderlyingObject(A) == Obj) PassesObj = true;
            if (PassesObj) return nullptr;
          }
        }
        Cur = Cur->getPrevNode();
      }
      const BasicBlock *Pred = BB->getSinglePredecessor();
      BB = Pred;
      Cur = BB ? BB->getTerminator() : nullptr;
    }
    return nullptr;
  }

  // Check if AP is proved inside [LoVal, HiVal] (inclusive if Incl).
  // Resolves LoadInst from (Obj + LoOff) to LoVal when checking offsets.
  const char *checkInRange(const Value *AP, const Value *LoVal, const Value *HiVal,
                           bool Incl, const Value *Obj, uint64_t LoOff,
                           std::string &Detail, unsigned Depth = 0) {
    if (Depth > 3) return "unknown";
    if (AP == LoVal) { Detail = "pos==begin"; return "proved"; }
    if (Incl && AP == HiVal) { Detail = "pos==end"; return "proved"; }
    if (auto *SI = dyn_cast<SelectInst>(AP)) {
      std::string D1, D2;
      const char *R1 = checkInRange(SI->getTrueValue(), LoVal, HiVal, Incl, Obj, LoOff, D1, Depth + 1);
      const char *R2 = checkInRange(SI->getFalseValue(), LoVal, HiVal, Incl, Obj, LoOff, D2, Depth + 1);
      if (!strcmp(R1, "proved") && !strcmp(R2, "proved")) { Detail = "select(" + D1 + "," + D2 + ")"; return "proved"; }
      return "unknown";
    }
    auto [BP, OP] = decomposePtr(AP);
    auto [BL, OL] = decomposePtr(LoVal);
    auto [BH, OH] = decomposePtr(HiVal);
    // If BP is a load from (Obj + LoOff), treat BP as LoVal (base BL, offset OL)
    if (auto *LI = dyn_cast<LoadInst>(BP)) {
      auto [LB, LO] = decomposePtr(LI->getPointerOperand());
      if (LB == Obj && LO && uint64_t(*LO) == LoOff && OL) {
        BP = BL;
        if (OP) *OP += *OL;
      }
    }
    if (OP && OL && OH && BP == BL && BL == BH) {
      bool Ok = (*OP >= *OL) && (Incl ? (*OP <= *OH) : (*OP < *OH));
      Detail = "off=" + itostr(*OP) + " in [" + itostr(*OL) + "," + itostr(*OH) + (Incl ? "]" : ")");
      return Ok ? "proved" : "entry_check";
    }
    return "unknown";
  }

  void discharge(Module &M) {
    for (Function &F : M) {
      for (BasicBlock &BB : F)
        for (Instruction &I : BB) {
          auto *CB = dyn_cast<CallBase>(&I);
          if (!CB) continue;
          Function *Callee = CB->getCalledFunction();
          if (!Callee) continue;
          for (Argument &P : Callee->args()) {
            if (!P.getType()->isPointerTy()) continue;
            auto R = reqOf(&P);
            if (!R) continue;
            unsigned K = P.getArgNo();
            if (K >= CB->arg_size()) continue;
            const Value *AP = CB->getArgOperand(K);
            std::string Req = P.getAttributes().getAttribute(memannot::SpanAttr).getValueAsString().str();
            for (const memannot::SpanRel &Rel : *R) {
              const char *Res = "unknown"; std::string Detail;
              if (Rel.F == memannot::SpanRel::RF_Len) {
                const Value *NV = nullptr;
                if (Rel.Len.O == memannot::SpanExpr::E_Arg && Rel.Len.K < CB->arg_size())
                  NV = CB->getArgOperand(Rel.Len.K);
                // 1. Caller-requirement discharge
                if (const Argument *CP = bxRootArg(AP, DL)) {
                  if (auto CR = reqOf(CP)) {
                    const Argument *CN = NV ? intArg(NV) : nullptr;
                    for (const memannot::SpanRel &CRel : *CR) {
                      if (CRel.F == memannot::SpanRel::RF_Len && CN &&
                          CRel.Len.O == memannot::SpanExpr::E_Arg && CRel.Len.K == CN->getArgNo() &&
                          CRel.Bytes == Rel.Bytes && CRel.ElemSize >= Rel.ElemSize &&
                          bxStrip(AP, &DL) == CP) {
                        Res = "proved_by_caller_req";
                        Detail = "caller_arg" + utostr(CP->getArgNo());
                        break;
                      }
                    }
                  }
                }
                // 2. Visible object + constant length
                if (!strcmp(Res, "unknown")) {
                  std::optional<uint64_t> Obj = objBytes(AP);
                  std::optional<uint64_t> Need;
                  if (NV) if (auto *C = dyn_cast<ConstantInt>(stripCast(NV))) {
                    uint64_t N = C->getZExtValue();
                    Need = Rel.Bytes ? N : N * Rel.ElemSize;
                    Detail = "n=" + utostr(N);
                  }
                  if (Obj && Need) {
                    auto [Base, Off] = decomposePtr(AP);
                    int64_t StartOff = (Off && *Off >= 0) ? *Off : 0;
                    Res = (uint64_t(StartOff) + *Need <= *Obj) ? "proved" : "entry_check";
                    Detail += " need=" + utostr(*Need) + " obj=" + utostr(*Obj);
                  } else if (Obj && NV) { Res = "runtime_len"; Detail += " obj=" + utostr(*Obj); }
                  else if (!Obj) Detail += " obj=unknown";
                }
              } else if (Rel.F == memannot::SpanRel::RF_Range) {
                const Value *AE = nullptr;
                if (Rel.End.K == memannot::SpanPtrExpr::P_Arg && Rel.End.A < CB->arg_size())
                  AE = CB->getArgOperand(Rel.End.A);
                if (AE) {
                  // 1. Empty range [p, p) is trivially valid
                  if (AP == AE) {
                    Res = "proved"; Detail = "empty_range";
                  }
                  // 2. Caller-requirement discharge (including sub-ranges like __introsort -> partition)
                  if (!strcmp(Res, "unknown")) {
                    if (const Argument *CP = bxRootArg(AP, DL)) {
                      if (auto CR = reqOf(CP)) {
                        const Argument *CE = bxSubRangeEndArg(AE, CP, DL);
                        for (const memannot::SpanRel &CRel : *CR) {
                          if (CRel.F == memannot::SpanRel::RF_Range && CE &&
                              CRel.End.K == memannot::SpanPtrExpr::P_Arg &&
                              CRel.End.A == CE->getArgNo() &&
                              (!Rel.Whole || (CRel.Whole && CRel.ElemSize == Rel.ElemSize))) {
                            Res = "proved_by_caller_req";
                            Detail = "caller_arg" + utostr(CP->getArgNo()) + "..arg" + utostr(CE->getArgNo());
                            break;
                          }
                        }
                      }
                    }
                  }
                  // 3. Same visible object (alloca, global, or constant-size heap alloc)
                  if (!strcmp(Res, "unknown")) {
                    auto [B1, O1] = decomposePtr(AP);
                    auto [B2, O2] = decomposePtr(AE);
                    if (B1 == B2 && !isa<Argument>(B1) && O1 && O2) {
                      bool Order = *O1 <= *O2;
                      bool Whole = !Rel.Whole || (Rel.ElemSize && ((*O2 - *O1) % int64_t(Rel.ElemSize) == 0));
                      std::optional<uint64_t> Obj = objBytes(B1);
                      bool InObj = !Obj || (*O1 >= 0 && uint64_t(*O2) <= *Obj);
                      Res = (Order && Whole && InObj) ? "proved" : "entry_check";
                      Detail = "same_object off1=" + itostr(*O1) + " off2=" + itostr(*O2);
                    } else if (getUnderlyingObject(AP) == getUnderlyingObject(AE) &&
                               !isa<Argument>(getUnderlyingObject(AP))) {
                      Res = "same_object_runtime_offset";
                    } else {
                      Detail = "objects_differ_or_argument";
                    }
                  }
                }
              } else if (Rel.F == memannot::SpanRel::RF_In) {
                if (Rel.Lo.K == memannot::SpanPtrExpr::P_Field &&
                    Rel.Hi.K == memannot::SpanPtrExpr::P_Field &&
                    Rel.Lo.A == Rel.Hi.A && Rel.Lo.A < CB->arg_size()) {
                  const Value *AC = CB->getArgOperand(Rel.Lo.A);
                  // 1. Caller-requirement discharge
                  if (const Argument *CP = bxRootArg(AP, DL)) {
                    if (const Argument *CC = bxRootArg(AC, DL)) {
                      if (auto CR = reqOf(CP)) {
                        for (const memannot::SpanRel &CRel : *CR) {
                          if (CRel.F == memannot::SpanRel::RF_In &&
                              CRel.Lo.K == memannot::SpanPtrExpr::P_Field &&
                              CRel.Hi.K == memannot::SpanPtrExpr::P_Field &&
                              CRel.Lo.A == CC->getArgNo() && CRel.Hi.A == CC->getArgNo() &&
                              CRel.Lo.Off == Rel.Lo.Off && CRel.Hi.Off == Rel.Hi.Off &&
                              (!CRel.Incl || Rel.Incl)) {
                            Res = "proved_by_caller_req";
                            Detail = "caller_in_arg" + utostr(CP->getArgNo());
                            break;
                          }
                        }
                      }
                    }
                  }
                  // 2. Local container field tracking (e.g. vector::insert in test())
                  if (!strcmp(Res, "unknown")) {
                    const Value *LoVal = findFieldStore(CB, AC, Rel.Lo.Off);
                    const Value *HiVal = findFieldStore(CB, AC, Rel.Hi.Off);
                    if (LoVal && HiVal)
                      Res = checkInRange(AP, LoVal, HiVal, Rel.Incl, AC, Rel.Lo.Off, Detail);
                    else
                      Detail = "membership_fields_unknown";
                  }
                } else {
                  Detail = "membership";
                }
              }
              if (!strcmp(Res, "proved")) ++NDis;
              else if (!strcmp(Res, "proved_by_caller_req")) ++NDisCaller;
              else if (!strcmp(Res, "entry_check")) ++NDisFail;
              else ++NDisUnknown;
              LLVM_DEBUG(dbgs() << "cheri-bx: callsite " << F.getName() << " -> " << Callee->getName()
                                << " arg" << K << " req=\"" << Req << "\" " << Res << " " << Detail
                                << dbgWhere(CB) << "\n");
            }
          }
        }
    }
  }
};
} // namespace

static void runBoundsExpr(Module &M) {
  if (!BoundsExpr) return;
  BXInfer(M).run();
}

bool memannot::runCheriInferBoundsChecks(Module &M) {
  // [LLM-generated] RC-67: temporal ownership facts first (signature facts
  // only; the spatial prover below does not read them).
  if (TemporalOwn)
    TemporalOwnInfer(M).run();
  // [LLM-generated] RC-44: spec records for the prover and the recognizer
  std::unique_ptr<SpecDB> Spec;
  if (ContractSpec) {
    Spec = loadSpec(M);
    CurSpec = Spec.get();
  }
  SpecSSOUsed.clear();
  SpecRtChecks.clear();
  SpecRtSeen.clear();
  SpecSSOStatic = false;
  SpecVecCands = 0;
  if (ContractFacts)
    runCheriContractFacts(M);
  else if (CurSpec && ContractSpecChecks) {
    // [LLM-generated] RC-45: no prover here to check (or drop) the pair and
    // slot annotations, so only the string invariant (checked at its uses)
    CurSpec->Pair.clear();
    CurSpec->Slot.clear();
  }
  // [LLM-generated] Round 10: proven contracts from CheriContractFacts.
  ContractSet Contracts = readContracts(M);
  CurContracts = Contracts.empty() ? nullptr : &Contracts;
  Stats S;
  TargetLibraryInfoImpl TLII(M.getTargetTriple());
  uint64_t NextSite = InferredSiteBase;
  bool Changed = false;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    TargetLibraryInfo TLI(TLII, &F);
    AssumptionCache AC(F);
    DominatorTree DT(F);
    LoopInfo LI(DT);
    ScalarEvolution SE(F, TLI, AC, DT, LI);
    AAResults AA(TLI);
    BasicAAResult BAR(M.getDataLayout(), F, TLI, AC, &DT);
    AA.addAAResult(BAR);
    FnInfer FI(F, TLI, DT, LI, SE, AA, S, NextSite);
    Changed |= FI.run();
  }
  // [LLM-generated] RC-45: the run-time checks, after the recognizer
  if (CurSpec && ContractSpecChecks)
    Changed |= emitSpecFacts(M);
  report(M, S);
  // [LLM-generated] Bounds-expression prototype: inferred requirements,
  // recovery under them, and call-site discharge.
  runBoundsExpr(M);
  CurContracts = nullptr;
  CurSpec = nullptr;
  SpecSSOStatic = false;
  SpecSSOUsed.clear();
  return Changed;
}

bool memannot::cheriTemporalOwnEnabled() { return TemporalOwn; }

PreservedAnalyses CheriTemporalOwnPass::run(Module &M,
                                            ModuleAnalysisManager &) {
  TemporalOwnInfer(M).run();
  return PreservedAnalyses::all(); // string attributes only
}

PreservedAnalyses CheriContractFactsPass::run(Module &M,
                                              ModuleAnalysisManager &) {
  memannot::runCheriContractFacts(M);
  return PreservedAnalyses::all(); // metadata only
}

PreservedAnalyses CheriInferBoundsChecksPass::run(Module &M,
                                                  ModuleAnalysisManager &) {
  if (!Always && !memannot::cheriInferBoundsChecksEnabled())
    return PreservedAnalyses::all();
  return memannot::runCheriInferBoundsChecks(M) ? PreservedAnalyses::none()
                                                : PreservedAnalyses::all();
}

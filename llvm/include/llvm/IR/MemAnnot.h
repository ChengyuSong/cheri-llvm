//===- MemAnnot.h - Memory-safety annotation vocabulary (M5r) ---*- C++ -*-===//
//
// [LLM-generated] CHERI M5r R0: front ends pass information only; late
// target passes (CheriBoundsLowering) make every architecture decision.
//
// Vocabulary (R1; R0 had claim/free/invalidate as facts)
//   call void @llvm.mem.fact() [ "<tag>"(...) ]   one bundle per fact call
//     "mem.alloc_inbounds"(ptr P)                  P stays inside its allocation
//     "mem.inbounds"(ptr P, ptr Base, i64 Bytes)   P in [Base, Base+Bytes)
//     "mem.dropped"(...)                           a droppable fact that a
//                                                  pass dropped (census only)
//   %q = call ptr @llvm.mem.claim(ptr P, i64 Bytes, i64 Flags)
//                                                  q == P, valid for Bytes (D11)
//   call @free(...) [ "mem.free"(ptr Base [, i64 Info]) ]
//                                                  the deallocation of Base
//   call void @llvm.mem.fact() [ "mem.move"(ptr Slot [, i64 Info]) ]
//                                                  M7.1a: unique owner moved out
//                                                  of frame slot Slot. Not a loan
//                                                  id. The late pass may null Slot.
//   call @panic...(...) [ "mem.check"(ptr Base, i64 Len, i64 ElemSize,
//                          i64 Site, i64 Kind [, ptr ParentBase, i64 ParentLen]) ]
//                                                  the bounds check whose
//                                                  failure edge this call is
//   !mem.guard !{i64 Site}   on the guarded GEP/load/store (droppable hint)
//   !mem.last_use !{i64 Loan, ...}  last use of the loans (program point) on a
//                                   carrier, or the same tag as a bundle on
//                                   llvm.mem.fact when no carrier can hold it.
//                                   The fact is an architecture-neutral anchor:
//                                   it is not a CHERI clear. Dropping a sound
//                                   anchor loses the invalidation. Moving it
//                                   earlier than a remaining slot reload is not
//                                   fail-safe. Inliner copy keys that do not fit
//                                   in bits 42..62 become !{i64 orig, i64 disambiguator}.
//   !mem.loan !{i64 Loan, ...}      on the store of a borrowed reference.
//                                   A list of i64s is that many packed loans.
//                                   An extended copy is one operand
//                                   !{!"mem.loan.ext", i64 orig, i64 disambiguator},
//                                   never a bare !{i64, i64}.
//   !mem.status !{i64 Info}          status/origin of the !mem.last_use and
//                                   !mem.loan facts on the same carrier.
//   Storage-dead of a slot is llvm.lifetime.end.
//   Signature facts (parameter / return / call-site string attributes):
//   "mem.span"=<span> and "mem.own"=<own> (RC-63; grammar and the old
//   spellings they replace below SpanAttr). Info words carry the status and
//   origin bits (FactInfoBits).
//
// Fail-safe directions: losing !mem.guard, "mem.alloc_inbounds" or
// "mem.inbounds" only loses optimization. A claim must not be folded into
// its operand and "mem.free" must not be dropped. A "mem.check" bundle
// disappears only with its call. A loan id must not be reused for a different
// loan in the same function. Nested inlining mixes the per-copy salt into the
// previous high bits and, if that field is full, keeps the copy as an extended
// id. A sound last-use is not dropped to pass an optimization.
//===----------------------------------------------------------------------===//
#ifndef LLVM_IR_MEMANNOT_H
#define LLVM_IR_MEMANNOT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Compiler.h"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace llvm {
class BasicBlock;
class CallBase;
class Instruction;
class LLVMContext;
class MDNode;
class Metadata;
class Value;
class DataLayout;
class AttributeList;
class AttributeSet;
template <typename T> class SmallVectorImpl;

namespace memannot {
/// "mem.claim": the name of the value-returning llvm.mem.claim fact; not a
/// fact bundle (the Verifier rejects one). As a parameter/return attribute
/// ("mem.claim"="N") it is a legacy spelling of an assumed "mem.span" (RC-63).
inline constexpr StringRef TagClaim = "mem.claim";
inline constexpr StringRef TagAllocInbounds = "mem.alloc_inbounds";
inline constexpr StringRef TagInbounds = "mem.inbounds";
/// "mem.free"(ptr base [, i64 info]): operand bundle on a deallocation call
/// (R1). [LLM-generated] RC-63: the optional info word carries the status and
/// origin bits (FactInfo below); a bundle without it is the pre-RC-63 form,
/// read with its old meaning.
inline constexpr StringRef TagFree = "mem.free";
/// [LLM-generated] M7.1a: "mem.move"(ptr slot) on llvm.mem.fact. The unique
/// owner that lived in this frame slot was moved out at this program point.
/// The operand is the slot address (alloca, or a constant-offset GEP of one),
/// not a loan id. Not droppable: losing it loses the clear. Generic passes
/// must not sink it past a re-init or promote the slot out from under it.
/// [LLM-generated] RC-63: "mem.move"(ptr slot [, i64 info]), info as for
/// "mem.free".
inline constexpr StringRef TagMove = "mem.move";
/// [LLM-generated] RC-67 (temporal ABI t0.2/t0.3 3.2, "last use"):
/// "mem.dead"(ptr V [, i64 info]) on llvm.mem.fact: no further use of the
/// SSA value V in this frame (copies of V in memory are not covered). Info as
/// for "mem.free". Droppable (losing it only loses a clear).
inline constexpr StringRef TagDead = "mem.dead";
/// [LLM-generated] M7.1b: "mem.loan_into"(ptr owner_ptr_field, ptr loan_val,
/// i64 id) on llvm.mem.fact. The loan was stored into a heap container whose
/// buffer pointer lives in this frame slot. The id matches !mem.last_use.
/// Generic passes keep it. Promotion of the owner alloca rewrites it to
/// "mem.loan_into.val"(ptr buf_cap, ptr loan_val, i64 id), the buffer
/// capability in SSA at the fact. If that value cannot be recovered the tag
/// becomes "mem.loan_into.promoted" and the late pass counts a skip.
inline constexpr StringRef TagLoanInto = "mem.loan_into";
inline constexpr StringRef TagLoanIntoVal = "mem.loan_into.val";
inline constexpr StringRef TagLoanIntoPromoted = "mem.loan_into.promoted";
/// [LLM-generated] M7.1d B2a: "mem.store_into"(ptr dest, ptr cap) on
/// llvm.mem.fact. rustc named a local destination that received a copy of
/// cap. The late CHERI pass may null dest at the source mem.free if dest
/// still holds cap. Not droppable: losing it loses the clear. Generic
/// passes must preserve dest and cap SSA. No remapping in this slice.
inline constexpr StringRef TagStoreInto = "mem.store_into";
/// [LLM-generated] M7.1d B2c: "mem.store_into_slot"(ptr base, i64 off, ptr cap)
/// on llvm.mem.fact. rustc named an indexed / GEP destination as a ready base
/// plus a byte offset (constant or SSA). The late pass rematerialises
/// GEP(i8, base, off) at the source mem.free if both are ready. The dest GEP
/// is not a fact operand, so mid-end need not keep it alive.
inline constexpr StringRef TagStoreIntoSlot = "mem.store_into_slot";
/// [LLM-generated] M7.1d B3a: ownership of cap arguments of an extern "C"
/// call. Borrow means the callee must not stash a usable copy; the late CHERI
/// pass may drop Global on that argument. Retain is an ownership hand-off; do
/// not narrow. Generic mid-end must preserve these string attributes. Not
/// droppable in the sense that losing borrow loses the narrow; losing retain
/// is fail-safe (no narrow).
/// RC-63 (temporal ABI t0.2, 3.1): spelled "mem.own"="k=borrow,..." /
/// "mem.own"="k=retain,..." (OwnAttr below). The pre-RC-63 spellings
/// "mem.ffi_borrow" / "mem.ffi_retain" are read for one release (counted).
inline constexpr StringRef LegacyFfiBorrowAttr = "mem.ffi_borrow";
inline constexpr StringRef LegacyFfiRetainAttr = "mem.ffi_retain";
/// [LLM-generated] M7.2a-w1: "mem.wipe_cap_words"(ptr base, i64 len) on
/// llvm.mem.fact. rustc named a cap-containing heap block being returned
/// to the allocator (Layout / capacity bytes). The late CHERI pass stores
/// a null capability in every 16-byte slot wholly in [base, base+len)
/// through an outlined non-volatile helper. Not droppable: losing it
/// loses the wipe. Generic passes must preserve base and len SSA.
inline constexpr StringRef TagWipeCapWords = "mem.wipe_cap_words";
/// [LLM-generated] M7.2n: "mem.escape_unknown"(ptr cap) on llvm.mem.fact. rustc
/// saw cap leave to a place it cannot name (a byte copy of unknown length, a
/// raw-pointer argument of an indirect call). The late CHERI pass lowers it to
/// a runtime note so the heap block holding cap is never reused. Not droppable:
/// losing it loses the note. If a generic pass drops the operand, the tag
/// becomes "mem.escape_unknown.lost" (operand poison) and the late pass falls
/// back to the global no-reuse note.
/// [LLM-generated] M7.2o: an optional second operand names the 16-byte slot
/// the pointer was copied into ("mem.escape_unknown"(ptr cap, ptr slot), from an
/// unknown-length byte copy). With -cheri-invalidate-noreuse-slots the late pass
/// lowers that form to cheri_note_escape_slot(cap, slot): the runtime nulls the
/// slot at the epoch and may still reuse the block. A lost slot keeps the
/// block note; a lost cap keeps the global note.
inline constexpr StringRef TagEscapeUnknown = "mem.escape_unknown";
inline constexpr StringRef TagEscapeUnknownLost = "mem.escape_unknown.lost";
/// [LLM-generated] M7.2f: "mem.spec_frees"="frees"|"relocates"|"drop" function
/// attribute. rustc puts it on functions whose library spec frees or relocates a
/// heap block (and on drop glue that reaches one). Generic LLVM keeps it like any
/// string attribute; the late CHERI machine pass reads it at direct calls.
inline constexpr StringRef SpecFreesAttr = "mem.spec_frees";
/// [LLM-generated] ABI v0.3 2.1 / 2.14 (allocator families). A pointer parameter
/// (or return) that carries an owned block of an allocator family: a Rust Box
/// of the global allocator, or a C type declared as one (mem_contract.h box).
/// Ownership moves with the value and the callee may free it.
/// RC-63 (temporal ABI t0.2, 3.1): spelled
/// "mem.own"="k=consume,fam=<family>,..." on a parameter and
/// "mem.own"="k=own,fam=<family>,..." on a return (rustc: "__rust_alloc").
/// Read for one release (counted): the v0.3 parameter / return spelling
/// "alloc-family"="<family>" (AllocFamilyAttr; as a function attribute it is
/// LLVM's standard family key and is not legacy) and the pre-ABI
/// "mem.box_family" (LegacyBoxFamilyAttr).
inline constexpr StringRef AllocFamilyAttr = "alloc-family";
inline constexpr StringRef LegacyBoxFamilyAttr = "mem.box_family";
/// [LLM-generated] ABI v0.3 2.8 / 2.14. Root-set linker section: every global
/// in it is one { ptr addrspace(200) address, i64 length } descriptor of a
/// static range that may hold capabilities and is writable by foreign code.
/// A C-identifier name, so the linker defines __start_cheri_roots /
/// __stop_cheri_roots for the runtime epoch walk; the late pass reads the
/// descriptors of its own module at mem.free. Replaces the legacy
/// @__cheri_croot / @__cheri_croot_slots table (still read for one release).
inline constexpr StringRef RootsSection = "cheri_roots";
/// [LLM-generated] ABI v0.3 2.10. Module flags a producer sets so a link of
/// Rust and C modules (LTO, old bitcode) knows what each side promised.
///  - cheri.memsafety.abi: i32 ABI version (0 = draft v0.3); merge Min.
///  - cheri.memsafety.profile: i32, MemSafetyProfileF (facts) or
///    MemSafetyProfileR (facts plus the revocation sweep); merge Min, so a
///    linked program is only as strong as its weakest module.
///  - cheri.memsafety.facts: tuple of fact-family names the module may
///    contain (MemSafetyFact* below); merge AppendUnique, i.e. the union.
///    (The spec text says "bitmask"; a bitmask has no union merge in LLVM.)
/// A module without the flags carries no promise (the floor applies).
inline constexpr StringRef ModFlagMemSafetyAbi = "cheri.memsafety.abi";
inline constexpr StringRef ModFlagMemSafetyProfile = "cheri.memsafety.profile";
inline constexpr StringRef ModFlagMemSafetyFacts = "cheri.memsafety.facts";
inline constexpr unsigned MemSafetyAbiVersion = 0;
inline constexpr unsigned MemSafetyProfileF = 1;
inline constexpr unsigned MemSafetyProfileR = 2;
inline constexpr StringRef MemSafetyFactFree = "free";             // 2.1
inline constexpr StringRef MemSafetyFactMove = "move";             // 2.2
inline constexpr StringRef MemSafetyFactStoreInto = "store_into";  // 2.2
inline constexpr StringRef MemSafetyFactOwning = "owning";         // 2.2
inline constexpr StringRef MemSafetyFactLoan = "loan";             // 2.3
inline constexpr StringRef MemSafetyFactFfi = "ffi";               // 2.3
inline constexpr StringRef MemSafetyFactBounds = "bounds";         // 2.6
inline constexpr StringRef MemSafetyFactWipe = "wipe";             // 2.7
inline constexpr StringRef MemSafetyFactRoots = "roots";           // 2.8
inline constexpr StringRef MemSafetyFactEscape = "escape";         // 2.9
/// True if parameter \p ArgNo in \p AL carries an owned block of an allocator
/// family: a "mem.own" with a family ("fam="), or a legacy spelling above.
LLVM_ABI bool hasOwnedFamilyParam(const AttributeList &AL, unsigned ArgNo);
/// Number of legacy "mem.box_family" hits since the process started (for the
/// deprecation line of -cheri-invalidate-stats-out).
LLVM_ABI unsigned legacyBoxFamilyReads();
/// Number of legacy dealloc-name hits in isDeallocCall (c_free and the
/// unmangled Rust allocator shim names) since the process started.
LLVM_ABI unsigned legacyDeallocNameReads();

//===--- [LLM-generated] RC-63: "mem.span" / "mem.own" signature facts ---===//
// Spatial ABI s0.3 decision 1 and temporal ABI t0.2 milestone item (a): one
// spelling per fact family, with status and origin. A rename: every reader
// treats a fact exactly as it treated the old spelling; nothing decides on
// the status yet.
//
//   "mem.span"="n=<extent>,esz=<N>[,acc=r|w|rw][,nn|,ornull][,al=<N>],
//               st=proved|assumed[,org=<origin>]"
//     extent: a<ARG> count in IR argument ARG, b<ARG> bytes, e<ARG> end
//     pointer, c<N> constant count, z NUL-terminated.
//   "mem.own"="k=borrow|consume|retain|own|borrowed[,mut][,from=a<ARG>]
//              [,fam=<family>][,uniq][,once],st=proved|assumed[,org=<origin>]"
//   origin: type|alloc|infer|src|spec|caller.
//   RC-84 (unified u0.1 2.1): "sum", a fact imported from another module's
//   contract record.
//   RC-82 (unified u0.2 6.3): "mem.span" may carry the init requirement
//   ",init=all" or ",init=<lo>:<hi>[+<lo>:<hi>...]"; the initializes effect
//   is "mem.inits" (see InitsFact).
//
// Old spellings, read for one release, counted (legacyReads) and, under
// -mem-annot-warn-legacy, warned about once each:
//   "mem.range"="<k>:<esz>"   -> "mem.span"="n=a<k>,esz=<esz>,..."
//   "mem.cstr"                -> "mem.span"="n=z,esz=1,...,st=assumed"
//   "mem.claim"="<N>"         -> "mem.span"="n=c<N>,esz=1,st=assumed"
//   "mem.untrusted" + dereferenceable(N)
//                             -> "mem.span"="n=c<N>,esz=1,st=assumed"
//   annotate("mem.contract.<kind>") (mem_contract.h)
//                             -> annotate("mem.span.<kind>")
//                                / annotate("mem.own.<kind>")
//   "mem.ffi_borrow" / "mem.ffi_retain"
//                             -> "mem.own"="k=borrow|retain,..."
//   "mem.box_family"=F, parameter "alloc-family"=F
//                             -> "mem.own"="k=consume,fam=F,..."
inline constexpr StringRef SpanAttr = "mem.span";
inline constexpr StringRef FieldsAttr = "mem.fields";
inline constexpr StringRef OwnAttr = "mem.own";
/// [LLM-generated] RC-64: a call-site argument carrying a source SAFETY claim
/// ("<claim> of <callee> at <file>:<line>:<col>"), and, once the claim is
/// proved from the caller's proved facts, the fact source that proved it.
inline constexpr StringRef ClaimSrcAttr = "mem.claim.src";
inline constexpr StringRef ClaimProofAttr = "mem.claim.proof";
inline constexpr StringRef LegacyRangeAttr = "mem.range";
inline constexpr StringRef LegacyCStrAttr = "mem.cstr";
inline constexpr StringRef LegacyClaimAttr = TagClaim;
inline constexpr StringRef LegacyUntrustedAttr = "mem.untrusted";
/// C source annotations (mem_contract.h, lowered by mem-contract-c).
inline constexpr StringRef SpanAnnotPrefix = "mem.span.";
inline constexpr StringRef OwnAnnotPrefix = "mem.own.";
inline constexpr StringRef LegacyContractAnnotPrefix = "mem.contract.";
/// [LLM-generated] RC-63: !mem.status !{i64 info} next to !mem.last_use /
/// !mem.loan on a carrier: the FactInfo of those loan facts. Absent: the
/// pre-RC-63 form (read with its old meaning).
inline constexpr StringRef StatusMD = "mem.status";
/// [LLM-generated] RC-71 (unified u0.2 3.1 P5): !mem.valid !{} on a load whose
/// !range is a trusted producer's language guarantee (rustc: an enum tag, bool
/// or char load). A bare !range (clang _Bool) is a front-end assertion and is
/// never a premise for a proved fact.
inline constexpr StringRef ValidMD = "mem.valid";

/// Status of a fact. Assumed is 0 so that an info word without status bits
/// (RC-58 "mem.span" bundles) stays a hint, the fail-safe reading.
enum FactStatus : unsigned { FS_Assumed = 0, FS_Proved = 1 };
/// Origin of a fact (info bits 10..12). The first four values are the
/// CheckOrigin values of an inferred check's pair.
enum FactOrigin : unsigned {
  FO_None = 0,
  FO_Infer = 1, ///< proved by the inference pass in this module ("infer")
  FO_Alloc = 2, ///< an allocation's own extent ("alloc")
  FO_Spec = 3,  ///< a library spec / class invariant ("spec")
  FO_Type = 4,  ///< a language type, e.g. a Rust reference or Box ("type")
  FO_Src = 5,   ///< a source annotation or SAFETY claim ("src")
  FO_Caller = 6, ///< proved at every call site ("caller")
  /// [LLM-generated] RC-84 (unified u0.1 2.1, 4.2): imported from another
  /// module's contract record by the link check ("sum"). Not encodable in
  /// the 3-bit origin field of an info word (values 0..6); used by the
  /// string facts only.
  FO_Sum = 7
};
/// Info word of a fact bundle ("mem.free", "mem.move", "mem.span") and of
/// !mem.status. Shared layout (spatial s0.3 2.3, temporal t0.2 3.3).
enum FactInfoBits : uint64_t {
  FI_OriginShift = 10,
  FI_OriginMask = uint64_t(7) << 10,
  FI_StatusShift = 24,
  FI_StatusMask = uint64_t(3) << 24,
  FI_Once = uint64_t(1) << 26,
  FI_Uniq = uint64_t(1) << 27,
};
inline uint64_t factInfo(FactStatus St, FactOrigin Org) {
  return (uint64_t(St) << FI_StatusShift) | (uint64_t(Org) << FI_OriginShift);
}
inline FactStatus factStatus(uint64_t Info) {
  return ((Info & FI_StatusMask) >> FI_StatusShift) == FS_Proved ? FS_Proved
                                                                 : FS_Assumed;
}
inline FactOrigin factOrigin(uint64_t Info) {
  return FactOrigin((Info & FI_OriginMask) >> FI_OriginShift);
}
LLVM_ABI StringRef factOriginName(FactOrigin O);
LLVM_ABI std::optional<FactOrigin> parseFactOrigin(StringRef S);

/// [LLM-generated] RC-82 (unified u0.2 6.3): one end of an init byte range:
/// a constant byte offset, or "a<ARG>*<ESZ>" (IR argument ARG times the
/// element size ESZ).
struct InitBound {
  bool Symbolic = false;
  uint64_t Value = 0;   ///< constant offset, or ARG when Symbolic
  uint64_t ElemSize = 0; ///< ESZ when Symbolic
  bool operator==(const InitBound &O) const {
    return Symbolic == O.Symbolic && Value == O.Value &&
           ElemSize == O.ElemSize;
  }
};
/// One init byte range "lo:hi" (half-open).
struct InitRange {
  InitBound Lo, Hi;
  bool operator==(const InitRange &O) const {
    return Lo == O.Lo && Hi == O.Hi;
  }
};

/// A parsed "mem.span" value.
struct SpanFact {
  enum ExtentKind : uint8_t { EK_Arg, EK_Bytes, EK_End, EK_Const, EK_CStr };
  ExtentKind Extent = EK_Const;
  uint64_t N = 0;        ///< argument index (a/b/e) or constant count (c)
  uint64_t ElemSize = 1; ///< esz
  unsigned Access = 1;   ///< 1 r, 2 w, 3 rw
  bool NonNull = false, OrNull = false;
  uint64_t Align = 0; ///< 0: not given
  FactStatus Status = FS_Assumed;
  FactOrigin Origin = FO_None;
  /// The fact was read from an old spelling.
  bool Legacy = false;
  /// [LLM-generated] RC-82 (unified u0.2 6.3): the init requirement
  /// ",init=all" (the whole span is initialized) or
  /// ",init=<lo>:<hi>[+<lo>:<hi>...]" (those byte ranges are). Init=None:
  /// no init= key.
  enum InitKind : uint8_t { IK_None, IK_All, IK_Ranges };
  InitKind Init = IK_None;
  std::vector<InitRange> InitRanges; ///< IK_Ranges only
};
/// Parse a "mem.span" value; std::nullopt if malformed.
LLVM_ABI std::optional<SpanFact> parseSpan(StringRef V);
LLVM_ABI std::string printSpan(const SpanFact &S);
/// The span of one parameter or return attribute set: "mem.span", else the
/// legacy "mem.range" / "mem.cstr" / "mem.claim" / "mem.untrusted" (counted).
LLVM_ABI std::optional<SpanFact> getSpan(const AttributeSet &A);

// [LLM-generated] Bounds-expression annotations (unified ABI draft, general
// ghost bounds expression). A "mem.span" value may hold several relations
// separated by ';'. Each relation is one of:
//   old spellings n=aK / b=aK / n=eK / n=cN / n=z (special cases),
//   len=EXPR[,unit=b|n]   p has EXPR bytes or elements
//   rng=PEXPR            [p, PEXPR) is one range
//   in=PEXPR..PEXPR[:incl]  p lies in [A, B] (end allowed with :incl)
// plus ",whole" ((end - p) a whole number of elements), esz, acc, st, org.
// EXPR terms: aK, r, cN, fK.OFF, (PJ-PI), sums and differences, *constant.
struct SpanExpr {
  enum Op : uint8_t { E_Arg, E_Ret, E_Const, E_Field, E_PDiff, E_Add, E_Sub, E_Mul };
  Op O = E_Const;
  uint64_t K = 0;    ///< argument index, constant, or field argument
  uint64_t Off = 0;  ///< field offset
  std::vector<SpanExpr> Kids;
  bool operator==(const SpanExpr &X) const {
    return O == X.O && K == X.K && Off == X.Off && Kids == X.Kids;
  }
};
struct SpanPtrExpr {
  enum Kind : uint8_t { P_Arg, P_Ret, P_Self, P_Field, P_Add };
  Kind K = P_Self;
  uint64_t A = 0, Off = 0;
  std::optional<SpanExpr> Plus; ///< byte offset added
};
struct SpanRel {
  enum Form : uint8_t { RF_Len, RF_Range, RF_In, RF_CStr };
  Form F = RF_Len;
  bool Bytes = false;    ///< len: EXPR counts bytes
  bool Incl = false;     ///< in: end allowed
  bool Whole = false;    ///< (end - p) a whole number of elements
  bool OldSpelling = false; ///< written with n=/b=
  SpanExpr Len;
  SpanPtrExpr End, Lo, Hi;
  uint64_t ElemSize = 1;
  unsigned Access = 1;
  bool NonNull = false, OrNull = false;
  uint64_t Align = 0;
  SpanFact::InitKind Init = SpanFact::IK_None;
  std::vector<InitRange> InitRanges;
  FactStatus Status = FS_Assumed;
  FactOrigin Origin = FO_None;
};
/// Parse a "mem.span" value with old or new spellings, one or several
/// relations; std::nullopt if malformed.
LLVM_ABI std::optional<std::vector<SpanRel>> parseSpanRels(StringRef V);
/// Print relations in the new spelling (old spellings are printed by printSpan).
LLVM_ABI std::string printSpanRels(ArrayRef<SpanRel> R);
LLVM_ABI std::string printSpanExpr(const SpanExpr &E);
LLVM_ABI std::string printSpanPtrExpr(const SpanPtrExpr &P);

/// A parsed "mem.own" value.
struct OwnFact {
  enum Kind : uint8_t { K_Borrow, K_Consume, K_Retain, K_Own, K_Borrowed };
  Kind K = K_Borrow;
  std::optional<unsigned> FromArg;
  std::string Family; ///< empty: no "fam="
  bool Uniq = false, Once = false;
  /// [LLM-generated] RC-67 (temporal t0.3 3.1): ",mut" on k=borrow, the
  /// exclusive borrow (Rust &mut T).
  bool Mut = false;
  /// [LLM-generated] RC-67 (temporal t0.4 3.4, 3.5): the place of an output
  /// entry: "at=out@OFF" (the slot behind this pointer parameter at byte
  /// offset OFF, as it is when the call returns; AtOut) or "at=@OFF" (the
  /// field of a direct aggregate return at byte offset OFF). No At: the
  /// entry describes the carrier itself (t0.3).
  std::optional<uint64_t> At;
  bool AtOut = false;
  /// ",inout": the slot's entry value is moved in (t0.4 3.4).
  bool InOut = false;
  /// ",when=COND": the entry holds only when the integer at the place
  /// compares as stated (t0.4 3.4; i128 from 3.5).
  struct Cond {
    enum Where : uint8_t { W_Ret, W_RetAt, W_OutAt } W = W_Ret;
    uint64_t Off = 0;
    unsigned Bits = 32;
    bool Eq = true;
    int64_t Val = 0;
    bool operator==(const Cond &O) const {
      return W == O.W && Off == O.Off && Bits == O.Bits && Eq == O.Eq &&
             Val == O.Val;
    }
  };
  std::optional<Cond> When;
  FactStatus Status = FS_Assumed;
  FactOrigin Origin = FO_None;
  bool Legacy = false;
};
/// The carrier's own entry (the first entry without "at="); std::nullopt if
/// malformed or if the value has only output entries (t0.4).
LLVM_ABI std::optional<OwnFact> parseOwn(StringRef V);
LLVM_ABI std::string printOwn(const OwnFact &O);
/// [LLM-generated] RC-67 (t0.4): every ";"-separated entry; false if any is
/// malformed (an "at=" entry with a kind other than own / borrowed, "inout"
/// without "at=out@", "when=" without "at=", or two carrier entries).
LLVM_ABI bool parseOwnEntries(StringRef V, SmallVectorImpl<OwnFact> &Out);
LLVM_ABI std::string printOwnEntries(ArrayRef<OwnFact> Es);
/// The ownership fact of one parameter or return attribute set: "mem.own",
/// else the legacy "mem.ffi_borrow" / "mem.ffi_retain" / "mem.box_family" /
/// "alloc-family" (counted).
LLVM_ABI std::optional<OwnFact> getOwn(const AttributeSet &A);

/// [LLM-generated] RC-82 (unified u0.2 6.3): the initializes effect on a
/// pointer parameter, a return or an out-slot:
///   "mem.inits"="r=<lo>:<hi>[+<lo>:<hi>...][,at=out@OFF][,when=<guard>],
///                st=proved|assumed[,org=<origin>][,via=<premise>]"
/// lo/hi: a constant byte offset or a<ARG>*<ESZ>. at=out@OFF and when= have
/// the "mem.own" meaning and grammar (t0.4 3.4).
inline constexpr StringRef InitsAttr = "mem.inits";
struct InitsFact {
  std::vector<InitRange> Ranges;
  /// ",at=out@OFF": the object whose pointer the callee stores into the
  /// slot at byte offset OFF behind this pointer parameter.
  std::optional<uint64_t> AtOut;
  std::optional<OwnFact::Cond> When;
  /// ",when=arg<K>!=0" (alone or combined as ",when=<ret-cond>&arg<K>!=0"):
  /// the guarantee holds only when pointer argument K is non-null.
  std::optional<unsigned> WhenNonNullArg;
  FactStatus Status = FS_Assumed;
  FactOrigin Origin = FO_None;
  std::string Via; ///< empty: no "via="
};
/// Parse a "mem.inits" value; std::nullopt if malformed.
LLVM_ABI std::optional<InitsFact> parseInits(StringRef V);
LLVM_ABI std::string printInits(const InitsFact &I);
/// The "mem.inits" fact of one parameter or return attribute set;
/// std::nullopt if absent or malformed.
LLVM_ABI std::optional<InitsFact> getInits(const AttributeSet &A);

/// Old spellings still read (one release). Counts are reads since the
/// process started (atomic: rustc runs codegen units on several threads).
enum LegacySpelling : unsigned {
  LS_BoxFamily,        ///< "mem.box_family"
  LS_DeallocName,      ///< c_free / __rust_dealloc / __rdl_dealloc /
                       ///< __rg_dealloc
  LS_Range,            ///< "mem.range"
  LS_CStr,             ///< "mem.cstr"
  LS_ClaimAttr,        ///< "mem.claim"="N" attribute
  LS_Untrusted,        ///< "mem.untrusted"
  LS_ContractAnnot,    ///< annotate("mem.contract.<kind>")
  LS_FfiBorrow,        ///< "mem.ffi_borrow"
  LS_FfiRetain,        ///< "mem.ffi_retain"
  LS_AllocFamilyParam, ///< "alloc-family" on a parameter or return
  LS_NumSpellings
};
LLVM_ABI StringRef legacySpellingName(LegacySpelling L);
LLVM_ABI unsigned legacyReads(LegacySpelling L);
/// Count one read of \p L; under -mem-annot-warn-legacy, the first read of
/// each spelling in the process prints one warning to stderr.
LLVM_ABI void noteLegacyRead(LegacySpelling L);
/// Info word of a "mem.free" / "mem.move" bundle (the operand after the
/// pointer), if present.
LLVM_ABI std::optional<uint64_t> bundleFactInfo(const CallBase &CB,
                                                StringRef Tag);
/// [LLM-generated] M7.2g: callee store marks, parameter string attributes. rustc
/// puts "mem.stores_into"="<key>:<off>[:*<d>];..." on a pointer parameter the body
/// stores (or, with ":*d", the pointer it reads at byte offset d through that
/// parameter) into the slot at byte offset off from the parameter marked
/// "mem.stores_into_dst"="<key>;...". The key only pairs the two. Generic LLVM keeps
/// them like any string attribute (a removed parameter loses its own mark); the
/// late CHERI pass turns a mark at a direct call into a caller-side
/// "mem.store_into_slot" fact.
inline constexpr StringRef StoresIntoAttr = "mem.stores_into";
inline constexpr StringRef StoresIntoDstAttr = "mem.stores_into_dst";
inline constexpr StringRef TagDropped = "mem.dropped";
inline constexpr StringRef TagCheck = "mem.check";
/// [LLM-generated] RC-58: llvm.mem.fact ["mem.span"(ptr B, E, i64 esz, i64
/// info, i64 seq[, ptr X, ptr S])]: a spec fact for the CHERI lowering
/// (CheriSpecLowering): (B, E) a pair of whole esz elements (E an end
/// pointer, or an element count) the recognizer used from a spec annotation,
/// to check at run time before the next instruction. See
/// CheriSpecLowering.cpp for info and seq. RC-63: the same name is the
/// signature attribute SpanAttr; an info word without status bits is an
/// assumed fact (FactInfoBits).
inline constexpr StringRef TagSpan = "mem.span";
inline constexpr StringRef GuardMD = "mem.guard";
/// !mem.last_use !{i64 loan, ...} on a carrier, and the "mem.last_use"(i64, ...)
/// bundle on llvm.mem.fact when the program point has no carrier (R15 anchor).
inline constexpr StringRef LastUseMD = "mem.last_use";
/// "mem.last_use.ext"(i64 orig, i64 disambiguator, ...): anchor form of an
/// extended loan copy. Pairs are one loan, not two packed ids (R16).
inline constexpr StringRef LastUseExt = "mem.last_use.ext";
/// [LLM-generated] M5r R5 (D35): rustc slot fact on a store: the stored value
/// is the reference of borrowck loan(s) !{i64 L, ...} (Track B loan-end).
inline constexpr StringRef LoanMD = "mem.loan";
/// [LLM-generated] M7.3: `!mem.owning !{}` on an alloca: rustc's type says the
/// slot can only hold owning heap pointers, pointers to statics or function
/// pointers (never a capability to a frame object).
inline constexpr StringRef OwningMD = "mem.owning";
/// R5: the LLVM inliner re-keys a cloned body's loan ids in bits 42..62; the
/// low bits keep the original id (census key). R16: if every non-zero high
/// value is already used for that census key, the copy is an extended operand
/// !{!"mem.loan.ext", i64 orig, i64 disambiguator}. A bare !{i64, i64} stays
/// two packed loans. If no packed key and no disambiguator is free, the
/// inliner stops compilation instead of reusing an id.
inline constexpr uint64_t LoanKeyMask = (uint64_t(1) << 42) - 1;
inline constexpr unsigned LoanHighBits = 21;
/// First operand of an extended loan-copy metadata node.
inline constexpr StringRef LoanExtTag = "mem.loan.ext";

/// One loan copy. Packed ids use \c Packed (high bits non-zero once rekeyed).
/// Extended ids use \c Orig and a non-zero \c Disambig; \c Packed is then 0.
struct LoanRef {
  uint64_t Orig = 0;
  uint64_t Packed = 0;
  uint64_t Disambig = 0;
  bool extended() const { return Disambig != 0; }
  bool sameCopy(const LoanRef &O) const {
    if (extended() || O.extended())
      return extended() && O.extended() && Orig == O.Orig && Disambig == O.Disambig;
    return Packed != 0 && Packed == O.Packed;
  }
};

/// Next copy of a loan. \p Orig is the census key, \p OldHigh the previous
/// copy field (0 for a rustc id). \p HighBits is 1..21 (21 in production).
/// \p PackedTaken / \p DisambigTaken are ids already live in the caller or
/// assigned earlier in this remap. \p DisambigLimit is the largest
/// disambiguator that may be used; 0 means the full 64-bit space. Does not
/// return. Stops compilation if every allowed id is taken.
LLVM_ABI LoanRef allocateLoanCopy(uint64_t Orig, uint64_t OldHigh, uint64_t Salt,
                                  function_ref<bool(uint64_t)> PackedTaken,
                                  function_ref<bool(uint64_t)> DisambigTaken,
                                  unsigned HighBits = LoanHighBits,
                                  uint64_t DisambigLimit = 0);
/// Operands of !mem.loan / !mem.last_use: a packed i64, or
/// !{!"mem.loan.ext", i64 orig, i64 disambiguator}. A !{i64, i64} node is not
/// an operand of this form.
LLVM_ABI void appendLoanRefs(const MDNode *N, SmallVectorImpl<LoanRef> &Out);
/// One operand. False if \p M is not a loan id (the caller keeps it).
LLVM_ABI bool decodeLoanRef(const Metadata *M, LoanRef &R);
/// "mem.last_use" and "mem.last_use.ext" bundles on \p CB.
LLVM_ABI void appendBundleLoanRefs(const CallBase &CB, SmallVectorImpl<LoanRef> &Out);
/// One metadata operand for \p R.
LLVM_ABI Metadata *encodeLoanRef(LLVMContext &Ctx, const LoanRef &R);
/// Insert fact calls before \p InsertBefore for every id in \p LU.
LLVM_ABI void insertLastUseAnchors(Instruction &InsertBefore, const MDNode *LU);
inline constexpr StringRef IdMD = "mem.annot.id";
/// Set on a claim just before InstCombine folds it as object-exact (R1), so
/// the census can classify the RAUW as explained.
inline constexpr StringRef ObjectExactMD = "mem.claim.object_exact";

// mem.claim flags (bit layout, informational for R0).
enum ClaimKind : uint64_t {
  CK_Ref = 0, CK_Slice, CK_Str, CK_Box, CK_CStr, CK_RawRef, CK_Transmute,
  CK_MemOp, CK_Ret, CK_Param
};
enum ClaimFlags : uint64_t {
  CF_KindMask = 0xff,
  CF_Untrusted = 1u << 8,
  CF_Nullable = 1u << 9,
  /// R1: the claimed pointer comes from a rustc-verified producer (inlined
  /// Vec/Box Global scope); the late pass may discharge the claim.
  CF_Verified = 1u << 10,
  /// [LLM-generated] RC-64: an unproven SAFETY claim the late pass enforces by a
  /// bounds check against the capability (tag, offset, length; trap on
  /// failure) without changing the pointer's provenance or bounds. A zero-byte
  /// claim always passes.
  CF_CheckOnly = 1u << 11,
  /// [LLM-generated] Init ABI i0.1 3.1: the claimed bytes are claimed to hold an
  /// initialised value of the claimed type (MaybeUninit::assume_init_read /
  /// ptr::read, the [MaybeUninit<T>; N] to &[T; N] cast, drop glue,
  /// Box<MaybeUninit<T>>::assume_init). Only with CF_Untrusted. With
  /// -cheri-init-claim-check, CheriSpecLowering tag-checks every claim-derived
  /// load of a non-null capability (!nonnull) and traps on an untagged one;
  /// CF_Verified never removes the check.
  CF_Init = 1u << 12,
};
enum CheckKind : uint64_t {
  CHK_Index = 0, CHK_RangeStart, CHK_RangeEnd, CHK_RangeOrder, CHK_CopyLen,
  CHK_RawChecked
};
enum CheckFlags : uint64_t {
  CHKF_KindMask = 0xff,
  /// R1: the guarded operation is a borrow (&a[i]), not an access; the check
  /// cannot be replaced by the hardware fault at the access.
  CHKF_Borrow = 1u << 8,
  /// [LLM-generated] C bounds recognizer v1 (cheri-infer-bounds-checks): the
  /// check is a C program's own compare that the late IR recognizer matched
  /// (index, access off the base, limit bound to the base, access only on the
  /// in-range path), not a front-end check. CheriBoundsLowering keeps it under
  /// every policy and never narrows its guards (v1 labels, never elides;
  /// round 3: only the off-by-default -cheri-infer-narrow trial narrows the
  /// proved accesses, keeping the compare). Its
  /// "mem.check" may sit on llvm.mem.fact in the failure block when the fail
  /// path has no call (return EINVAL, goto error, skip the access, a loop
  /// exit).
  CHKF_Inferred = 1u << 9,
  /// [LLM-generated] RC-58 (replaces RC-46's CHKF_PairSound): bits 10..11 of
  /// an inferred check, where its (base, limit) pair comes from. A fact, not
  /// a decision: CheriBoundsLowering decides what it may do with it
  /// (-cheri-infer-elide-paired: replace a trap-only check whose pair has an
  /// origin by a narrow of the base to the pair, the hardware enforcing it).
  ///  - CHKO_None: an assumption (pointer difference of two fields, loaded
  ///    pair, C type range, field pair, the used parameter convention, a
  ///    spec annotation used unchecked) or no pair;
  ///  - CHKO_Proved: proven in this module (a dereferenceable parameter, a
  ///    caller contract proven at every call, a length bounded by the
  ///    allocation), possibly resting on a spec annotation that is checked
  ///    (at run time or at every caller) or not used unchecked;
  ///  - CHKO_Alloc: the allocation's own extent (requested bytes, element
  ///    count, constant array);
  ///  - CHKO_Spec: a spec annotation checked at run time where it is read
  ///    (the spec "vec" pairs).
  CHKF_OriginShift = 10,
  CHKF_OriginMask = 0x3u << 10,
  /// [LLM-generated] Bits 16..19 of an inferred check: the pair strength
  /// (InferredStrength). Census only; no pass decides on it in v1.
  CHKF_StrengthShift = 16,
  CHKF_StrengthMask = 0xfull << 16,
};
/// [LLM-generated] RC-58: the origin of an inferred check's pair
/// (CHKF_OriginMask).
enum CheckOrigin : uint64_t { CHKO_None = 0, CHKO_Proved, CHKO_Alloc, CHKO_Spec };
inline uint64_t checkOrigin(uint64_t Kind) {
  return (Kind & CHKF_OriginMask) >> CHKF_OriginShift;
}
/// [LLM-generated] Strength of the (base, limit) pair of an inferred check.
enum InferredStrength : uint64_t {
  IS_None = 0,
  IS_AllocBytes, ///< limit == requested byte size (or bytes / esz) of the allocation
  IS_ElemCount,  ///< limit == element count n of a visible n * esz allocation
  IS_ConstN,     ///< alloca / global array of constant length
  IS_FieldPair,  ///< s->data / s->len stored together, visible in this function
  IS_UsedParam,  ///< (ptr p, int n) parameters: a used pair, not allocation-bounded
  IS_LenLeCap,   ///< limit <= the allocation's size: a used length
  /// [LLM-generated] Round 3: a constant limit on a field-like base (a
  /// constant non-zero offset from some pointer, e.g. tptr->weekday[i]). The
  /// guarded accesses are proved inside [base, base + limit * esz); that the
  /// field really has this length is the C type, not a visible allocation.
  IS_CheckRange,
  /// [LLM-generated] Round 4: limit = (End - Begin) / esz (or the byte
  /// difference when esz == 1) and the access is Begin[i] of that esz. The
  /// guarded accesses are proved inside [Begin, Begin + limit * esz) from the
  /// compare alone; End is paired with Begin either by derivation (End is
  /// Begin plus non-negative no-wrap steps) or as two fields of the same
  /// object (the container convention begin/end; not proved, and not needed
  /// for the fact itself).
  IS_PtrDiff,
  /// [LLM-generated] Round 4: a constant limit on a parameter at offset 0
  /// with dereferenceable(N), N >= limit * esz (std::array by reference).
  IS_DerefParam,
  /// [LLM-generated] Round 5: data pointer and size both loaded from one
  /// object (span, string_view, string with its SSO select). The guarded
  /// accesses are proved inside [data, data + size * esz) by the compare;
  /// that the size field describes the data is the class invariant (assumed,
  /// gated by -cheri-infer-bounds-loaded-pair).
  IS_LoadedPair,
  /// [LLM-generated] Round 6: the guarded accesses are proved inside
  /// [base, base + limit * esz) by the check, but the limit is not shown to
  /// be (or to fit) the object's extent: a bounds check of the index against
  /// some limit. Nothing assumed; no pairing claimed.
  IS_Unpaired,
};
/// [LLM-generated] Site ids of inferred checks (bit 62 set), so they cannot
/// collide with front-end sites.
inline constexpr uint64_t InferredSiteBase = uint64_t(1) << 62;
inline bool isInferredCheckKind(uint64_t Kind) { return Kind & CHKF_Inferred; }

/// Any "mem." bundle tag (fact tags and "mem.check").
/// The legacy M2 "mem.checked" bundle (on llvm.cheri.cap.bounds.set, read by
/// CheriSkipNarrow) is not part of the M5r vocabulary and keeps its local/m5
/// treatment as an ordinary bundle.
inline bool isMemTag(StringRef Tag) {
  return Tag.starts_with("mem.") && Tag != "mem.checked";
}
/// Fact tags that may be dropped (losing them is fail-safe).
inline bool isDroppableFactTag(StringRef Tag) {
  return Tag == TagAllocInbounds || Tag == TagInbounds || Tag == TagDropped;
}
LLVM_ABI bool isMemFact(const Instruction *I);
/// [LLM-generated] M7.1a: llvm.mem.fact ["mem.move"(ptr slot)].
LLVM_ABI bool isMemMoveFact(const Instruction *I);
/// [LLM-generated] M7.1b: llvm.mem.fact ["mem.loan_into"(ptr slot, ptr val, i64 id)].
LLVM_ABI bool isMemLoanIntoFact(const Instruction *I);
/// [LLM-generated] M7.1b: "mem.loan_into.val"(ptr buf_cap, ptr val, i64 id).
/// The owner slot was promoted; \c buf_cap is the buffer pointer itself.
LLVM_ABI bool isMemLoanIntoValFact(const Instruction *I);
/// [LLM-generated] M7.1d B2a: llvm.mem.fact ["mem.store_into"(ptr dest, ptr cap)].
LLVM_ABI bool isMemStoreIntoFact(const Instruction *I);
/// [LLM-generated] M7.1d B2c: llvm.mem.fact ["mem.store_into_slot"(ptr base, i64 off, ptr cap)].
LLVM_ABI bool isMemStoreIntoSlotFact(const Instruction *I);
/// [LLM-generated] M7.2a-w1: llvm.mem.fact ["mem.wipe_cap_words"(ptr, i64 len)].
LLVM_ABI bool isMemWipeCapWordsFact(const Instruction *I);
/// [LLM-generated] M7.2n: llvm.mem.fact ["mem.escape_unknown"(ptr)] or its
/// ".lost" form.
LLVM_ABI bool isMemEscapeUnknownFact(const Instruction *I);
/// Frame slot clobbered by a mem.move or mem.loan_into fact, otherwise null.
/// Header copies must not be reordered across that program point.
LLVM_ABI const Value *slotClobber(const Instruction *I);
/// The i64 loan id of a mem.loan_into fact, as a packed LoanRef.
LLVM_ABI void appendLoanIntoRefs(const CallBase &CB, SmallVectorImpl<LoanRef> &Out);
/// llvm.mem.claim call (value-returning claim, D11).
LLVM_ABI bool isMemClaim(const Value *V);
/// Deallocation call that may carry a "mem.free" bundle (ABI v0.3 2.1, 2.14):
/// the call site or the callee has allockind("free"). Names are kept only for
/// library functions whose contract is fixed and which carry no attribute
/// before inferattrs (-O0): libc free and the Itanium C++ operator delete
/// family. For one release the pre-ABI names c_free / __rust_dealloc /
/// __rdl_dealloc / __rg_dealloc are still read (legacy, counted).
LLVM_ABI bool isDeallocCall(const CallBase &CB);
/// [LLM-generated] ABI v0.3 2.14: libc free or an Itanium operator delete
/// (delete / delete[], sized, aligned, nothrow, __hot_cold_t forms).
LLVM_ABI bool isLibraryFreeName(StringRef Name);
/// [LLM-generated] Allocator family (LLVM's "alloc-family" names, ABI u0.2
/// 5.2) of a library allocation or deallocation function by name: "malloc"
/// (malloc, calloc, realloc, reallocf, aligned_alloc, posix_memalign, strdup,
/// strndup, free), "_Znwm" / "_ZnwmSt11align_val_t" (operator new, delete),
/// "_Znam" / "_ZnamSt11align_val_t" (array new, delete). The aligned forms are
/// separate families, as in LLVM's MemoryBuiltins. std::nullopt otherwise.
LLVM_ABI std::optional<StringRef> libraryAllocFamily(StringRef Name);
/// [LLM-generated] Allocator family of the function called by \p CB: an
/// "alloc-family" attribute (call site or callee), else libraryAllocFamily.
LLVM_ABI std::optional<StringRef> callAllocFamily(const CallBase &CB);
/// [LLM-generated] -cheri-free-facts (default off): give every deallocation
/// call (isDeallocCall) that has no "mem.free" bundle one on its freed
/// pointer, status assumed, origin spec (ABI u0.2 5.1). An assumed fact only
/// adds protection: the late stage clears copies of the freed pointer.
LLVM_ABI bool freeFactsEnabled();
/// Add those bundles in \p M now (whatever the option says). Returns the
/// number of calls given a bundle. realloc gets none (see MemAnnot.cpp).
LLVM_ABI unsigned addLibraryFreeFacts(Module &M);
/// [LLM-generated] Allocator family check (ABI u0.2 5.5). A pointer whose
/// family is known (an ownership entry with fam= on the call-site argument,
/// an allocation call, an own return or a consume parameter with fam=)
/// reaching a deallocation call or a consume,fam= parameter of another family
/// is a mismatch. -cheri-alloc-family-check=off|warn|trap (default off):
/// warn prints one line per mismatch; trap also plants llvm.trap just before
/// the call, so the dealloc traps when it is reached. NoFam counts ownership
/// entries (consume / retain / own, at call sites and on signatures) without
/// fam=. Returns the number of mismatches.
struct AllocFamilyCounts {
  unsigned Mismatch = 0, Trapped = 0, NoFamSite = 0, NoFamSig = 0, Checked = 0;
};
LLVM_ABI AllocFamilyCounts checkAllocFamilies(Module &M, bool Warn, bool Trap);
/// The -cheri-alloc-family-check mode: 0 off, 1 warn, 2 trap.
LLVM_ABI unsigned allocFamilyCheckMode();
/// R1: \p Claim (an llvm.mem.claim call) claims exactly a whole stack or
/// global object: its operand is the object's start (constant offset 0) and
/// the claimed size equals the object's known size. Such a claim carries no
/// information beyond the allocation itself, so it can be folded into its
/// operand without losing anything a late pass could use.
LLVM_ABI bool isClaimObjectExact(const CallBase &Claim, const DataLayout &DL);
/// R1: \p V is (a constant in-range offset into) a stack or global object, so
/// "mem.alloc_inbounds"(V) is implied by the allocation itself.
LLVM_ABI bool isTriviallyAllocInbounds(const Value *V, const DataLayout &DL);
/// True if this call carries a "mem.check" bundle.
LLVM_ABI bool hasMemCheck(const CallBase &CB);
/// True if every operand bundle on \p CB is a "mem." bundle.
LLVM_ABI bool onlyMemBundles(const CallBase &CB);
/// R4 (D28): instructions that may carry !mem.last_use (memory accesses and
/// calls other than annotation intrinsics).
LLVM_ABI bool isLastUseCarrier(const Instruction &I);
/// R4 (D28): add the loan ids of LU to To's !mem.last_use.
LLVM_ABI void mergeLastUse(Instruction &To, MDNode *LU);
/// [LLM-generated] M5r R6 (D44): put loan ids that ended at the start of BB on
/// the next carrier on BB's unique forward path (fail-safe: lost if none).
LLVM_ABI void forwardLastUse(BasicBlock &BB, MDNode *LU);
/// [LLM-generated] M5r R15: same walk, starting at \p Start (inclusive).
LLVM_ABI void forwardLastUseFrom(Instruction &Start, MDNode *LU);
/// [LLM-generated] M5r R15: \p I is about to move to an earlier program point.
/// Take !mem.last_use off it and forward those ids from the next instruction,
/// so the clear does not pass a slot reload that used to be before I.
/// If no later carrier exists, leave an llvm.mem.fact ["mem.last_use"] anchor
/// at the old point.
LLVM_ABI void detachLastUseBeforeEarlierMove(Instruction &I);
/// [LLM-generated] M5r R15: a widened load/store replaces \p Scalars. Put each
/// lane's last-use on \p Vec only when \p Vec is after that lane. A lane that
/// \p Vec does not follow keeps an anchor at the lane, so the widened op does
/// not clear earlier than that lane.
/// [LLM-generated] RC-64: set the !mem.status of \p To for loan facts with
/// status \p St (null: none) joining the ones \p To already carries: kept
/// when equal, else dropped (assumed). mergeLastUse calls it with the status
/// of the carrier being erased or detached when it is known.
LLVM_ABI void mergeLastUseStatus(Instruction &To, MDNode *St);
/// mergeLastUse for ids whose carrier had !mem.status \p St.
LLVM_ABI void mergeLastUse(Instruction &To, MDNode *LU, MDNode *St);
LLVM_ABI void preserveWidenedLastUse(Instruction &Vec, ArrayRef<Value *> Scalars);
/// [LLM-generated] M6.1 D96. The post-RA spill walk reports bound failures and
/// nulls it actually inserted. llc appends one line to
/// -cheri-invalidate-stats-out from the machine pass.
LLVM_ABI void noteSpillSearchAbort();
LLVM_ABI void noteSpillNull();
LLVM_ABI void noteCapRegSkippedLive();
/// [LLM-generated] M6.1 D99–D102. Scope clears the late pass dropped, by reason.
LLVM_ABI void noteCapRegSkippedNoEscape();
LLVM_ABI void noteCapRegSkippedCSR();
LLVM_ABI void noteCapRegSkippedSoonRedef();
LLVM_ABI void noteCapRegSkippedEdge();
LLVM_ABI void noteCapRegSkippedDup();
LLVM_ABI void flushSpillInvalidateStats();
/// [LLM-generated] M7.1c. Append one line to -cheri-invalidate-stats-out.
LLVM_ABI void appendInvalidateStatsLine(StringRef Line);
/// [LLM-generated] M7.1c. -cheri-free-zero-regs (default on). The inliner, the
/// free-site tail demotion, and the backend marker all read this one switch.
LLVM_ABI bool cheriFreeZeroRegsEnabled();
/// [LLM-generated] M7.1c-2c-narrow. -cheri-invalidate-dead-csr.
/// Off: no C1 clears. MayFree (default): a dead CSR or spill slot is cleared
/// only when it would still hold the capability across a mem.free or a call
/// that takes a moved owner. All: the previous C1 rule, any call or return.
enum class CheriDeadCapMode { Off, MayFree, All };
LLVM_ABI CheriDeadCapMode cheriDeadCapMode();
/// [LLM-generated] M7.2c fixes r2. True when -cheri-invalidate=none. The
/// round-1 gap-fix transforms are off then, so the none ablation stays
/// byte-identical to builds without them.
LLVM_ABI bool cheriInvalidateNone();

/// [LLM-generated] Module-level and value-level struct-field contract metadata.
///   !cheri.struct.fields = !{!S0, ...} where !Si = !{!"<StructKey>", !"<Items>"}
///   !mem.struct_fields !Si on a LoadInst/CallBase/PHINode/SelectInst/AllocaInst/Global
///   !mem.arg_struct_fields !{i32 argNo, !Si, ...} on a Function
inline constexpr StringRef StructFieldsNamedMD = "cheri.struct.fields";
inline constexpr StringRef StructFieldsInstMD = "mem.struct_fields";
inline constexpr StringRef ArgStructFieldsMD = "mem.arg_struct_fields";
/// [LLM-generated] Pre-InstCombine struct-type preservation metadata (zero !tbaa):
///   !mem.struct_type !{!"struct.<Name>"} on allocation CallBase/AllocaInst/Global
///   !mem.struct_field !{!"struct.<Name>", i64 <ByteOff>} on LoadInst/StoreInst
///   !mem.arg_struct_type !{i32 <ArgNo>, !"struct.<Name>", ...} on Function
inline constexpr StringRef StructTypeMD = "mem.struct_type";
inline constexpr StringRef StructFieldMD = "mem.struct_field";
inline constexpr StringRef ArgStructTypeMD = "mem.arg_struct_type";
///   !cheri.struct.sizes = !{!{!"struct.<Name>", i64 <FixedPrefix>, i64 <AllocSize>, i1 <HasFAM>}, ...}
///   !mem.arg_array_span !{i32 <ArgNo>, i64 <ArrayBytes>, ...} on Function
inline constexpr StringRef StructSizesNamedMD = "cheri.struct.sizes";
inline constexpr StringRef ArgArraySpanMD = "mem.arg_array_span";

/// [LLM-generated] Struct-field spatial contract item ("mem.fields").
///   FK_Const:    p=<PtrOff>,n=c<Val>,esz=<ElemSize>,acc=rw[,ornull],st=...,org=...
///   FK_LenField: p=<PtrOff>,n=@<Val>,esz=<ElemSize>,acc=rw[,ornull],st=...,org=...
///   FK_EndField: p=<PtrOff>,e=@<Val>,esz=<ElemSize>,acc=rw[,ornull],st=...,org=...
///   FK_TailLen:  tail=<HdrOff>,n=@<LenOff>,esz=<ElemSize>,acc=rw[,ornull],st=...,org=...
///   FK_TailEnd:  tail=<HdrOff>,e=@<EndOff>,esz=1,acc=rw[,ornull],st=...,org=...
struct FieldItem {
  enum Kind : uint8_t {
    FK_Const,
    FK_LenField,
    FK_EndField,
    FK_TailLen,
    FK_TailEnd
  };
  Kind K = FK_Const;
  uint64_t PtrOff = 0;
  uint64_t Val = 0;
  uint64_t ElemSize = 1;
  std::optional<uint64_t> ElemSizeOff; // runtime element-size field (esz=@<Off>)
  bool OrNull = true;
  FactStatus Status = FS_Proved;
  FactOrigin Origin = FO_Infer;

  bool operator==(const FieldItem &O) const {
    return K == O.K && PtrOff == O.PtrOff && Val == O.Val &&
           ElemSize == O.ElemSize && ElemSizeOff == O.ElemSizeOff &&
           OrNull == O.OrNull && Status == O.Status && Origin == O.Origin;
  }
};
LLVM_ABI bool parseFieldItems(StringRef S, SmallVectorImpl<FieldItem> &Out);
LLVM_ABI std::string printFieldItems(ArrayRef<FieldItem> Items);

} // namespace memannot
} // namespace llvm
#endif

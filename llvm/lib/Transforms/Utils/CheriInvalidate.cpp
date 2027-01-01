//===- CheriInvalidate.cpp - M5r R4 Track B prototype -------------------===//
// [LLM-generated] CHERI M5r R4 (Track B, RELAYER-DESIGN.md section 7).
//
// Precise invalidation of the capability copies a function keeps in its own
// frame, decided late from the events rustc and the generic passes carry:
//   * llvm.lifetime.end(A): null A's own capability slots; clear the tag of
//     any other live frame capability slot whose base lies inside A;
//   * "mem.free"(p) on a deallocation call: after the call, clear the tag of
//     any live frame capability slot whose base lies inside p's bounds.
//   * R5: !mem.last_use of loan L: after the carrier, null every frame slot
//     that only ever holds L's reference (all its capability stores carry
//     the rustc slot fact !mem.loan !{L}).
//   * M7.1a: llvm.mem.fact ["mem.move"(ptr Slot)] nulls that frame slot and
//     clears a capability register still holding the moved-from value. The
//     slot may have escaped. The free-log loop is not involved.
//   * M7.1b: llvm.mem.fact ["mem.loan_into"(ptr Slot, ptr Loan, i64 Id)] at a
//     last use of Id re-reads Slot and, when that buffer is still live,
//     nulls each 16-byte element exactly equal to Loan. The scan is a loop
//     in this function. A promoted slot keeps a "mem.loan_into.promoted"
//     marker and is counted, not scanned. Promotion that recovers the buffer
//     pointer rewrites the fact to "mem.loan_into.val"(ptr buf, ptr loan, i64 id)
//     and the scan uses that capability directly.
//   * M7.1d A: a mem.move of the owner slot no longer drops the scan when
//     the buffer is still live (clear/forget of a live Vec, or finish_grow).
//     The scan uses the still-named carrier, or the buffer capability, and
//     is off with -cheri-invalidate-loan-into-moved-live=false.
//   * M7.1d B1: a loan_into the pass would skip as skipped_freed (or
//     skipped_val_freed) instead scans the still-live buffer through the
//     ready dealloc capability immediately before mem.free, when the loan
//     is a capability. Off with -cheri-invalidate-loan-into-freed-wipe=false.
//   * M7.2a-w1: llvm.mem.fact ["mem.wipe_cap_words"(ptr, i64 len)] is
//     lowered here to a call to an outlined non-volatile helper that
//     stores a null capability in every 16-byte slot wholly in
//     [ptr, ptr+len). No ra/sp clears. Off with
//     -cheri-invalidate-wipe-cap-words=false and -cheri-invalidate=none
//     drop the fact and plant no stores. The rustc typic/grow path is
//     a separate rustc flag (-Zcheri-wipe-cap-words=no).
//   * M7.2n: llvm.mem.fact ["mem.escape_unknown"(ptr cap)] becomes a call to
//     the runtime's cheri_note_escape(cap) under -cheri-invalidate-noreuse
//     (a lost operand: cheri_note_escape_anywhere()). Off: dropped.
//   * M7.2o: under -cheri-invalidate-noreuse-slots, the two-operand form
//     "mem.escape_unknown"(cap, slot) and every store_into / store_into_slot
//     fact the free-time planning could not fully plan become calls to
//     cheri_note_escape_slot(cap, slot) at the fact. Off: unchanged.
// Only capabilities into dead storage (or of an ended loan) are touched
// (fail-safe). -cheri-invalidate=none|scope|slite|free|loan|all, or a
// '+'-list. Default is loan+free+scope+aflog (M7.1c: own-slot nulls on).
//===----------------------------------------------------------------------===//
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/Transforms/Utils/MemAnnotCensus.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/Analysis/CFG.h"
#include "llvm/Analysis/CaptureTracking.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/GetElementPtrTypeIterator.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ModRef.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include <array>
#include <map>
#include <set>
#include <tuple>

using namespace llvm;

static cl::opt<std::string> InvalidateOpt(
    "cheri-invalidate", cl::init("loan+free+scope+aflog"), cl::Hidden,
    cl::desc("M5r Track B: none, scope, slite (scope range checks without "
             "own-slot nulls, R10 D73), free, loan, flog (R10 D72 free log, "
             "opt-in), aflog (R12 D80 argument free log), "
             "loan+free+scope+aflog (default since M7.1c, own-slot nulls on; "
             "R14 D83 through M7.1b: loan+free+slite+aflog; R10-R13: "
             "loan+free+slite, which disables aflog; R9 D69: "
             "loan+free; R8 D57: loan), all, or a "
             "'+'-list (scope+free = R4 all). slite remains selectable."));
// [LLM-generated] R5 (D40): a clear of a slot that is about to die (own slot
// before lifetime.end, or a loan clear) is a dead store to codegen:
// SelectionDAG drops stores to a frame object before its LIFETIME_END, so the
// R4 own-slot nulling never reached the binary. Volatile keeps it.
// [LLM-generated] M5r R6 (D48): tag every inserted clear with !pcsections
// "cheri_inv_{own,loan,scope,free}" so an ELF-level verifier can count the
// clears that reach the binary and check each one is a capability store.
// Data only (no .text change).
static cl::opt<bool> InvPcMap(
    "cheri-invalidate-pc-map", cl::init(true), cl::Hidden,
    cl::desc("M5r R6 (D48): record each inserted clear's pc in a "
             "cheri_inv_* pcsections section (ELF verifier)"));
static void markClear(Instruction *I, StringRef Sec) {
  if (!InvPcMap || !I)
    return;
  LLVMContext &Ctx = I->getContext();
  I->setMetadata(LLVMContext::MD_pcsections,
                 MDNode::get(Ctx, {MDString::get(Ctx, Sec)}));
}
// [LLM-generated] R10 (D73): scope mode without the own-slot nulls (the
// range checks of other slots into the dying object stay: u2).
// [LLM-generated] M7.1c-2a. A static alloca filled by memcpy/memmove, or
// written by a capability store at a variable index, has no constant-offset
// slot, so own-null at lifetime.end never sees it. Widen it to every aligned
// word, up to a byte cap. Off is the pre-A1 slot set.
enum class WideToggle { Off, On };
static cl::opt<WideToggle> WideSlotsOpt(
    "cheri-invalidate-wide-slots", cl::init(WideToggle::On), cl::Hidden,
    cl::desc("M7.1c-2a: capability slots for memcpy/memmove destinations and "
             "variable-index capability stores into a static alloca"),
    cl::values(clEnumValN(WideToggle::Off, "off", "fixed-offset stores only"),
               clEnumValN(WideToggle::On, "on", "widen (default)")));
// [LLM-generated] M7.1c-2b. At a mem.free, null this function's live capability
// slots that no path reads again. A non-escaping slot is a plain null. An
// escaping one is a range check against the freed region. Off leaves the
// free site as it was on 978c1f75.
enum class FreeDeadToggle { Off, On };
static cl::opt<FreeDeadToggle> FreeDeadOpt(
    "cheri-invalidate-free-dead-slots", cl::init(FreeDeadToggle::On), cl::Hidden,
    cl::desc("M7.1c-2b: at mem.free, clear live alloca capability slots that "
             "are not read again"),
    cl::values(clEnumValN(FreeDeadToggle::Off, "off", "do not clear"),
               clEnumValN(FreeDeadToggle::On, "on", "clear (default)")));
// Call-site half of B1. drop_in_place / drop_glue free the owner in the
// callee, so the caller's dead slots never see an inline mem.free. Off keeps
// only the inline mem.free triggers. The main switch off disables both.
static cl::opt<FreeDeadToggle> FreeDeadCallsOpt(
    "cheri-invalidate-free-dead-calls", cl::init(FreeDeadToggle::On), cl::Hidden,
    cl::desc("M7.1c-2b: also clear dead slots after an out-of-line drop of "
             "their owner"),
    cl::values(clEnumValN(FreeDeadToggle::Off, "off", "inline mem.free only"),
               clEnumValN(FreeDeadToggle::On, "on", "drop calls too (default)")));
static cl::opt<unsigned> WideBytesOpt(
    "cheri-invalidate-wide-bytes", cl::init(512), cl::Hidden,
    cl::desc("M7.1c-2a: largest static alloca (bytes) widened into per-word "
             "nulls. 512 is 32 words. Larger allocas are skipped."));
static cl::opt<bool> InvOwnNull(
    "cheri-invalidate-own-null", cl::init(true), cl::Hidden,
    cl::desc("M5r R10 (D73): at a lifetime.end, null the dying object's own "
             "capability slots (default; =false keeps only the range checks)"));
static bool InvOwnNullEff = true;
// [LLM-generated] R11 (D77): cheaper free log.
static cl::opt<bool> FLogMayFree(
    "cheri-flog-may-free", cl::init(true), cl::Hidden,
    cl::desc("M5r R11 (D77): check the free log only after calls that may free "
             "(module may-free fixpoint; nofree declarations/intrinsics skip)"));
static cl::opt<unsigned> FLogRing("cheri-flog-ring", cl::init(4), cl::Hidden,
    cl::desc("M5r R11 (D77): free log ring entries (power of 2; R10: 8)"));
static cl::opt<unsigned> FLogChecks("cheri-flog-checks", cl::init(2), cl::Hidden,
    cl::desc("M5r R11 (D77): entries checked after a call (R10: 4)"));
static unsigned FLogNoFree = 0;
static cl::opt<bool> InvVolatile(
    "cheri-invalidate-volatile", cl::init(true), cl::Hidden,
    cl::desc("M5r R5: emit own-slot nulls and loan clears as volatile stores"));
// [LLM-generated] M6.0 D87, M6.1 D90. Off leaves only the slot stores. On also
// emits llvm.cheri.cap.invalidate so the capability cannot survive in a
// register (including a callee-saved one) past a loan last-use, a free, or a
// scope end. The post-RA pass nulls RA spill slots that still hold that value.
// Callee-saved save slots (the caller's incoming register) are not written.
// D89: this does not put loan ids on MMOs.
static cl::opt<bool> InvCapReg(
    "cheri-invalidate-cap-reg", cl::init(true), cl::Hidden,
    cl::desc("M6.1 D90: at a loan last-use, free, or scope end, clear the "
             "capability register (including a callee-saved one) and, after "
             "RA, spill slots that still hold it"));
// [LLM-generated] R6 (D41): a loan slot may have its address passed to a
// call or stored (fmt's `&&T` arguments). Every Rust pointer to the slot is a
// borrow of it whose region is inside the slot's type region, which is inside
// L's region, so nothing can legitimately read the slot after L ends, and a
// callee's write leaves a value whose region is dead too. Only raw-pointer
// reads after L ends (the gadget class) see the clear.
static cl::opt<bool> InvLoanEscape(
    "cheri-invalidate-loan-escape", cl::init(true), cl::Hidden,
    cl::desc("M5r R6: loan slots may escape to calls/memory (NLL region "
             "containment); variable-offset stores and atomics still disqualify"));
static cl::opt<bool> InvLoanDebug(
    "cheri-invalidate-loan-debug", cl::init(false), cl::Hidden,
    cl::desc("M5r R6: print why each !mem.loan slot is (not) a loan slot"));
// [LLM-generated] M7.3: rustc marks a frame slot !mem.owning when its type can
// only hold owning heap pointers, pointers to statics or function pointers
// (-Zcheri-owning-slots). No capability to a frame object can be in it, so the
// scope-end range check of that slot against a dying frame object is dropped.
// Own-nulls of the slot itself and range checks at frees stay. A slot that the
// IR visibly stores a frame address into keeps its checks (IR beats the fact).
static cl::opt<bool> InvOwningSlots(
    "cheri-invalidate-owning-slots", cl::init(true), cl::Hidden,
    cl::desc("M7.3: skip scope-end range checks of !mem.owning slots against "
             "dying frame objects (default on; false ignores the fact)"));
static cl::opt<bool> InvAsmNoEscape(
    "cheri-invalidate-asm-noescape", cl::init(true), cl::Hidden,
    cl::desc("R5 (D37): an inline asm with an empty template (black_box) does "
             "not capture, read or write the pointers it is given"));
static cl::opt<bool> InvLoanSkip(
    "cheri-invalidate-loan-skip", cl::init(true), cl::Hidden,
    cl::desc("R5 (D37): no range check at a scope/free event for a loan slot "
             "whose loan-end clear lies on every path from its stores"));
static cl::opt<bool> InvLoanIntoMovedLive(
    "cheri-invalidate-loan-into-moved-live", cl::init(true), cl::Hidden,
    cl::desc("M7.1d A: do not skip a mem.loan_into scan after mem.move when "
             "the moved owner's buffer is still live (default on; false is "
             "byte-identical to the pre-1d-A pass)"));
static cl::opt<bool> InvLoanIntoFreedWipe(
    "cheri-invalidate-loan-into-freed-wipe", cl::init(true), cl::Hidden,
    cl::desc("M7.1d B1: wipe capability slots of a buffer a mem.loan_into "
             "would skip as freed, through the ready dealloc cap before "
             "mem.free (default on; false is byte-identical to 94303ea2)"));
// [LLM-generated] M7.2c gap fixes round 1. Each is default on; false
// restores the round-3 output for that rule alone.
static cl::opt<bool> InvBoxFamilyMayFree(
    "cheri-invalidate-box-family-mayfree", cl::init(true), cl::Hidden,
    cl::desc("M7.2c: tag a call that takes an owned allocator-family "
             "capability argument (mem.own with fam=; legacy alloc-family, "
             "mem.box_family) as may-free for the dead callee-saved clear"));
// [LLM-generated] M7.2f: a call to a function marked "mem.spec_frees" (its
// library spec frees or relocates a block) may free.
static cl::opt<bool> InvSpecFreesMayFree(
    "cheri-invalidate-spec-frees-mayfree", cl::init(true), cl::Hidden,
    cl::desc("M7.2f: tag a call to a function marked mem.spec_frees as "
             "may-free for the dead callee-saved clear and the late "
             "address-only rewrite"));
static cl::opt<bool> InvLoanIntoExitAnchor(
    "cheri-invalidate-loan-into-exit-anchor", cl::init(true), cl::Hidden,
    cl::desc("M7.2c: invalidate the loan_into comparison cap at the scan "
             "loop exit, so a dead register is nulled there"));
static cl::opt<bool> InvStoreIntoInt(
    "cheri-invalidate-store-into-int", cl::init(true), cl::Hidden,
    cl::desc("M7.2c: compare a store_into slot against an address/high/tag "
             "snapshot taken at the fact, not the live old capability"));
static cl::opt<bool> InvHeapFreeUntag(
    "cheri-invalidate-heap-free-untag", cl::init(true), cl::Hidden,
    cl::desc("M7.2c: mark mem.free register invalidates as heap free, so the "
             "late pass clears the tag of a register still live after the "
             "free instead of dropping the invalidate"));
static cl::opt<bool> InvStoreInto(
    "cheri-invalidate-store-into", cl::init(true), cl::Hidden,
    cl::desc("M7.1d B2a/B2b: null a mem.store_into dest at the source mem.free "
             "when dest is a ready fat pointer (alloca or GlobalVariable, "
             "or a constant GEP of one) still holding that cap "
             "(default on; false is byte-identical to 0c127e28)"));
// [LLM-generated] M7.2g: callee store marks. At a direct call to a function
// whose parameter carries "mem.stores_into", add the caller-side
// "mem.store_into_slot"(dst arg, off, stored cap) fact after the call. The
// store_into plan then treats it like a local fact: compare and null at the
// free of the stored pointer's target. Off (or -cheri-invalidate=none, or
// -cheri-invalidate-store-into=false) adds nothing.
static cl::opt<bool> InvStoresIntoMarks(
    "cheri-invalidate-stores-into-marks", cl::init(true), cl::Hidden,
    cl::desc("M7.2g: add a caller store_into fact at direct calls to "
             "functions with mem.stores_into parameter marks (default on; "
             "false adds nothing)"));
// [LLM-generated] M7.2h: also lower the marks at invokes (calls that can
// unwind). The fact goes at the start of the normal destination, only when the
// invoke is that block's single predecessor; the unwind path gets no fact.
static cl::opt<bool> InvStoresIntoMarksInvoke(
    "cheri-invalidate-stores-into-marks-invoke", cl::init(true), cl::Hidden,
    cl::desc("M7.2h: lower mem.stores_into marks at invokes too, on the normal "
             "path (default on; false is the M7.2g output)"));
// [LLM-generated] M7.2j: rustc emits the caller-side fact for a callee store
// mark itself, right after the call at codegen time, tagged
// !mem.stores_into.at_call (and !mem.stores_into.mark), so it is still there
// when the callee is inlined before this pass. On: the store_into plan uses
// those facts like the ones lowerStoresIntoMarks adds, and lowerStoresIntoMarks
// does not add a second fact for the same mark at a call that survives. Off:
// the at-call facts are erased before planning (the M7.2i plan).
static cl::opt<bool> InvStoresIntoMarksAtCall(
    "cheri-invalidate-stores-into-marks-at-call", cl::init(true), cl::Hidden,
    cl::desc("M7.2j: honor rustc's !mem.stores_into.at_call store_into facts "
             "(default on; false erases them, the M7.2i plan)"));
// [LLM-generated] M7.2m: rustc tags a store_into_slot fact for a byte copy out
// of a pointer-holding value (copy_nonoverlapping::<u8> of a pointer, or of a
// byte buffer an earlier such copy filled) with !mem.store_into.bytes. The
// destination of a byte copy has no alignment guarantee, so at the free the
// slot is compared and nulled only when its address is capability-aligned (a
// misaligned copy carries no tag). Like a mark fact, it is skipped when the
// destination buffer may already be freed. Off: those facts are not planned.
static cl::opt<bool> InvStoreIntoBytes(
    "cheri-invalidate-store-into-bytes", cl::init(true), cl::Hidden,
    cl::desc("M7.2m: honor rustc's !mem.store_into.bytes store_into facts "
             "(byte copies of pointers; default on; false ignores them)"));
// [LLM-generated] M7.2n: rustc's "mem.escape_unknown"(cap) facts (a pointer
// left to a place no fact names). On: each becomes a call to the runtime's
// cheri_note_escape(cap), so the heap block holding cap is never reused; a
// fact whose operand was lost (poison/undef or the ".lost" tag) becomes
// cheri_note_escape_anywhere() (global no-reuse). The note reads no address
// and clears no tag; the runtime decides at its epoch. Off (default), and
// with -cheri-invalidate=none, the facts are dropped: no call, no symbol.
static cl::opt<bool> InvNoReuse(
    "cheri-invalidate-noreuse", cl::init(false), cl::Hidden,
    cl::desc("M7.2n: lower mem.escape_unknown facts to cheri_note_escape "
             "runtime calls (default off: drop them)"));
// [LLM-generated] M7.2o: (cap, slot) runtime notes. On: a
// "mem.escape_unknown"(cap, slot) fact becomes cheri_note_escape_slot(cap,
// slot) (the runtime nulls slot at the epoch that quarantines cap's block, then
// may reuse the block), and so does each store_into / store_into_slot fact the
// planning skipped (slot address not ready at the free, no free in this
// function, or a byte-copy fact it does not plan). A fact whose slot is a frame
// alloca of the same function gets no call (the frame clears own it). The call
// reads no address and clears no tag. Off (default): the two-operand fact
// follows -cheri-invalidate-noreuse as a plain block note, and store facts get
// nothing.
static cl::opt<bool> InvNoReuseSlots(
    "cheri-invalidate-noreuse-slots", cl::init(false), cl::Hidden,
    cl::desc("M7.2o: lower slot-bearing escape facts and unplanned store_into "
             "facts to cheri_note_escape_slot(cap, slot) runtime calls "
             "(default off)"));
static cl::opt<bool> InvFfiNarrow(
    "cheri-invalidate-ffi-narrow", cl::init(true), cl::Hidden,
    cl::desc("M7.1d B3a: drop Global on borrowed (mem.own k=borrow) cap "
             "arguments at extern C calls (default on; false is "
             "byte-identical when rustc also emits no fact)"));
static unsigned FfiBorrowFacts = 0;
static unsigned FfiNarrows = 0;
static unsigned FfiRetainAssumedNarrowed = 0; // [LLM-generated] RC-64
static unsigned FfiRetainSkipped = 0;
static cl::opt<bool> InvCroot(
    "cheri-invalidate-croot", cl::init(true), cl::Hidden,
    cl::desc("M7.1d CR-1: at mem.free, walk a non-empty typic C-root table "
             "and null any ready slot that exact-equals the freed cap "
             "(csc zero through the ready global; no ra/sp clear). "
             "Default on; false plants no walk, even if a table is present"));
// [LLM-generated] M7.1d S-1a ident-off sub-flag. Official ident-off still
// runs default InvOwnNull for locally-stored CapSlots, so disabling the
// whole pass or own-null would itself DIFF. This flag is the only way to
// keep flag-off .text official-identical.
static cl::opt<bool> InvSretSlots(
    "cheri-invalidate-sret-slots", cl::init(true), cl::Hidden,
    cl::desc("M7.1d S-1a: classify a static alloca used as an sret cap "
             "dest as a CapSlots member at offset 0 (pointer word only), "
             "so InvOwnNull at lifetime.end wipes it. Writeonly out-params "
             "are not classified. Default on; false plants no sret "
             "classification"));
static unsigned CrootSlots = 0;
static unsigned CrootWalks = 0;
static unsigned CrootNulls = 0;
static cl::opt<bool> InvWipeCapWords(
    "cheri-invalidate-wipe-cap-words", cl::init(true), cl::Hidden,
    cl::desc("M7.2a-w1: lower mem.wipe_cap_words to ready-address "
             "csc-null stores (default on; false plants no wipes)"));
// [LLM-generated] M7.2a-w1-opt. Inline/unroll when len is a constant of
// at most this many cap words. Default 8 (128 B): w1 r1 heapbench had
// 42/46 calls at typic-const 2 or 5 words; 8 covers those plus slightly
// larger ADTs, while 12/60/64-word variable Vecs stay on the helper.
// 0 disables unroll (every fact becomes a helper call).
// [LLM-generated] M7.2c lb register gaps, fix 1. rustc emits
// mem.wipe_cap_words(P, len) for the whole buffer after element drop and
// right before its final dealloc. A mem.loan_into scan of that buffer after
// the wipe is subsumed (the wipe nulled every capability word) and, when the
// dealloc is out of line (no mem.free bundle in this function), would run
// through the stale buffer cap after the block may have been reused. Lowered
// wipe: drop the scan. Wipe lowering off: run the scan at the wipe instead.
// Off is byte-identical to 5b8f6c01 (eb81fda9a).
static cl::opt<bool> InvLoanIntoWipeFree(
    "cheri-invalidate-loan-into-wipe-free", cl::init(true), cl::Hidden,
    cl::desc("M7.2c: treat mem.wipe_cap_words as the free point of its "
             "buffer for mem.loan_into scans (drop the subsumed scan, or "
             "anchor it at the wipe when wipe lowering is off)"));
static cl::opt<unsigned> InvWipeCapWordsUnroll(
    "cheri-invalidate-wipe-cap-words-unroll", cl::init(8), cl::Hidden,
    cl::desc("Inline/unroll mem.wipe_cap_words for constant len of at "
             "most this many cap words (0 = never unroll)"));
static unsigned WipeCapWordsFacts = 0;
static unsigned WipeCapWordsCalls = 0;
static unsigned WipeCapWordsInlined = 0;
static unsigned WipeCapWordsSkipped = 0;
static cl::opt<bool> InvFilter(
    "cheri-invalidate-filter", cl::init(true), cl::Hidden,
    cl::desc("Only range-check a slot whose stored capabilities may point "
             "into the dead object (underlying-object provenance)"));
static cl::opt<std::string> InvStatsOut(
    "cheri-invalidate-stats-out", cl::init(""), cl::Hidden,
    cl::desc("Append one line of per-module invalidation counts"));
// D96. The machine pass increments these; flushSpillInvalidateStats appends.
static unsigned SpillSearchAborts = 0;
static unsigned SpillNulls = 0;
static unsigned CapRegSkippedLive = 0;
static unsigned CapRegSkippedNoEscape = 0;
static unsigned CapRegSkippedCSR = 0;
static unsigned CapRegSkippedSoon = 0;
static unsigned CapRegSkippedEdge = 0;
static unsigned CapRegSkippedDup = 0;
void llvm::memannot::noteSpillSearchAbort() { ++SpillSearchAborts; }
void llvm::memannot::noteSpillNull() { ++SpillNulls; }
void llvm::memannot::noteCapRegSkippedLive() { ++CapRegSkippedLive; }
void llvm::memannot::noteCapRegSkippedNoEscape() { ++CapRegSkippedNoEscape; }
void llvm::memannot::noteCapRegSkippedCSR() { ++CapRegSkippedCSR; }
void llvm::memannot::noteCapRegSkippedSoonRedef() { ++CapRegSkippedSoon; }
void llvm::memannot::noteCapRegSkippedEdge() { ++CapRegSkippedEdge; }
void llvm::memannot::noteCapRegSkippedDup() { ++CapRegSkippedDup; }
void llvm::memannot::appendInvalidateStatsLine(StringRef Line) {
  if (InvStatsOut.empty() || Line.empty())
    return;
  std::error_code EC;
  raw_fd_ostream OS(InvStatsOut, EC, sys::fs::OF_Append | sys::fs::OF_Text);
  if (!EC)
    OS << Line << "\n";
}

void llvm::memannot::flushSpillInvalidateStats() {
  if (InvStatsOut.empty())
    return;
  std::error_code EC;
  raw_fd_ostream OS(InvStatsOut, EC, sys::fs::OF_Append | sys::fs::OF_Text);
  if (!EC)
    OS << "cheri-invalidate-spill: aborts=" << SpillSearchAborts
       << " nulls=" << SpillNulls
       << " capreg_skipped_live=" << CapRegSkippedLive
       << " capreg_skipped_noescape=" << CapRegSkippedNoEscape
       << " capreg_skipped_csr=" << CapRegSkippedCSR
       << " capreg_skipped_soon_redef=" << CapRegSkippedSoon
       << " capreg_skipped_edge=" << CapRegSkippedEdge
       << " capreg_skipped_dup=" << CapRegSkippedDup << "\n";
  SpillSearchAborts = 0;
  SpillNulls = 0;
  CapRegSkippedLive = 0;
  CapRegSkippedNoEscape = 0;
  CapRegSkippedCSR = 0;
  CapRegSkippedSoon = 0;
  CapRegSkippedEdge = 0;
  CapRegSkippedDup = 0;
}

namespace {
struct Slot {
  AllocaInst *A;
  int64_t Off;
};

struct Inv {
  Module &M;
  const DataLayout &DL;
  bool Scope, Free, Loan, FLog = false, AFLog = false;
  unsigned AFLogSkipFree = 0, AFLogSkipCall = 0;
  unsigned FLogFrees = 0, FLogCalls = 0, FLogLoops = 0;
  unsigned ScopeEvents = 0, FreeEvents = 0, OwnNulled = 0, RangeChecks = 0,
           Slots = 0, LUFrameCopies = 0, LUCarriers = 0, Filtered = 0;
  unsigned LoanFacts = 0, LoanSlots = 0, LoanClears = 0, LoanSkipped = 0, LoanEscaped = 0,
           AsmNoEscape = 0;
  // M6.1 D90: register clears emitted, by kind.
  unsigned CapRegLoan = 0, CapRegFree = 0, CapRegScope = 0;
  // [LLM-generated] M7.3: scope range checks skipped for !mem.owning slots, and
  // marked slots whose IR stores show a frame address (fact ignored).
  unsigned OwningSkipped = 0, OwningIgnored = 0;
  // M7.1a: source slots nulled at a "mem.move" fact, and facts skipped
  // because the slot may still be read after the fact.
  unsigned MoveNulls = 0, MoveNullSkippedLive = 0;
  // M7.1b: heap loans. nulls is the number of null stores emitted (one per
  // scan loop), not the number of elements a run of the loop clears.
  unsigned LoanIntoFacts = 0, LoanIntoScans = 0, LoanIntoNulls = 0;
  unsigned LoanIntoSkippedFreed = 0, LoanIntoSkippedMoved = 0;
  unsigned LoanIntoMovedLive = 0;
  unsigned LoanIntoFreedWipe = 0;
  // M7.2c fix 1: scans dropped because a lowered mem.wipe_cap_words of the
  // buffer lies between the fact and the last use, or re-anchored at it.
  unsigned LoanIntoSkippedWiped = 0, LoanIntoWipeAnchored = 0;
  unsigned LoanIntoExitAnchors = 0, StoreIntoIntCompares = 0;
  unsigned LoanIntoSkippedPromoted = 0, LoanIntoSkippedNoval = 0;
  unsigned LoanIntoValFacts = 0, LoanIntoSkippedValFreed = 0;
  unsigned LoanIntoSkippedValReassigned = 0;
  // M7.1d B2a: store_into facts, dests nulled at the source free, and dests
  // skipped because the address was not ready or was reassigned.
  unsigned StoreIntoFacts = 0, StoreIntoNulls = 0;
  unsigned StoreIntoSkippedUnready = 0, StoreIntoSkippedReassigned = 0;
  // M7.1c-2a: words nulled only at lifetime.end. They are not CapSlots, so
  // free-log, free-site and scope range checks, and loan bookkeeping ignore
  // them. A fixed-offset store stays in CapSlots and is not repeated here.
  unsigned WideAllocas = 0, WideSkippedLarge = 0, OwnNulledWide = 0;
  // M7.1c-2b: plain nulls and range-checked clears of slots dead after a free.
  unsigned FreeDeadPlain = 0, FreeDeadChecked = 0;
  unsigned FreeDeadCallPlain = 0, FreeDeadCallChecked = 0;
  // M7.1d S-1a: static sret / callee-written cap allocas added as CapSlots
  // at offset 0 (pointer word only).
  unsigned SretSlots = 0;
  DenseMap<std::pair<AllocaInst *, int64_t>, SmallVector<Value *, 2>> SlotStored;
  // Every pointer store into an alloca, any index. Unknown if a copy or too
  // many stores hide the values. Used to see through a load from a local
  // array such as s1's %array.i.
  struct AllocaFill {
    SmallVector<Value *, 4> Vals;
    bool Unknown = false;
  };
  DenseMap<AllocaInst *, AllocaFill> Fills;
  MapVector<AllocaInst *, SmallVector<int64_t, 4>> WideByAlloca;
  struct LoanIntoScan {
    Instruction *At;
    Value *Slot; // slot address, or the buffer cap when Direct
    Value *Loan;
    bool Direct = false;
  };
  SmallVector<LoanIntoScan, 4> PendingLoanInto;
  struct StoreIntoWipe {
    Instruction *Free = nullptr;
    Instruction *Fact = nullptr;
    // B2a: a ready dest pointer used as-is. B2c: rematerialise
    // GEP(i8, Base, Index*Scale+Add) at the free. If BaseReload / IdxReload
    // are set, load those addresses first (the SSA did not dominate).
    Value *Dest = nullptr;
    Value *Base = nullptr;
    Value *Index = nullptr;
    Value *BaseReload = nullptr;
    Value *IdxReload = nullptr;
    int64_t Scale = 1;
    int64_t Add = 0;
    Value *Cap = nullptr;
    // [LLM-generated] M7.2i: the fact came from a callee store mark (stats).
    bool Mark = false;
    // [LLM-generated] M7.2m: the fact came from a byte copy (!mem.store_into.bytes):
    // the slot may be misaligned, so check its address before the load.
    bool Bytes = false;
  };
  SmallVector<StoreIntoWipe, 4> PendingStoreInto;
  // [LLM-generated] M7.2i: clears planted from callee store mark facts, and the
  // functions they sit in (stats only; the census of where marks fire).
  unsigned StoreIntoMarkNulls = 0;
  // [LLM-generated] M7.2m: clears planted from byte-copy facts (stats only).
  unsigned StoreIntoBytesNulls = 0;
  SmallVector<std::string, 4> StoreIntoMarkFns;
  // [LLM-generated] M7.2c: one address/high/tag snapshot per fact and cap.
  DenseMap<std::pair<Instruction *, Value *>, std::array<Value *, 3>>
      StoreIntoSnaps;
  // Provenance of the capabilities stored into each slot (R4 filter):
  // the identified underlying objects, and whether any origin is unknown.
  struct Prov {
    SmallPtrSet<const Value *, 4> Objs;
    bool Unknown = false;
  };
  DenseMap<std::pair<AllocaInst *, int64_t>, Prov> SlotProv;
  Inv(Module &M, bool Scope, bool Free, bool Loan)
      : M(M), DL(M.getDataLayout()), Scope(Scope), Free(Free), Loan(Loan) {}

  // R5 (D37): `asm sideeffect ""` (core::hint::black_box) executes nothing,
  // so it cannot capture, read or write anything at run time. Only this late
  // pass treats it so; the generic passes keep their conservative view.
  static bool isEmptyAsm(const CallBase *CB) {
    auto *IA = dyn_cast<InlineAsm>(CB->getCalledOperand());
    if (!IA)
      return false;
    StringRef T = StringRef(IA->getAsmString()).trim();
    while (T.consume_front("/*")) {
      size_t E = T.find("*/");
      if (E == StringRef::npos)
        return false;
      T = T.drop_front(E + 2).trim();
    }
    return T.empty();
  }
  struct NoAsmTracker : CaptureTracker {
    bool Captured = false, SawAsm = false;
    void tooManyUses() override { Captured = true; }
    Action captured(const Use *U, UseCaptureInfo) override {
      // A volatile access only uses the address (LLVM counts it as a
      // capture); it hands the pointer to nobody.
      if (auto *LI = dyn_cast<LoadInst>(U->getUser()))
        if (U->getOperandNo() == LI->getPointerOperandIndex())
          return ContinueIgnoringReturn;
      if (auto *SI = dyn_cast<StoreInst>(U->getUser()))
        if (U->getOperandNo() == SI->getPointerOperandIndex())
          return ContinueIgnoringReturn;
      if (auto *CB = dyn_cast<CallBase>(U->getUser()))
        if (InvAsmNoEscape && isEmptyAsm(CB)) {
          SawAsm = true;
          return ContinueIgnoringReturn;
        }
      // Reading a capability's address/bounds/tag (e.g. this pass's own
      // range-check operands) hands out no provenance.
      if (auto *II = dyn_cast<IntrinsicInst>(U->getUser()))
        switch (II->getIntrinsicID()) {
        case Intrinsic::cheri_cap_address_get:
        case Intrinsic::cheri_cap_base_get:
        case Intrinsic::cheri_cap_length_get:
        case Intrinsic::cheri_cap_tag_get:
        case Intrinsic::cheri_cap_invalidate:
          return ContinueIgnoringReturn;
        default:
          break;
        }
      Captured = true;
      return Stop;
    }
  };
  DenseMap<const Value *, bool> EscCache;
  bool escapes(const Value *V) {
    auto It = EscCache.find(V);
    if (It != EscCache.end())
      return It->second;
    NoAsmTracker T;
    PointerMayBeCaptured(V, &T);
    if (!T.Captured && T.SawAsm)
      ++AsmNoEscape;
    return EscCache[V] = T.Captured;
  }

  Function *decl(Intrinsic::ID ID, ArrayRef<Type *> Tys = {}) {
    return Intrinsic::getOrInsertDeclaration(&M, ID, Tys);
  }

  // Frame capability slots: (alloca, constant offset) written by a
  // capability-typed store. memcpy/memmove destinations and variable-index
  // capability stores are recorded separately and only own-nulled.
  void addWide(AllocaInst *A,
               const MapVector<AllocaInst *, SmallVector<int64_t, 2>> &Fixed) {
    if (!A->isStaticAlloca())
      return;
    std::optional<TypeSize> Sz = A->getAllocationSize(DL);
    if (!Sz || Sz->isScalable())
      return;
    uint64_t N = Sz->getFixedValue();
    if (A->getAlign().value() < 16 || N < 16)
      return;
    if (N > WideBytesOpt) {
      ++WideSkippedLarge;
      return;
    }
    const SmallVector<int64_t, 2> *Have = nullptr;
    if (auto It = Fixed.find(A); It != Fixed.end())
      Have = &It->second;
    bool Added = false;
    auto &V = WideByAlloca[A];
    for (uint64_t Off = 0; Off + 16 <= N; Off += 16) {
      // A constant-offset store is already a normal slot. Leaving it there
      // keeps free-log and range checks identical to the fixed-offset set.
      if (Have && is_contained(*Have, (int64_t)Off))
        continue;
      if (is_contained(V, (int64_t)Off))
        continue;
      V.push_back((int64_t)Off);
      Added = true;
    }
    if (V.empty())
      WideByAlloca.erase(A);
    if (Added)
      ++WideAllocas;
  }
  void collectWide(Function &F,
                   const MapVector<AllocaInst *, SmallVector<int64_t, 2>> &Fixed) {
    if (WideSlotsOpt != WideToggle::On)
      return;
    SmallPtrSet<AllocaInst *, 8> Seen;
    auto Consider = [&](AllocaInst *A) {
      if (Seen.insert(A).second)
        addWide(A, Fixed);
    };
    for (Instruction &I : instructions(F)) {
      if (auto *MT = dyn_cast<MemTransferInst>(&I)) {
        if (auto *A = dyn_cast<AllocaInst>(getUnderlyingObject(MT->getDest())))
          Consider(A);
        continue;
      }
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !DL.isFatPointer(SI->getValueOperand()->getType()))
        continue;
      int64_t Off = 0;
      Value *Base = GetPointerBaseWithConstantOffset(SI->getPointerOperand(), Off, DL);
      if (isa<AllocaInst>(Base) && Off >= 0 && (Off % 16) == 0)
        continue;
      if (auto *A = dyn_cast<AllocaInst>(getUnderlyingObject(SI->getPointerOperand())))
        Consider(A);
    }
  }
  void collectSlots(Function &F, MapVector<AllocaInst *, SmallVector<int64_t, 2>> &Out) {
    WideByAlloca.clear();
    SlotStored.clear();
    Fills.clear();
    for (Instruction &I : instructions(F)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !DL.isFatPointer(SI->getValueOperand()->getType()))
        continue;
      int64_t Off = 0;
      Value *Base = GetPointerBaseWithConstantOffset(SI->getPointerOperand(), Off, DL);
      auto *A = dyn_cast_or_null<AllocaInst>(Base);
      if (!A || Off < 0 || Off % 16)
        continue;
      auto &V = Out[A];
      if (!is_contained(V, Off))
        V.push_back(Off);
      auto &Stored = SlotStored[{A, Off}];
      if (Stored.size() < 4)
        Stored.push_back(SI->getValueOperand());
      Prov &Pv = SlotProv[{A, Off}];
      SmallVector<const Value *, 4> Objs;
      getUnderlyingObjects(SI->getValueOperand(), Objs);
      for (const Value *O : Objs) {
        if (isa<AllocaInst>(O) || isa<Argument>(O) || isa<GlobalValue>(O))
          Pv.Objs.insert(O);
        else if (!isa<ConstantPointerNull>(O) && !isa<UndefValue>(O))
          Pv.Unknown = true;
      }
    }
    collectSretSlots(F, Out);
    collectWide(F, Out);
    for (auto &[A, Offs] : Out)
      Slots += Offs.size();
    Fills.clear();
    for (Instruction &I : instructions(F)) {
      if (auto *MT = dyn_cast<MemTransferInst>(&I)) {
        if (auto *A = dyn_cast<AllocaInst>(getUnderlyingObject(MT->getRawDest())))
          Fills[A].Unknown = true;
        continue;
      }
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !DL.isFatPointer(SI->getValueOperand()->getType()))
        continue;
      auto *A = dyn_cast<AllocaInst>(getUnderlyingObject(SI->getPointerOperand()));
      if (!A)
        continue;
      AllocaFill &Fill = Fills[A];
      if (Fill.Vals.size() >= 32)
        Fill.Unknown = true;
      else
        Fill.Vals.push_back(SI->getValueOperand());
    }
  }

  // [LLM-generated] M7.1d S-1a. A static alloca used as an sret dest (a
  // cap-holding return slot written by the callee) is a CapSlots member at
  // offset 0, the pointer word only. The callee store is not a StoreInst in
  // this function, so the walk above misses it, and InvOwnNull at
  // lifetime.end never wiped the caller's slot. Offset 16+ (String/Vec
  // length and capacity usizes) stay out. The address escaped to the sret
  // callee; that must not skip own-null at the caller's later lifetime.end
  // (InvOwnNull does not consult escapes()). Clears go through the alloca
  // (a ready address). No ra/sp clears.
  //
  // Byte-attribution prototype (S-1a r3): classify only in a function that
  // already contains a reachable mem.free. Official leftover close for
  // bench-O2-on and the sret_drop witness lives in such functions
  // (cheri_test_main drops the returned String). Slots in functions with no
  // mem.free (fmt helpers, RawVec::grow_one / finish_grow result) accounted
  // for most of the .text overshoot and are skipped.
  void collectSretSlots(Function &F,
                        MapVector<AllocaInst *, SmallVector<int64_t, 2>> &Out) {
    if (!InvSretSlots)
      return;
    bool HasFree = false;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (CB->getOperandBundle(memannot::TagFree)) {
          HasFree = true;
          break;
        }
    if (!HasFree)
      return;
    auto add = [&](Value *V) {
      int64_t Off = 0;
      Value *Base = GetPointerBaseWithConstantOffset(V, Off, DL);
      auto *A = dyn_cast_or_null<AllocaInst>(Base);
      if (!A || !A->isStaticAlloca() || Off != 0)
        return;
      if (A->getAlign().value() < 16)
        return;
      std::optional<TypeSize> Sz = A->getAllocationSize(DL);
      if (!Sz || Sz->isScalable() || Sz->getFixedValue() < 16)
        return;
      auto &Vec = Out[A];
      if (is_contained(Vec, (int64_t)0))
        return;
      Vec.push_back(0);
      ++SretSlots;
    };
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm() || isa<IntrinsicInst>(CB))
        continue;
      for (unsigned i = 0, e = CB->arg_size(); i != e; ++i) {
        // sret is how rustc returns String / Vec / other cap-owning values
        // that do not fit in registers. Writeonly out-params are not
        // classified: they are a broader set than the sret leftover and
        // overran the 0.3% .text bar in S-1a r1.
        if (!CB->paramHasAttr(i, Attribute::StructRet))
          continue;
        add(CB->getArgOperand(i));
      }
    }
  }

  static void lifetimeMarkers(AllocaInst *A, SmallVectorImpl<Instruction *> &Starts,
                              SmallVectorImpl<Instruction *> &Ends) {
    SmallVector<Value *, 4> Work{A};
    SmallPtrSet<Value *, 8> Seen;
    while (!Work.empty()) {
      Value *V = Work.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      for (User *U : V->users()) {
        if (auto *II = dyn_cast<IntrinsicInst>(U)) {
          if (II->getIntrinsicID() == Intrinsic::lifetime_start)
            Starts.push_back(II);
          else if (II->getIntrinsicID() == Intrinsic::lifetime_end)
            Ends.push_back(II);
        } else if (isa<CastInst>(U) || isa<GetElementPtrInst>(U))
          Work.push_back(U);
      }
    }
  }

  bool liveAt(AllocaInst *A, Instruction *At, DominatorTree &DT) {
    SmallVector<Instruction *, 2> Starts, Ends;
    lifetimeMarkers(A, Starts, Ends);
    if (Starts.empty() && Ends.empty())
      return true;
    bool Dom = false;
    for (Instruction *S : Starts)
      Dom |= DT.dominates(S, At);
    if (!Dom)
      return false;
    for (Instruction *E : Ends)
      if (E != At && isPotentiallyReachable(E, At, nullptr, &DT))
        return false;
    return true;
  }

  // R4 filter: can slot S hold a capability into the frame object A?
  // An argument or global cannot (A is created in this frame); an unknown
  // origin (a load, a call result) can only if A's address escapes.
  // [LLM-generated] M7.3: slot S (every offset in Offs) is !mem.owning and no
  // capability store into it is visibly derived from a frame object: it cannot
  // hold a capability to the dying frame object, so it gets no range check.
  bool owningSkip(AllocaInst *S, ArrayRef<int64_t> Offs) {
    if (!InvOwningSlots || !S->hasMetadata(memannot::OwningMD))
      return false;
    for (int64_t Off : Offs) {
      auto PI = SlotProv.find({S, Off});
      if (PI != SlotProv.end() &&
          any_of(PI->second.Objs, [](const Value *O) { return isa<AllocaInst>(O); })) {
        ++OwningIgnored;
        return false;
      }
    }
    OwningSkipped += Offs.size();
    return true;
  }
  bool mayHoldFrame(Slot S, AllocaInst *A) {
    if (!InvFilter)
      return true;
    auto It = SlotProv.find({S.A, S.Off});
    if (It == SlotProv.end())
      return true;
    if (It->second.Objs.count(A))
      return true;
    if (It->second.Unknown && escapes(A))
      return true;
    ++Filtered;
    return false;
  }
  // Can slot S hold a capability into a heap block? Only an argument or an
  // unknown origin can; frame objects and globals cannot.
  bool mayHoldHeap(Slot S) {
    if (!InvFilter)
      return true;
    auto It = SlotProv.find({S.A, S.Off});
    if (It == SlotProv.end() || It->second.Unknown)
      return true;
    for (const Value *O : It->second.Objs)
      if (isa<Argument>(O))
        return true;
    ++Filtered;
    return false;
  }

  // R4 filter: a non-escaping slot object that is never read again after
  // the event cannot hand out the stale capability; skip it.
  bool readLater(AllocaInst *S, Instruction *At, DominatorTree &DT) {
    if (!InvFilter)
      return true;
    auto It = ReadLater.find({S, At});
    if (It != ReadLater.end())
      return It->second;
    bool R = escapes(S);
    if (!R) {
      SmallVector<const Value *, 8> WL{S};
      SmallPtrSet<const Value *, 16> Seen;
      while (!WL.empty() && !R) {
        const Value *V = WL.pop_back_val();
        if (!Seen.insert(V).second)
          continue;
        for (const User *U : V->users()) {
          auto *I = dyn_cast<Instruction>(U);
          if (!I)
            continue;
          if (isa<GetElementPtrInst>(I) || isa<CastInst>(I) || isa<PHINode>(I) ||
              isa<SelectInst>(I)) {
            WL.push_back(I);
            continue;
          }
          if (isa<StoreInst>(I) || I->isLifetimeStartOrEnd() ||
              isa<DbgInfoIntrinsic>(I))
            continue;
          if (auto *CB = dyn_cast<CallBase>(I))
            if (InvAsmNoEscape && isEmptyAsm(CB))
              continue;
          // A load or any other reader (memcpy source, call): reachable?
          if (I != At && isPotentiallyReachable(At, I, nullptr, &DT)) {
            R = true;
            break;
          }
        }
      }
    }
    if (!R)
      ++Filtered;
    ReadLater[{S, At}] = R;
    return R;
  }
  DenseMap<std::pair<AllocaInst *, Instruction *>, bool> ReadLater;

  // A real read of A's stored words reachable after At, including a load
  // reached by a loop back edge. Escape alone is not a read: an address that
  // was passed to an earlier call can still be dead from here on.
  bool readAfter(AllocaInst *A, Instruction *At, DominatorTree &DT) {
    auto It = ReadAfter.find({A, At});
    if (It != ReadAfter.end())
      return It->second;
    bool R = false;
    SmallVector<const Value *, 8> WL{A};
    SmallPtrSet<const Value *, 16> Seen;
    while (!WL.empty() && !R) {
      const Value *V = WL.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      for (const User *U : V->users()) {
        auto *I = dyn_cast<Instruction>(U);
        if (!I)
          continue;
        if (isa<GetElementPtrInst>(I) || isa<CastInst>(I) || isa<PHINode>(I) ||
            isa<SelectInst>(I)) {
          WL.push_back(I);
          continue;
        }
        if (isa<StoreInst>(I) || I->isLifetimeStartOrEnd() ||
            isa<DbgInfoIntrinsic>(I))
          continue;
        if (auto *CB = dyn_cast<CallBase>(I))
          if (InvAsmNoEscape && isEmptyAsm(CB))
            continue;
        if (I != At && isPotentiallyReachable(At, I, nullptr, &DT)) {
          R = true;
          break;
        }
      }
    }
    ReadAfter[{A, At}] = R;
    return R;
  }
  DenseMap<std::pair<AllocaInst *, Instruction *>, bool> ReadAfter;

  static bool isAlias(const Value *V, ArrayRef<const Value *> Aliases) {
    if (!V)
      return false;
    for (const Value *A : Aliases)
      if (V == A)
        return true;
    return false;
  }
  // Stored capability comes from one of Aliases: the pointer itself, a field
  // or element, a load of it (Vec's heap buffer), or that value passed
  // through black_box / empty asm. If the walk goes through such a load,
  // *Heap is that load: its bounds are the freed allocation, not the Vec
  // header that drop_glue receives.
  bool derivedFrom(const Value *V, ArrayRef<const Value *> Aliases,
                   const Value **Heap, unsigned Depth = 0) {
    SmallVector<const Value *, 8> WL{V};
    SmallPtrSet<const Value *, 8> Seen;
    for (unsigned Steps = 0; Steps < 16 && !WL.empty(); ++Steps) {
      const Value *X = WL.pop_back_val();
      if (!X || !Seen.insert(X).second)
        continue;
      if (isAlias(X, Aliases) || isAlias(getUnderlyingObject(X), Aliases))
        return true;
      if (auto *GEP = dyn_cast<GEPOperator>(X)) {
        WL.push_back(GEP->getPointerOperand());
        continue;
      }
      if (auto *CI = dyn_cast<CastInst>(X)) {
        WL.push_back(CI->getOperand(0));
        continue;
      }
      if (auto *LI = dyn_cast<LoadInst>(X)) {
        const Value *P = LI->getPointerOperand();
        const Value *PU = getUnderlyingObject(P);
        if (isAlias(P, Aliases) || isAlias(PU, Aliases)) {
          if (Heap && !*Heap)
            *Heap = LI;
          return true;
        }
        // s1: rN = load %array.i, and %array.i was filled with gep(load %v).
        // Follow every store, at any index. Give up if the array escapes, a
        // store is unknown, or the chain is too deep.
        auto *SrcA = dyn_cast<AllocaInst>(PU);
        if (!SrcA || Depth >= 3 || escapes(SrcA))
          continue;
        auto Fit = Fills.find(SrcA);
        if (Fit == Fills.end() || Fit->second.Unknown || Fit->second.Vals.empty())
          continue;
        bool All = true;
        for (const Value *S : Fit->second.Vals)
          if (!derivedFrom(S, Aliases, Heap, Depth + 1)) {
            All = false;
            break;
          }
        if (All)
          return true;
        continue;
      }
      if (auto *PHI = dyn_cast<PHINode>(X)) {
        for (const Value *Inc : PHI->incoming_values())
          WL.push_back(Inc);
        continue;
      }
      if (auto *Sel = dyn_cast<SelectInst>(X)) {
        WL.push_back(Sel->getTrueValue());
        WL.push_back(Sel->getFalseValue());
        continue;
      }
      if (const auto *CB = dyn_cast<CallBase>(X)) {
        bool Through = isEmptyAsm(CB);
        if (!Through)
          if (const Function *CF = CB->getCalledFunction())
            Through = CF->getName().contains("black_box");
        if (!Through)
          continue;
        for (const Value *Arg : CB->args())
          if (Arg->getType()->isPointerTy())
            WL.push_back(Arg);
      }
    }
    return false;
  }
  // drop(%tmp) after memcpy(%tmp, %src) + mem.move(%src): %tmp aliases %src,
  // so a load of %src is a load of the dropped object. A whole-object copy
  // before the drop aliases even without the fact. Chains stay short.
  void ownerAliases(const Value *Owner, Instruction *Drop, DominatorTree &DT,
                    SmallVectorImpl<const Value *> &Out) {
    const Value *Root = getUnderlyingObject(Owner);
    Out.push_back(Root);
    SmallPtrSet<const Value *, 4> Seen;
    Seen.insert(Root);
    SmallVector<const Value *, 4> WL{Root};
    Function *Fn = Drop->getFunction();
    while (!WL.empty() && Out.size() < 4) {
      const Value *Dest = WL.pop_back_val();
      for (Instruction &I : instructions(*Fn)) {
        auto *MT = dyn_cast<MemTransferInst>(&I);
        if (!MT || !DT.dominates(MT, Drop))
          continue;
        if (getUnderlyingObject(MT->getRawDest()) != Dest)
          continue;
        const Value *Src = getUnderlyingObject(MT->getRawSource());
        if (!Src || !Seen.insert(Src).second)
          continue;
        bool Moved = false;
        for (Instruction &J : instructions(*Fn)) {
          if (!memannot::isMemMoveFact(&J) || !DT.dominates(&J, Drop))
            continue;
          const Value *Slot = memannot::slotClobber(&J);
          if (Slot && getUnderlyingObject(Slot) == Src)
            Moved = true;
        }
        bool Whole = false;
        if (auto *Len = dyn_cast<ConstantInt>(MT->getLength())) {
          uint64_t N = Len->getZExtValue();
          uint64_t Need = 0;
          auto NeedOf = [&](const Value *Obj) {
            if (auto *SA = dyn_cast<AllocaInst>(Obj))
              if (auto Sz = SA->getAllocationSize(DL))
                if (!Sz->isScalable())
                  Need = std::max(Need, Sz->getFixedValue());
          };
          NeedOf(Src);
          NeedOf(Dest);
          Whole = Need && N >= Need && N >= 16;
        }
        if (!Moved && !Whole)
          continue;
        Out.push_back(Src);
        WL.push_back(Src);
      }
    }
  }
  bool slotHoldsOwner(AllocaInst *A, int64_t Off, ArrayRef<const Value *> Aliases,
                      const Value **Heap) {
    auto It = SlotStored.find({A, Off});
    if (It != SlotStored.end()) {
      for (const Value *S : It->second)
        if (derivedFrom(S, Aliases, Heap, 0))
          return true;
      return false;
    }
    // No constant-offset store (s1's %array.i). If every pointer stored into
    // it, at any index, is derived from the owner, the array itself is too.
    if (escapes(A))
      return false;
    auto Fit = Fills.find(A);
    if (Fit == Fills.end() || Fit->second.Unknown || Fit->second.Vals.empty())
      return false;
    for (const Value *S : Fit->second.Vals)
      if (!derivedFrom(S, Aliases, Heap, 0))
        return false;
    return true;
  }
  static bool isOwnerFreeCall(const CallBase &CB) {
    if (CB.getOperandBundle(memannot::TagFree) || CB.isInlineAsm())
      return false;
    if (const Function *CF = CB.getCalledFunction()) {
      StringRef N = CF->getName();
      if (N.contains("drop_in_place") || N.contains("drop_glue"))
        return true;
    }
    return memannot::isDeallocCall(CB);
  }
  // O1 inlines past drop_glue to RawVecInner::deallocate(%tmp). The callee
  // name is not special: the argument is the mem.move'd owner, or the
  // memcpy temp whose source that fact covers.
  bool takesMovedOwner(const CallBase &CB, DominatorTree &DT) {
    const Function *Fn = CB.getFunction();
    SmallVector<const Value *, 4> Moved;
    for (const Instruction &J : instructions(*Fn)) {
      if (!memannot::isMemMoveFact(&J) || !DT.dominates(&J, &CB))
        continue;
      if (const Value *Slot = memannot::slotClobber(&J))
        Moved.push_back(getUnderlyingObject(Slot));
    }
    if (Moved.empty())
      return false;
    for (const Value *Arg : CB.args()) {
      if (!DL.isFatPointer(Arg->getType()))
        continue;
      const Value *U = getUnderlyingObject(Arg);
      for (const Value *Mv : Moved)
        if (U == Mv)
          return true;
      for (const Instruction &I : instructions(*Fn)) {
        auto *MT = dyn_cast<MemTransferInst>(&I);
        if (!MT || !DT.dominates(MT, &CB))
          continue;
        if (getUnderlyingObject(MT->getRawDest()) != U)
          continue;
        const Value *Src = getUnderlyingObject(MT->getRawSource());
        for (const Value *Mv : Moved)
          if (Src == Mv)
            return true;
      }
    }
    return false;
  }

  // if (tag(c) && base(c) - Lo <u Len) slot = cleartag(c)
  void checkAndClear(IRBuilder<> &B, Slot S, Value *Lo, Value *Len,
                     StringRef RangeSec) {
    Type *CapTy = PointerType::get(M.getContext(), 200);
    Value *P = S.Off ? B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), S.A, S.Off) : S.A;
    LoadInst *C = B.CreateAlignedLoad(CapTy, P, Align(16), "cheri.inv.cap");
    Value *T = B.CreateCall(decl(Intrinsic::cheri_cap_tag_get), {C});
    Value *Bs = B.CreateCall(decl(Intrinsic::cheri_cap_base_get, {B.getInt64Ty()}), {C});
    Value *In = B.CreateICmpULT(B.CreateSub(Bs, Lo), Len);
    Value *Kill = B.CreateAnd(T, In);
    Value *Cl = B.CreateCall(decl(Intrinsic::cheri_cap_tag_clear), {C});
    markClear(B.CreateAlignedStore(B.CreateSelect(Kill, Cl, C), P, Align(16)),
              RangeSec);
    ++RangeChecks;
  }

  // ---- R5 (D36): loan-end invalidation ------------------------------------
  // A loan slot is a frame cap slot whose every capability store carries the
  // rustc slot fact !mem.loan with a common loan id L, and which nothing else
  // can write (no overlapping non-capability store, memory intrinsic or call,
  // and the alloca does not escape). At L's last use nothing can read the
  // reference any more (borrowck), so the slot is nulled right after it.
  struct LoanSlot {
    SmallVector<StoreInst *, 2> Stores;
    SmallVector<memannot::LoanRef, 2> Ids; // common to every store
    SmallVector<Instruction *, 2> Clears;
    bool OK = true;
  };
  MapVector<std::pair<AllocaInst *, int64_t>, LoanSlot> LS;

  static bool refsOverlap(ArrayRef<memannot::LoanRef> A,
                          ArrayRef<memannot::LoanRef> B) {
    for (const memannot::LoanRef &X : A)
      for (const memannot::LoanRef &Y : B)
        if (X.sameCopy(Y))
          return true;
    return false;
  }

  void collectLoanSlots(Function &F) {
    LS.clear();
    BadWhy.clear();
    unsigned LoanKind = M.getContext().getMDKindID(memannot::LoanMD);
    SmallPtrSet<AllocaInst *, 8> Bad;
    for (Instruction &I : instructions(F)) {
      if (auto *SI = dyn_cast<StoreInst>(&I)) {
        int64_t Off = 0;
        Value *Base = GetPointerBaseWithConstantOffset(SI->getPointerOperand(), Off, DL);
        auto *A = dyn_cast_or_null<AllocaInst>(Base);
        if (!A) {
          if (auto *U = dyn_cast<AllocaInst>(getUnderlyingObject(SI->getPointerOperand()))) {
            Bad.insert(U); // variable offset: may hit any slot
            BadWhy[U] = "var-offset-store";
          }
          continue;
        }
        MDNode *N = SI->getMetadata(LoanKind);
        if (N)
          ++LoanFacts;
        if (DL.isFatPointer(SI->getValueOperand()->getType()) && Off >= 0 && Off % 16 == 0) {
          LoanSlot &L = LS[{A, Off}];
          SmallVector<memannot::LoanRef, 2> Ids;
          memannot::appendLoanRefs(N, Ids);
          if (Ids.empty())
            L.OK = false;
          else if (L.Stores.empty())
            L.Ids = Ids;
          else
            erase_if(L.Ids, [&](const memannot::LoanRef &X) {
              return !any_of(Ids, [&](const memannot::LoanRef &Y) {
                return X.sameCopy(Y);
              });
            });
          L.Stores.push_back(SI);
          continue;
        }
        // A non-capability store overlapping a slot of A.
        uint64_t Sz = DL.getTypeStoreSize(SI->getValueOperand()->getType()).getKnownMinValue();
        for (int64_t O = (Off / 16) * 16; O < Off + (int64_t)Sz; O += 16)
          LS[{A, O}].OK = false;
        continue;
      }
      if (isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I)) {
        Value *P = isa<AtomicRMWInst>(I) ? cast<AtomicRMWInst>(I).getPointerOperand()
                                         : cast<AtomicCmpXchgInst>(I).getPointerOperand();
        if (auto *U = dyn_cast<AllocaInst>(getUnderlyingObject(P))) {
          Bad.insert(U);
          BadWhy[U] = "atomic";
        }
        continue;
      }
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        if (CB->isLifetimeStartOrEnd() || isa<DbgInfoIntrinsic>(CB) ||
            (InvAsmNoEscape && isEmptyAsm(CB)) || memannot::isMemFact(CB))
          continue;
        for (Value *Arg : CB->args())
          if (Arg->getType()->isPointerTy())
            if (auto *U = dyn_cast<AllocaInst>(getUnderlyingObject(Arg))) {
              Bad.insert(U); // memcpy/memset destination or a callee
              if (BadWhy[U].empty())
                BadWhy[U] = (Twine("call:") + (CB->getCalledFunction() ? CB->getCalledFunction()->getName() : StringRef("indirect"))).str();
            }
      }
    }
    for (auto &[K, L] : LS) {
      bool HadFact = any_of(L.Stores, [&](StoreInst *S) { return S->getMetadata(LoanKind); });
      const char *Why = !L.OK ? "untagged-or-overlap" : nullptr;
      if (!Why && Bad.count(K.first) && BadWhy.lookup(K.first).empty())
        Why = "bad";
      std::string BW = Bad.count(K.first) ? BadWhy.lookup(K.first) : "";
      if (!Why && !BW.empty() && !(InvLoanEscape && StringRef(BW).starts_with("call:") &&
                                            !StringRef(BW).starts_with("call:llvm.")))
        Why = BW.c_str();
      if (!Why && L.Ids.empty())
        Why = "no-common-id";
      if (!Why && L.Stores.empty())
        Why = "no-stores";
      if (!Why && !InvLoanEscape && escapes(K.first))
        Why = "escapes";
      if (!Why && InvLoanEscape && (!BW.empty() || escapes(K.first)))
        ++LoanEscaped;
      if (Why)
        L.OK = false;
      if (L.OK)
        ++LoanSlots;
      if (InvLoanDebug && HadFact)
        errs() << "loan-slot " << F.getName() << " " << K.first->getName() << "+"
               << K.second << " stores=" << L.Stores.size() << ": "
               << (Why ? Why : "OK") << "\n";
    }
  }
  DenseMap<AllocaInst *, std::string> BadWhy;

  // Capability value to clear at this last-use. Prefer the pointer the
  // carrier actually uses: that is the copy which may sit in a callee-saved
  // register or have been spilled. Otherwise the value stored into the slot.
  Value *loanCapValue(LoanSlot &L, Instruction *C, Instruction *At,
                      DominatorTree &DT) {
    const Value *Slot = nullptr;
    if (!L.Stores.empty())
      Slot = getUnderlyingObject(L.Stores.front()->getPointerOperand());
    auto Usable = [&](Value *V) {
      if (!V || !V->getType()->isPointerTy() || isa<Constant>(V))
        return false;
      if (Slot && getUnderlyingObject(V) == Slot)
        return false;
      if (auto *I = dyn_cast<Instruction>(V))
        return DT.dominates(I, At);
      return isa<Argument>(V);
    };
    if (auto *LI = dyn_cast<LoadInst>(C))
      if (LI->getType()->isPointerTy() && Slot &&
          getUnderlyingObject(LI->getPointerOperand()) == Slot &&
          DT.dominates(LI, At))
        return LI;
    if (Value *P = getLoadStorePointerOperand(C))
      if (Usable(P))
        return P;
    if (auto *CB = dyn_cast<CallBase>(C))
      for (Value *A : CB->args())
        if (Usable(A))
          return A;
    Value *Best = nullptr;
    const Instruction *BestAt = nullptr;
    for (StoreInst *S : L.Stores) {
      Value *V = S->getValueOperand();
      if (!Usable(V))
        continue;
      const Instruction *Where = dyn_cast<Instruction>(V);
      if (!Best || (Where && (!BestAt || DT.dominates(BestAt, Where)))) {
        Best = V;
        BestAt = Where;
      }
    }
    return Best;
  }

  // M6.1 D91/D92. Root plus dominating copies of that capability: bitcast,
  // addrspacecast, freeze, GEP, a phi or select whose incoming caps are all
  // already copies, and an empty inline asm that returns its pointer operand.
  // Bound: 8 values and 32 users. A phi/select that mixes in another object
  // is left alone (the register at the merge is not this capability on every
  // path).
  bool fatCap(const Value *V) const {
    return V && !isa<Constant>(V) && DL.isFatPointer(V->getType());
  }
  bool dominatesAt(const Value *V, Instruction *At, DominatorTree &DT) const {
    if (const auto *I = dyn_cast<Instruction>(V))
      return DT.dominates(I, At);
    return isa<Argument>(V);
  }
  // Trunc is set when the copy walk hits its bound, so a missed user is
  // treated as an escape rather than dropped.
  void capCopies(Value *Root, Instruction *At, DominatorTree &DT,
                 SmallVectorImpl<Value *> &Out, bool &Trunc) {
    Trunc = false;
    if (!At || !fatCap(Root) || !dominatesAt(Root, At, DT))
      return;
    SmallPtrSet<Value *, 16> In;
    SmallVector<Value *, 8> Wave;
    auto Push = [&](Value *V) {
      if (!fatCap(V) || !dominatesAt(V, At, DT))
        return;
      if (Out.size() >= 8) {
        Trunc = true;
        return;
      }
      if (!In.insert(V).second)
        return;
      Out.push_back(V);
      Wave.push_back(V);
    };
    Push(Root);
    unsigned SeenUsers = 0;
    while (!Wave.empty() && Out.size() < 8 && SeenUsers < 32) {
      Value *V = Wave.pop_back_val();
      for (User *U : V->users()) {
        if (Out.size() >= 8 || SeenUsers >= 32) {
          Trunc = true;
          break;
        }
        ++SeenUsers;
        auto *I = dyn_cast<Instruction>(U);
        if (!I || !fatCap(I) || !dominatesAt(I, At, DT))
          continue;
        bool Take = false;
        if (isa<BitCastInst>(I) || isa<AddrSpaceCastInst>(I) ||
            isa<FreezeInst>(I) || isa<GetElementPtrInst>(I))
          Take = true;
        else if (auto *PN = dyn_cast<PHINode>(I))
          Take = any_of(PN->incoming_values(),
                        [&](Value *Inc) { return In.count(Inc); }) &&
                 all_of(PN->incoming_values(), [&](Value *Inc) {
                   return isa<UndefValue>(Inc) || In.count(Inc);
                 });
        else if (auto *Sel = dyn_cast<SelectInst>(I))
          Take = (In.count(Sel->getTrueValue()) ||
                  In.count(Sel->getFalseValue())) &&
                 (isa<UndefValue>(Sel->getTrueValue()) ||
                  In.count(Sel->getTrueValue())) &&
                 (isa<UndefValue>(Sel->getFalseValue()) ||
                  In.count(Sel->getFalseValue()));
        else if (auto *CB = dyn_cast<CallBase>(I))
          if (InvAsmNoEscape && isEmptyAsm(CB)) {
            bool Any = false, All = true;
            for (Value *A : CB->args()) {
              if (!A->getType()->isPointerTy())
                continue;
              if (In.count(A))
                Any = true;
              else
                All = false;
            }
            Take = Any && All;
          }
        if (Take)
          Push(I);
      }
    }
  }
  static bool realCall(const Instruction &I) {
    const auto *CB = dyn_cast<CallBase>(&I);
    return CB && !CB->isInlineAsm() &&
           CB->getIntrinsicID() == Intrinsic::not_intrinsic;
  }
  // Blocks that contain a real call, or can reach one. Built per function.
  DenseSet<BasicBlock *> CallReach;
  void buildCallReach(Function &F) {
    CallReach.clear();
    SmallVector<BasicBlock *, 16> Work;
    for (BasicBlock &BB : F)
      for (Instruction &I : BB)
        if (realCall(I)) {
          Work.push_back(&BB);
          break;
        }
    while (!Work.empty()) {
      BasicBlock *BB = Work.pop_back_val();
      if (!CallReach.insert(BB).second)
        continue;
      for (BasicBlock *P : predecessors(BB))
        Work.push_back(P);
    }
  }
  // D94. A callee after this point can save a callee-saved register that
  // still holds the cap. With no later call, the epilogue restores the
  // incoming register before any other function runs, so a dead address
  // does not need a clear (and adding one forces a save).
  bool callAfter(Instruction *E) const {
    BasicBlock *BB = E->getParent();
    for (auto It = std::next(E->getIterator()); It != BB->end(); ++It)
      if (realCall(*It))
        return true;
    for (BasicBlock *S : successors(BB))
      if (CallReach.count(S))
        return true;
    return false;
  }
  // 0 loan/free, 1 scope that escapes, 2 scope that does not.
  static constexpr unsigned KindLoanFree = 0;
  static constexpr unsigned KindScopeEscape = 1;
  static constexpr unsigned KindScopeLocal = 2;
  // Real heap mem.free only: preserve bits but revoke a live register.
  static constexpr unsigned KindHeapFree = 3;

  // D104. PHIs must stay grouped at the top of the block. A last use that is
  // a PHI (or the next instruction, which is still a PHI) is not a valid
  // insertion point. The first non-PHI is after every PHI, so it is still
  // after that use.
  static Instruction *afterPhiGroup(Instruction *At) {
    if (!At || !isa<PHINode>(At))
      return At;
    return At->getParent()->getFirstNonPHI();
  }
  void emitOne(IRBuilder<> &B, Value *V, Instruction *At, unsigned Kind,
               unsigned &Counter) {
    At = afterPhiGroup(At);
    if (!At)
      return;
    // One invalidate of this value and kind per block. A scope end that is
    // visited again, or several copies that share this value, must not stack
    // identical calls between (or after) the PHIs.
    for (Instruction &I : *At->getParent()) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->getIntrinsicID() != Intrinsic::cheri_cap_invalidate ||
          CB->arg_size() < 2 || CB->getArgOperand(0) != V)
        continue;
      if (auto *K = dyn_cast<ConstantInt>(CB->getArgOperand(1)))
        if (K->getZExtValue() == Kind)
          return;
    }
    B.SetInsertPoint(At);
    B.CreateCall(decl(Intrinsic::cheri_cap_invalidate),
                 {V, B.getInt32(Kind)});
    ++Counter;
  }
  // Latest use of V that dominates End, ignoring lifetime markers and the
  // invalidate itself. The pseudo goes immediately after this use so the
  // live range does not stretch to lifetime.end across a later call (D100).
  Instruction *latestUse(Value *V, Instruction *End, DominatorTree &DT) const {
    Instruction *Best = nullptr;
    for (User *U : V->users()) {
      auto *I = dyn_cast<Instruction>(U);
      if (!I || I == End || isa<DbgInfoIntrinsic>(I))
        continue;
      if (auto *CB = dyn_cast<CallBase>(I)) {
        if (CB->isLifetimeStartOrEnd() ||
            CB->getIntrinsicID() == Intrinsic::cheri_cap_invalidate)
          continue;
      }
      if (!DT.dominates(I, End))
        continue;
      if (!Best || DT.dominates(Best, I))
        Best = I;
    }
    return Best;
  }
  static bool memIntrinsic(const CallBase &CB) {
    switch (CB.getIntrinsicID()) {
    case Intrinsic::memcpy:
    case Intrinsic::memcpy_inline:
    case Intrinsic::memset:
    case Intrinsic::memset_inline:
    case Intrinsic::memmove:
      return true;
    default:
      return false;
    }
  }
  // D99. The address leaves this function: passed to a real call, stored,
  // returned, or handed to something that is not a local use of the memory.
  // memcpy/memset and an empty asm do not capture it. A truncated copy walk
  // counts as escape so a missed user is not treated as local.
  bool allocaEscapes(ArrayRef<Value *> Copies, bool Trunc) const {
    if (Trunc)
      return true;
    SmallPtrSet<const Value *, 8> In;
    for (Value *V : Copies)
      In.insert(V);
    for (Value *V : Copies) {
      for (User *U : V->users()) {
        auto *I = dyn_cast<Instruction>(U);
        if (!I)
          continue;
        if (auto *SI = dyn_cast<StoreInst>(I)) {
          if (In.count(SI->getValueOperand()))
            return true;
          continue;
        }
        if (isa<ReturnInst>(I))
          return true;
        if (auto *CB = dyn_cast<CallBase>(I)) {
          if (CB->isLifetimeStartOrEnd() || isa<DbgInfoIntrinsic>(CB) ||
              CB->getIntrinsicID() == Intrinsic::cheri_cap_invalidate)
            continue;
          if (InvAsmNoEscape && isEmptyAsm(CB))
            continue;
          if (memIntrinsic(*CB))
            continue;
          for (Value *A : CB->args())
            if (In.count(A))
              return true;
          continue;
        }
        if (isa<LoadInst>(I) || isa<AtomicRMWInst>(I) || isa<ICmpInst>(I) ||
            isa<PtrToIntInst>(I) || isa<GetElementPtrInst>(I) ||
            isa<BitCastInst>(I) || isa<AddrSpaceCastInst>(I) ||
            isa<FreezeInst>(I) || isa<PHINode>(I) || isa<SelectInst>(I))
          continue;
        if (auto *CX = dyn_cast<AtomicCmpXchgInst>(I)) {
          if (CX->getPointerOperand() == V)
            continue;
          return true;
        }
        return true;
      }
    }
    return false;
  }
  // D97 decides at the physical register whether this use is a kill. Loan
  // and free pass kind 0. Scope passes 1 or 2 (D99).
  void emitCapRegs(IRBuilder<> &B, Value *Root, Instruction *At,
                   DominatorTree &DT, unsigned &Counter) {
    emitCapRegsKind(B, Root, At, DT, Counter, KindLoanFree);
  }
  void emitCapRegsKind(IRBuilder<> &B, Value *Root, Instruction *At,
                       DominatorTree &DT, unsigned &Counter, unsigned Kind) {
    if (!InvCapReg)
      return;
    SmallVector<Value *, 8> Vs;
    bool Trunc = false;
    capCopies(Root, At, DT, Vs, Trunc);
    if (Kind == KindScopeLocal && allocaEscapes(Vs, Trunc))
      Kind = KindScopeEscape;
    for (Value *V : Vs) {
      // Loan and free stay at At: after the call and after the range-check
      // loads inserted at the same point. Moving them earlier breaks the
      // free sequence and can clear a register the call still needs.
      if (Kind == KindLoanFree || Kind == KindHeapFree) {
        emitOne(B, V, At, Kind, Counter);
        continue;
      }
      Instruction *U = latestUse(V, At, DT);
      // Loan, free, and an escaping scope still name a copy that has no
      // further use: a pinned register can hold the capability with no
      // other instruction reading it. A local scope object does not.
      if (!U && Kind == KindScopeLocal)
        continue;
      // After the last real use when that use is before End, so the live
      // range is not stretched across a later call. With no such use, End
      // itself is the point.
      Instruction *Ins = At;
      if (U && !U->isTerminator())
        if (Instruction *N = U->getNextNode())
          Ins = N;
      emitOne(B, V, Ins, Kind, Counter);
    }
  }

  // [LLM-generated] M7.1a. Resolve "mem.move"'s operand to one frame slot:
  // an alloca at a constant, non-negative, 16-byte-aligned offset. A variable
  // index, a heap/argument/global address, poison, or a misaligned offset is
  // not a slot this pass can null.
  bool frameSlot(Value *P, AllocaInst *&A, int64_t &Off) const {
    A = nullptr;
    Off = 0;
    if (!P || !P->getType()->isPointerTy())
      return false;
    Value *Base = GetPointerBaseWithConstantOffset(P, Off, DL);
    A = dyn_cast<AllocaInst>(Base);
    return A && Off >= 0 && Off % 16 == 0;
  }
  bool isThisSlot(Value *P, AllocaInst *A, int64_t Off) const {
    AllocaInst *B = nullptr;
    int64_t O = 0;
    return frameSlot(P, B, O) && B == A && O == Off;
  }

  // B2b: a GlobalVariable (or a constant GEP of one, or a GlobalAlias
  // of one) is a process-lifetime ready dest. Functions are not dests.
  // Offset must be cap-aligned, same as a frame slot.
  bool staticSlot(Value *P, GlobalVariable *&GV, int64_t &Off) const {
    GV = nullptr;
    Off = 0;
    if (!P || !P->getType()->isPointerTy())
      return false;
    Value *Base = GetPointerBaseWithConstantOffset(P, Off, DL);
    Base = peelRepresent(Base);
    if (!Base)
      return false;
    if (auto *A = dyn_cast<GlobalAlias>(Base))
      Base = A->getAliaseeObject();
    Base = peelRepresent(Base);
    GV = dyn_cast<GlobalVariable>(Base);
    return GV && Off >= 0 && Off % 16 == 0;
  }
  // A Vec move passes the slot itself to the callee. That call is the move
  // even though it does not load the owner into a register.
  bool callTakesSlot(const Instruction *I, AllocaInst *A, int64_t Off) const {
    auto *CB = dyn_cast<CallBase>(I);
    if (!CB || memannot::isMemFact(CB) || CB->isLifetimeStartOrEnd())
      return false;
    for (Value *Arg : CB->args())
      if (isThisSlot(Arg, A, Off))
        return true;
    return false;
  }
  // Last write of the slot in this block before the fact, if that write is
  // not followed by a move-out of the slot itself. A move-out is a load of
  // the slot (Box: the fact follows the load) or a call that takes the slot
  // (Vec: the fact follows that call, including a memcpy that copies it out).
  // A later use of the value that was stored is not a move-out: that SSA
  // value can still be live while the slot is copied (from_elem fills the
  // buffer from the same cap it stored). Treating it as one justified a null
  // of a slot the memcpy had not read yet. A store with no slot move-out
  // still occupies the slot at the fact. No store in this block is not a
  // re-init (the owner store may be in a predecessor).
  bool reinitBefore(Instruction *Fact, AllocaInst *A, int64_t Off) const {
    Instruction *Last = nullptr;
    for (Instruction &I : *Fact->getParent()) {
      if (&I == Fact)
        break;
      Value *Ptr = nullptr;
      if (auto *SI = dyn_cast<StoreInst>(&I))
        Ptr = SI->getPointerOperand();
      else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I))
        Ptr = RMW->getPointerOperand();
      else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I))
        Ptr = CX->getPointerOperand();
      if (!Ptr || !isThisSlot(Ptr, A, Off))
        continue;
      Last = &I;
    }
    if (!Last)
      return false;
    for (Instruction *I = Last->getNextNode(); I && I != Fact;
         I = I->getNextNode()) {
      if (isa<DbgInfoIntrinsic>(I))
        continue;
      if (auto *LI = dyn_cast<LoadInst>(I))
        if (isThisSlot(LI->getPointerOperand(), A, Off))
          return false;
      if (callTakesSlot(I, A, Off))
        return false;
    }
    return true;
  }
  // Pointer into A, or the address of A itself. A loaded capability is not
  // this: getUnderlyingObject does not look through the load.
  bool derivedFrom(const Value *P, const AllocaInst *A) const {
    return P && P->getType()->isPointerTy() && getUnderlyingObject(P) == A;
  }
  // [Start, Start+Len) overlaps the 16 bytes this fact would null. An unknown
  // length or a non-constant offset into A may overlap.
  bool overlapsNull(const Value *P, const AllocaInst *A, int64_t Off,
                    std::optional<uint64_t> Len) const {
    if (!derivedFrom(P, A))
      return false;
    int64_t O = 0;
    if (GetPointerBaseWithConstantOffset(P, O, DL) != A)
      return true;
    if (O >= Off + 16)
      return false;
    if (!Len)
      return true;
    return O + (int64_t)*Len > Off;
  }
  bool coversNull(const Value *P, const AllocaInst *A, int64_t Off,
                  uint64_t Len) const {
    if (!derivedFrom(P, A))
      return false;
    int64_t O = 0;
    if (GetPointerBaseWithConstantOffset(P, O, DL) != A)
      return false;
    return O <= Off && O + (int64_t)Len >= Off + 16;
  }
  static std::optional<uint64_t> constLen(const Value *V) {
    if (auto *C = dyn_cast<ConstantInt>(V))
      if (C->getBitWidth() <= 64)
        return C->getZExtValue();
    return std::nullopt;
  }
  // The only misplacement we have seen is a consuming copy-out after the
  // fact: memcpy/memmove whose source still overlaps the bytes we would null.
  // A plain load, an atomic read, a call that takes the slot, or an escaping
  // use is the use-after-move the null exists to trap, not a reason to skip.
  bool copyOutOfSlot(const Instruction *I, AllocaInst *A, int64_t Off) const {
    auto *MT = dyn_cast<MemTransferInst>(I);
    if (!MT)
      return false;
    return overlapsNull(MT->getRawSource(), A, Off, constLen(MT->getLength()));
  }
  // A write that replaces every byte the null would clear. Later reads see
  // the new value. An unknown size is not a re-init.
  bool reinitsSlot(const Instruction *I, AllocaInst *A, int64_t Off) const {
    if (auto *SI = dyn_cast<StoreInst>(I)) {
      if (derivedFrom(SI->getValueOperand(), A))
        return false;
      TypeSize Sz = DL.getTypeStoreSize(SI->getValueOperand()->getType());
      if (Sz.isScalable())
        return false;
      return coversNull(SI->getPointerOperand(), A, Off, Sz.getFixedValue());
    }
    if (auto *MS = dyn_cast<MemSetInst>(I)) {
      auto N = constLen(MS->getLength());
      return N && coversNull(MS->getRawDest(), A, Off, *N);
    }
    if (auto *MT = dyn_cast<MemTransferInst>(I)) {
      if (overlapsNull(MT->getRawSource(), A, Off, constLen(MT->getLength())))
        return false;
      auto N = constLen(MT->getLength());
      return N && coversNull(MT->getRawDest(), A, Off, *N);
    }
    return false;
  }
  // True when a memcpy/memmove source that overlaps the nulled bytes is
  // reachable after Fact and before a store that covers them. The rest of
  // the block is scanned, then every successor. A backedge re-scans only the
  // prefix of this block (instructions before the fact) for that copy-out.
  bool copyOutAfter(Instruction *Fact, AllocaInst *A, int64_t Off) const {
    Instruction *Start = Fact->getNextNode();
    if (!Start)
      return false;
    BasicBlock *FactBB = Fact->getParent();
    // 1: copy-out, 0: covering re-init ends this path, -1: fell off the range.
    auto Scan = [&](Instruction *From, Instruction *Stop) -> int {
      for (Instruction *I = From; I && I != Stop; I = I->getNextNode()) {
        if (copyOutOfSlot(I, A, Off))
          return 1;
        if (reinitsSlot(I, A, Off))
          return 0;
      }
      return -1;
    };
    SmallPtrSet<BasicBlock *, 8> Queued;
    SmallVector<std::pair<BasicBlock *, Instruction *>, 8> WL;
    Queued.insert(FactBB);
    WL.push_back({FactBB, Start});
    while (!WL.empty()) {
      auto [BB, From] = WL.pop_back_val();
      int R = Scan(From, nullptr);
      if (R == 1)
        return true;
      if (R == 0)
        continue;
      for (BasicBlock *S : successors(BB)) {
        if (!Queued.insert(S).second) {
          if (S == FactBB && Scan(&*FactBB->begin(), Fact) == 1)
            return true;
          continue;
        }
        WL.push_back({S, &*S->begin()});
      }
    }
    return false;
  }
  // Capability still holding the moved-from value. Prefer the latest load of
  // the slot before the fact (the reload that was moved), else the value of
  // the latest store. The slot address itself is not that capability.
  Value *moveCap(Instruction *Fact, AllocaInst *A, int64_t Off,
                 DominatorTree &DT) const {
    Instruction *Best = nullptr;
    Value *Cap = nullptr;
    auto Consider = [&](Instruction *Where, Value *V) {
      if (!V || !DL.isFatPointer(V->getType()) || isa<Constant>(V))
        return;
      if (!isa<LoadInst>(V) && getUnderlyingObject(V) == A)
        return;
      if (!DT.dominates(Where, Fact))
        return;
      if (Best && !DT.dominates(Best, Where))
        return;
      Best = Where;
      Cap = V;
    };
    for (Instruction &I : *Fact->getParent()) {
      if (&I == Fact)
        break;
      if (auto *LI = dyn_cast<LoadInst>(&I)) {
        if (isThisSlot(LI->getPointerOperand(), A, Off))
          Consider(LI, LI);
      } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
        if (isThisSlot(SI->getPointerOperand(), A, Off))
          Consider(SI, SI->getValueOperand());
      }
    }
    return Cap;
  }
  // Box: the fact is the instruction after the load, and the call that
  // receives the register is still ahead. Invalidating at the fact would be
  // before that use, and the post-RA pass drops a pseudo whose register is
  // still live (no spill null either). Put the pseudo after the last use of
  // the cap in this block. Vec: the fact is already after the call, so the
  // cap usually has no later use and the pseudo stays at the fact.
  Instruction *invalidateAt(Value *Cap, Instruction *Fact) const {
    Instruction *Last = nullptr;
    if (Cap) {
      for (User *U : Cap->users()) {
        auto *I = dyn_cast<Instruction>(U);
        if (!I || I == Fact || isa<DbgInfoIntrinsic>(I))
          continue;
        if (I->getParent() != Fact->getParent() || !Fact->comesBefore(I))
          continue;
        if (!Last || Last->comesBefore(I))
          Last = I;
      }
    }
    if (Last) {
      if (!Last->isTerminator())
        if (Instruction *N = Last->getNextNode())
          return N;
      return Last;
    }
    return Fact->getNextNode();
  }
  // [LLM-generated] M7.1a. At each "mem.move"(slot), null the slot and
  // invalidate one copy of the capability that was in it (kind 0, the
  // loan/free class: the post-RA pass spills the same way). The null is the
  // next instruction after the fact. Escaping does not skip the clear. The
  // free log is not consulted.
  //
  // rustc places the fact immediately after the move. For Box that is after
  // the load and before the call that takes the register, so the null is
  // before that call and the register clear is after it. For Vec the slot is
  // the call argument, so the fact (and the null) follow the call.
  //
  // Ignored when the operand is not a constant-offset frame slot, the slot's
  // lifetime has already ended, or the same block re-initialized it before
  // the fact (reinitBefore). A memcpy/memmove whose source overlaps the slot
  // and is reachable after the fact, before a covering store, skips the null:
  // that is the early-fact misplacement. A later plain load is the
  // use-after-move the null exists to trap. A re-init store after the fact
  // overwrites the null.
  void moveClears(Function &F, DominatorTree &DT) {
    struct Act {
      CallBase *Fact;
      Value *Ptr;
      Value *Cap;
      Instruction *CapAt;
    };
    SmallVector<Act, 4> Acts;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || !memannot::isMemMoveFact(CB))
        continue;
      auto OB = CB->getOperandBundle(memannot::TagMove);
      if (!OB || OB->Inputs.empty())
        continue;
      Value *P = OB->Inputs[0];
      AllocaInst *A = nullptr;
      int64_t Off = 0;
      if (!frameSlot(P, A, Off) || !DL.isFatPointer(P->getType()))
        continue;
      if (!liveAt(A, CB, DT))
        continue;
      // A consuming copy-out after the fact means the slot is still live.
      // A later load does not: safe Rust does not read a moved-from place,
      // so that load is the use-after-move this null is for.
      if (copyOutAfter(CB, A, Off)) {
        ++MoveNullSkippedLive;
        continue;
      }
      if (reinitBefore(CB, A, Off))
        continue;
      Value *Cap = moveCap(CB, A, Off, DT);
      Acts.push_back({CB, P, Cap, invalidateAt(Cap, CB)});
    }
    IRBuilder<> B(M.getContext());
    for (Act &A : Acts) {
      Instruction *At = A.Fact->getNextNode();
      if (!At)
        continue;
      B.SetInsertPoint(At);
      auto *S = B.CreateAlignedStore(
          ConstantPointerNull::get(cast<PointerType>(A.Ptr->getType())), A.Ptr,
          Align(16), InvVolatile);
      markClear(S, "cheri_inv_move");
      ++MoveNulls;
      if (!InvCapReg || !A.Cap || !A.CapAt)
        continue;
      // The null was inserted before At. A clear that belongs at At must
      // follow that null, not precede it.
      Instruction *CapAt = A.CapAt == At ? At : A.CapAt;
      if (CapAt->getParent() != A.Fact->getParent())
        continue;
      B.SetInsertPoint(CapAt);
      B.CreateCall(decl(Intrinsic::cheri_cap_invalidate),
                   {A.Cap, B.getInt32(KindLoanFree)});
    }
  }

  // [LLM-generated] M7.1b. A mem.loan_into fact is live at a last use of its id
  // when the fact dominates that point, the owner slot's lifetime has not
  // ended, no mem.move of the slot sits between them, and the buffer currently
  // in the slot was not passed to mem.free without a later store. The scan
  // re-reads the slot (grow/realloc) and walks [base, base+length) by 16.
  // M7.1d A: an intervening mem.move is not a skip when the buffer is still
  // live, rustc did not re-establish the same id after the last move, and
  // the loan is a capability. The scan then uses the still-named carrier
  // (memcpy dest, or the slot if it was re-inited) or the buffer cap itself.
  bool dominatesBetween(Instruction *From, Instruction *Mid, Instruction *To,
                        DominatorTree &DT) const {
    return From != Mid && Mid != To && DT.dominates(From, Mid) &&
           DT.dominates(Mid, To);
  }
  bool loadFromSlot(Value *P, AllocaInst *A, int64_t Off) const {
    SmallPtrSet<Value *, 8> Seen;
    SmallVector<Value *, 4> Work{P};
    while (!Work.empty()) {
      Value *X = Work.pop_back_val()->stripPointerCasts();
      if (!Seen.insert(X).second)
        continue;
      if (auto *L = dyn_cast<LoadInst>(X))
        if (isThisSlot(L->getPointerOperand(), A, Off))
          return true;
      if (auto *G = dyn_cast<GetElementPtrInst>(X))
        Work.push_back(G->getPointerOperand());
    }
    return false;
  }
  bool storeToSlotBetween(Instruction *From, Instruction *To, AllocaInst *A,
                          int64_t Off, DominatorTree &DT) const {
    for (Instruction &I : instructions(*From->getFunction())) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !isThisSlot(SI->getPointerOperand(), A, Off))
        continue;
      if (dominatesBetween(From, SI, To, DT))
        return true;
    }
    return false;
  }
  // The value in the slot at Free was passed to this mem.free, and nothing
  // stored a new buffer before the last use.
  bool freesThisBuffer(CallBase *Free, AllocaInst *A, int64_t Off,
                       Instruction *At, DominatorTree &DT) const {
    auto OB = Free->getOperandBundle(memannot::TagFree);
    if (!OB || OB->Inputs.empty())
      return false;
    Value *P = OB->Inputs[0];
    bool This = loadFromSlot(P, A, Off);
    if (!This)
      for (User *U : P->users()) {
        auto *SI = dyn_cast<StoreInst>(U);
        if (!SI || SI->getValueOperand() != P)
          continue;
        if (!isThisSlot(SI->getPointerOperand(), A, Off))
          continue;
        if (!DT.dominates(SI, Free))
          continue;
        if (!storeToSlotBetween(SI, Free, A, Off, DT))
          This = true;
      }
    return This && !storeToSlotBetween(Free, At, A, Off, DT);
  }
  bool loanValAvailable(Value *V, Instruction *At, DominatorTree &DT) const {
    if (!V || isa<UndefValue>(V) || !V->getType()->isPointerTy())
      return false;
    if (auto *I = dyn_cast<Instruction>(V))
      return DT.dominates(I, At);
    return true;
  }

  bool isMemcpyLike(const Instruction *I, Value *&Dst, Value *&Src) const {
    auto *CB = dyn_cast<CallBase>(I);
    if (!CB)
      return false;
    Intrinsic::ID Id = CB->getIntrinsicID();
    if (Id != Intrinsic::memcpy && Id != Intrinsic::memmove)
      return false;
    if (CB->arg_size() < 2)
      return false;
    Dst = CB->getArgOperand(0);
    Src = CB->getArgOperand(1);
    return true;
  }
  // The latest instruction that stores to or loads a fat pointer from this
  // slot and dominates At. Same-block later wins; otherwise dominance.
  Instruction *latestDominating(Instruction *Best, Instruction *I,
                                Instruction *At, DominatorTree &DT) const {
    if (!I || I == At || !DT.dominates(I, At))
      return Best;
    if (!Best)
      return I;
    if (DT.dominates(Best, I))
      return I;
    if (!DT.dominates(I, Best) && Best->getParent() == I->getParent() &&
        Best->comesBefore(I))
      return I;
    return Best;
  }
  StoreInst *lastStoreToSlot(AllocaInst *A, int64_t Off, Instruction *At,
                             DominatorTree &DT) const {
    StoreInst *Best = nullptr;
    for (Instruction &I : instructions(*At->getFunction())) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !isThisSlot(SI->getPointerOperand(), A, Off))
        continue;
      Best = dyn_cast_or_null<StoreInst>(latestDominating(Best, SI, At, DT));
    }
    return Best;
  }
  Value *lastCapFromSlot(AllocaInst *A, int64_t Off, Instruction *At,
                         DominatorTree &DT) const {
    Value *BestV = nullptr;
    Instruction *BestI = nullptr;
    for (Instruction &I : instructions(*At->getFunction())) {
      if (auto *LI = dyn_cast<LoadInst>(&I)) {
        if (!isThisSlot(LI->getPointerOperand(), A, Off))
          continue;
        if (!DL.isFatPointer(LI->getType()))
          continue;
        Instruction *N = latestDominating(BestI, LI, At, DT);
        if (N == LI) {
          BestI = LI;
          BestV = LI;
        }
      } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
        if (!isThisSlot(SI->getPointerOperand(), A, Off))
          continue;
        Value *V = SI->getValueOperand();
        if (!V->getType()->isPointerTy() || !DL.isFatPointer(V->getType()))
          continue;
        if (isa<ConstantPointerNull>(V))
          continue;
        Instruction *N = latestDominating(BestI, SI, At, DT);
        if (N == SI) {
          BestI = SI;
          BestV = V;
        }
      }
    }
    return BestV;
  }
  // memcpy/memmove immediately before Move whose source is this slot.
  bool memcpyDestBefore(Instruction *Move, AllocaInst *A, int64_t Off,
                        AllocaInst *&DstA, int64_t &DstOff,
                        Value *&DstVal) const {
    for (Instruction *P = Move->getPrevNode(); P; P = P->getPrevNode()) {
      if (P->isDebugOrPseudoInst())
        continue;
      if (auto *CB = dyn_cast<CallBase>(P))
        if (memannot::isMemFact(CB))
          continue;
      Value *Dst = nullptr, *Src = nullptr;
      if (!isMemcpyLike(P, Dst, Src))
        return false;
      if (isThisSlot(Src, A, Off) && frameSlot(Dst, DstA, DstOff)) {
        DstVal = Dst;
        return true;
      }
      return false;
    }
    return false;
  }
  bool slotHoldsLiveBuf(AllocaInst *A, int64_t Off, Instruction *At,
                        DominatorTree &DT) {
    if (!liveAt(A, At, DT))
      return false;
    StoreInst *S = lastStoreToSlot(A, Off, At, DT);
    if (!S)
      return true;
    return !isa<ConstantPointerNull>(S->getValueOperand());
  }
  // rustc already re-emitted this id on a still-live slot after the last move.
  bool loanIntoReestablished(uint64_t Id, Instruction *Fact, Instruction *At,
                             ArrayRef<CallBase *> Moves,
                             ArrayRef<CallBase *> Facts,
                             AllocaInst *A, int64_t Off,
                             DominatorTree &DT) {
    CallBase *LastMv = nullptr;
    for (CallBase *Mv : Moves) {
      auto MB = Mv->getOperandBundle(memannot::TagMove);
      if (!MB || MB->Inputs.empty() || !isThisSlot(MB->Inputs[0], A, Off))
        continue;
      if (dominatesBetween(Fact, Mv, At, DT))
        LastMv = Mv;
    }
    if (!LastMv)
      return false;
    for (CallBase *F2 : Facts) {
      if (F2 == Fact)
        continue;
      auto OB = F2->getOperandBundle(memannot::TagLoanInto);
      if (!OB || OB->Inputs.size() < 3)
        continue;
      auto *IdC = dyn_cast<ConstantInt>(OB->Inputs[2]);
      if (!IdC || IdC->getZExtValue() != Id)
        continue;
      if (!dominatesBetween(LastMv, F2, At, DT) && F2 != At)
        continue;
      if (!DT.dominates(F2, At) && F2 != At)
        continue;
      AllocaInst *A2 = nullptr;
      int64_t Off2 = 0;
      if (!frameSlot(OB->Inputs[0], A2, Off2))
        continue;
      if (slotHoldsLiveBuf(A2, Off2, At, DT))
        return true;
    }
    return false;
  }
  // A mem.free between Fact and At of this buffer cap (or something that
  // may be it). Used when the owner slot was moved, so freesThisBuffer on
  // the source slot may not see a free of the SSA buffer pointer.
  bool capFreedBetween(Value *Buf, Instruction *Fact, Instruction *At,
                       ArrayRef<CallBase *> Frees, DominatorTree &DT) const {
    if (!Buf)
      return false;
    for (CallBase *Fr : Frees) {
      auto FB = Fr->getOperandBundle(memannot::TagFree);
      if (!FB || FB->Inputs.empty())
        continue;
      if (mayRunBetween(Fact, Fr, At, DT) &&
          mayBeThisBuffer(FB->Inputs[0], Buf))
        return true;
    }
    return false;
  }
  // Buffer still live after moves of A+Off: not freed without a replacement,
  // and we can name the current carrier or a dominating buffer cap.
  // Only capability loans are scanned.
  bool loanIntoMovedLiveTarget(AllocaInst *A, int64_t Off, Value *Slot,
                               Value *Loan, uint64_t Id, Instruction *Fact,
                               Instruction *At, DominatorTree &DT,
                               ArrayRef<CallBase *> Moves,
                               ArrayRef<CallBase *> Frees,
                               Value *&OutSlot, bool &Direct) {
    if (!InvLoanIntoMovedLive)
      return false;
    if (!Loan || !DL.isFatPointer(Loan->getType()))
      return false;
    for (CallBase *Fr : Frees)
      if (dominatesBetween(Fact, Fr, At, DT) &&
          freesThisBuffer(Fr, A, Off, At, DT))
        return false;
    AllocaInst *CurA = A;
    int64_t CurOff = Off;
    Value *CurSlot = Slot;
    for (CallBase *Mv : Moves) {
      auto MB = Mv->getOperandBundle(memannot::TagMove);
      if (!MB || MB->Inputs.empty() ||
          !isThisSlot(MB->Inputs[0], CurA, CurOff))
        continue;
      if (!dominatesBetween(Fact, Mv, At, DT))
        continue;
      AllocaInst *DstA = nullptr;
      int64_t DstOff = 0;
      Value *DstVal = nullptr;
      if (memcpyDestBefore(Mv, CurA, CurOff, DstA, DstOff, DstVal)) {
        CurA = DstA;
        CurOff = DstOff;
        CurSlot = DstVal;
      }
    }
    Value *CurBuf = lastCapFromSlot(CurA, CurOff, At, DT);
    Value *SrcBuf = lastCapFromSlot(A, Off, At, DT);
    if (capFreedBetween(CurBuf, Fact, At, Frees, DT) ||
        capFreedBetween(SrcBuf, Fact, At, Frees, DT))
      return false;
    if (slotHoldsLiveBuf(CurA, CurOff, At, DT)) {
      OutSlot = CurSlot;
      Direct = false;
      return true;
    }
    Value *Buf = CurBuf ? CurBuf : SrcBuf;
    if (!Buf || !loanValAvailable(Buf, At, DT) ||
        !DL.isFatPointer(Buf->getType()) ||
        capFreedBetween(Buf, Fact, At, Frees, DT))
      return false;
    OutSlot = Buf;
    Direct = true;
    return true;
  }

  // Dealloc cap of a mem.free of this slot's buffer between Fact and At.
  CallBase *freeOfSlotBetween(AllocaInst *A, int64_t Off, Instruction *Fact,
                              Instruction *At, ArrayRef<CallBase *> Frees,
                              DominatorTree &DT) const {
    CallBase *Found = nullptr;
    for (CallBase *Fr : Frees)
      if (dominatesBetween(Fact, Fr, At, DT) &&
          freesThisBuffer(Fr, A, Off, At, DT))
        Found = Fr;
    return Found;
  }
  CallBase *freeOfCapBetween(Value *Buf, Instruction *Fact, Instruction *At,
                             ArrayRef<CallBase *> Frees,
                             DominatorTree &DT) const {
    if (!Buf)
      return nullptr;
    CallBase *Found = nullptr;
    for (CallBase *Fr : Frees) {
      auto FB = Fr->getOperandBundle(memannot::TagFree);
      if (!FB || FB->Inputs.empty())
        continue;
      if (mayRunBetween(Fact, Fr, At, DT) &&
          mayBeThisBuffer(FB->Inputs[0], Buf))
        Found = Fr;
    }
    return Found;
  }
  // Ready dealloc cap to scan before Fr. Only capability loans, and only
  // when both the loan and the dealloc cap dominate the free.
  bool loanIntoFreedWipeTarget(Value *Loan, CallBase *Fr, DominatorTree &DT,
                               Value *&OutBuf) const {
    if (!InvLoanIntoFreedWipe || !Fr)
      return false;
    if (!Loan || !DL.isFatPointer(Loan->getType()))
      return false;
    auto FB = Fr->getOperandBundle(memannot::TagFree);
    if (!FB || FB->Inputs.empty())
      return false;
    Value *Buf = FB->Inputs[0];
    if (!Buf || !Buf->getType()->isPointerTy() ||
        !DL.isFatPointer(Buf->getType()))
      return false;
    if (!loanValAvailable(Loan, Fr, DT) || !loanValAvailable(Buf, Fr, DT))
      return false;
    OutBuf = Buf;
    return true;
  }

  // M7.2c fix 1. A mem.wipe_cap_words fact of Buf on every path from Fact
  // to At. Buf is the buffer cap itself (Direct) or, when Buf is null, the
  // cap currently held in frame slot A+Off (no store between wipe and At).
  CallBase *wipeOfBufBetween(Value *Buf, AllocaInst *A, int64_t Off,
                             Instruction *Fact, Instruction *At,
                             ArrayRef<CallBase *> Wipes,
                             DominatorTree &DT) const {
    CallBase *Found = nullptr;
    for (CallBase *W : Wipes) {
      auto OB = W->getOperandBundle(memannot::TagWipeCapWords);
      if (!OB || OB->Inputs.size() < 2)
        continue;
      Value *P = OB->Inputs[0];
      if (!P->getType()->isPointerTy() || isa<UndefValue>(P))
        continue;
      if (!dominatesBetween(Fact, W, At, DT))
        continue;
      bool This = false;
      if (Buf) {
        This = mayBeThisBuffer(P, Buf);
        // Two loads of the same frame slot with no store in between.
        if (!This)
          if (auto *BL = dyn_cast<LoadInst>(Buf->stripPointerCasts())) {
            AllocaInst *BA = nullptr;
            int64_t BOff = 0;
            if (frameSlot(BL->getPointerOperand(), BA, BOff) &&
                loadFromSlot(P, BA, BOff)) {
              if (DT.dominates(BL, W))
                This = !storeToSlotBetween(BL, W, BA, BOff, DT);
              else if (DT.dominates(W, BL))
                This = !storeToSlotBetween(W, BL, BA, BOff, DT);
            }
          }
      } else if (A) {
        This = loadFromSlot(P, A, Off) && !storeToSlotBetween(W, At, A, Off, DT);
      }
      if (This)
        Found = W;
    }
    return Found;
  }
  // Returns true when the scan was handled (dropped or re-anchored).
  bool loanIntoWipeFree(Value *Buf, AllocaInst *A, int64_t Off, Value *Loan,
                        Instruction *Fact, Instruction *At,
                        ArrayRef<CallBase *> Wipes, DominatorTree &DT) {
    if (!InvLoanIntoWipeFree || Wipes.empty())
      return false;
    CallBase *W = wipeOfBufBetween(Buf, A, Off, Fact, At, Wipes, DT);
    if (!W)
      return false;
    if (InvWipeCapWords) {
      ++LoanIntoSkippedWiped;
      return true;
    }
    Value *WBuf = W->getOperandBundle(memannot::TagWipeCapWords)->Inputs[0];
    if (!DL.isFatPointer(WBuf->getType()) || !loanValAvailable(Loan, W, DT) ||
        !loanValAvailable(WBuf, W, DT))
      return false;
    ++LoanIntoWipeAnchored;
    PendingLoanInto.push_back({W, WBuf, Loan, true});
    return true;
  }
  void collectWipes(Function &F, SmallVectorImpl<CallBase *> &Wipes) const {
    if (!InvLoanIntoWipeFree)
      return;
    for (Instruction &I : instructions(F))
      if (memannot::isMemWipeCapWordsFact(&I))
        Wipes.push_back(cast<CallBase>(&I));
  }

  void loanIntoPlan(Function &F, DominatorTree &DT) {
    unsigned LUKind = M.getContext().getMDKindID(memannot::LastUseMD);
    SmallVector<Instruction *, 8> Carriers;
    for (Instruction &I : instructions(F)) {
      if (I.isTerminator())
        continue;
      bool Meta = I.getMetadata(LUKind);
      SmallVector<memannot::LoanRef, 2> Bundle;
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (memannot::isMemFact(CB))
          memannot::appendBundleLoanRefs(*CB, Bundle);
      if ((Meta || !Bundle.empty()) && I.getNextNode())
        Carriers.push_back(&I);
    }
    SmallVector<CallBase *, 4> Facts, Moves, Frees;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      if (memannot::isMemLoanIntoFact(CB))
        Facts.push_back(CB);
      else if (memannot::isMemMoveFact(CB))
        Moves.push_back(CB);
      if (CB->getOperandBundle(memannot::TagFree))
        Frees.push_back(CB);
    }
    SmallVector<CallBase *, 4> Wipes;
    collectWipes(F, Wipes);
    for (CallBase *Fact : Facts) {
      auto OB = Fact->getOperandBundle(memannot::TagLoanInto);
      if (!OB || OB->Inputs.size() < 3)
        continue;
      Value *Slot = OB->Inputs[0];
      Value *Loan = OB->Inputs[1];
      auto *IdC = dyn_cast<ConstantInt>(OB->Inputs[2]);
      if (!IdC || !IdC->getType()->isIntegerTy(64))
        continue;
      uint64_t Id = IdC->getZExtValue();
      memannot::LoanRef Ref{Id & memannot::LoanKeyMask, Id, 0};
      AllocaInst *A = nullptr;
      int64_t Off = 0;
      if (!frameSlot(Slot, A, Off))
        continue;
      for (Instruction *C : Carriers) {
        SmallVector<memannot::LoanRef, 4> Ids;
        memannot::appendLoanRefs(C->getMetadata(LUKind), Ids);
        if (auto *CB = dyn_cast<CallBase>(C))
          if (memannot::isMemFact(CB))
            memannot::appendBundleLoanRefs(*CB, Ids);
        if (!refsOverlap(ArrayRef<memannot::LoanRef>(Ref), Ids))
          continue;
        Instruction *At = C->getNextNode();
        if (!DT.dominates(Fact, At))
          continue;
        if (!liveAt(A, At, DT))
          continue;
        bool Moved = false;
        for (CallBase *Mv : Moves) {
          auto MB = Mv->getOperandBundle(memannot::TagMove);
          if (!MB || MB->Inputs.empty() ||
              !isThisSlot(MB->Inputs[0], A, Off))
            continue;
          if (dominatesBetween(Fact, Mv, At, DT))
            Moved = true;
        }
        if (Moved) {
          // Off is the pre-1d-A skip, including the counter.
          if (!InvLoanIntoMovedLive) {
            ++LoanIntoSkippedMoved;
            continue;
          }
          if (loanIntoReestablished(Id, Fact, At, Moves, Facts, A, Off, DT)) {
            ++LoanIntoSkippedMoved;
            continue;
          }
          Value *Tgt = nullptr;
          bool Direct = false;
          if (loanIntoMovedLiveTarget(A, Off, Slot, Loan, Id, Fact, At, DT,
                                      Moves, Frees, Tgt, Direct)) {
            if (!Wipes.empty()) {
              AllocaInst *TA = nullptr;
              int64_t TOff = 0;
              bool Handled =
                  Direct ? loanIntoWipeFree(Tgt, nullptr, 0, Loan, Fact, At,
                                            Wipes, DT)
                         : frameSlot(Tgt, TA, TOff) &&
                               loanIntoWipeFree(nullptr, TA, TOff, Loan, Fact,
                                                At, Wipes, DT);
              if (!Handled)
                Handled = loanIntoWipeFree(nullptr, A, Off, Loan, Fact, At,
                                           Wipes, DT);
              if (Handled)
                continue;
            }
            ++LoanIntoMovedLive;
            PendingLoanInto.push_back({At, Tgt, Loan, Direct});
            continue;
          }
          {
            Value *WBuf = nullptr;
            CallBase *Fr = freeOfCapBetween(lastCapFromSlot(A, Off, At, DT),
                                            Fact, At, Frees, DT);
            if (!Fr)
              Fr = freeOfSlotBetween(A, Off, Fact, At, Frees, DT);
            if (Fr && loanIntoFreedWipeTarget(Loan, Fr, DT, WBuf)) {
              ++LoanIntoFreedWipe;
              PendingLoanInto.push_back({Fr, WBuf, Loan, true});
            } else if (Fr)
              ++LoanIntoSkippedFreed;
            else
              ++LoanIntoSkippedMoved;
          }
          continue;
        }
        bool Freed = false;
        for (CallBase *Fr : Frees)
          if (dominatesBetween(Fact, Fr, At, DT) &&
              freesThisBuffer(Fr, A, Off, At, DT))
            Freed = true;
        if (Freed) {
          Value *WBuf = nullptr;
          CallBase *Fr = freeOfSlotBetween(A, Off, Fact, At, Frees, DT);
          if (Fr && loanIntoFreedWipeTarget(Loan, Fr, DT, WBuf)) {
            ++LoanIntoFreedWipe;
            PendingLoanInto.push_back({Fr, WBuf, Loan, true});
          } else
            ++LoanIntoSkippedFreed;
          continue;
        }
        if (!loanValAvailable(Loan, At, DT)) {
          ++LoanIntoSkippedNoval;
          continue;
        }
        if (loanIntoWipeFree(nullptr, A, Off, Loan, Fact, At, Wipes, DT))
          continue;
        PendingLoanInto.push_back({At, Slot, Loan, false});
      }
    }
  }
  // P, or a cast/GEP/phi/select that can yield P, may be Buf.
  bool mayBeThisBuffer(Value *P, Value *Buf) const {
    SmallPtrSet<Value *, 8> Seen;
    SmallVector<Value *, 8> Work{P};
    while (!Work.empty()) {
      Value *X = Work.pop_back_val()->stripPointerCasts();
      if (!Seen.insert(X).second)
        continue;
      if (X == Buf)
        return true;
      if (auto *G = dyn_cast<GetElementPtrInst>(X))
        Work.push_back(G->getPointerOperand());
      else if (auto *PN = dyn_cast<PHINode>(X))
        for (Value *In : PN->incoming_values())
          Work.push_back(In);
      else if (auto *Sel = dyn_cast<SelectInst>(X)) {
        Work.push_back(Sel->getTrueValue());
        Work.push_back(Sel->getFalseValue());
      }
    }
    return false;
  }
  // Mid can execute after From and before To, including on one side of a branch.
  bool mayRunBetween(Instruction *From, Instruction *Mid, Instruction *To,
                     DominatorTree &DT) const {
    if (dominatesBetween(From, Mid, To, DT))
      return true;
    auto ComesAfter = [](Instruction *A, Instruction *B) {
      return A->getParent() == B->getParent() && A->comesBefore(B);
    };
    if (From->getParent() == Mid->getParent()) {
      if (!ComesAfter(From, Mid))
        return false;
    } else if (!isPotentiallyReachable(From->getParent(), Mid->getParent(),
                                       nullptr, &DT))
      return false;
    if (Mid->getParent() == To->getParent()) {
      if (!ComesAfter(Mid, To))
        return false;
    } else if (!isPotentiallyReachable(Mid->getParent(), To->getParent(),
                                       nullptr, &DT))
      return false;
    return true;
  }
  // A grow/realloc replaces the promoted field with a new pointer. Scan that
  // pointer only when every replacement is still this allocation; a call
  // result or a phi with another object is not.
  bool valueReassigned(Value *Buf, Instruction *Fact, Instruction *At,
                       DominatorTree &DT) const {
    for (Instruction &I : instructions(*Fact->getFunction())) {
      if (&I == Fact || &I == At || !mayRunBetween(Fact, &I, At, DT))
        continue;
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        if (!CB->getType()->isPointerTy() || CB->isInlineAsm())
          continue;
        if (const Function *Callee = CB->getCalledFunction())
          if (Callee->isIntrinsic())
            continue;
        for (Value *Arg : CB->args())
          if (Arg->getType()->isPointerTy() && mayBeThisBuffer(Arg, Buf))
            return true;
      } else if (auto *PN = dyn_cast<PHINode>(&I)) {
        bool SawBuf = false, SawOther = false;
        for (Value *In : PN->incoming_values()) {
          if (!In->getType()->isPointerTy() || isa<UndefValue>(In))
            continue;
          if (mayBeThisBuffer(In, Buf))
            SawBuf = true;
          else
            SawOther = true;
        }
        if (SawBuf && SawOther)
          return true;
      }
    }
    return false;
  }
  void loanIntoValPlan(Function &F, DominatorTree &DT) {
    unsigned LUKind = M.getContext().getMDKindID(memannot::LastUseMD);
    SmallVector<Instruction *, 8> Carriers;
    for (Instruction &I : instructions(F)) {
      if (I.isTerminator())
        continue;
      bool Meta = I.getMetadata(LUKind);
      SmallVector<memannot::LoanRef, 2> Bundle;
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (memannot::isMemFact(CB))
          memannot::appendBundleLoanRefs(*CB, Bundle);
      if ((Meta || !Bundle.empty()) && I.getNextNode())
        Carriers.push_back(&I);
    }
    SmallVector<CallBase *, 4> Facts, Frees;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      if (memannot::isMemLoanIntoValFact(CB))
        Facts.push_back(CB);
      if (CB->getOperandBundle(memannot::TagFree))
        Frees.push_back(CB);
    }
    SmallVector<CallBase *, 4> Wipes;
    collectWipes(F, Wipes);
    for (CallBase *Fact : Facts) {
      auto OB = Fact->getOperandBundle(memannot::TagLoanIntoVal);
      if (!OB || OB->Inputs.size() < 3)
        continue;
      Value *Buf = OB->Inputs[0];
      Value *Loan = OB->Inputs[1];
      auto *IdC = dyn_cast<ConstantInt>(OB->Inputs[2]);
      if (!IdC || !IdC->getType()->isIntegerTy(64) || !Buf->getType()->isPointerTy())
        continue;
      uint64_t Id = IdC->getZExtValue();
      memannot::LoanRef Ref{Id & memannot::LoanKeyMask, Id, 0};
      for (Instruction *C : Carriers) {
        SmallVector<memannot::LoanRef, 4> Ids;
        memannot::appendLoanRefs(C->getMetadata(LUKind), Ids);
        if (auto *CB = dyn_cast<CallBase>(C))
          if (memannot::isMemFact(CB))
            memannot::appendBundleLoanRefs(*CB, Ids);
        if (!refsOverlap(ArrayRef<memannot::LoanRef>(Ref), Ids))
          continue;
        Instruction *At = C->getNextNode();
        if (!DT.dominates(Fact, At))
          continue;
        if (isa<UndefValue>(Buf)) {
          ++LoanIntoSkippedPromoted;
          continue;
        }
        if (!loanValAvailable(Buf, At, DT) || !loanValAvailable(Loan, At, DT)) {
          ++LoanIntoSkippedNoval;
          continue;
        }
        if (valueReassigned(Buf, Fact, At, DT)) {
          ++LoanIntoSkippedValReassigned;
          continue;
        }
        bool Freed = false;
        for (CallBase *Fr : Frees) {
          auto FB = Fr->getOperandBundle(memannot::TagFree);
          if (!FB || FB->Inputs.empty())
            continue;
          if (mayRunBetween(Fact, Fr, At, DT) &&
              mayBeThisBuffer(FB->Inputs[0], Buf))
            Freed = true;
        }
        if (Freed) {
          Value *WBuf = nullptr;
          CallBase *Fr = freeOfCapBetween(Buf, Fact, At, Frees, DT);
          if (Fr && loanIntoFreedWipeTarget(Loan, Fr, DT, WBuf)) {
            ++LoanIntoFreedWipe;
            PendingLoanInto.push_back({Fr, WBuf, Loan, true});
          } else
            ++LoanIntoSkippedValFreed;
          continue;
        }
        if (loanIntoWipeFree(Buf, nullptr, 0, Loan, Fact, At, Wipes, DT))
          continue;
        PendingLoanInto.push_back({At, Buf, Loan, true});
      }
    }
  }
  // In-function loop, not an out-of-line helper. One static null store.
  void loanIntoEmit() {
    Type *CapTy = PointerType::get(M.getContext(), 200);
    for (const LoanIntoScan &S : PendingLoanInto) {
      Instruction *At = S.At;
      if (!At || !At->getParent())
        continue;
      BasicBlock *Cont =
          SplitBlock(At->getParent(), At->getIterator(),
                     static_cast<DominatorTree *>(nullptr), nullptr, nullptr,
                     "loaninto.cont");
      BasicBlock *Pre = Cont->getSinglePredecessor();
      Pre->getTerminator()->eraseFromParent();
      LLVMContext &Ctx = M.getContext();
      Function *Fn = Cont->getParent();
      auto *Hdr = BasicBlock::Create(Ctx, "loaninto.hdr", Fn, Cont);
      auto *Loop = BasicBlock::Create(Ctx, "loaninto.loop", Fn, Cont);
      auto *Body = BasicBlock::Create(Ctx, "loaninto.body", Fn, Cont);
      auto *NullBB = BasicBlock::Create(Ctx, "loaninto.null", Fn, Cont);
      auto *Next = BasicBlock::Create(Ctx, "loaninto.next", Fn, Cont);
      IRBuilder<> B(Pre);
      // Direct: the fact already names the buffer capability (promoted slot).
      Value *Buf = S.Direct ? S.Slot
                            : B.CreateAlignedLoad(CapTy, S.Slot, Align(16),
                                                  "loaninto.buf");
      Value *Tag = B.CreateCall(decl(Intrinsic::cheri_cap_tag_get), {Buf});
      Value *Live = B.CreateAnd(
          Tag, B.CreateICmpNE(Buf, ConstantPointerNull::get(cast<PointerType>(CapTy))));
      B.CreateCondBr(Live, Hdr, Cont);
      B.SetInsertPoint(Hdr);
      Value *Base = B.CreateCall(
          decl(Intrinsic::cheri_cap_base_get, {B.getInt64Ty()}), {Buf});
      Value *AtBase = B.CreateCall(
          decl(Intrinsic::cheri_cap_address_set, {B.getInt64Ty()}),
          {Buf, Base});
      Value *Len = B.CreateCall(
          decl(Intrinsic::cheri_cap_length_get, {B.getInt64Ty()}), {Buf});
      Value *N = B.CreateLShr(Len, B.getInt64(4), "loaninto.n");
      B.CreateBr(Loop);
      B.SetInsertPoint(Loop);
      PHINode *IV = B.CreatePHI(B.getInt64Ty(), 2, "loaninto.i");
      IV->addIncoming(B.getInt64(0), Hdr);
      B.CreateCondBr(B.CreateICmpULT(IV, N), Body, Cont);
      B.SetInsertPoint(Body);
      Value *Byte = B.CreateShl(IV, B.getInt64(4));
      Value *Elt = B.CreateInBoundsGEP(B.getInt8Ty(), AtBase, Byte, "loaninto.elt");
      Value *Got = B.CreateAlignedLoad(CapTy, Elt, Align(16), "loaninto.eltv");
      Value *Eq = B.CreateCall(decl(Intrinsic::cheri_cap_equal_exact),
                               {Got, S.Loan});
      B.CreateCondBr(Eq, NullBB, Next);
      B.SetInsertPoint(NullBB);
      auto *St = B.CreateAlignedStore(
          ConstantPointerNull::get(cast<PointerType>(CapTy)), Elt, Align(16),
          InvVolatile);
      markClear(St, "cheri_inv_loan_into");
      B.CreateBr(Next);
      ++LoanIntoNulls;
      B.SetInsertPoint(Next);
      Value *Inc = B.CreateAdd(IV, B.getInt64(1));
      B.CreateBr(Loop);
      IV->addIncoming(Inc, Next);
      ++LoanIntoScans;
      // [LLM-generated] M7.2c: put a last-use anchor on the loop exit.
      // D97 keeps a live owner; a dead comparison cap is nulled here,
      // including the zero-trip path, not on the loop's backedge.
      if (InvCapReg && InvLoanIntoExitAnchor && !memannot::cheriInvalidateNone() &&
          fatCap(S.Loan)) {
        ++LoanIntoExitAnchors;
        B.SetInsertPoint(&*Cont->getFirstInsertionPt());
        B.CreateCall(decl(Intrinsic::cheri_cap_invalidate),
                     {S.Loan, B.getInt32(KindLoanFree)});
      }
    }
    PendingLoanInto.clear();
  }

  // Peel represent layers of an *address* (claim / bounds.set of a GEP or
  // alloca). Never used to walk an allocating claim of a box cap down to
  // the arena (that would alias bump-allocated siblings).
  Value *peelRepresent(Value *V) const {
    while (V) {
      V = V->stripPointerCasts();
      auto *C = dyn_cast<CallBase>(V);
      if (!C || !C->arg_size() || !C->getArgOperand(0)->getType()->isPointerTy())
        break;
      Function *Fn = C->getCalledFunction();
      StringRef N = Fn ? Fn->getName() : StringRef();
      if (memannot::isMemClaim(C) || N.starts_with("llvm.mem.claim") ||
          N.starts_with("llvm.cheri.cap.bounds.set") ||
          N.starts_with("llvm.cheri.cap.address.set") ||
          N.starts_with("llvm.cheri.cap.perms.and"))
        V = C->getArgOperand(0);
      else
        break;
    }
    return V;
  }

  // Same alloca / GEP-of-alloca after peeling represent layers. No load walk.
  bool sameConstSlot(const Value *CA, const Value *CB) const {
    if (!CA || !CB)
      return false;
    Value *A = peelRepresent(const_cast<Value *>(CA));
    Value *B = peelRepresent(const_cast<Value *>(CB));
    if (!A || !B)
      return false;
    if (A == B)
      return true;
    int64_t OA = 0, OB = 0;
    Value *BA = GetPointerBaseWithConstantOffset(A, OA, DL);
    Value *BB = GetPointerBaseWithConstantOffset(B, OB, DL);
    return BA && BB && BA == BB && OA == OB;
  }

  // Latest dominating constant store to the same slot as LI. A later
  // increment of Vec::len after the load is ignored.
  bool availableConstInt(const LoadInst *LI, const DominatorTree *DT,
                         int64_t &Out) const {
    if (!LI || !LI->getType()->isIntegerTy() || !LI->getFunction())
      return false;
    Function *Fn = const_cast<Function *>(LI->getFunction());
    const StoreInst *Best = nullptr;
    const ConstantInt *BestC = nullptr;
    for (Instruction &I : instructions(*Fn)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || !sameConstSlot(SI->getPointerOperand(), LI->getPointerOperand()))
        continue;
      bool Dom = false;
      if (DT)
        Dom = DT->dominates(const_cast<StoreInst *>(SI),
                            const_cast<LoadInst *>(LI));
      else if (SI->getParent() == LI->getParent() && SI->comesBefore(LI))
        Dom = true;
      if (!Dom)
        continue;
      if (Best) {
        bool Later = false;
        if (DT && DT->dominates(const_cast<StoreInst *>(Best),
                                const_cast<StoreInst *>(SI)))
          Later = true;
        else if (DT && DT->dominates(const_cast<StoreInst *>(SI),
                                     const_cast<StoreInst *>(Best)))
          Later = false;
        else if (Best->getParent() == SI->getParent())
          Later = Best->comesBefore(SI);
        else
          return false;
        if (!Later)
          continue;
      }
      Best = SI;
      BestC = dyn_cast<ConstantInt>(SI->getValueOperand());
    }
    if (!BestC)
      return false;
    Out = BestC->getSExtValue();
    return true;
  }

  // Constant byte offset of a GEP, resolving a loaded index via a unique
  // dominating constant store (Vec::len at push).
  bool gepConstByteOffset(const GEPOperator *GEP, int64_t &Off,
                          const DominatorTree *DT) const {
    if (!GEP)
      return false;
    unsigned AS = GEP->getPointerAddressSpace();
    APInt APOff(DL.getIndexSizeInBits(AS), 0);
    auto Resolve = [&](Value &Idx, APInt &Val) -> bool {
      int64_t K = 0;
      auto *LI = dyn_cast<LoadInst>(&Idx);
      if (!LI || !LI->getType()->isIntegerTy() ||
          !availableConstInt(LI, DT, K))
        return false;
      // accumulateConstantOffset passes a default-constructed APInt
      // (bitwidth 1). Size the result to the index type; the caller
      // sextOrTruncs it to the pointer-index width.
      Val = APInt(Idx.getType()->getIntegerBitWidth(), K, true);
      return true;
    };
    if (!GEP->accumulateConstantOffset(DL, APOff, Resolve))
      return false;
    Off = APOff.getSExtValue();
    return true;
  }

  // Identify a store/load address as (buffer origin, field of that origin,
  // const byte offset). Two loads of the same Vec::ptr field share an origin
  // so a later ptr::read from a Vec heap slot can match the store from push.
  // The origin is the Vec alloca (or its ptr field), never the bump arena.
  struct SlotId {
    Value *Origin = nullptr;
    int64_t FieldOff = 0;
    int64_t SlotOff = 0;
    bool valid() const { return Origin != nullptr; }
    bool operator==(const SlotId &O) const {
      return Origin == O.Origin && FieldOff == O.FieldOff && SlotOff == O.SlotOff;
    }
  };

  SlotId identifySlot(Value *P, const DominatorTree *DT) const {
    SlotId S;
    P = peelRepresent(P);
    if (!P)
      return S;
    int64_t COff = 0;
    // GetPointerBaseWithConstantOffset never returns null: it stops at a
    // non-constant GEP and reports offset 0 from that GEP. Resolve a
    // remaining variable index via a dominating constant store.
    Value *Base = GetPointerBaseWithConstantOffset(P, COff, DL);
    if (auto *GEP = dyn_cast<GEPOperator>(Base)) {
      int64_t GOff = 0;
      if (gepConstByteOffset(GEP, GOff, DT)) {
        COff += GOff;
        Base = peelRepresent(const_cast<Value *>(GEP->getPointerOperand()));
        int64_t Inner = 0;
        Value *InnerBase = GetPointerBaseWithConstantOffset(Base, Inner, DL);
        if (InnerBase) {
          COff += Inner;
          Base = peelRepresent(InnerBase);
        }
      } else {
        Base = peelRepresent(Base);
      }
    } else {
      Base = peelRepresent(Base);
    }
    if (!Base)
      return S;
    // A load from a container field (Vec::ptr). Also a PHI of such loads:
    // mid-end CSE of an earlier header reload with the post-grow path
    // turns the store's base into phi(load %v, load %v), which must still
    // identify as the same field as a later load %v (ptr_read / read_local).
    auto originFromLoad = [&](Value *V) -> SlotId {
      SlotId T;
      V = peelRepresent(V);
      auto *LI = dyn_cast<LoadInst>(V);
      if (!LI)
        return T;
      Value *LP = peelRepresent(LI->getPointerOperand());
      int64_t FOff = 0;
      Value *FBase = GetPointerBaseWithConstantOffset(LP, FOff, DL);
      T.Origin = FBase ? FBase : LP;
      T.FieldOff = FBase ? FOff : 0;
      return T;
    };
    if (auto *LI = dyn_cast<LoadInst>(Base)) {
      SlotId T = originFromLoad(LI);
      T.SlotOff = COff;
      return T;
    }
    if (auto *PN = dyn_cast<PHINode>(Base)) {
      SlotId Common;
      for (Value *In : PN->incoming_values()) {
        SlotId T = originFromLoad(In);
        if (!T.valid())
          return S;
        if (!Common.valid())
          Common = T;
        else if (Common.Origin != T.Origin || Common.FieldOff != T.FieldOff)
          return S;
      }
      if (!Common.valid())
        return S;
      Common.SlotOff = COff;
      return Common;
    }
    S.Origin = Base;
    S.FieldOff = 0;
    S.SlotOff = COff;
    return S;
  }

  bool sameSlot(Value *A, Value *B, const DominatorTree *DT) const {
    if (sameConstSlot(A, B))
      return true;
    SlotId SA = identifySlot(A, DT), SB = identifySlot(B, DT);
    return SA.valid() && SB.valid() && SA == SB;
  }

  // Cap is a copy of a pointer into the buffer being freed (or is that
  // buffer): walk GEP/PHI/select and one load so a payload GEP of a Box
  // matches the dealloc pointer loaded from the same slot.
  bool capRefersToFreed(Value *Cap, Value *FreeBuf,
                        const DominatorTree *DT = nullptr) const {
    if (!Cap || !FreeBuf)
      return false;
    if (mayBeThisBuffer(Cap, FreeBuf) || mayBeThisBuffer(FreeBuf, Cap))
      return true;
    if (getUnderlyingObject(Cap) == getUnderlyingObject(FreeBuf))
      return true;
    // Peel every represent layer (mem.claim wrapping a bounds.set already
    // lowered from an inner claim). Applied only to a stored *copy*, never
    // to the box cap itself, so we do not walk an allocating claim to the
    // arena and alias bump-allocated siblings.
    auto PeelRepresent = [this](Value *V) -> Value * { return peelRepresent(V); };
    // ptr::read dest: Cap is a load of a slot that stored this referent
    // (or a claim/bounds.set of it). Do not walk the box's allocating
    // claim down to the arena.
    if (auto *LI = dyn_cast<LoadInst>(Cap)) {
      if (Function *Fn = LI->getFunction()) {
        for (Instruction &I : instructions(*Fn)) {
          auto *SI = dyn_cast<StoreInst>(&I);
          if (!SI || !sameSlot(SI->getPointerOperand(), LI->getPointerOperand(), DT))
            continue;
          Value *SV = SI->getValueOperand();
          Value *Peeled = PeelRepresent(SV);
          if (SV == FreeBuf || Peeled == FreeBuf)
            return true;
          if (mayBeThisBuffer(Peeled, FreeBuf) || mayBeThisBuffer(FreeBuf, Peeled))
            return true;
          if (mayBeThisBuffer(SV, FreeBuf) || mayBeThisBuffer(FreeBuf, SV))
            return true;
        }
      }
    }
    SmallPtrSet<const Value *, 8> FromCap, FromFree;
    auto Collect = [&](Value *Start, SmallPtrSetImpl<const Value *> &Out) {
      SmallVector<Value *, 8> Work{Start};
      while (!Work.empty()) {
        Value *X = Work.pop_back_val()->stripPointerCasts();
        if (!X || !Out.insert(X).second)
          continue;
        if (auto *G = dyn_cast<GetElementPtrInst>(X))
          Work.push_back(G->getPointerOperand());
        else if (auto *LI = dyn_cast<LoadInst>(X)) {
          Work.push_back(LI->getPointerOperand());
          // Store-to-load: a ptr::read dest holds a copy of a cap stored
          // to the same slot. Identify heap slots as (Vec alloca after
          // peeling represent and loads from the same field, plus a
          // resolved constant byte offset). Peel one represent layer of
          // the stored value so claim(%b) still refers to %b, but do not
          // walk the box's own allocating claim down to the arena.
          if (Function *Fn = LI->getFunction()) {
            for (Instruction &I : instructions(*Fn)) {
              auto *SI = dyn_cast<StoreInst>(&I);
              if (!SI)
                continue;
              if (!sameSlot(SI->getPointerOperand(), LI->getPointerOperand(), DT))
                continue;
              Value *SV = SI->getValueOperand();
              Work.push_back(SV);
              Work.push_back(PeelRepresent(SV));
            }
          }
        } else if (auto *PN = dyn_cast<PHINode>(X))
          for (Value *In : PN->incoming_values())
            Work.push_back(In);
        else if (auto *Sel = dyn_cast<SelectInst>(X)) {
          Work.push_back(Sel->getTrueValue());
          Work.push_back(Sel->getFalseValue());
        }
      }
    };
    Collect(Cap, FromCap);
    Collect(FreeBuf, FromFree);
    for (const Value *X : FromCap)
      if (FromFree.contains(X))
        return true;
    return false;
  }

  // Box::leak and the lit helper: the callee takes the box but does not free.
  bool isBoxLeakCallee(const Function *F) const {
    if (!F)
      return false;
    StringRef N = F->getName();
    if (N == "leak_box" || N.ends_with("leak_box"))
      return true;
    // rustc Itanium: _ZN5alloc5boxed...4leak...
    if (N.contains("5boxed") && N.contains("4leak"))
      return true;
    return false;
  }

  // True only when the callee body contains mem.free of this argument.
  // A declaration with no body is not known to free.
  bool calleeFreesArg(const Function *F, unsigned ArgI) const {
    if (!F || F->isDeclaration() || F->arg_size() <= ArgI)
      return false;
    Function *Fn = const_cast<Function *>(F);
    const Argument *Arg = Fn->getArg(ArgI);
    for (Instruction &I : instructions(*Fn)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      auto FB = CB->getOperandBundle(memannot::TagFree);
      if (!FB || FB->Inputs.empty())
        continue;
      if (capRefersToFreed(FB->Inputs[0], const_cast<Argument *>(Arg)))
        return true;
    }
    return false;
  }

  // The source end of life is a call known to free the box (drop / dealloc
  // paths), not every owned-family ("mem.own" k=consume) consume. Box::leak
  // and any other consume that does not free are exempt.
  bool callConsumesCap(const CallBase *C, Value *Cap,
                       const DominatorTree *DT = nullptr) const {
    if (!C || !Cap)
      return false;
    Function *F = C->getCalledFunction();
    if (isBoxLeakCallee(F))
      return false;
    for (unsigned I = 0, E = C->arg_size(); I != E; ++I) {
      Value *A = C->getArgOperand(I);
      if (!capRefersToFreed(Cap, A, DT))
        continue;
      if (!memannot::hasOwnedFamilyParam(C->getAttributes(), I))
        continue;
      if (calleeFreesArg(F, I))
        return true;
    }
    return false;
  }

  // Integer (offset) available at At: a constant, an SSA that dominates At,
  // or a load that can be rematerialised from a ready, unreassigned address.
  bool idxReadyAt(Value *Idx, Instruction *At, DominatorTree &DT) const {
    if (!Idx || !Idx->getType()->isIntegerTy())
      return false;
    if (isa<Constant>(Idx))
      return true;
    if (auto *I = dyn_cast<Instruction>(Idx)) {
      if (DT.dominates(I, At))
        return true;
      auto *LI = dyn_cast<LoadInst>(I);
      if (!LI)
        return false;
      Value *P = LI->getPointerOperand();
      if (!addrReloadable(P, LI, At, DT))
        return false;
      return true;
    }
    return true;
  }

  // True if Base's underlying object is a global (variable, alias, or
  // function). B2b wipes GlobalVariable dests when they are ready; this
  // helper is only a classification, not a skip.
  bool isStaticBase(Value *Base) const {
    if (!Base)
      return false;
    Value *P = peelRepresent(Base);
    if (!P)
      return false;
    if (isa<GlobalValue>(P))
      return true;
    return isa<GlobalValue>(getUnderlyingObject(P));
  }

  // Pointer available at At, or reloadable from a ready frame slot.
  bool baseReadyAt(Value *Base, Instruction *At, DominatorTree &DT) const {
    if (!Base || !Base->getType()->isPointerTy() ||
        !DL.isFatPointer(Base->getType()))
      return false;
    Value *P = peelRepresent(Base);
    if (!P)
      return false;
    if (auto *II = dyn_cast<IntrinsicInst>(P)) {
      switch (II->getIntrinsicID()) {
      case Intrinsic::returnaddress:
      case Intrinsic::addressofreturnaddress:
      case Intrinsic::sponentry:
        return false;
      default:
        break;
      }
    }
    if (loanValAvailable(P, At, DT))
      return true;
    auto *LI = dyn_cast<LoadInst>(P);
    if (!LI)
      return false;
    return addrReloadable(LI->getPointerOperand(), LI, At, DT);
  }

  bool addrReloadable(Value *Addr, Instruction *From, Instruction *At,
                      DominatorTree &DT) const {
    if (!Addr || !destReadyAt(Addr, At, DT))
      return false;
    return !destReassignedBetween(Addr, From, At, DT);
  }

  // The heap buffer pointed to by Base may have moved (Vec realloc / a store
  // to the pointer field) between From and To.
  bool bufferMayMove(Value *Base, Instruction *From, Instruction *To,
                     DominatorTree &DT) const {
    if (!Base || !From || !To)
      return false;
    Value *P = peelRepresent(Base);
    int64_t Off = 0;
    AllocaInst *A = nullptr;
    if (frameSlot(P, A, Off))
      return false; // the base is the local array itself
    GlobalVariable *GV = nullptr;
    int64_t SOff = 0;
    if (staticSlot(P, GV, SOff))
      return false; // process-lifetime static does not realloc
    auto *LI = dyn_cast<LoadInst>(P);
    if (LI && destReassignedBetween(LI->getPointerOperand(), From, To, DT))
      return true;
    Value *Origin = P;
    int64_t FOff = 0;
    if (LI) {
      SlotId S = identifySlot(LI->getPointerOperand(), &DT);
      if (S.valid())
        Origin = S.Origin;
      else {
        Value *LB = GetPointerBaseWithConstantOffset(LI->getPointerOperand(),
                                                     FOff, DL);
        if (LB)
          Origin = peelRepresent(LB);
      }
    }
    Function *Fn = To->getFunction();
    for (Instruction &I : instructions(*Fn)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || memannot::isMemFact(CB) || CB->isLifetimeStartOrEnd())
        continue;
      if (!dominatesBetween(From, CB, To, DT))
        continue;
      Function *C = CB->getCalledFunction();
      StringRef N = C ? C->getName() : StringRef();
      if (!N.contains("realloc") && !N.contains("try_reserve") &&
          !N.contains("try_grow") && !N.contains("shrink_to") &&
          !N.contains("reserve") && !N.contains("grow"))
        continue;
      for (Value *Arg : CB->args()) {
        if (!Arg || !Arg->getType()->isPointerTy())
          continue;
        if (peelRepresent(Arg) == Origin || mayBeThisBuffer(Arg, Origin) ||
            mayBeThisBuffer(Origin, Arg))
          return true;
        if (getUnderlyingObject(Arg) == getUnderlyingObject(Origin))
          return true;
      }
    }
    return false;
  }

  // Decode a GEP that has at most one variable index into Base + Index*Scale+Add.
  bool gepToSlot(const GEPOperator *GEP, Value *&Base, Value *&Index,
                 int64_t &Scale, int64_t &Add,
                 const DominatorTree *DT) const {
    if (!GEP)
      return false;
    int64_t COff = 0;
    if (gepConstByteOffset(GEP, COff, DT)) {
      Base = peelRepresent(const_cast<Value *>(GEP->getPointerOperand()));
      int64_t Inner = 0;
      Value *IB = GetPointerBaseWithConstantOffset(Base, Inner, DL);
      if (IB) {
        COff += Inner;
        Base = peelRepresent(IB);
      }
      Index = ConstantInt::get(Type::getInt64Ty(GEP->getContext()), 0, true);
      Scale = 1;
      Add = COff;
      return Base != nullptr;
    }
    Value *Var = nullptr;
    int64_t VarStride = 0;
    int64_t Const = 0;
    auto GTI = gep_type_begin(GEP);
    for (auto I = GEP->idx_begin(), E = GEP->idx_end(); I != E; ++I, ++GTI) {
      Value *Idx = *I;
      if (StructType *ST = GTI.getStructTypeOrNull()) {
        auto *CI = dyn_cast<ConstantInt>(Idx);
        if (!CI)
          return false;
        Const += DL.getStructLayout(ST)->getElementOffset(CI->getZExtValue());
        continue;
      }
      int64_t Stride = (int64_t)GTI.getSequentialElementStride(DL).getFixedValue();
      if (auto *CI = dyn_cast<ConstantInt>(Idx)) {
        Const += CI->getSExtValue() * Stride;
        continue;
      }
      if (Var)
        return false;
      Var = Idx;
      VarStride = Stride;
    }
    Base = peelRepresent(const_cast<Value *>(GEP->getPointerOperand()));
    int64_t Inner = 0;
    Value *IB = GetPointerBaseWithConstantOffset(Base, Inner, DL);
    if (IB && !isa<GEPOperator>(IB)) {
      Const += Inner;
      Base = peelRepresent(IB);
    }
    if (!Base)
      return false;
    if (!Var) {
      Index = ConstantInt::get(Type::getInt64Ty(GEP->getContext()), 0, true);
      Scale = 1;
      Add = Const;
      return true;
    }
    Index = Var;
    Scale = VarStride;
    Add = Const;
    return true;
  }

  // Peel a dest address to (Base, Index*Scale+Add). True even for offset 0
  // (the dest is Base itself).
  bool destToSlot(Value *Dest, Value *&Base, Value *&Index, int64_t &Scale,
                  int64_t &Add, const DominatorTree *DT) const {
    Dest = peelRepresent(Dest);
    if (!Dest)
      return false;
    int64_t COff = 0;
    Value *B = GetPointerBaseWithConstantOffset(Dest, COff, DL);
    B = peelRepresent(B);
    if (auto *GEP = dyn_cast<GEPOperator>(B)) {
      if (gepToSlot(GEP, Base, Index, Scale, Add, DT)) {
        Add += COff;
        return true;
      }
      return false;
    }
    Base = B ? B : Dest;
    Index = ConstantInt::get(Type::getInt64Ty(Dest->getContext()), 0, true);
    Scale = 1;
    Add = COff;
    return Base != nullptr;
  }

  bool slotAddrReady(Value *Base, Value *Index, int64_t /*Scale*/, int64_t /*Add*/,
                     Instruction *At, DominatorTree &DT) const {
    return baseReadyAt(Base, At, DT) && idxReadyAt(Index, At, DT);
  }

  bool slotReassignedBetween(Value *Base, Value *Index, int64_t Scale, int64_t Add,
                             Instruction *From, Instruction *To,
                             DominatorTree &DT) const {
    Function *Fn = To->getFunction();
    for (Instruction &I : instructions(*Fn)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI)
        continue;
      if (!dominatesBetween(From, SI, To, DT))
        continue;
      Value *PB = nullptr, *PI = nullptr;
      int64_t PS = 1, PA = 0;
      if (!destToSlot(SI->getPointerOperand(), PB, PI, PS, PA, &DT))
        continue;
      if (peelRepresent(PB) != peelRepresent(Base))
        continue;
      if (Scale == PS && Add == PA && (PI == Index ||
                                       (isa<ConstantInt>(PI) && isa<ConstantInt>(Index) &&
                                        cast<ConstantInt>(PI)->getSExtValue() ==
                                            cast<ConstantInt>(Index)->getSExtValue())))
        return true;
    }
    return false;
  }

  Value *materializeBase(IRBuilder<> &B, Value *Base, Instruction *At,
                         DominatorTree &DT) const {
    Value *P = peelRepresent(Base);
    if (!P)
      return nullptr;
    if (loanValAvailable(P, At, DT))
      return P;
    auto *LI = dyn_cast<LoadInst>(P);
    if (!LI)
      return nullptr;
    Value *Addr = LI->getPointerOperand();
    if (!addrReloadable(Addr, LI, At, DT))
      return nullptr;
    return B.CreateAlignedLoad(LI->getType(), Addr, LI->getAlign(),
                               "storeinto.base");
  }

  Value *materializeIdx(IRBuilder<> &B, Value *Idx, Instruction *At,
                        DominatorTree &DT) const {
    if (!Idx)
      return nullptr;
    if (isa<Constant>(Idx) || !isa<Instruction>(Idx) ||
        DT.dominates(cast<Instruction>(Idx), At))
      return Idx;
    auto *LI = dyn_cast<LoadInst>(Idx);
    if (!LI)
      return nullptr;
    Value *Addr = LI->getPointerOperand();
    if (!addrReloadable(Addr, LI, At, DT))
      return nullptr;
    return B.CreateAlignedLoad(LI->getType(), Addr, LI->getAlign(),
                               "storeinto.idx");
  }

  Value *rematerializeSlot(IRBuilder<> &B, Value *Base, Value *Index,
                           int64_t Scale, int64_t Add, Instruction *At,
                           DominatorTree &DT) const {
    Value *MB = materializeBase(B, Base, At, DT);
    Value *MI = materializeIdx(B, Index, At, DT);
    if (!MB || !MI)
      return nullptr;
    Type *I64 = B.getInt64Ty();
    Value *Off = MI;
    if (Off->getType() != I64)
      Off = B.CreateSExtOrTrunc(Off, I64, "storeinto.off");
    if (Scale != 1)
      Off = B.CreateMul(Off, ConstantInt::get(I64, Scale, true), "storeinto.scl");
    if (Add)
      Off = B.CreateAdd(Off, ConstantInt::get(I64, Add, true), "storeinto.add");
    return B.CreateInBoundsGEP(B.getInt8Ty(), MB, Off, "storeinto.slot");
  }

  bool destReadyAt(Value *Dest, Instruction *At, DominatorTree &DT) const {
    if (!Dest || !Dest->getType()->isPointerTy() ||
        !DL.isFatPointer(Dest->getType()))
      return false;
    if (!loanValAvailable(Dest, At, DT))
      return false;
    // No ra/sp register clears. A dest is ready if it is an alloca or a
    // GlobalVariable, or a constant GEP of one (csc zero through that
    // address). Heap cells (Box::leak, Vec buffers) are still not ready
    // as a dest-SSA unless rematerialised via store_into_slot.
    if (auto *II = dyn_cast<IntrinsicInst>(Dest)) {
      switch (II->getIntrinsicID()) {
      case Intrinsic::returnaddress:
      case Intrinsic::addressofreturnaddress:
      case Intrinsic::sponentry:
        return false;
      default:
        break;
      }
    }
    // A ptr::write dest is often mem.claim / bounds.set of a GEP of the
    // local or of a static. Peel those represent layers.
    auto readyBase = [&](Value *Q) -> bool {
      AllocaInst *Slot = nullptr;
      int64_t Off = 0;
      if (frameSlot(Q, Slot, Off))
        return true;
      GlobalVariable *GV = nullptr;
      return staticSlot(Q, GV, Off);
    };
    Value *P = Dest;
    for (int I = 0; I < 2 && P; ++I) {
      if (readyBase(P))
        return true;
      P = P->stripPointerCasts();
      auto *C = dyn_cast<CallBase>(P);
      if (!C || !C->arg_size() || !C->getArgOperand(0)->getType()->isPointerTy())
        break;
      Function *Fn = C->getCalledFunction();
      StringRef N = Fn ? Fn->getName() : StringRef();
      if (memannot::isMemClaim(C) || N.starts_with("llvm.mem.claim") ||
          N.starts_with("llvm.cheri.cap.bounds.set") ||
          N.starts_with("llvm.cheri.cap.address.set") ||
          N.starts_with("llvm.cheri.cap.perms.and"))
        P = C->getArgOperand(0);
      else
        break;
    }
    return P && readyBase(P);
  }

  bool destReassignedBetween(Value *Dest, Instruction *From, Instruction *To,
                             DominatorTree &DT) const {
    AllocaInst *A = nullptr;
    int64_t Off = 0;
    bool Slot = frameSlot(Dest, A, Off);
    int64_t DestOff = 0;
    Value *DestBase = GetPointerBaseWithConstantOffset(Dest, DestOff, DL);
    Function *Fn = To->getFunction();
    for (Instruction &I : instructions(*Fn)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI)
        continue;
      if (!dominatesBetween(From, SI, To, DT))
        continue;
      Value *P = SI->getPointerOperand();
      if (Slot && isThisSlot(P, A, Off))
        return true;
      int64_t PO = 0;
      Value *PB = GetPointerBaseWithConstantOffset(P, PO, DL);
      if (PB && DestBase && PB == DestBase && PO == DestOff)
        return true;
    }
    return false;
  }

  void collectStoreIntoEnds(Function &F, DominatorTree &DT, CallBase *Fact,
                            Value *Cap, SmallVector<CallBase *, 4> &Frees,
                            SmallVectorImpl<Instruction *> &Ends) const {
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || memannot::isMemFact(CB) || CB->isLifetimeStartOrEnd())
        continue;
      if (!DT.dominates(Fact, CB))
        continue;
      if (callConsumesCap(CB, Cap, &DT))
        Ends.push_back(CB);
    }
    for (CallBase *Fr : Frees) {
      auto FB = Fr->getOperandBundle(memannot::TagFree);
      if (!FB || FB->Inputs.empty())
        continue;
      Value *Buf = FB->Inputs[0];
      if (!DT.dominates(Fact, Fr))
        continue;
      if (!capRefersToFreed(Cap, Buf, &DT))
        continue;
      Ends.push_back(Fr);
    }
  }

  void fillReload(Value *V, Instruction *At, DominatorTree &DT,
                  Value *&Keep, Value *&Reload) const {
    Keep = V;
    Reload = nullptr;
    if (!V || isa<Constant>(V))
      return;
    auto *I = dyn_cast<Instruction>(V);
    if (!I || DT.dominates(I, At))
      return;
    auto *LI = dyn_cast<LoadInst>(I);
    if (!LI || !addrReloadable(LI->getPointerOperand(), LI, At, DT)) {
      Keep = nullptr;
      return;
    }
    Reload = LI->getPointerOperand();
  }

  // [LLM-generated] M7.2g: whether the buffer of Base may be freed between
  // From and To (a mem.free of it, or a call that consumes it).
  bool baseFreedBetween(Value *Base, Instruction *From, Instruction *To,
                        ArrayRef<CallBase *> Frees, DominatorTree &DT) const {
    Value *P = peelRepresent(Base);
    for (CallBase *Fr : Frees) {
      if (Fr == To || !dominatesBetween(From, Fr, To, DT))
        continue;
      auto FB = Fr->getOperandBundle(memannot::TagFree);
      if (FB && !FB->Inputs.empty() && capRefersToFreed(P, FB->Inputs[0], &DT))
        return true;
    }
    for (Instruction &I : instructions(*To->getFunction())) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB == To || memannot::isMemFact(CB) ||
          CB->isLifetimeStartOrEnd())
        continue;
      if (dominatesBetween(From, CB, To, DT) && callConsumesCap(CB, P, &DT))
        return true;
    }
    return false;
  }

  void storeIntoPlan(Function &F, DominatorTree &DT) {
    if (!InvStoreInto)
      return;
    SmallVector<CallBase *, 4> Facts, Frees;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      if (memannot::isMemStoreIntoFact(CB) || memannot::isMemStoreIntoSlotFact(CB))
        Facts.push_back(CB);
      if (CB->getOperandBundle(memannot::TagFree))
        Frees.push_back(CB);
    }
    for (CallBase *Fact : Facts) {
      Value *Dest = nullptr, *Base = nullptr, *Index = nullptr, *Cap = nullptr;
      int64_t Scale = 1, Add = 0;
      bool SlotFact = false;
      if (auto OB = Fact->getOperandBundle(memannot::TagStoreIntoSlot)) {
        if (OB->Inputs.size() < 3)
          continue;
        Base = OB->Inputs[0];
        Index = OB->Inputs[1];
        Cap = OB->Inputs[2];
        Scale = 1;
        Add = 0;
        SlotFact = true;
      } else {
        auto SI = Fact->getOperandBundle(memannot::TagStoreInto);
        if (!SI || SI->Inputs.size() < 2)
          continue;
        Dest = SI->Inputs[0];
        Cap = SI->Inputs[1];
        // Peel a GEP dest so a heap / variable-index store_into can still
        // rematerialise at the free (B2c-1/2, existing rustc facts).
        Value *B = nullptr, *I = nullptr;
        int64_t Sc = 1, Ad = 0;
        if (Dest && destToSlot(Dest, B, I, Sc, Ad, &DT)) {
          AllocaInst *A = nullptr;
          int64_t FOff = 0;
          // Keep the B2a dest-SSA path for a constant GEP of an alloca
          // when that dest is already ready (array_write). Otherwise use
          // the peeled slot (heap or variable index).
          bool FrameConst = frameSlot(peelRepresent(Dest), A, FOff) ||
                            (Ad != 0 && !I && false);
          (void)FrameConst;
          if (!frameSlot(peelRepresent(Dest), A, FOff)) {
            // dest itself is not a frame slot. Try peeled form.
            Base = B;
            Index = I;
            Scale = Sc;
            Add = Ad;
            SlotFact = true;
          } else if (auto *GEP = dyn_cast<GEPOperator>(peelRepresent(Dest))) {
            // Variable GEP of an alloca (array_add): frameSlot fails on
            // Dest, so the first frameSlot is false... handled above.
            (void)GEP;
          }
        }
      }
      if (!Cap || (SlotFact && (!Base || !Index)) || (!SlotFact && !Dest))
        continue;
      // [LLM-generated] M7.2m: see InvStoreIntoBytes.
      bool Bytes = Fact->getMetadata("mem.store_into.bytes") != nullptr;
      if (Bytes && (!InvStoreIntoBytes || !SlotFact))
        continue;
      bool AnyEnd = false;
      // [LLM-generated] M7.2o: a fact all of whose ends were planned is marked
      // "mem.store_into.planned"; any other gets a slot note (InvNoReuseSlots).
      unsigned SkipBefore = StoreIntoSkippedUnready;
      // Consuming call first: mem.free of the referent may live in a
      // callee (eat_u64 / drop of a Box). Only a call known to free that
      // box (drop / dealloc) is the source end of life; Box::leak is not.
      SmallVector<Instruction *, 4> Ends;
      collectStoreIntoEnds(F, DT, Fact, Cap, Frees, Ends);
      for (Instruction *At : Ends) {
        AnyEnd = true;
        if (!loanValAvailable(Cap, At, DT)) {
          ++StoreIntoSkippedUnready;
          continue;
        }
        StoreIntoWipe W;
        W.Free = At;
        W.Mark = Fact->getMetadata("mem.stores_into.mark") != nullptr;
        W.Bytes = Bytes;
        // The integer snapshot sits at the fact, so it must dominate.
        if (DT.dominates(Fact, At))
          W.Fact = Fact;
        W.Cap = Cap;
        if (SlotFact) {
          // B2b: a GlobalVariable base is ready (process-lifetime). Do not
          // skip it just for being static; slotAddrReady / bufferMayMove
          // still decline an unready or moved dest. Exact-equal at the
          // free decides whether to null (including a cross-crate static).
          if (!slotAddrReady(Base, Index, Scale, Add, At, DT) ||
              bufferMayMove(Base, Fact, At, DT)) {
            ++StoreIntoSkippedUnready;
            continue;
          }
          if (slotReassignedBetween(Base, Index, Scale, Add, Fact, At, DT)) {
            ++StoreIntoSkippedReassigned;
            continue;
          }
          // [LLM-generated] M7.2g: a caller-side fact from a callee store mark
          // names a slot in memory the caller does not own. Skip it when that
          // memory may already be freed (a free of it, or a call that consumes
          // it, between the fact and this free): the slot load could go
          // through a revoked capability.
          if ((W.Mark || W.Bytes) &&
              baseFreedBetween(Base, Fact, At, Frees, DT)) {
            ++StoreIntoSkippedUnready;
            continue;
          }
          W.Base = Base;
          W.Index = Index;
          W.Scale = Scale;
          W.Add = Add;
          fillReload(peelRepresent(Base), At, DT, W.Base, W.BaseReload);
          fillReload(Index, At, DT, W.Index, W.IdxReload);
          if (!W.Base || !W.Index) {
            ++StoreIntoSkippedUnready;
            continue;
          }
        } else {
          if (!destReadyAt(Dest, At, DT)) {
            ++StoreIntoSkippedUnready;
            continue;
          }
          if (destReassignedBetween(Dest, Fact, At, DT)) {
            ++StoreIntoSkippedReassigned;
            continue;
          }
          W.Dest = Dest;
        }
        PendingStoreInto.push_back(W);
      }
      if (!AnyEnd)
        ++StoreIntoSkippedUnready;
      else if (InvNoReuseSlots && StoreIntoSkippedUnready == SkipBefore)
        Fact->setMetadata("mem.store_into.planned",
                          MDNode::get(Fact->getContext(), {}));
    }
  }

  // Single-slot wipe immediately before mem.free: load dest, exact-equal to
  // cap, store null through the ready dest pointer. Not a buffer scan. A
  // B2c slot is rematerialised as GEP(i8, base, idx*scale+add).
  void storeIntoEmit() {
    Type *CapTy = PointerType::get(M.getContext(), 200);
    Type *I64 = Type::getInt64Ty(M.getContext());
    for (const StoreIntoWipe &S : PendingStoreInto) {
      Instruction *At = S.Free;
      if (!At || !At->getParent() || !S.Cap)
        continue;
      // [LLM-generated] M7.2c: snapshot the exact capability bits at
      // the store fact. Only integers, never the old capability, cross
      // intervening calls. The tag is a separate part of exact equality.
      Value *OldAddr = nullptr, *OldHigh = nullptr, *OldTag = nullptr;
      if (S.Fact && InvStoreIntoInt && !memannot::cheriInvalidateNone()) {
        auto &Snap = StoreIntoSnaps[{S.Fact, S.Cap}];
        if (!Snap[0]) {
          IRBuilder<> Capture(S.Fact);
          Snap[0] = Capture.CreateCall(
              decl(Intrinsic::cheri_cap_address_get, {I64}), {S.Cap});
          Snap[1] = Capture.CreateCall(
              decl(Intrinsic::cheri_cap_high_get, {I64}), {S.Cap});
          Snap[2] = Capture.CreateCall(decl(Intrinsic::cheri_cap_tag_get),
                                       {S.Cap});
        }
        OldAddr = Snap[0];
        OldHigh = Snap[1];
        OldTag = Snap[2];
      }
      BasicBlock *Cont =
          SplitBlock(At->getParent(), At->getIterator(),
                     static_cast<DominatorTree *>(nullptr), nullptr, nullptr,
                     "storeinto.cont");
      BasicBlock *Pre = Cont->getSinglePredecessor();
      Pre->getTerminator()->eraseFromParent();
      LLVMContext &Ctx = M.getContext();
      Function *Fn = Cont->getParent();
      auto *NullBB = BasicBlock::Create(Ctx, "storeinto.null", Fn, Cont);
      IRBuilder<> B(Pre);
      Value *Dest = S.Dest;
      if (!Dest && S.Base && S.Index) {
        Value *MB = S.Base;
        if (S.BaseReload)
          MB = B.CreateAlignedLoad(S.Base->getType(), S.BaseReload, Align(16),
                                   "storeinto.base");
        Value *MI = S.Index;
        if (S.IdxReload)
          MI = B.CreateAlignedLoad(S.Index->getType(), S.IdxReload, Align(8),
                                   "storeinto.idx");
        Value *Off = MI;
        if (Off->getType() != I64)
          Off = B.CreateSExtOrTrunc(Off, I64, "storeinto.off");
        if (S.Scale != 1)
          Off = B.CreateMul(Off, ConstantInt::get(I64, S.Scale, true),
                            "storeinto.scl");
        if (S.Add)
          Off = B.CreateAdd(Off, ConstantInt::get(I64, S.Add, true),
                            "storeinto.add");
        Dest = B.CreateInBoundsGEP(B.getInt8Ty(), MB, Off, "storeinto.slot");
      }
      if (!Dest) {
        B.CreateBr(Cont);
        continue;
      }
      // [LLM-generated] M7.2m: a byte-copy slot is loaded and nulled only when
      // capability-aligned (committed path, before the free; an address read).
      if (S.Bytes) {
        Value *A = B.CreateCall(decl(Intrinsic::cheri_cap_address_get, {I64}),
                                {Dest});
        Value *Ok = B.CreateICmpEQ(B.CreateAnd(A, ConstantInt::get(I64, 15)),
                                   ConstantInt::get(I64, 0));
        auto *ChkBB = BasicBlock::Create(Ctx, "storeinto.bytes", Fn, NullBB);
        B.CreateCondBr(Ok, ChkBB, Cont);
        B.SetInsertPoint(ChkBB);
      }
      Value *Got =
          B.CreateAlignedLoad(CapTy, Dest, Align(16), "storeinto.got");
      Value *Eq;
      if (OldAddr) {
        Value *Addr = B.CreateCall(
            decl(Intrinsic::cheri_cap_address_get, {I64}), {Got});
        Value *High = B.CreateCall(
            decl(Intrinsic::cheri_cap_high_get, {I64}), {Got});
        Value *Tag = B.CreateCall(decl(Intrinsic::cheri_cap_tag_get), {Got});
        // [LLM-generated] Named steps: C++ leaves the order of nested call
        // arguments unspecified, so GCC and Clang builds emitted the three
        // compares in different orders.
        Value *EqAddr = B.CreateICmpEQ(Addr, OldAddr);
        Value *EqHigh = B.CreateICmpEQ(High, OldHigh);
        Value *EqTag = B.CreateICmpEQ(Tag, OldTag);
        Eq = B.CreateAnd(EqAddr, B.CreateAnd(EqHigh, EqTag));
        ++StoreIntoIntCompares;
      } else
        Eq = B.CreateCall(decl(Intrinsic::cheri_cap_equal_exact),
                          {Got, S.Cap});
      B.CreateCondBr(Eq, NullBB, Cont);
      B.SetInsertPoint(NullBB);
      auto *St = B.CreateAlignedStore(
          ConstantPointerNull::get(cast<PointerType>(CapTy)), Dest, Align(16),
          InvVolatile);
      markClear(St, "cheri_inv_store_into");
      B.CreateBr(Cont);
      ++StoreIntoNulls;
      if (S.Bytes)
        ++StoreIntoBytesNulls;
      if (S.Mark) {
        ++StoreIntoMarkNulls;
        std::string Name = Fn->getName().str();
        if (!llvm::is_contained(StoreIntoMarkFns, Name))
          StoreIntoMarkFns.push_back(Name);
      }
    }
    PendingStoreInto.clear();
    StoreIntoSnaps.clear();
  }

  void loanClears(Function &F, DominatorTree &DT) {
    unsigned LUKind = M.getContext().getMDKindID(memannot::LastUseMD);
    Type *CapTy = PointerType::get(M.getContext(), 200);
    SmallVector<Instruction *, 16> Carriers;
    auto bundleIds = [](Instruction &I, SmallVectorImpl<memannot::LoanRef> &Out) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || !memannot::isMemFact(CB))
        return;
      memannot::appendBundleLoanRefs(*CB, Out);
    };
    for (Instruction &I : instructions(F)) {
      bool Meta = I.getMetadata(LUKind);
      SmallVector<memannot::LoanRef, 2> Bundle;
      bundleIds(I, Bundle);
      if (Meta || !Bundle.empty())
        Carriers.push_back(&I);
    }
    IRBuilder<> B(M.getContext());
    for (Instruction *C : Carriers) {
      if (C->isTerminator())
        continue; // invoke: the normal edge may be shared
      SmallVector<memannot::LoanRef, 4> Ids;
      memannot::appendLoanRefs(C->getMetadata(LUKind), Ids);
      bundleIds(*C, Ids);
      for (auto &[K, L] : LS) {
        if (!L.OK || !refsOverlap(L.Ids, Ids))
          continue;
        Instruction *At = C->getNextNode();
        if (!liveAt(K.first, At, DT))
          continue; // never store to a dead (possibly recoloured) slot
        B.SetInsertPoint(At);
        Value *P = K.second ? B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), K.first, K.second)
                            : K.first;
        L.Clears.push_back(B.CreateAlignedStore(ConstantPointerNull::get(
                                                    cast<PointerType>(CapTy)),
                                                P, Align(16), InvVolatile));
        markClear(L.Clears.back(), "cheri_inv_loan");
        // D89: the clear's identity for the rest of codegen is this
        // !pcsections tag, not a loan id on the store's MachineMemOperand.
        if (InvCapReg)
          if (Value *Cap = loanCapValue(L, C, At, DT)) {
            B.CreateCall(decl(Intrinsic::cheri_cap_invalidate),
                         {Cap, B.getInt32(KindLoanFree)});
            ++CapRegLoan;
          }
        ++LoanClears;
      }
    }
    if (InvLoanDebug)
      for (auto &[K, L] : LS)
        if (L.OK && L.Clears.empty()) {
          bool Any = any_of(Carriers, [&](Instruction *C) {
            SmallVector<memannot::LoanRef, 4> Ids;
            memannot::appendLoanRefs(C->getMetadata(LUKind), Ids);
            bundleIds(*C, Ids);
            return refsOverlap(L.Ids, Ids);
          });
          errs() << "loan-noclear " << F.getName() << " " << K.first->getName()
                 << ": " << (Any ? "carrier-not-live-or-terminator" : "no-carrier") << "\n";
        }
  }

  // Can From reach To without passing one of Block?
  static bool reachAvoid(Instruction *From, Instruction *To,
                         const SmallPtrSetImpl<Instruction *> &Block) {
    auto Scan = [&](BasicBlock::iterator It, BasicBlock *BB) -> int {
      for (; It != BB->end(); ++It) {
        if (&*It == To)
          return 1;
        if (Block.count(&*It))
          return 0;
      }
      return -1;
    };
    int R = Scan(std::next(From->getIterator()), From->getParent());
    if (R >= 0)
      return R == 1;
    SmallVector<BasicBlock *, 8> WL(successors(From->getParent()));
    SmallPtrSet<BasicBlock *, 32> Seen;
    while (!WL.empty()) {
      BasicBlock *BB = WL.pop_back_val();
      if (!Seen.insert(BB).second)
        continue;
      R = Scan(BB->begin(), BB);
      if (R == 1)
        return true;
      if (R == 0)
        continue;
      append_range(WL, successors(BB));
    }
    return false;
  }

  // R5 (D37): a loan slot whose clear lies on every path from each of its
  // stores to the event cannot hold a stale capability there.
  bool loanCovered(AllocaInst *A, int64_t Off, Instruction *E) {
    if (!InvLoanSkip || !Loan)
      return false;
    auto It = LS.find({A, Off});
    if (It == LS.end() || !It->second.OK || It->second.Clears.empty())
      return false;
    SmallPtrSet<Instruction *, 4> Blk(It->second.Clears.begin(), It->second.Clears.end());
    for (StoreInst *St : It->second.Stores)
      if (reachAvoid(St, E, Blk))
        return false;
    ++LoanSkipped;
    return true;
  }

  // [LLM-generated] R10 (D72) free log: a small global ring of the last
  // freed [base, len) ranges and a free counter. A free event appends; a
  // caller whose live heap-capable frame slots are read after a call checks
  // them against the entries the call appended (frees in other frames, hu5).
  // Fail-safe: an overflowed ring only misses clears, it never adds one.
  // R11 (D77): ring size and entries checked per call are options; the
  // global's name carries the size so differently built crates cannot mix.
  // D115: those entries are checked by one loop, not FLogCheck unrolled copies.
  unsigned FLogN = 8, FLogCheck = 4;
  SmallPtrSet<const Function *, 32> MayFree;
  // [LLM-generated] RC-71 (unified u0.2 3.1 P3/P5): the memory attributes of
  // a call (nofree, readonly, inaccessiblememonly) are premises only where they
  // are not a front end's assertion: an intrinsic, or a declaration of a known
  // library function (TLI, the platform library contract). A definition in
  // this module is judged by its body (the MayFree fixpoint), not by its
  // attributes; any other declaration or call-site attribute may lie.
  std::optional<TargetLibraryInfoImpl> TLII;
  std::optional<TargetLibraryInfo> TLI;
  bool trustedMemAttrs(const CallBase *C) {
    const Function *Fn = C->getCalledFunction();
    if (!Fn)
      return false;
    if (Fn->isIntrinsic())
      return true;
    if (!Fn->isDeclaration())
      return false;
    if (!TLI) {
      TLII.emplace(M.getTargetTriple());
      TLI.emplace(*TLII);
    }
    LibFunc LF;
    return TLI->getLibFunc(*Fn, LF) && TLI->has(LF);
  }
  bool callMayFree(const CallBase *C) {
    if (C->hasFnAttr(Attribute::NoFree) && trustedMemAttrs(C))
      return false;
    if (C->getOperandBundle(memannot::TagFree))
      return true;
    const Function *Fn = C->getCalledFunction();
    if (!Fn)
      return true;
    if (Fn->isIntrinsic())
      return false;
    if (Fn->isDeclaration())
      return !(trustedMemAttrs(C) && Fn->doesNotFreeMemory());
    return MayFree.count(Fn);
  }
  void computeMayFree() {
    bool Changed = true;
    while (Changed) {
      Changed = false;
      for (Function &F : M) {
        if (F.isDeclaration() || MayFree.count(&F))
          continue;
        for (Instruction &I : instructions(F))
          if (auto *CB = dyn_cast<CallBase>(&I); CB && callMayFree(CB)) {
            MayFree.insert(&F);
            Changed = true;
            break;
          }
      }
    }
  }
  // [LLM-generated] R12 (D80, "aflog"): argument-free free log. Only frees of
  // objects reached from a function argument append to the log, and only calls
  // passing a pointer to a callee that may free through that argument check it
  // (lu6: an owner moved into a callee that drops it). Frees of a function's
  // own allocations and calls that cannot free a caller's object stay unchecked.
  DenseMap<const Function *, SmallBitVector> FreesArg;
  static int argOf(Value *V) {
    SmallPtrSet<Value *, 16> Seen;
    SmallVector<Value *, 8> W{V};
    while (!W.empty()) {
      Value *X = W.pop_back_val()->stripPointerCasts();
      if (!Seen.insert(X).second)
        continue;
      if (auto *A = dyn_cast<Argument>(X))
        return A->getArgNo();
      if (auto *G = dyn_cast<GetElementPtrInst>(X))
        W.push_back(G->getPointerOperand());
      else if (auto *L = dyn_cast<LoadInst>(X))
        W.push_back(L->getPointerOperand());
      else if (auto *P = dyn_cast<PHINode>(X))
        for (Value *In : P->incoming_values())
          W.push_back(In);
      else if (auto *S = dyn_cast<SelectInst>(X)) {
        W.push_back(S->getTrueValue());
        W.push_back(S->getFalseValue());
      } else if (auto *C = dyn_cast<CallBase>(X); C && C->arg_size() &&
                 C->getCalledFunction() && C->getCalledFunction()->isIntrinsic() &&
                 C->getArgOperand(0)->getType()->isPointerTy())
        W.push_back(C->getArgOperand(0));
      else if (auto *C = dyn_cast<CallBase>(X); C && C->getCalledFunction() &&
                 C->getCalledFunction()->getName().starts_with("llvm.mem.claim"))
        W.push_back(C->getArgOperand(0));
      else if (auto *I2P = dyn_cast<IntToPtrInst>(X))
        W.push_back(I2P->getOperand(0));
    }
    return -1;
  }
  bool callFreesArg(const CallBase *C, unsigned J) const {
    const Function *Fn = C->getCalledFunction();
    if (!Fn)
      return false;
    auto It = FreesArg.find(Fn);
    return It != FreesArg.end() && J < It->second.size() && It->second.test(J);
  }
  void computeFreesArg() {
    bool Changed = true;
    while (Changed) {
      Changed = false;
      for (Function &F : M) {
        if (F.isDeclaration())
          continue;
        SmallBitVector &BV = FreesArg[&F];
        if (BV.size() < F.arg_size())
          BV.resize(F.arg_size());
        for (Instruction &I : instructions(F)) {
          auto *CB = dyn_cast<CallBase>(&I);
          if (!CB)
            continue;
          SmallVector<Value *, 4> Freed;
          if (auto OB = CB->getOperandBundle(memannot::TagFree))
            Freed.push_back(OB->Inputs[0]);
          for (unsigned J = 0; J < CB->arg_size(); ++J)
            if (callFreesArg(CB, J))
              Freed.push_back(CB->getArgOperand(J));
          for (Value *P : Freed) {
            int A = argOf(P);
            if (A >= 0 && !BV.test(A)) {
              BV.set(A);
              Changed = true;
            }
          }
        }
      }
    }
  }
  GlobalVariable *FLogGV = nullptr;
  GlobalVariable *flog() {
    if (FLogGV)
      return FLogGV;
    Type *I64 = Type::getInt64Ty(M.getContext());
    auto *Ent = ArrayType::get(I64, 2 * FLogN);
    auto *Ty = StructType::get(M.getContext(), {I64, Ent});
    std::string Name = FLogN == 8 ? "__cheri_free_log" : "__cheri_free_log" + std::to_string(FLogN);
    FLogGV = M.getGlobalVariable(Name);
    if (!FLogGV) {
      FLogGV = new GlobalVariable(M, Ty, false, GlobalValue::LinkOnceODRLinkage,
                                  Constant::getNullValue(Ty), Name,
                                  nullptr, GlobalValue::NotThreadLocal, 200);
      FLogGV->setVisibility(GlobalValue::HiddenVisibility);
      FLogGV->setAlignment(Align(16));
    }
    return FLogGV;
  }
  Value *flogCount(IRBuilder<> &B) {
    return B.CreateAlignedLoad(B.getInt64Ty(), flog(), Align(8), true, "cheri.flog.n");
  }
  Value *flogEnt(IRBuilder<> &B, Value *Idx, unsigned Field) {
    Type *I64 = B.getInt64Ty();
    Value *I = B.CreateAdd(B.CreateShl(B.CreateAnd(Idx, FLogN - 1), 1), B.getInt64(Field));
    return B.CreateInBoundsGEP(flog()->getValueType(), flog(), {B.getInt32(0), B.getInt32(1), I});
    (void)I64;
  }
  void flogAppend(IRBuilder<> &B, Value *Lo, Value *Len) {
    Value *N = flogCount(B);
    B.CreateAlignedStore(Lo, flogEnt(B, N, 0), Align(8), true);
    B.CreateAlignedStore(Len, flogEnt(B, N, 1), Align(8), true);
    B.CreateAlignedStore(B.CreateAdd(N, B.getInt64(1)), flog(), Align(8), true);
    ++FLogFrees;
  }
  // Self-referential loop id. Unroll (and unroll-and-jam) would turn this
  // back into FLogCheck copies; vectorising a volatile cap check is not a
  // win and can spill the capability being tested. LICM / LSR stay enabled
  // so the hoisted log pointer can live in one register.
  static MDNode *flogLoopMetadata(LLVMContext &Ctx) {
    MDNode *NoUnroll = MDNode::get(
        Ctx, {MDString::get(Ctx, "llvm.loop.unroll.disable")});
    MDNode *NoJam = MDNode::get(
        Ctx, {MDString::get(Ctx, "llvm.loop.unroll_and_jam.disable")});
    Metadata *False =
        ConstantAsMetadata::get(ConstantInt::getFalse(Ctx));
    MDNode *NoVec = MDNode::get(
        Ctx, {MDString::get(Ctx, "llvm.loop.vectorize.enable"), False});
    MDNode *ID = MDNode::getDistinct(Ctx, {nullptr, NoUnroll, NoJam, NoVec});
    ID->replaceOperandWith(0, ID);
    return ID;
  }
  // [LLM-generated] D115. One checkAndClear template per slot, all of them
  // inside a single loop shared by this call:
  //   for K = 0 .. min(D, FLogCheck)-1:
  //     (Lo, Len) = log[N1 - 1 - K]   // flogEnt's ring mask, same as before
  //     checkAndClear(slot, Lo, Len)
  // A per-slot loop would repeat the index, the ring mask and both volatile
  // log loads once per slot. Sharing them is less IR and less code. Each
  // template loads, tests and stores its capability before the next slot, so
  // the cap under test dies at the store and a second slot does not extend a
  // cap live range. The loop-carried state is the integer index plus the log
  // pointer materialised once in the preheader.
  //
  // The loop is bottom-tested, so it is only sound inside the D != 0 split
  // the caller already emitted. D == 0 must not run K = 0: that would read
  // log[N1 - 1], an entry this call did not append, and could invent a clear.
  // Ring overflow still only misses a clear (the mask never addresses a
  // slot outside the ring, and K stops at FLogCheck).
  // range_checks increments once per template, in checkAndClear, not per K.
  void emitFlogLoop(Instruction *ThenTerm, Value *N1, Value *D,
                    ArrayRef<Slot> Ss) {
    assert(FLogCheck != 0 && "zero trip count would still run the body");
    BasicBlock *Enter = ThenTerm->getParent();
    BasicBlock *Exit = ThenTerm->getSuccessor(0);
    Function *Fn = Enter->getParent();
    LLVMContext &Ctx = Fn->getContext();
    BasicBlock *Header = BasicBlock::Create(Ctx, "cheri.flog.loop", Fn, Exit);
    Enter->setName("cheri.flog.enter");
    ThenTerm->eraseFromParent();
    // The empty then-block was the only D != 0 predecessor of Exit.
    Exit->replacePhiUsesWith(Enter, Header);

    IRBuilder<> PH(Enter);
    Value *Bound = PH.CreateBinaryIntrinsic(
        Intrinsic::umin, D, PH.getInt64(FLogCheck), {}, "cheri.flog.bound");
    // flogEnt's (0, 1, 0): the first i64 of the {count, entries[]} ring.
    // Insert, do not let the builder fold this into a constant expression,
    // so the log capability is one SSA value in the preheader (one register
    // across the loop) rather than rematerialised at each GEP.
    // The loop then applies the same ((idx & (FLogN-1)) << 1) + field.
    Value *Entries = PH.Insert(
        GetElementPtrInst::CreateInBounds(
            flog()->getValueType(), flog(),
            {PH.getInt32(0), PH.getInt32(1), PH.getInt64(0)}),
        "cheri.flog.ptr");
    PH.CreateBr(Header);

    IRBuilder<> HB(Header);
    PHINode *K = HB.CreatePHI(HB.getInt64Ty(), 2, "cheri.flog.k");
    K->addIncoming(HB.getInt64(0), Enter);
    // KNext = K + 1, so the entry is log[N1 - (K + 1)], today's Idx.
    Value *KNext =
        HB.CreateAdd(K, HB.getInt64(1), "cheri.flog.knext", true, false);
    Value *Idx = HB.CreateSub(N1, KNext, "cheri.flog.idx");
    Value *SlotIx =
        HB.CreateAnd(Idx, HB.getInt64(FLogN - 1), "cheri.flog.slot");
    Value *Pair = HB.CreateShl(SlotIx, 1, "cheri.flog.pair", true, false);
    Value *LoPtr =
        HB.CreateInBoundsGEP(HB.getInt64Ty(), Entries, Pair, "cheri.flog.lop");
    Value *LenOff =
        HB.CreateAdd(Pair, HB.getInt64(1), "cheri.flog.lenoff", true, false);
    Value *LenPtr = HB.CreateInBoundsGEP(HB.getInt64Ty(), Entries, LenOff,
                                         "cheri.flog.lenp");
    Value *Lo = HB.CreateAlignedLoad(HB.getInt64Ty(), LoPtr, Align(8), true,
                                     "cheri.flog.lo");
    Value *Len = HB.CreateAlignedLoad(HB.getInt64Ty(), LenPtr, Align(8), true,
                                      "cheri.flog.len");
    for (Slot S : Ss)
      checkAndClear(HB, S, Lo, Len, "cheri_inv_free");
    Value *More = HB.CreateICmpULT(KNext, Bound, "cheri.flog.more");
    Instruction *Back = HB.CreateCondBr(More, Header, Exit);
    K->addIncoming(KNext, Header);
    Back->setMetadata(LLVMContext::MD_loop, flogLoopMetadata(Ctx));
    ++FLogLoops;
  }
  void flogCalls(Function &F, MapVector<AllocaInst *, SmallVector<int64_t, 2>> &CapSlots,
                 DominatorTree &DT) {
    SmallVector<CallBase *, 8> Calls;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        // RC-71: readonly / inaccessiblememonly only from trusted attributes
        // (trustedMemAttrs); noreturn stays: LLVM already treats the code after
        // such a call as unreachable, so no check placed there could run.
        if (isa<IntrinsicInst>(CB) || CB->isInlineAsm() || isa<InvokeInst>(CB) ||
            CB->getOperandBundle(memannot::TagFree) || CB->doesNotReturn() ||
            ((CB->onlyReadsMemory() || CB->onlyAccessesInaccessibleMemory()) &&
             trustedMemAttrs(CB)))
          continue;
        if (FLogMayFree && !callMayFree(CB)) {
          ++FLogNoFree;
          continue;
        }
        if (AFLog) {
          bool Any = false;
          for (unsigned J = 0; J < CB->arg_size() && !Any; ++J)
            Any = CB->getArgOperand(J)->getType()->isPointerTy() && callFreesArg(CB, J);
          if (!Any) {
            ++AFLogSkipCall;
            continue;
          }
        }
        Calls.push_back(CB);
      }
    // Decide every call first: the splits below invalidate DT.
    SmallVector<std::pair<CallBase *, SmallVector<Slot, 4>>, 8> Todo;
    for (CallBase *C : Calls) {
      SmallVector<Slot, 4> Ss;
      // An escaping slot may be rewritten by the callee with a capability to
      // an object allocated in a block the same call freed: not checked.
      for (auto &[S, Offs] : CapSlots)
        if (!escapes(S) && liveAt(S, C, DT) && readLater(S, C, DT))
          for (int64_t Off : Offs)
            if (mayHoldHeap({S, Off}))
              Ss.push_back({S, Off});
      if (!Ss.empty())
        Todo.push_back({C, Ss});
    }
    for (auto &[C, Ss] : Todo) {
      IRBuilder<> B(C);
      Value *N0 = flogCount(B);
      B.SetInsertPoint(C->getNextNode());
      Value *N1 = flogCount(B);
      Value *D = B.CreateSub(N1, N0, "cheri.flog.d");
      // D == 0 skips the whole bundle. Required, not just a fast path: the
      // loop below is bottom-tested and would otherwise read an older entry.
      Instruction *Then = SplitBlockAndInsertIfThen(
          B.CreateICmpNE(D, B.getInt64(0), "cheri.flog.nz"),
          &*B.GetInsertPoint(), false);
      if (FLogCheck != 0)
        emitFlogLoop(Then, N1, D, Ss);
      ++FLogCalls;
    }
  }

  void runOn(Function &F) {
    MapVector<AllocaInst *, SmallVector<int64_t, 2>> CapSlots;
    collectSlots(F, CapSlots);
    if (FLog) {
      // R10 (D72): every free event of every function appends to the log.
      for (Instruction &I : instructions(F))
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (!isa<InvokeInst>(CB))
            if (auto OB = CB->getOperandBundle(memannot::TagFree))
              if (DL.isFatPointer(OB->Inputs[0]->getType())) {
                if (AFLog && argOf(OB->Inputs[0]) < 0) {
                  ++AFLogSkipFree;
                  continue;
                }
                IRBuilder<> B(CB);
                Value *P = OB->Inputs[0];
                Value *Lo = B.CreateCall(decl(Intrinsic::cheri_cap_base_get, {B.getInt64Ty()}), {P});
                Value *Len = B.CreateCall(decl(Intrinsic::cheri_cap_length_get, {B.getInt64Ty()}), {P});
                Value *T = B.CreateCall(decl(Intrinsic::cheri_cap_tag_get), {P});
                flogAppend(B, Lo, B.CreateSelect(T, Len, B.getInt64(0)));
              }
    }
    // Feasibility count for loan-end invalidation (design only, 7.2).
    for (Instruction &I : instructions(F))
      if (I.getMetadata(memannot::LastUseMD)) {
        ++LUCarriers;
        if (Value *P = getLoadStorePointerOperand(&I)) {
          int64_t Off;
          Value *Root = GetPointerBaseWithConstantOffset(P, Off, DL);
          if (auto *LI = dyn_cast_or_null<LoadInst>(Root))
            if (isa<AllocaInst>(GetPointerBaseWithConstantOffset(LI->getPointerOperand(), Off, DL)))
              ++LUFrameCopies;
        }
      }
    // D91/D92: a free or scope end still clears registers when this function
    // has no frame capability slot for the existing range checks.
    // M7.1a: a move fact is cleared even when this function has no other
    // capability slot for the range checks.
    bool HasMove = false;
    bool HasLoanInto = false;
    bool HasStoreInto = false;
    for (Instruction &I : instructions(F)) {
      if (memannot::isMemStoreIntoFact(&I) ||
          memannot::isMemStoreIntoSlotFact(&I)) {
        ++StoreIntoFacts;
        HasStoreInto = true;
      }
      if (!Loan)
        continue;
      if (memannot::isMemMoveFact(&I))
        HasMove = true;
      if (memannot::isMemLoanIntoFact(&I)) {
        ++LoanIntoFacts;
        HasLoanInto = true;
      } else if (memannot::isMemLoanIntoValFact(&I)) {
        ++LoanIntoValFacts;
        HasLoanInto = true;
      } else if (auto *CB = dyn_cast<CallBase>(&I))
        if (memannot::isMemFact(CB) &&
            CB->getOperandBundle(memannot::TagLoanIntoPromoted))
          ++LoanIntoSkippedPromoted;
    }
    bool RegFree = InvCapReg && (Free || AFLog);
    bool RegScope = InvCapReg && Scope;
    // M7.1b: a loan_into fact is scanned even when this function has no other
    // frame capability slot. A promoted marker is only counted.
    if (CapSlots.empty() && WideByAlloca.empty() && !RegFree && !RegScope &&
        !HasMove && !HasLoanInto && !HasStoreInto)
      return;
    DominatorTree DT(F);
    buildCallReach(F);
    if (!CapSlots.empty()) {
      collectLoanSlots(F);
      if (Loan)
        loanClears(F, DT);
    }
    // Before flogCalls: that splits blocks. The free-log loop is unchanged.
    if (HasMove)
      moveClears(F, DT);
    // Plan while the CFG (and DT) still match the incoming IR. Emit after
    // flogCalls, which splits blocks; the carrier's next instruction stays.
    if (Loan && HasLoanInto) {
      loanIntoPlan(F, DT);
      loanIntoValPlan(F, DT);
    }
    if (HasStoreInto && (Loan || Free))
      storeIntoPlan(F, DT);
    SmallVector<IntrinsicInst *, 8> Ends;
    SmallVector<CallBase *, 4> Frees;
    for (Instruction &I : instructions(F)) {
      if (auto *II = dyn_cast<IntrinsicInst>(&I))
        if (II->getIntrinsicID() == Intrinsic::lifetime_end)
          Ends.push_back(II);
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (CB->getOperandBundle(memannot::TagFree))
          Frees.push_back(CB);
    }
    IRBuilder<> B(M.getContext());
    if (Scope)
      for (IntrinsicInst *E : Ends) {
        Value *Op = E->getArgOperand(E->arg_size() - 1)->stripPointerCasts();
        auto *A = dyn_cast<AllocaInst>(getUnderlyingObject(Op));
        B.SetInsertPoint(E);
        if (A && A->isStaticAlloca()) {
          std::optional<TypeSize> Sz = A->getAllocationSize(DL);
          if (Sz && !Sz->isScalable()) {
            ++ScopeEvents;
            if (InvOwnNullEff) {
              auto NullWord = [&](int64_t Off) {
                Value *P = Off ? B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), A, Off) : A;
                markClear(B.CreateAlignedStore(
                    ConstantPointerNull::get(PointerType::get(M.getContext(), 200)), P,
                    Align(16), InvVolatile), "cheri_inv_own");
                ++OwnNulled;
              };
              if (auto It = CapSlots.find(A); It != CapSlots.end())
                for (int64_t Off : It->second)
                  NullWord(Off);
              // Widened words are own-nulled here and nowhere else.
              if (auto W = WideByAlloca.find(A); W != WideByAlloca.end())
                for (int64_t Off : W->second) {
                  NullWord(Off);
                  ++OwnNulledWide;
                }
            }
            Value *Lo = nullptr;
            for (auto &[S, Offs] : CapSlots) {
              if (S == A || !liveAt(S, E, DT) || !readLater(S, E, DT))
                continue;
              if (owningSkip(S, Offs))
                continue;
              if (!Lo)
                Lo = B.CreateCall(decl(Intrinsic::cheri_cap_address_get, {B.getInt64Ty()}), {A});
              for (int64_t Off : Offs)
                if (mayHoldFrame({S, Off}, A) && !loanCovered(S, Off, E))
                  checkAndClear(B, {S, Off}, Lo, B.getInt64(Sz->getFixedValue()),
                                "cheri_inv_scope");
            }
          }
        }
        // D94: only when a real call follows. D99 tags a non-escaping alloca
        // so the late pass can drop it unless the register was spilled. The
        // pseudo is placed just after the last real use (D100), not at
        // lifetime.end, so the live range does not cross a later call.
        if (RegScope && callAfter(E))
          emitCapRegsKind(B, A ? static_cast<Value *>(A) : Op, E, DT,
                          CapRegScope, KindScopeLocal);
      }
    auto clearFreedReg = [&](CallBase *C, Instruction *At) {
      if (!At)
        return;
      Value *P = C->getOperandBundle(memannot::TagFree)->Inputs[0];
      if (!DL.isFatPointer(P->getType()))
        return;
      B.SetInsertPoint(At);
      // D91: the pointer passed to dealloc and dominating copies. Aflog
      // records base/length before the call; this clear is after it, and
      // after any frame-slot range check inserted at the same point.
      // M7.2c: only rustc's post-dealloc llvm.mem.fact free is a real heap
      // free. A free bundle on another call (realloc may return the same
      // block) keeps the drop-if-live rule.
      // [LLM-generated] ABI u0.2 5.1: so is a library free fact (origin spec,
      // -cheri-free-facts) on a free / operator delete call: those always free
      // the block (realloc never gets one), so a register still live after
      // the call loses its tag instead of keeping the stale capability.
      bool SpecFree = false;
      if (auto Info = memannot::bundleFactInfo(*C, memannot::TagFree))
        SpecFree = memannot::factOrigin(*Info) == memannot::FO_Spec &&
                   memannot::isDeallocCall(*C);
      bool Heap = InvHeapFreeUntag && !memannot::cheriInvalidateNone() &&
                  (memannot::isMemFact(C) || SpecFree);
      emitCapRegsKind(B, P, At, DT, CapRegFree,
                      Heap ? KindHeapFree : KindLoanFree);
    };
    if (Free)
      for (CallBase *C : Frees) {
        // A musttail must be the instruction before the return. Inserting
        // the free clear after it is invalid IR, and it is not a zero site.
        if (isa<InvokeInst>(C))
          continue;
        if (auto *CI = dyn_cast<CallInst>(C))
          if (CI->isMustTailCall())
            continue;
        Value *P = C->getOperandBundle(memannot::TagFree)->Inputs[0];
        if (!DL.isFatPointer(P->getType()))
          continue;
        Instruction *At = C->getNextNode();
        ++FreeEvents;
        B.SetInsertPoint(C);
        Value *Lo = B.CreateCall(decl(Intrinsic::cheri_cap_base_get, {B.getInt64Ty()}), {P});
        Value *Len = B.CreateCall(decl(Intrinsic::cheri_cap_length_get, {B.getInt64Ty()}), {P});
        B.SetInsertPoint(At);
        for (auto &[S, Offs] : CapSlots) {
          if (!liveAt(S, C, DT) || !readLater(S, C, DT))
            continue;
          for (int64_t Off : Offs)
            if (mayHoldHeap({S, Off}) && !loanCovered(S, Off, C))
              checkAndClear(B, {S, Off}, Lo, Len, "cheri_inv_free");
        }
        // Slots not read again. Non-escaping: plain null. Escaping fixed
        // slots are already range-checked above (escape counts as a later
        // read there). Escaping widened words are not in that set.
        if (FreeDeadOpt == FreeDeadToggle::On) {
          SmallPtrSet<AllocaInst *, 8> SeenA;
          auto ClearDead = [&](AllocaInst *A, ArrayRef<int64_t> Offs,
                               bool WideOnly) {
            if (!SeenA.insert(A).second && !WideOnly)
              return;
            if (!liveAt(A, C, DT) || readAfter(A, C, DT))
              return;
            bool Esc = escapes(A);
            for (int64_t Off : Offs) {
              if (loanCovered(A, Off, C))
                continue;
              if (Esc) {
                if (!WideOnly)
                  continue;
                checkAndClear(B, {A, Off}, Lo, Len, "cheri_inv_free");
                ++FreeDeadChecked;
              } else {
                Value *P = Off ? B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), A, Off)
                               : A;
                markClear(B.CreateAlignedStore(
                              ConstantPointerNull::get(
                                  PointerType::get(M.getContext(), 200)),
                              P, Align(16), InvVolatile),
                          "cheri_inv_free_dead");
                ++FreeDeadPlain;
              }
            }
          };
          for (auto &[A, Offs] : CapSlots)
            ClearDead(A, Offs, false);
          for (auto &[A, Offs] : WideByAlloca)
            ClearDead(A, Offs, true);
        }
        clearFreedReg(C, At);
      }
    else if (RegFree)
      for (CallBase *C : Frees) {
        if (isa<InvokeInst>(C))
          continue;
        if (auto *CI = dyn_cast<CallInst>(C))
          if (CI->isMustTailCall())
            continue;
        clearFreedReg(C, C->getNextNode());
      }
    // Out-of-line drop: the mem.free is in the callee. Slots that still hold
    // a capability derived from the dropped owner, and are not read again,
    // are cleared here. Same plain-null / range-check split as an inline free.
    if (FreeDeadOpt == FreeDeadToggle::On &&
        FreeDeadCallsOpt == FreeDeadToggle::On) {
      for (Instruction &I : instructions(F)) {
        auto *C = dyn_cast<CallBase>(&I);
        if (!C || C->getOperandBundle(memannot::TagFree) || C->isInlineAsm())
          continue;
        if (!isOwnerFreeCall(*C) && !takesMovedOwner(*C, DT))
          continue;
        if (auto *CI = dyn_cast<CallInst>(C))
          if (CI->isMustTailCall())
            continue;
        Instruction *At = C->getNextNode();
        if (!At)
          continue;
        struct DeadHit {
          AllocaInst *A;
          int64_t Off;
          const Value *Bounds;
        };
        SmallVector<DeadHit, 8> Plain, Checked;
        auto Consider = [&](AllocaInst *A, int64_t Off,
                            ArrayRef<const Value *> Aliases, const Value *Owner) {
          const Value *Heap = nullptr;
          if (!slotHoldsOwner(A, Off, Aliases, &Heap))
            return;
          if (!liveAt(A, C, DT) || readAfter(A, C, DT) || loanCovered(A, Off, C))
            return;
          const Value *Bounds = Heap ? Heap : Owner;
          if (escapes(A))
            Checked.push_back({A, Off, Bounds});
          else
            Plain.push_back({A, Off, nullptr});
        };
        for (Value *Owner : C->args()) {
          if (!DL.isFatPointer(Owner->getType()))
            continue;
          if (memannot::isDeallocCall(*C)) {
            const Function *CF = C->getCalledFunction();
            StringRef N = CF ? CF->getName() : "";
            bool NamedDrop = N.contains("drop_in_place") || N.contains("drop_glue");
            if (!NamedDrop) {
              unsigned Idx = 0;
              bool ND = false;
              for (; Idx < C->arg_size(); ++Idx)
                if (C->getArgOperand(Idx) == Owner &&
                    C->paramHasAttr(Idx, Attribute::NoUndef))
                  ND = true;
              if (!ND)
                continue;
            }
          }
          SmallVector<const Value *, 4> Aliases;
          ownerAliases(Owner, C, DT, Aliases);
          Plain.clear();
          Checked.clear();
          for (auto &[A, Offs] : CapSlots)
            for (int64_t Off : Offs)
              Consider(A, Off, Aliases, Owner);
          for (auto &[A, Offs] : WideByAlloca)
            for (int64_t Off : Offs)
              Consider(A, Off, Aliases, Owner);
          B.SetInsertPoint(At);
          for (const DeadHit &H : Plain) {
            Value *P = H.Off ? B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), H.A, H.Off)
                             : H.A;
            markClear(B.CreateAlignedStore(
                          ConstantPointerNull::get(
                              PointerType::get(M.getContext(), 200)),
                          P, Align(16), InvVolatile),
                      "cheri_inv_free_dead");
            ++FreeDeadCallPlain;
          }
          DenseMap<const Value *, std::pair<Value *, Value *>> Bounds;
          for (const DeadHit &H : Checked) {
            auto &BL = Bounds[H.Bounds];
            if (!BL.first) {
              B.SetInsertPoint(C);
              BL.first = B.CreateCall(
                  decl(Intrinsic::cheri_cap_base_get, {B.getInt64Ty()}),
                  {const_cast<Value *>(H.Bounds)});
              BL.second = B.CreateCall(
                  decl(Intrinsic::cheri_cap_length_get, {B.getInt64Ty()}),
                  {const_cast<Value *>(H.Bounds)});
              B.SetInsertPoint(At);
            }
            checkAndClear(B, {H.A, H.Off}, BL.first, BL.second, "cheri_inv_free");
            ++FreeDeadCallChecked;
          }
        }
      }
    }
    if (FLog && !CapSlots.empty())
      flogCalls(F, CapSlots, DT); // last DT user: it splits blocks
    if (Loan && !PendingLoanInto.empty())
      loanIntoEmit();
    if (!PendingStoreInto.empty())
      storeIntoEmit();
  }

  void run() {
    FLogN = FLogRing;
    FLogCheck = std::min<unsigned>(FLogChecks, FLogN);
    if (FLog && FLogMayFree)
      computeMayFree();
    if (AFLog)
      computeFreesArg();
    for (Function &F : M)
      if (!F.isDeclaration())
        runOn(F);
    if (!InvStatsOut.empty()) {
      std::error_code EC;
      raw_fd_ostream OS(InvStatsOut, EC, sys::fs::OF_Append | sys::fs::OF_Text);
      if (!EC)
        OS << "cheri-invalidate: " << M.getModuleIdentifier() << " mode="
           << InvalidateOpt << " cap_slots=" << Slots
           << " scope_events=" << ScopeEvents << " free_events=" << FreeEvents
           << " own_nulled=" << OwnNulled << " range_checks=" << RangeChecks
           << " lu_carriers=" << LUCarriers
           << " lu_frame_copies=" << LUFrameCopies << " filtered=" << Filtered
           << " loan_facts=" << LoanFacts << " loan_slots=" << LoanSlots
           << " loan_clears=" << LoanClears << " loan_skipped=" << LoanSkipped << " loan_escaped=" << LoanEscaped
           << " asm_noescape=" << AsmNoEscape << " flog_frees=" << FLogFrees
         << " flog_calls=" << FLogCalls << " flog_loops=" << FLogLoops
         << " flog_nofree=" << FLogNoFree
         << " aflog_skip_free=" << AFLogSkipFree << " aflog_skip_call=" << AFLogSkipCall
         << " capreg_loan=" << CapRegLoan << " capreg_free=" << CapRegFree
         << " capreg_scope=" << CapRegScope << " move_nulls=" << MoveNulls
         << " move_null_skipped_live=" << MoveNullSkippedLive
         << " loan_into_facts=" << LoanIntoFacts
         << " loan_into_scans=" << LoanIntoScans
         << " loan_into_nulls=" << LoanIntoNulls
         << " loan_into_skipped_freed=" << LoanIntoSkippedFreed
         << " loan_into_skipped_moved=" << LoanIntoSkippedMoved
         << " loan_into_moved_live=" << LoanIntoMovedLive
         << " loan_into_freed_wipe=" << LoanIntoFreedWipe
         << " loan_into_skipped_wiped=" << LoanIntoSkippedWiped
         << " loan_into_wipe_anchored=" << LoanIntoWipeAnchored
         << " loan_into_skipped_promoted=" << LoanIntoSkippedPromoted
         << " loan_into_skipped_noval=" << LoanIntoSkippedNoval
         << " loan_into_val_facts=" << LoanIntoValFacts
         << " loan_into_skipped_val_freed=" << LoanIntoSkippedValFreed
         << " loan_into_skipped_val_reassigned=" << LoanIntoSkippedValReassigned
         << " wide_allocas=" << WideAllocas
         << " wide_skipped_large=" << WideSkippedLarge
         << " own_nulled_wide=" << OwnNulledWide
         << " free_dead_plain=" << FreeDeadPlain
         << " free_dead_checked=" << FreeDeadChecked
         << " free_dead_call_plain=" << FreeDeadCallPlain
         << " free_dead_call_checked=" << FreeDeadCallChecked
         << " store_into_facts=" << StoreIntoFacts
         << " store_into_nulls=" << StoreIntoNulls
         << " store_into_skipped_unready=" << StoreIntoSkippedUnready
         << " store_into_skipped_reassigned=" << StoreIntoSkippedReassigned
         << " ffi_borrow_facts=" << FfiBorrowFacts
         << " ffi_narrows=" << FfiNarrows
         << " ffi_retain_skipped=" << FfiRetainSkipped
         << " wipe_cap_words_facts=" << WipeCapWordsFacts
         << " wipe_cap_words_calls=" << WipeCapWordsCalls
         << " wipe_cap_words_inlined=" << WipeCapWordsInlined
         << " wipe_cap_words_skipped=" << WipeCapWordsSkipped
         << " croot_slots=" << CrootSlots
         << " croot_walks=" << CrootWalks
         << " croot_nulls=" << CrootNulls
         << " sret_slots=" << SretSlots
         << " loan_into_exit_anchor=" << LoanIntoExitAnchors
         << " store_into_int=" << StoreIntoIntCompares
         << " owning_skipped=" << OwningSkipped
         << " owning_ignored=" << OwningIgnored
         << "\n";
      // [LLM-generated] RC-64: a separate line, only when an assumed retain
      // was narrowed, so stats files of builds without one stay unchanged.
      if (!EC && FfiRetainAssumedNarrowed)
        OS << "cheri-ffi-retain-assumed: " << M.getModuleIdentifier()
           << " narrowed=" << FfiRetainAssumedNarrowed << "\n";
    }
    // [LLM-generated] M7.2i: a separate line, only when a mark clear was
    // planted, so stats files of builds without one stay unchanged.
    if (StoreIntoMarkNulls) {
      std::string Line = "cheri-stores-into-mark-nulls: " +
                         M.getModuleIdentifier() +
                         " nulls=" + std::to_string(StoreIntoMarkNulls) +
                         " fns=";
      for (size_t I = 0; I != StoreIntoMarkFns.size(); ++I)
        Line += (I ? "," : "") + StoreIntoMarkFns[I];
      memannot::appendInvalidateStatsLine(Line);
    }
    // [LLM-generated] M7.2m: same, for byte-copy clears.
    if (StoreIntoBytesNulls)
      memannot::appendInvalidateStatsLine(
          "cheri-store-into-bytes-nulls: " + M.getModuleIdentifier() +
          " nulls=" + std::to_string(StoreIntoBytesNulls));
  }
};
} // namespace

// [LLM-generated] R9 (D67 gating): the inliner keeps an inlined
// deallocator's free fact only when free mode is on.
bool memannot::cheriInvalidateFreeActive() {
  StringRef Mode = InvalidateOpt;
  return Mode == "all" || Mode.contains("free");
}

// [LLM-generated] M7.1c. One switch for the IR planting, the helper attribute,
// the tail-call demotion, and the backend cmoves. Off leaves those calls as
// they were before this pass.
enum class FreeZeroToggle { Off, On };
static cl::opt<FreeZeroToggle> FreeZeroRegsOpt(
    "cheri-free-zero-regs", cl::init(FreeZeroToggle::On), cl::Hidden,
    cl::desc("M7.1c: after a mem.free call, cmove dead caller-saved "
             "capability registers to cnull (purecap)"),
    cl::values(clEnumValN(FreeZeroToggle::Off, "off", "do not zero"),
               clEnumValN(FreeZeroToggle::On, "on",
                          "zero (default on purecap)")));

bool memannot::cheriFreeZeroRegsEnabled() {
  return FreeZeroRegsOpt == FreeZeroToggle::On;
}

// [LLM-generated] M7.1c-2c-narrow. Bench was paying for a cmove at every dead
// CSR, including fmt and base64, where the epilogue restore already drops the
// capability. Default mayfree plants a clear only across a free.
enum class DeadCapToggle { Off, MayFree, All };
static cl::opt<DeadCapToggle> DeadCapOpt(
    "cheri-invalidate-dead-csr", cl::init(DeadCapToggle::MayFree), cl::Hidden,
    cl::desc("M7.1c-2c: null a dead callee-saved capability and a dead "
             "capability spill slot"),
    cl::values(clEnumValN(DeadCapToggle::Off, "off", "do not clear"),
               clEnumValN(DeadCapToggle::MayFree, "mayfree",
                          "only across a mem.free or moved-owner call (default)"),
               clEnumValN(DeadCapToggle::All, "all",
                          "across any later call or return")));

bool memannot::cheriInvalidateNone() { return StringRef(InvalidateOpt) == "none"; }

memannot::CheriDeadCapMode memannot::cheriDeadCapMode() {
  switch (DeadCapOpt) {
  case DeadCapToggle::Off:
    return CheriDeadCapMode::Off;
  case DeadCapToggle::All:
    return CheriDeadCapMode::All;
  case DeadCapToggle::MayFree:
    return CheriDeadCapMode::MayFree;
  }
  return CheriDeadCapMode::MayFree;
}

// [LLM-generated] M7.1c-2c-narrow. Tag may-free calls before ISel, on a
// DominatorTree that lives only for this function. LowerCall reads the
// attribute; it does not rebuild a tree. A process-wide cache here races
// when rustc runs ISel on many codegen units at once.
static void tagMayFreeCalls(Module &M) {
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    DominatorTree DT(F);
    const DataLayout &DL = M.getDataLayout();
    SmallVector<std::pair<const Instruction *, const Value *>, 4> Moves;
    SmallVector<std::tuple<const Instruction *, const Value *, const Value *>, 4>
        Xfers;
    for (const Instruction &J : instructions(F)) {
      if (memannot::isMemMoveFact(&J)) {
        if (const Value *Slot = memannot::slotClobber(&J))
          Moves.emplace_back(&J, getUnderlyingObject(Slot));
      }
      if (const auto *MT = dyn_cast<MemTransferInst>(&J))
        Xfers.emplace_back(MT, getUnderlyingObject(MT->getRawDest()),
                           getUnderlyingObject(MT->getRawSource()));
    }
    auto takesMoved = [&](const CallBase &CB) {
      for (const Value *Arg : CB.args()) {
        if (!DL.isFatPointer(Arg->getType()))
          continue;
        const Value *U = getUnderlyingObject(Arg);
        for (auto [Fact, Mv] : Moves)
          if (DT.dominates(Fact, &CB) && U == Mv)
            return true;
        for (auto [MT, Dest, Src] : Xfers) {
          if (!DT.dominates(MT, &CB) || Dest != U)
            continue;
          for (auto [Fact, Mv] : Moves)
            if (DT.dominates(Fact, &CB) && Src == Mv)
              return true;
        }
      }
      return false;
    };
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      bool MayFree = false;
      if (CB->getOperandBundle(memannot::TagFree))
        MayFree = true;
      else if (!CB->isInlineAsm()) {
        if (const Function *CF = CB->getCalledFunction()) {
          StringRef N = CF->getName();
          if (N.contains("drop_in_place") || N.contains("drop_glue"))
            MayFree = true;
        }
        if (!MayFree && memannot::isDeallocCall(*CB))
          MayFree = true;
        if (!MayFree && takesMoved(*CB))
          MayFree = true;
        // [LLM-generated] M7.2f: the callee frees or relocates by spec.
        if (!MayFree && InvSpecFreesMayFree &&
            !memannot::cheriInvalidateNone() && CB->getCalledFunction() &&
            CB->getCalledFunction()->hasFnAttribute(memannot::SpecFreesAttr))
          MayFree = true;
        // [LLM-generated] M7.2c: an owned Box can be moved in SSA,
        // without a moved alloca. Its callee may free it.
        for (unsigned A = 0; !MayFree && A != CB->arg_size(); ++A)
          if (InvBoxFamilyMayFree && !memannot::cheriInvalidateNone() &&
              DL.isFatPointer(CB->getArgOperand(A)->getType()) &&
              memannot::hasOwnedFamilyParam(CB->getAttributes(), A))
            MayFree = true;
      }
      if (MayFree)
        CB->addFnAttr(Attribute::get(CB->getContext(), "cheri-may-free"));
    }
  }
}


// [LLM-generated] M7.1d CR-1. Collect typic C-root slot addresses from the
// module-local table rustc (or a later CR-2 section) emits. The preferred
// form is a constant
//   @__cheri_croot = { i64 N, ptr @__cheri_croot_slots }
//   @__cheri_croot_slots = [N x ptr addrspace(200)] [ptr @SLOT, ...]
// If that header is absent or empty, plant nothing. A later link-time
// section can add entries under section "cheri_croot" as pointer constants.
// [LLM-generated] ABI v0.3 2.8 / 2.14: the root set is now the linker section
// "cheri_roots" (see memannot::RootsSection): every global placed there is
// one { ptr addrspace(200) address, i64 length } descriptor. Each 16-byte
// granule of a descriptor's range is a slot. The __cheri_croot table above
// is the legacy form, still read for one release (counted in CrootLegacy).
static unsigned CrootLegacy = 0;
static void collectCrootSlots(Module &M, SmallVectorImpl<Value *> &Slots) {
  auto addSlot = [&](Value *V) {
    if (!V)
      return;
    Value *P = V->stripPointerCasts();
    if (!P->getType()->isPointerTy())
      return;
    if (auto *GV = dyn_cast<GlobalVariable>(P)) {
      if (GV->getName() == "__cheri_croot" ||
          GV->getName() == "__cheri_croot_slots" ||
          GV->getSection() == memannot::RootsSection)
        return;
    }
    if ((isa<GlobalVariable>(P) || isa<GEPOperator>(P) || isa<Constant>(P)) &&
        !is_contained(Slots, P))
      Slots.push_back(P);
  };
  auto addFromInit = [&](Constant *Init) {
    if (!Init)
      return;
    if (auto *CA = dyn_cast<ConstantArray>(Init)) {
      for (unsigned I = 0, E = CA->getNumOperands(); I != E; ++I)
        addSlot(CA->getOperand(I));
      return;
    }
    if (auto *CV = dyn_cast<ConstantVector>(Init)) {
      for (unsigned I = 0, E = CV->getNumOperands(); I != E; ++I)
        addSlot(CV->getOperand(I));
      return;
    }
    addSlot(Init);
  };
  // cheri_roots descriptors, in module order (rustc emits them sorted).
  // A range longer than one capability contributes one slot per granule, up
  // to MaxRootGranules (the runtime epoch walk covers the rest).
  constexpr uint64_t CapBytes = 16, MaxRootGranules = 16;
  Type *I8 = Type::getInt8Ty(M.getContext());
  for (GlobalVariable &GV : M.globals()) {
    if (GV.getSection() != memannot::RootsSection || !GV.hasInitializer())
      continue;
    auto *CS = dyn_cast<ConstantStruct>(GV.getInitializer());
    if (!CS || CS->getNumOperands() < 2)
      continue;
    auto *Addr = dyn_cast<Constant>(CS->getOperand(0));
    auto *Len = dyn_cast<ConstantInt>(CS->getOperand(1));
    if (!Addr || !Len || !Addr->getType()->isPointerTy() ||
        Addr->isNullValue())
      continue;
    uint64_t N = std::min<uint64_t>(Len->getZExtValue() / CapBytes,
                                    MaxRootGranules);
    for (uint64_t G = 0; G < N; ++G)
      addSlot(G == 0 ? Addr
                     : ConstantExpr::getGetElementPtr(
                           I8, Addr,
                           ConstantInt::get(Type::getInt64Ty(M.getContext()),
                                            G * CapBytes)));
  }
  if (GlobalVariable *Hdr = M.getGlobalVariable("__cheri_croot", /*AllowLocal=*/true)) {
    if (Hdr->hasInitializer()) {
      ++CrootLegacy;
      Constant *Init = Hdr->getInitializer();
      if (auto *CS = dyn_cast<ConstantStruct>(Init)) {
        if (CS->getNumOperands() >= 2) {
          Value *Arr = CS->getOperand(1)->stripPointerCasts();
          if (auto *AG = dyn_cast<GlobalVariable>(Arr))
            addFromInit(AG->getInitializer());
          else if (auto *CA = dyn_cast<ConstantArray>(Arr))
            addFromInit(CA);
        }
      } else {
        addFromInit(Init);
      }
    }
  }
}

// Insert, immediately before each mem.free, an exact-equal null of every
// C-root slot that still holds the freed cap. Ready-address stores only
// (the slots are globals). No ra/sp clear. Unrolled: official tables are
// tiny (the gadget has one slot). Empty / absent table: this is a no-op.
static void insertCrootWalk(Module &M) {
  if (!InvCroot)
    return;
  SmallVector<Value *, 8> Slots;
  collectCrootSlots(M, Slots);
  CrootSlots = Slots.size();
  if (Slots.empty())
    return;
  Type *CapTy = PointerType::get(M.getContext(), 200);
  Function *EqFn =
      Intrinsic::getOrInsertDeclaration(&M, Intrinsic::cheri_cap_equal_exact);
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<CallBase *, 8> Frees;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm())
        continue;
      auto FB = CB->getOperandBundle(memannot::TagFree);
      if (!FB || FB->Inputs.empty())
        continue;
      Frees.push_back(CB);
    }
    for (CallBase *Fr : Frees) {
      Value *Cap = Fr->getOperandBundle(memannot::TagFree)->Inputs[0];
      if (!Cap || !Cap->getType()->isPointerTy())
        continue;
      ++CrootWalks;
      for (Value *Slot : Slots) {
        if (!Slot)
          continue;
        BasicBlock *Cont = SplitBlock(
            Fr->getParent(), Fr->getIterator(),
            static_cast<DominatorTree *>(nullptr), nullptr, nullptr,
            "croot.cont");
        BasicBlock *Pre = Cont->getSinglePredecessor();
        Pre->getTerminator()->eraseFromParent();
        auto *NullBB =
            BasicBlock::Create(M.getContext(), "croot.null", &F, Cont);
        IRBuilder<> B(Pre);
        Value *Got = B.CreateAlignedLoad(CapTy, Slot, Align(16), "croot.got");
        Value *Eq = B.CreateCall(EqFn, {Got, Cap}, "croot.eq");
        B.CreateCondBr(Eq, NullBB, Cont);
        B.SetInsertPoint(NullBB);
        auto *St = B.CreateAlignedStore(
            ConstantPointerNull::get(cast<PointerType>(CapTy)), Slot, Align(16),
            InvVolatile);
        St->setMetadata("pcsections",
                        MDNode::get(M.getContext(),
                                    {MDString::get(M.getContext(),
                                                   "cheri_inv_croot")}));
        B.CreateBr(Cont);
        ++CrootNulls;
      }
    }
  }
}


// [LLM-generated] Temporal and initialization ABI lowering for C and hybrid
// Rust-C IR, through the mechanisms safe Rust already uses here.
//
// Temporal:
//  - Global permission is dropped (llvm.cheri.cap.perms.and, candperm) as
//    insertFfiNarrow does for call-site borrows. C facts sit on the callee's
//    signature instead of the call site, so the same drop is applied to a
//    capability argument whose callee parameter is "mem.own" k=borrow (or an
//    assumed k=retain), at the entry of a defined function whose parameter is
//    k=borrow, and on a return "mem.own" k=borrowed (before each return of a
//    defined function, after each call of a declaration). A borrowed
//    capability is then local: storing it into a global or the heap faults
//    (store local), while the caller's own copy keeps its permissions.
//  - A call whose callee parameter is a proved "mem.own" k=consume and whose
//    callee frees that argument (a deallocation call in its body, directly or
//    through another proved consumer) gets the "mem.free" bundle rustc puts
//    on deallocation calls, so the existing free invalidation clears the
//    caller's frame copies of the consumed pointer. A consume that does not
//    free (Box::leak), an assumed consume, and a library deallocation itself
//    (left to -cheri-free-facts) get nothing.
// Initialization (force initialization, like Rust):
//  - Uninitialized bytes that are not statically proved initialized are
//    zeroed with llvm.memset, never left as stale stack or heap contents,
//    and Load permission is not stripped.
//  - A defined function whose out-parameter carries "mem.inits" (on the
//    parameter or in the module's contract record) zeroes that range at
//    entry when the post-condition does not prove the bytes initialized on
//    every return (st=assumed, or conditional when=...), or when the body
//    reads the parameter before writing it. A proved unconditional
//    "mem.inits" whose body does not read before writing skips the zeroing.
//  - A declaration out-parameter with an unproved or conditional
//    "mem.inits" is zeroed by the caller before the call, over the known
//    alloca size or span length.
//  - A call that passes an untouched stack buffer to a callee that reads
//    its parameter before writing it (proved "initreq" in the contract
//    record, or a span "init=" requirement) zeroes the buffer first. A
//    proved initialized argument (span init=all, st=proved) discharges that.
// Status rule: assumed facts only add protection; a proved fact discharges
// only where it proves the obligation (a proved initialized input).
static cl::opt<bool> AbiTemporalLowering(
    "cheri-abi-temporal-lowering", cl::init(true), cl::Hidden,
    cl::desc("Lower C/hybrid temporal signature facts (callee k=borrow, "
             "k=borrowed returns, proved freeing k=consume) through the "
             "existing Global drop and mem.free invalidation"));
static cl::opt<bool> AbiInitLowering(
    "cheri-abi-init-lowering", cl::init(true), cl::Hidden,
    cl::desc("Lower C/hybrid initialization facts (mem.inits out-parameters, "
             "initreq read requirements) by zeroing unproved uninitialized "
             "bytes"));

static bool isCapTy(const Value *V) {
  auto *PTy = dyn_cast<PointerType>(V->getType());
  return PTy && PTy->getAddressSpace() == 200;
}

static bool isCapRet(const Function &F) {
  auto *PTy = dyn_cast<PointerType>(F.getReturnType());
  return PTy && PTy->getAddressSpace() == 200;
}

static std::optional<memannot::OwnFact> ownOf(const AttributeSet &AS) {
  if (!AS.hasAttribute(memannot::OwnAttr) &&
      !AS.hasAttribute(memannot::LegacyFfiBorrowAttr) &&
      !AS.hasAttribute(memannot::LegacyFfiRetainAttr))
    return std::nullopt;
  return memannot::getOwn(AS);
}

// The carrier's own entry: an "at=" output entry describes a slot, not the
// pointer itself.
static std::optional<memannot::OwnFact> carrierOwn(const AttributeSet &AS) {
  Attribute A = AS.getAttribute(memannot::OwnAttr);
  if (A.isValid() && A.isStringAttribute()) {
    SmallVector<memannot::OwnFact, 2> Es;
    if (!memannot::parseOwnEntries(A.getValueAsString(), Es))
      return std::nullopt;
    for (const memannot::OwnFact &E : Es)
      if (!E.At)
        return E;
    return std::nullopt;
  }
  return ownOf(AS);
}

static bool borrowLike(const memannot::OwnFact &O) {
  if (O.K == memannot::OwnFact::K_Borrow)
    return true;
  // As in insertFfiNarrow: an assumed retain is a claim nothing checks.
  return O.K == memannot::OwnFact::K_Retain &&
         O.Status == memannot::FS_Assumed;
}

static bool isPermsAnd(const Value *V) {
  auto *CB = dyn_cast<CallBase>(V);
  return CB && CB->getIntrinsicID() == Intrinsic::cheri_cap_perms_and;
}

static bool isBoundsSet(const Value *V) {
  auto *CB = dyn_cast<CallBase>(V);
  return CB && CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set;
}

static Value *andPerms(Module &M, Instruction *At, Value *Cap, uint64_t Mask,
                       const Twine &Name) {
  IRBuilder<> B(At);
  Type *I64 = Type::getInt64Ty(M.getContext());
  Function *And = Intrinsic::getOrInsertDeclaration(
      &M, Intrinsic::cheri_cap_perms_and, {I64});
  return B.CreateCall(And, {Cap, ConstantInt::get(I64, Mask)}, Name);
}

// Where instructions go right after a call (normal destination of an invoke).
static Instruction *afterCall(CallBase *CB) {
  if (isa<CallInst>(CB))
    return CB->getNextNode();
  if (auto *II = dyn_cast<InvokeInst>(CB))
    return &*II->getNormalDest()->getFirstInsertionPt();
  return nullptr;
}

// Proved "initreq" read requirements in this module's contract record.
static void readInitReqRecord(
    Module &M, std::set<std::pair<std::string, unsigned>> &Out) {
  NamedMDNode *NM = M.getNamedMetadata("cheri.contracts.abi");
  if (!NM)
    return;
  for (const MDNode *N : NM->operands()) {
    if (N->getNumOperands() < 5)
      continue;
    auto Str = [&](unsigned I) -> StringRef {
      auto *S = dyn_cast_or_null<MDString>(N->getOperand(I));
      return S ? S->getString() : StringRef();
    };
    StringRef Kind = Str(0);
    if ((Kind != "def" && Kind != "decl") || Str(3) != "initreq")
      continue;
    StringRef Place = Str(2);
    unsigned Idx = 0;
    if (!Place.consume_front("arg") || Place.getAsInteger(10, Idx))
      continue;
    StringRef Val = Str(4);
    if (!Val.starts_with("read") || !Val.contains("st=proved"))
      continue;
    Out.insert({Str(1).str(), Idx});
  }
}

// Parameters with a "mem.inits" post-condition in this module's contract
// record (C inference records it there), keyed by function and argument.
static void readInitsRecord(
    Module &M, std::map<std::pair<std::string, unsigned>, std::string> &Out) {
  NamedMDNode *NM = M.getNamedMetadata("cheri.contracts.abi");
  if (!NM)
    return;
  for (const MDNode *N : NM->operands()) {
    if (N->getNumOperands() < 5)
      continue;
    auto Str = [&](unsigned I) -> StringRef {
      auto *S = dyn_cast_or_null<MDString>(N->getOperand(I));
      return S ? S->getString() : StringRef();
    };
    StringRef Kind = Str(0);
    if ((Kind != "def" && Kind != "decl") || Str(3) != memannot::InitsAttr)
      continue;
    StringRef Place = Str(2);
    unsigned Idx = 0;
    if (!Place.consume_front("arg") || Place.getAsInteger(10, Idx))
      continue;
    Out.emplace(std::make_pair(Str(1).str(), Idx), Str(4).str());
  }
}

static StringRef spanText(const AttributeSet &AS) {
  Attribute A = AS.getAttribute(memannot::SpanAttr);
  if (!A.isValid() || !A.isStringAttribute())
    return StringRef();
  return A.getValueAsString();
}

static bool spanRequiresInit(const AttributeSet &AS) {
  return spanText(AS).contains("init=");
}

static bool spanProvedInitAll(const AttributeSet &AS) {
  StringRef V = spanText(AS);
  return V.contains("init=all") && V.contains("st=proved");
}

// Does the body of F read memory through A? Follows pointer derivations; a
// call that receives the pointer may read it.
static bool bodyReadsThrough(const Argument *A) {
  SmallVector<const Value *, 16> Work{A};
  SmallPtrSet<const Value *, 16> Seen{A};
  auto Add = [&](const Value *V) {
    if (Seen.insert(V).second)
      Work.push_back(V);
  };
  while (!Work.empty()) {
    const Value *V = Work.pop_back_val();
    for (const User *U : V->users()) {
      if (const auto *LI = dyn_cast<LoadInst>(U)) {
        if (LI->getPointerOperand() == V)
          return true;
        continue;
      }
      if (isa<GetElementPtrInst, CastInst, PHINode, SelectInst>(U)) {
        Add(U);
        continue;
      }
      if (const auto *SI = dyn_cast<StoreInst>(U)) {
        if (SI->getValueOperand() == V)
          return true; // the stored copy may be read elsewhere
        continue;
      }
      if (isa<ReturnInst, PtrToIntInst, ICmpInst>(U))
        continue;
      if (const auto *CB = dyn_cast<CallBase>(U)) {
        if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB))
          continue;
        switch (CB->getIntrinsicID()) {
        case Intrinsic::memset:
        case Intrinsic::memset_inline:
          continue;
        case Intrinsic::memcpy:
        case Intrinsic::memmove:
          if (CB->getArgOperand(0) == V && CB->getArgOperand(1) != V)
            continue; // destination only
          return true;
        case Intrinsic::cheri_cap_perms_and:
        case Intrinsic::cheri_cap_bounds_set:
        case Intrinsic::mem_claim:
          Add(CB);
          continue;
        default:
          break;
        }
        if (memannot::isMemClaim(CB)) {
          Add(CB);
          continue;
        }
        for (const Use &AU : CB->args())
          if (AU.get() == V)
            return true;
        continue;
      }
      return true;
    }
  }
  return false;
}

// Does the body of F read through A at a point no write through A
// dominates? Such a read can see uninitialized bytes, so the parameter is
// made write-only. If every read is dominated by a write through A (write,
// then read back), the parameter keeps Load permission.
static bool readsBeforeWrite(Function *F, const Argument *A) {
  SmallVector<const Value *, 16> Derived{A};
  SmallPtrSet<const Value *, 16> Seen{A};
  for (unsigned I = 0; I < Derived.size(); ++I) {
    const Value *V = Derived[I];
    for (const User *U : V->users()) {
      if (isa<GetElementPtrInst, CastInst, PHINode, SelectInst>(U) ||
          isPermsAnd(U) || isBoundsSet(U) || memannot::isMemClaim(U))
        if (Seen.insert(U).second)
          Derived.push_back(U);
    }
  }
  auto Through = [&](const Value *P) { return Seen.count(P->stripPointerCasts()) || Seen.count(P); };
  SmallVector<Instruction *, 8> Writes, Reads;
  for (Instruction &I : instructions(*F)) {
    if (auto *SI = dyn_cast<StoreInst>(&I)) {
      if (Through(SI->getPointerOperand()))
        Writes.push_back(SI);
      if (Seen.count(SI->getValueOperand()))
        return true; // the stored copy may be read elsewhere
    } else if (auto *LI = dyn_cast<LoadInst>(&I)) {
      if (Through(LI->getPointerOperand()))
        Reads.push_back(LI);
    } else if (auto *CB = dyn_cast<CallBase>(&I)) {
      if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB) ||
          isPermsAnd(CB) || isBoundsSet(CB) || memannot::isMemClaim(CB))
        continue;
      unsigned ID = CB->getIntrinsicID();
      if (ID == Intrinsic::memset || ID == Intrinsic::memset_inline) {
        if (Through(CB->getArgOperand(0)))
          Writes.push_back(CB);
        continue;
      }
      if (ID == Intrinsic::memcpy || ID == Intrinsic::memmove) {
        if (Through(CB->getArgOperand(0)))
          Writes.push_back(CB);
        if (Through(CB->getArgOperand(1)))
          Reads.push_back(CB);
        continue;
      }
      for (const Use &AU : CB->args())
        if (Seen.count(AU.get()))
          return true; // a callee may read it
    }
  }
  if (Reads.empty())
    return false;
  DominatorTree DT(*F);
  for (Instruction *R : Reads) {
    bool After = false;
    for (Instruction *W : Writes)
      if (W != R && DT.dominates(W, R))
        After = true;
    if (!After)
      return true;
  }
  return false;
}

// An untouched stack buffer: an alloca with no store into it and no call
// that may write it anywhere in the function.
// P, looking through pointer casts and the permission / bounds narrowing
// the lowering itself inserted.
static Value *unwrapDerived(Value *P) {
  while (true) {
    Value *S = P->stripPointerCasts();
    auto *CB = dyn_cast<CallBase>(S);
    if (CB && CB->arg_size() >= 1 &&
        (CB->getIntrinsicID() == Intrinsic::cheri_cap_perms_and ||
         CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
         memannot::isMemClaim(CB))) {
      P = CB->getArgOperand(0);
      continue;
    }
    return S;
  }
}

static bool isUntouchedAlloca(Value *P) {
  auto *AI = dyn_cast<AllocaInst>(unwrapDerived(P));
  if (!AI)
    return false;
  SmallVector<const Value *, 8> Work{AI};
  SmallPtrSet<const Value *, 8> Seen{AI};
  while (!Work.empty()) {
    const Value *V = Work.pop_back_val();
    for (const User *U : V->users()) {
      if (isa<LoadInst, PtrToIntInst, ICmpInst>(U))
        continue;
      if (isa<GetElementPtrInst, CastInst>(U)) {
        if (Seen.insert(U).second)
          Work.push_back(U);
        continue;
      }
      auto *CB = dyn_cast<CallBase>(U);
      if (!CB)
        return false; // a store into it, or an unknown use
      if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB))
        continue;
      if (CB->getIntrinsicID() == Intrinsic::cheri_cap_perms_and ||
          CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
          memannot::isMemClaim(CB)) {
        if (Seen.insert(CB).second)
          Work.push_back(CB);
        continue;
      }
      if (CB->getIntrinsicID() == Intrinsic::memset ||
          CB->getIntrinsicID() == Intrinsic::memset_inline) {
        // memset of undef leaves the bytes uninitialized.
        if (isa<UndefValue>(CB->getArgOperand(1)))
          continue;
        return false;
      }
      if (CB->getIntrinsicID() == Intrinsic::memcpy ||
          CB->getIntrinsicID() == Intrinsic::memmove)
        return false;
      if (CB->onlyReadsMemory())
        continue;
      // A declaration without memory attributes may still only read; the
      // read requirement itself says it reads before writing.
      if (const Function *CF = CB->getCalledFunction();
          CF && CF->isDeclaration() && !CF->isIntrinsic())
        continue;
      return false;
    }
  }
  return true;
}


// [LLM-generated] Ownership and escape facts recorded only in this module's
// contract record (!cheri.contracts.abi), as C inference leaves them: the
// signature facts of a definition or declaration, and the call-site facts a
// caller states for a callee. The lowering reads them when the parameter or
// return carries no "mem.own" attribute of its own, so a C module gets the
// temporal lowering from cheri-emit-contracts + cheri-link-contracts alone.
struct AbiContractFacts {
  // (function, place) -> carrier "mem.own" text of a def/decl signature.
  std::map<std::pair<std::string, std::string>, std::string> SigOwn;
  // (callee, caller, place) -> "mem.own" texts stated at that caller's calls.
  std::map<std::tuple<std::string, std::string, std::string>,
           SmallVector<std::string, 2>>
      CallOwn;
  // (function, argument) parameters with an "escape" fact.
  std::set<std::pair<std::string, unsigned>> Escape;
};

static AbiContractFacts readAbiContractFacts(Module &M) {
  AbiContractFacts R;
  NamedMDNode *NM = M.getNamedMetadata("cheri.contracts.abi");
  if (!NM)
    return R;
  for (const MDNode *N : NM->operands()) {
    if (N->getNumOperands() < 5)
      continue;
    auto Str = [&](unsigned I) -> StringRef {
      auto *S = dyn_cast_or_null<MDString>(N->getOperand(I));
      return S ? S->getString() : StringRef();
    };
    StringRef Kind = Str(0);
    StringRef Place = Str(2);
    if (Kind == "def" || Kind == "decl") {
      if (Str(3) == memannot::OwnAttr &&
          (Place == "ret" ||
           (Place.starts_with("arg") && !Place.contains('.'))))
        R.SigOwn.emplace(std::make_pair(Str(1).str(), Place.str()),
                         Str(4).str());
      unsigned Idx = 0;
      // An escape fact says the parameter may be kept past the call. Both
      // proved and assumed escape facts only add protection (a note).
      if (Str(3) == "escape" && Place.starts_with("arg") &&
          !Place.drop_front(3).getAsInteger(10, Idx) &&
          !Str(4).contains("noescape"))
        R.Escape.insert({Str(1).str(), Idx});
      continue;
    }
    if (Kind == "call" && N->getNumOperands() >= 7 &&
        Str(3) == memannot::OwnAttr && Place.starts_with("arg") &&
        !Place.contains('.'))
      R.CallOwn[std::make_tuple(Str(1).str(), Str(5).str(), Place.str())]
          .push_back(Str(4).str());
  }
  return R;
}

// The carrier entry of a recorded "mem.own" text (an "at=" output entry
// describes a slot, not the pointer itself).
static std::optional<memannot::OwnFact> carrierOwnText(StringRef V) {
  SmallVector<memannot::OwnFact, 2> Es;
  if (!memannot::parseOwnEntries(V, Es))
    return std::nullopt;
  for (const memannot::OwnFact &E : Es)
    if (!E.At)
      return E;
  return std::nullopt;
}

static std::optional<memannot::OwnFact>
contractSigOwn(const AbiContractFacts &C, const Function *F, StringRef Place) {
  auto It = C.SigOwn.find({F->getName().str(), Place.str()});
  if (It == C.SigOwn.end())
    return std::nullopt;
  return carrierOwnText(It->second);
}

// Signature attribute first, then the contract record's signature fact.
static std::optional<memannot::OwnFact>
sigOwnOrContract(const AbiContractFacts &C, const Function *F,
                 const AttributeSet &AS, StringRef Place) {
  if (AS.hasAttribute(memannot::OwnAttr))
    return carrierOwn(AS);
  if (auto O = carrierOwn(AS))
    return O; // legacy borrow / retain spelling
  return contractSigOwn(C, F, Place);
}

// A stack object argument: an alloca reached through GEPs and casts (and the
// permission / bounds narrowing the lowering itself inserted).
static bool stackObjectArg(const Value *V) {
  SmallPtrSet<const Value *, 8> Seen;
  while (V && Seen.insert(V).second) {
    if (isa<AllocaInst>(V))
      return true;
    if (const auto *G = dyn_cast<GEPOperator>(V)) {
      V = G->getPointerOperand();
      continue;
    }
    if (const auto *Op = dyn_cast<Operator>(V);
        Op && (Op->getOpcode() == Instruction::BitCast ||
               Op->getOpcode() == Instruction::AddrSpaceCast)) {
      V = Op->getOperand(0);
      continue;
    }
    if (const auto *CB = dyn_cast<CallBase>(V);
        CB && CB->arg_size() >= 1 &&
        (CB->getIntrinsicID() == Intrinsic::cheri_cap_perms_and ||
         CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
         memannot::isMemClaim(CB))) {
      V = CB->getArgOperand(0);
      continue;
    }
    return false;
  }
  return false;
}

// Call-site facts of the contract record for argument I of CB, used only
// when neither the call nor the callee signature states ownership. A
// recorded assumed borrow describes a stack object the caller passed, so it
// applies to this call only when the argument is such a stack object.
static std::optional<memannot::OwnFact>
contractCallOwn(const AbiContractFacts &C, const CallBase *CB,
                const Function *Callee, unsigned I) {
  const Function *Caller = CB->getFunction();
  auto It = C.CallOwn.find(std::make_tuple(
      Callee->getName().str(), Caller->getName().str(),
      "arg" + std::to_string(I)));
  if (It == C.CallOwn.end())
    return std::nullopt;
  for (const std::string &V : It->second) {
    auto O = carrierOwnText(V);
    if (O && borrowLike(*O) && stackObjectArg(CB->getArgOperand(I)))
      return O;
  }
  return std::nullopt;
}

static unsigned lowerAbiTemporal(Module &M) {
  if (!AbiTemporalLowering || !InvFfiNarrow)
    return 0;
  unsigned N = 0;
  AbiContractFacts Contracts = readAbiContractFacts(M);
  constexpr uint64_t NotGlobal = (uint64_t)-2;

  // 1. Call arguments whose callee parameter is a borrow. Call-site facts
  //    are already handled by insertFfiNarrow.
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm() || CB->isMustTailCall())
        continue;
      Function *Callee = CB->getCalledFunction();
      if (!Callee || Callee->isIntrinsic())
        continue;
      for (unsigned i = 0, e = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
           i != e; ++i) {
        Value *Arg = CB->getArgOperand(i);
        if (!isCapTy(Arg) || isa<ConstantPointerNull>(Arg) || isPermsAnd(Arg))
          continue;
        if (ownOf(CB->getAttributes().getParamAttrs(i)))
          continue; // call-site fact: insertFfiNarrow decided
        auto Own = sigOwnOrContract(Contracts, Callee,
                                    Callee->getAttributes().getParamAttrs(i),
                                    "arg" + std::to_string(i));
        if (!Own)
          Own = contractCallOwn(Contracts, CB, Callee, i);
        if (!Own || !borrowLike(*Own))
          continue;
        CB->setArgOperand(i, andPerms(M, CB, Arg, NotGlobal, "abi_borrow"));
        ++N;
      }
    }
  }

  // 2. Defined functions: a borrowed parameter is local inside the body, and
  //    a borrowed return is local for the caller.
  for (Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic() || F.empty())
      continue;
    for (Argument &A : F.args()) {
      if (!isCapTy(&A) || A.use_empty())
        continue;
      auto Own = sigOwnOrContract(
          Contracts, &F, F.getAttributes().getParamAttrs(A.getArgNo()),
          "arg" + std::to_string(A.getArgNo()));
      if (!Own || !borrowLike(*Own))
        continue;
      SmallVector<Use *, 8> ToRep;
      for (Use &U : A.uses())
        ToRep.push_back(&U);
      Instruction *IP = &*F.getEntryBlock().getFirstInsertionPt();
      Value *Loc = andPerms(M, IP, &A, NotGlobal, "abi_borrow_param");
      for (Use *U : ToRep)
        U->set(Loc);
      ++N;
    }
    if (!isCapRet(F))
      continue;
    auto RO = sigOwnOrContract(Contracts, &F, F.getAttributes().getRetAttrs(),
                               "ret");
    if (!RO || RO->K != memannot::OwnFact::K_Borrowed)
      continue;
    for (BasicBlock &BB : F) {
      auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
      if (!RI)
        continue;
      Value *RV = RI->getReturnValue();
      if (!RV || !isCapTy(RV) || isa<ConstantPointerNull>(RV) ||
          isa<UndefValue>(RV) || isPermsAnd(RV))
        continue;
      RI->setOperand(0, andPerms(M, RI, RV, NotGlobal, "abi_borrowed_ret"));
      ++N;
    }
  }

  // 3. Declarations returning a borrowed pointer: local after each call.
  for (Function &F : M) {
    if (!F.isDeclaration() || F.isIntrinsic() || !isCapRet(F))
      continue;
    auto RO = sigOwnOrContract(Contracts, &F, F.getAttributes().getRetAttrs(),
                               "ret");
    if (!RO || RO->K != memannot::OwnFact::K_Borrowed)
      continue;
    SmallVector<CallBase *, 8> Calls;
    for (User *U : F.users())
      if (auto *CB = dyn_cast<CallBase>(U))
        if (CB->getCalledFunction() == &F && !CB->use_empty() &&
            !CB->isMustTailCall())
          Calls.push_back(CB);
    for (CallBase *CB : Calls) {
      Instruction *IP = afterCall(CB);
      if (!IP)
        continue;
      Value *Loc = andPerms(M, IP, CB, NotGlobal, "abi_borrowed_ret");
      CB->replaceUsesWithIf(Loc, [&](Use &U) {
        auto *Inst = dyn_cast<Instruction>(U.getUser());
        return U.getUser() != Loc && (!Inst || !memannot::isMemFact(Inst));
      });
      ++N;
    }
  }
  return N;
}

// Does the body of F free its argument ArgI? A deallocation call (free,
// operator delete) or a "mem.free" of it, or a call to another proved
// consumer that frees it. A function that returns the argument (Box::leak
// shape) does not free it for the caller.
static bool calleeFreesParam(Function *F, unsigned ArgI, unsigned Depth,
                            const AbiContractFacts &Contracts) {
  if (!F || F->isDeclaration() || F->isIntrinsic() || ArgI >= F->arg_size() ||
      Depth > 4)
    return false;
  Argument *A = F->getArg(ArgI);
  auto IsArg = [&](Value *V) {
    return V->stripPointerCasts() == A;
  };
  bool Frees = false;
  for (Instruction &I : instructions(*F)) {
    if (auto *RI = dyn_cast<ReturnInst>(&I))
      if (RI->getReturnValue() && IsArg(RI->getReturnValue()))
        return false;
    auto *CB = dyn_cast<CallBase>(&I);
    if (!CB || CB->isInlineAsm())
      continue;
    if (auto FB = CB->getOperandBundle(memannot::TagFree))
      if (!FB->Inputs.empty() && IsArg(FB->Inputs[0]))
        Frees = true;
    Function *Callee = CB->getCalledFunction();
    if (!Callee)
      continue;
    if (memannot::isDeallocCall(*CB) && CB->arg_size() &&
        IsArg(CB->getArgOperand(0))) {
      Frees = true;
      continue;
    }
    for (unsigned J = 0, E = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
         J != E; ++J) {
      if (!IsArg(CB->getArgOperand(J)))
        continue;
      auto Own = sigOwnOrContract(Contracts, Callee,
                                  Callee->getAttributes().getParamAttrs(J),
                                  "arg" + std::to_string(J));
      if (Own && Own->K == memannot::OwnFact::K_Consume &&
          Own->Status == memannot::FS_Proved &&
          calleeFreesParam(Callee, J, Depth + 1, Contracts))
        Frees = true;
    }
  }
  return Frees;
}

// Before invalidation: give calls to proved freeing consumers a "mem.free"
// bundle on the consumed argument.
static unsigned addConsumeFreeFacts(Module &M) {
  if (!AbiTemporalLowering)
    return 0;
  unsigned N = 0;
  AbiContractFacts Contracts = readAbiContractFacts(M);
  SmallVector<std::pair<CallBase *, Value *>, 8> Work;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm() || CB->getOperandBundle(memannot::TagFree))
        continue;
      Function *Callee = CB->getCalledFunction();
      if (!Callee || Callee->isIntrinsic() || Callee->isDeclaration() ||
          memannot::isDeallocCall(*CB))
        continue;
      for (unsigned J = 0, E = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
           J != E; ++J) {
        Value *Arg = CB->getArgOperand(J);
        if (!Arg->getType()->isPointerTy() || isa<ConstantPointerNull>(Arg))
          continue;
        auto Own = sigOwnOrContract(Contracts, Callee,
                                    Callee->getAttributes().getParamAttrs(J),
                                    "arg" + std::to_string(J));
        if (!Own) {
          Own = carrierOwn(CB->getAttributes().getParamAttrs(J));
          if (Own && Own->K != memannot::OwnFact::K_Consume)
            Own.reset();
          // A call-site fact counts only with the callee's proved consume.
          if (Own) {
            auto CO = sigOwnOrContract(
                Contracts, Callee, Callee->getAttributes().getParamAttrs(J),
                "arg" + std::to_string(J));
            if (!CO)
              Own.reset();
          }
        }
        if (!Own || Own->K != memannot::OwnFact::K_Consume ||
            Own->Status != memannot::FS_Proved)
          continue;
        if (!calleeFreesParam(Callee, J, 0, Contracts))
          continue;
        Work.push_back({CB, Arg});
        break;
      }
    }
  }
  for (auto &[CB, Arg] : Work) {
    SmallVector<OperandBundleDef, 2> Defs;
    CB->getOperandBundlesAsDefs(Defs);
    Value *Ops[] = {Arg};
    Defs.emplace_back(std::string(memannot::TagFree), Ops);
    CallBase *NB = CallBase::Create(CB, Defs, CB->getIterator());
    NB->copyMetadata(*CB);
    NB->takeName(CB);
    CB->replaceAllUsesWith(NB);
    CB->eraseFromParent();
    ++N;
  }
  return N;
}

// Byte count of an init bound: a constant, or argument K times ESZ.
static Value *initBoundValue(Function *F, const memannot::InitBound &B,
                            IRBuilder<> &IRB) {
  Type *I64 = IRB.getInt64Ty();
  if (!B.Symbolic)
    return ConstantInt::get(I64, B.Value);
  if (B.Value >= F->arg_size())
    return nullptr;
  Value *A = F->getArg(B.Value);
  if (!A->getType()->isIntegerTy())
    return nullptr;
  if (A->getType() != I64)
    A = IRB.CreateZExtOrTrunc(A, I64);
  if (B.ElemSize != 1)
    A = IRB.CreateMul(A, ConstantInt::get(I64, B.ElemSize));
  return A;
}

// Bytes covered by a "mem.inits" range that starts at 0. Null if unknown.
static Value *initsSize(Function *F, const memannot::InitsFact &IF,
                        IRBuilder<> &IRB) {
  if (IF.Ranges.empty())
    return nullptr;
  const memannot::InitRange &R = IF.Ranges.front();
  if (R.Lo.Symbolic || R.Lo.Value != 0)
    return nullptr;
  return initBoundValue(F, R.Hi, IRB);
}

// Bytes of a span "len=aK" / "n=aK" / "n=cN", from the callee arguments of
// CB (or from F's own arguments when CB is null).
static Value *spanSize(Function *F, CallBase *CB, const AttributeSet &AS,
                       IRBuilder<> &IRB) {
  auto SF = memannot::getSpan(AS);
  if (!SF)
    return nullptr;
  Type *I64 = IRB.getInt64Ty();
  uint64_t Esz = SF->ElemSize ? SF->ElemSize : 1;
  if (SF->Extent == memannot::SpanFact::EK_Const)
    return ConstantInt::get(I64, SF->N * Esz);
  if (SF->Extent != memannot::SpanFact::EK_Arg || SF->N >= F->arg_size())
    return nullptr;
  Value *A = CB ? (SF->N < CB->arg_size() ? CB->getArgOperand(SF->N) : nullptr)
                : static_cast<Value *>(F->getArg(SF->N));
  if (!A || !A->getType()->isIntegerTy())
    return nullptr;
  if (A->getType() != I64)
    A = IRB.CreateZExtOrTrunc(A, I64);
  if (Esz != 1)
    A = IRB.CreateMul(A, ConstantInt::get(I64, Esz));
  return A;
}

static void zeroBytes(Module &M, IRBuilder<> &IRB, Value *Ptr, Value *Size) {
  IRB.CreateMemSet(Ptr, IRB.getInt8(0), Size, Align(1));
  (void)M;
}

// A proved, unconditional "mem.inits" guarantees the bytes on every return.

static bool initsProvedAlways(const memannot::InitsFact &IF) {
  return IF.Status == memannot::FS_Proved && !IF.When && !IF.WhenNonNullArg;
}

static unsigned lowerAbiInit(Module &M) {
  if (!AbiInitLowering)
    return 0;
  unsigned N = 0;
  const DataLayout &DL = M.getDataLayout();

  std::map<std::pair<std::string, unsigned>, std::string> InitsRec;
  readInitsRecord(M, InitsRec);

  auto initsOf = [&](Function &F, unsigned ArgNo) -> std::optional<memannot::InitsFact> {
    AttributeSet AS = F.getAttributes().getParamAttrs(ArgNo);
    if (auto IF = memannot::getInits(AS))
      return IF;
    auto It = InitsRec.find({F.getName().str(), ArgNo});
    if (It == InitsRec.end())
      return std::nullopt;
    return memannot::parseInits(It->second);
  };

  // 1. Defined out-parameters: zero the range at entry unless a proved
  //    unconditional mem.inits guarantees it and the body does not read it
  //    before writing it.
  for (Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic() || F.empty())
      continue;
    for (Argument &A : F.args()) {
      if (!isCapTy(&A) || A.use_empty())
        continue;
      auto IF = initsOf(F, A.getArgNo());
      if (!IF || IF->AtOut)
        continue;
      bool EarlyRead = readsBeforeWrite(&F, &A);
      if (initsProvedAlways(*IF) && !EarlyRead)
        continue;
      Instruction *IP = &*F.getEntryBlock().getFirstInsertionPt();
      IRBuilder<> IRB(IP);
      Value *Size = initsSize(&F, *IF, IRB);
      if (!Size)
        Size = spanSize(&F, nullptr, F.getAttributes().getParamAttrs(A.getArgNo()), IRB);
      if (!Size)
        continue;
      zeroBytes(M, IRB, &A, Size);
      ++N;
    }
  }

  // 2. Calls: zero an untouched stack buffer before a callee reads it
  //    without a proved initialization, and before a declaration whose
  //    out-parameter post-condition is unproved or conditional.
  std::set<std::pair<std::string, unsigned>> Req;
  readInitReqRecord(M, Req);
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<CallBase *, 8> Calls;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        Calls.push_back(CB);
    for (CallBase *CB : Calls) {
      if (CB->isInlineAsm() || CB->isMustTailCall())
        continue;
      Function *Callee = CB->getCalledFunction();
      if (!Callee || Callee->isIntrinsic())
        continue;
      for (unsigned J = 0, E = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
           J != E; ++J) {
        Value *Arg = CB->getArgOperand(J);
        if (!isCapTy(Arg) || isa<ConstantPointerNull>(Arg))
          continue;
        AttributeSet PS = Callee->getAttributes().getParamAttrs(J);
        bool Reads = Req.count({Callee->getName().str(), J}) ||
                     spanRequiresInit(PS);
        if (!Callee->isDeclaration() && Reads &&
            !bodyReadsThrough(Callee->getArg(J)))
          Reads = false;
        bool DeclOut = false;
        if (Callee->isDeclaration()) {
          if (auto IF = initsOf(*Callee, J))
            DeclOut = !IF->AtOut && !initsProvedAlways(*IF);
        }
        if (!Reads && !DeclOut)
          continue;
        if (spanProvedInitAll(CB->getAttributes().getParamAttrs(J)))
          continue; // proved initialized: discharged
        if (!isUntouchedAlloca(Arg))
          continue;
        auto *AI = cast<AllocaInst>(unwrapDerived(Arg));
        IRBuilder<> IRB(CB);
        Value *Size = nullptr;
        if (std::optional<TypeSize> Sz = AI->getAllocationSize(DL))
          if (!Sz->isScalable())
            Size = ConstantInt::get(IRB.getInt64Ty(), Sz->getFixedValue());
        if (!Size)
          Size = spanSize(Callee, CB, PS, IRB);
        if (!Size)
          continue;
        // Zero the alloca itself, before any narrowing of the argument.
        zeroBytes(M, IRB, AI, Size);
        ++N;
      }
    }
  }
  return N;
}


// [LLM-generated] Allocation-site initialization (UniSan-style, using the ABI
// as function summaries). Every stack alloca, and every heap allocation, is a
// source. A sink is any read that may observe a byte of the source before that
// byte was written: a load, the source of a memcpy/memmove, a call that passes
// the pointer to a callee whose ABI init fact says it reads those bytes
// (span "init=", proved "initreq"), a call that passes it to a callee or an
// indirect callee with no ABI fact (conservative), and an escape (the pointer
// is stored, returned, converted to an integer or passed on in a way we cannot
// follow). A callee's facts are per parameter, so a callee that writes buffer A
// and reads buffer B is writes-only for A. The decision is made at the
// allocation, so inlining or deleting a later call cannot lose it.
//
// Byte-level and flow-sensitive: initialized byte ranges are propagated
// forward through the CFG (must-initialized at joins). A write initializes
// its bytes; a read of a byte that is not initialized on every path to it
// makes the allocation unsafe. An unsafe stack allocation is zeroed right
// after the alloca, and only over the bytes that no write in the function
// ever initializes when those bytes form a suffix or the allocation is partly
// written; otherwise the whole allocation is zeroed. An unsafe heap
// allocation is zeroed right after the allocation: a malloc or surviving
// __rust_alloc result gets a memset (guarded by a non-null check), and an
// inlined Rust allocation gets a memset after the bounds.set.exact that
// bounds the fresh block (the allocator itself is reused unchanged).
//
// Only proved facts (such as a proved initialized parameter span at a call
// site, or a proved unconditional mem.inits) discharge zeroing. An assumed
// fact never removes zeroing.
static cl::opt<bool> AbiInitAllocSite(
    "cheri-abi-init-alloc-site", cl::init(true), cl::Hidden,
    cl::desc("Zero unsafe stack and heap allocations at the allocation site "
             "(UniSan-style), using ABI init facts as callee summaries"));
static cl::opt<bool> AbiInitAllocStats(
    "cheri-abi-init-stats", cl::init(false), cl::Hidden,
    cl::desc("Print allocation-site initialization counts"));
// [LLM-generated] Diagnostic: one line per allocation site with the decision
// and the sink that forced zeroing.
static cl::opt<bool> AbiInitSiteReasons(
    "cheri-abi-init-site-reasons", cl::init(false), cl::Hidden,
    cl::desc("Print per-site allocation initialization decisions and sink reasons"));

namespace initsite {

struct ByteRange {
  uint64_t Lo, Hi; // [Lo, Hi)
};

// Sorted, merged set of initialized byte ranges.
struct Bytes {
  SmallVector<ByteRange, 4> R;
  bool Top = true; // unknown / everything initialized (entry of unreachable)
  static Bytes all() { return Bytes{}; }
  static Bytes none() {
    Bytes B;
    B.Top = false;
    return B;
  }
  bool operator==(const Bytes &O) const { return Top == O.Top && R.size() == O.R.size() && std::equal(R.begin(), R.end(), O.R.begin(), [](const ByteRange &A, const ByteRange &B) { return A.Lo == B.Lo && A.Hi == B.Hi; }); }
  void add(uint64_t Lo, uint64_t Hi) {
    if (Top || Lo >= Hi)
      return;
    SmallVector<ByteRange, 4> N;
    for (auto &X : R) {
      if (X.Hi < Lo || Hi < X.Lo)
        N.push_back(X);
      else {
        Lo = std::min(Lo, X.Lo);
        Hi = std::max(Hi, X.Hi);
      }
    }
    N.push_back({Lo, Hi});
    llvm::sort(N, [](const ByteRange &A, const ByteRange &B) { return A.Lo < B.Lo; });
    R = std::move(N);
  }
  bool covers(uint64_t Lo, uint64_t Hi) const {
    if (Top)
      return true;
    if (Lo >= Hi)
      return true;
    for (auto &X : R)
      if (X.Lo <= Lo && Hi <= X.Hi)
        return true;
    return false;
  }
  void meet(const Bytes &O) {
    if (O.Top)
      return;
    if (Top) {
      *this = O;
      return;
    }
    Bytes N = none();
    for (auto &A : R)
      for (auto &B : O.R) {
        uint64_t Lo = std::max(A.Lo, B.Lo), Hi = std::min(A.Hi, B.Hi);
        if (Lo < Hi)
          N.R.push_back({Lo, Hi});
      }
    llvm::sort(N.R, [](const ByteRange &A, const ByteRange &B) { return A.Lo < B.Lo; });
    R = std::move(N.R);
  }
  // Union of bytes ever written (for the partial-zero decision).
  void join(const Bytes &O) {
    if (Top || O.Top) {
      Top = true;
      R.clear();
      return;
    }
    for (auto &X : O.R)
      add(X.Lo, X.Hi);
  }
};

static bool isPassThrough(const Value *V) {
  if (isa<GetElementPtrInst, CastInst, PHINode, SelectInst>(V))
    return true;
  auto *CB = dyn_cast<CallBase>(V);
  if (!CB)
    return false;
  if (CB->getIntrinsicID() == Intrinsic::cheri_cap_perms_and ||
      CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
      CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact ||
      CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact ||
      memannot::isMemClaim(CB))
    return CB->arg_size() >= 1 && CB->getArgOperand(0)->getType()->isPointerTy();
  return false;
}

// Offset of P from Base, following casts, GEPs with constant offsets and
// the lowering's own permission/bounds/claim calls. nullopt if unknown.
static std::optional<int64_t> offsetFromBase(const Value *P, const Value *Base,
                                             const DataLayout &DL,
                                             unsigned Depth = 0) {
  int64_t Off = 0;
  const Value *V = P;
  if (Depth > 32)
    return std::nullopt;
  for (unsigned Step = 0; Step < 64; ++Step) {
    if (V == Base)
      return Off;
    const Value *S = V->stripPointerCasts();
    if (S == Base)
      return Off;
    if (auto *G = dyn_cast<GEPOperator>(S)) {
      // Constant offsets only, computed without DataLayout queries that
      // assume an integer index width matching the pointer.
      int64_t GO = 0;
      Type *CurTy = G->getSourceElementType();
      bool Ok = true;
      for (auto Idx = G->idx_begin(), E = G->idx_end(); Idx != E; ++Idx) {
        auto *C = dyn_cast<ConstantInt>(Idx->get());
        if (!C) { Ok = false; break; }
        int64_t I = C->getSExtValue();
        if (Idx == G->idx_begin()) {
          TypeSize Sz = DL.getTypeAllocSize(CurTy);
          if (Sz.isScalable()) { Ok = false; break; }
          GO += I * (int64_t)Sz.getFixedValue();
          continue;
        }
        if (auto *ST = dyn_cast<StructType>(CurTy)) {
          if (I < 0 || (uint64_t)I >= ST->getNumElements()) { Ok = false; break; }
          GO += (int64_t)DL.getStructLayout(ST)->getElementOffset((unsigned)I);
          CurTy = ST->getElementType((unsigned)I);
        } else if (auto *AT = dyn_cast<ArrayType>(CurTy)) {
          TypeSize Sz = DL.getTypeAllocSize(AT->getElementType());
          if (Sz.isScalable()) { Ok = false; break; }
          GO += I * (int64_t)Sz.getFixedValue();
          CurTy = AT->getElementType();
        } else if (auto *VT = dyn_cast<VectorType>(CurTy)) {
          TypeSize Sz = DL.getTypeAllocSize(VT->getElementType());
          if (Sz.isScalable()) { Ok = false; break; }
          GO += I * (int64_t)Sz.getFixedValue();
          CurTy = VT->getElementType();
        } else { Ok = false; break; }
      }
      if (!Ok)
        return std::nullopt;
      Off += GO;
      V = G->getPointerOperand();
      continue;
    }
    if (auto *CB = dyn_cast<CallBase>(S)) {
      if (isPassThrough(CB) && CB->getArgOperand(0) != S) {
        V = CB->getArgOperand(0);
        continue;
      }
    }
    if (auto *PN = dyn_cast<PHINode>(S)) {
      // A phi is followed only when every incoming has the same offset.
      std::optional<int64_t> Common;
      for (const Value *In : PN->incoming_values()) {
        if (In == PN)
          continue;
        auto O = offsetFromBase(In, Base, DL, Depth + 1);
        if (!O)
          return std::nullopt;
        if (Common && *Common != *O)
          return std::nullopt;
        Common = O;
      }
      if (!Common)
        return std::nullopt;
      return Off + *Common;
    }
    if (auto *Sel = dyn_cast<SelectInst>(S)) {
      auto A = offsetFromBase(Sel->getTrueValue(), Base, DL, Depth + 1);
      auto B = offsetFromBase(Sel->getFalseValue(), Base, DL, Depth + 1);
      if (!A || !B || *A != *B)
        return std::nullopt;
      return Off + *A;
    }
    return std::nullopt;
  }
  return std::nullopt;
}

enum class UseKind { Ignore, Write, Read, Call, Escape, Pass };

struct Use {
  const Instruction *I;
  const Value *Ptr; // the derived pointer used
  UseKind K;
  unsigned ArgNo = 0; // for calls: which argument
};

} // namespace initsite

// Allocation-site analysis for one source (an alloca or a heap allocation
// result) inside one function.
struct AllocSiteStats {
  unsigned StackSeen = 0, StackZeroed = 0, StackZeroedPartial = 0,
           StackProvedSkip = 0, StackNoSink = 0;
  unsigned HeapSeen = 0, HeapZeroed = 0, HeapProvedSkip = 0, HeapNoSink = 0;
  unsigned HeapGrown = 0, HeapGrownZeroed = 0;
};

static bool isRustAllocName(StringRef N) {
  return N.ends_with("___rust_alloc") || N == "__rust_alloc";
}
static bool isRustReallocName(StringRef N) {
  return N.ends_with("___rust_realloc") || N == "__rust_realloc";
}
static bool isCMallocName(StringRef N) {
  return N == "malloc" || N == "__rust_alloc";
}

class AllocSiteAnalysis {
  Module &M;
  const DataLayout &DL;
  std::map<std::pair<std::string, unsigned>, std::string> InitsRec;
  std::set<std::pair<std::string, unsigned>> Req;
  AllocSiteStats &St;

public:
  AllocSiteAnalysis(Module &M, AllocSiteStats &St) : M(M), DL(M.getDataLayout()), St(St) {
    readInitsRecord(M, InitsRec);
    readInitReqRecord(M, Req);
  }

  std::optional<memannot::InitsFact> initsOf(const Function *F, unsigned ArgNo) {
    if (auto IF = memannot::getInits(F->getAttributes().getParamAttrs(ArgNo)))
      return IF;
    auto It = InitsRec.find({F->getName().str(), ArgNo});
    if (It == InitsRec.end())
      return std::nullopt;
    return memannot::parseInits(It->second);
  }

  // Does the callee read through parameter J (before writing it)?
  // Returns: 1 = reads (sink), 0 = does not read (writes-only or unused),
  // -1 = unknown.
  int calleeReads(const CallBase *CB, unsigned J) {
    const Function *Callee = CB->getCalledFunction();
    if (!Callee || Callee->isIntrinsic())
      return -1;
    if (J >= Callee->arg_size())
      return -1;
    AttributeSet PS = Callee->getAttributes().getParamAttrs(J);
    if (spanRequiresInit(PS) || Req.count({Callee->getName().str(), J}))
      return 1;
    if (auto SF = memannot::getSpan(PS)) {
      if (SF->Access == 2)
        return 0; // writes-only
    } else if (Attribute SA = PS.getAttribute(memannot::SpanAttr);
               SA.isValid() && SA.isStringAttribute()) {
      // Relational span spellings ("len=a1,unit=n,...,acc=w").
      if (auto Rels = memannot::parseSpanRels(SA.getValueAsString()))
        if (!Rels->empty() && (*Rels)[0].Access == 2)
          return 0; // writes-only
    }
    if (auto IF = initsOf(Callee, J))
      return 0; // an out-parameter: the callee initializes it
    StringRef Acc = accessRecord(Callee->getName(), J);
    if (Acc == "w")
      return 0;
    if (Acc == "r" || Acc == "rw")
      return 1;
    if (!Callee->isDeclaration())
      return bodyReadsThrough(Callee->getArg(J)) ? 1 : 0;
    // A declaration with no ABI fact: it may read, unless it is known not to
    // access memory through this argument.
    if (CB->doesNotAccessMemory(J) || CB->paramHasAttr(J, Attribute::ReadNone))
      return 0;
    return -1;
  }

  StringRef accessRecord(StringRef Fn, unsigned J) {
    NamedMDNode *NM = M.getNamedMetadata("cheri.contracts.abi");
    if (!NM)
      return StringRef();
    for (const MDNode *N : NM->operands()) {
      if (N->getNumOperands() < 5)
        continue;
      auto Str = [&](unsigned I) -> StringRef {
        auto *S = dyn_cast_or_null<MDString>(N->getOperand(I));
        return S ? S->getString() : StringRef();
      };
      if ((Str(0) != "def" && Str(0) != "decl") || Str(1) != Fn || Str(3) != "access")
        continue;
      StringRef Place = Str(2);
      unsigned Idx = 0;
      if (!Place.consume_front("arg") || Place.getAsInteger(10, Idx) || Idx != J)
        continue;
      return Str(4);
    }
    return StringRef();
  }

  // Proved initialized bytes a callee writes through parameter J, as a
  // constant range from 0. Only proved, unconditional mem.inits count.
  std::optional<uint64_t> calleeProvedInitBytes(const CallBase *CB, unsigned J) {
    const Function *Callee = CB->getCalledFunction();
    if (!Callee || J >= Callee->arg_size())
      return std::nullopt;
    auto IF = initsOf(Callee, J);
    if (!IF || !initsProvedAlways(*IF) || IF->AtOut)
      return std::nullopt;
    if (IF->Ranges.empty())
      return std::nullopt;
    const memannot::InitRange &R = IF->Ranges.front();
    if (R.Lo.Symbolic || R.Lo.Value != 0 || R.Hi.Symbolic)
      return std::nullopt;
    return R.Hi.Value;
  }

  // Collect derived pointers and classify uses.
  struct Derived {
    SmallPtrSet<const Value *, 16> Ptrs;
  };

  void collectDerived(const Value *Base, SmallPtrSetImpl<const Value *> &Ptrs,
                      SmallVectorImpl<initsite::Use> &Uses, bool &Escaped) {
    SmallVector<const Value *, 16> Work{Base};
    Ptrs.insert(Base);
    auto Add = [&](const Value *V) {
      if (Ptrs.insert(V).second)
        Work.push_back(V);
    };
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      for (const Use &U : V->uses()) {
        const User *Usr = U.getUser();
        if (initsite::isPassThrough(Usr) || isa<PHINode, SelectInst>(Usr)) {
          Add(Usr);
          continue;
        }
        const auto *I = dyn_cast<Instruction>(Usr);
        if (!I)
          continue;
        if (const auto *LI = dyn_cast<LoadInst>(I)) {
          if (LI->getPointerOperand() == V)
            Uses.push_back({I, V, initsite::UseKind::Read});
          continue; // loading a pointer stored elsewhere is not our concern here
        }
        if (const auto *SI = dyn_cast<StoreInst>(I)) {
          if (SI->getPointerOperand() == V)
            Uses.push_back({I, V, initsite::UseKind::Write});
          if (SI->getValueOperand() == V)
            Uses.push_back({I, V, initsite::UseKind::Escape});
          continue;
        }
        if (isa<PtrToIntInst, ReturnInst>(I)) {
          Uses.push_back({I, V, initsite::UseKind::Escape});
          continue;
        }
        if (isa<ICmpInst, PtrToAddrInst>(I))
          continue;
        if (const auto *CB = dyn_cast<CallBase>(I)) {
          if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB))
            continue;
          unsigned ID = CB->getIntrinsicID();
          if (ID == Intrinsic::memset || ID == Intrinsic::memset_inline) {
            if (CB->getArgOperand(0) == V && !isa<UndefValue>(CB->getArgOperand(1)))
              Uses.push_back({I, V, initsite::UseKind::Write});
            continue;
          }
          if (ID == Intrinsic::memcpy || ID == Intrinsic::memmove ||
              ID == Intrinsic::memcpy_inline) {
            if (CB->getArgOperand(0) == V)
              Uses.push_back({I, V, initsite::UseKind::Write});
            if (CB->getArgOperand(1) == V)
              Uses.push_back({I, V, initsite::UseKind::Read});
            continue;
          }
          if (CB->isInlineAsm()) {
            Uses.push_back({I, V, initsite::UseKind::Escape});
            continue;
          }
          // Capability inspection and liveness markers (for example
          // llvm.cheri.cap.address.get, llvm.cheri.cap.invalidate) do not
          // access the pointed-to bytes, so they neither read nor write them.
          if (CB->getCalledFunction() && CB->getCalledFunction()->isIntrinsic() &&
              (CB->doesNotAccessMemory() || CB->onlyAccessesInaccessibleMemory()))
            continue;
          for (unsigned J = 0; J < CB->arg_size(); ++J)
            if (CB->getArgOperand(J) == V)
              Uses.push_back({I, V, initsite::UseKind::Call, J});
          continue;
        }
        // Unknown use: conservative escape.
        Uses.push_back({I, V, initsite::UseKind::Escape});
      }
    }
    (void)Escaped;
  }

  std::optional<uint64_t> accessSize(const Instruction *I, const Value *Ptr) {
    if (const auto *LI = dyn_cast<LoadInst>(I)) {
      TypeSize S = DL.getTypeStoreSize(LI->getType());
      if (S.isScalable())
        return std::nullopt;
      return S.getFixedValue();
    }
    if (const auto *SI = dyn_cast<StoreInst>(I)) {
      TypeSize S = DL.getTypeStoreSize(SI->getValueOperand()->getType());
      if (S.isScalable())
        return std::nullopt;
      return S.getFixedValue();
    }
    if (const auto *CB = dyn_cast<CallBase>(I)) {
      if (CB->arg_size() >= 3)
        if (auto *C = dyn_cast<ConstantInt>(CB->getArgOperand(2)))
          return C->getZExtValue();
    }
    (void)Ptr;
    return std::nullopt;
  }
};

// [LLM-generated] Bytes of an inlined Rust heap block that were written
// between the allocator and the bounds.set.exact that bounds the block
// (for example the memset of an inlined __rust_alloc_zeroed, which runs
// before cheri_heap::bound). Only writes that dominate the bound count.
static initsite::Bytes preBoundInit(AllocSiteAnalysis &A, CallBase *Bound,
                                    const DataLayout &DL) {
  initsite::Bytes R = initsite::Bytes::none();
  Value *In = Bound->getArgOperand(0)->stripPointerCasts();
  SmallPtrSet<const Value *, 8> Objs{In};
  SmallVector<const Value *, 8> W{In};
  while (!W.empty()) {
    const Value *V = W.pop_back_val();
    auto AddObj = [&](const Value *X) {
      const Value *Y = X->stripPointerCasts();
      if (Objs.insert(Y).second) W.push_back(Y);
    };
    // Do not walk to the GEP base: for the bump allocator that is the heap
    // global, whose other users are unrelated allocations.
    for (const User *U : V->users()) {
      if (isa<GEPOperator, CastInst>(U)) {
        AddObj(U);
      } else if (auto *CB2 = dyn_cast<CallBase>(U)) {
        if ((CB2->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
             CB2->getIntrinsicID() == Intrinsic::cheri_cap_perms_and ||
             memannot::isMemClaim(CB2)) &&
            CB2->getArgOperand(0) == V)
          AddObj(CB2);
      }
    }
  }
  DominatorTree DT(*Bound->getFunction());
  auto OffsetOf = [&](const Value *P) -> std::optional<int64_t> {
    const Value *Q = P;
    for (unsigned Step = 0; Step < 16; ++Step) {
      if (Q == In)
        return 0;
      if (auto *G = dyn_cast<GEPOperator>(Q)) {
        APInt Off(DL.getIndexTypeSizeInBits(G->getType()), 0);
        if (!G->accumulateConstantOffset(DL, Off))
          return std::nullopt;
        auto Base = initsite::offsetFromBase(G->getPointerOperand(), In, DL);
        if (!Base)
          return std::nullopt;
        return *Base + Off.getSExtValue();
      }
      if (auto *C = dyn_cast<CastInst>(Q)) { Q = C->getOperand(0); continue; }
      if (auto *CB2 = dyn_cast<CallBase>(Q)) {
        if (initsite::isPassThrough(CB2)) { Q = CB2->getArgOperand(0); continue; }
      }
      return initsite::offsetFromBase(Q, In, DL);
    }
    return std::nullopt;
  };
  for (const Value *O : Objs) {
    for (const User *U : O->users()) {
      const auto *I = dyn_cast<Instruction>(U);
      if (!I || I == Bound || I->getFunction() != Bound->getFunction() ||
          !DT.dominates(I, Bound))
        continue;
      const Value *Dst = nullptr;
      std::optional<uint64_t> Sz;
      if (auto *SI = dyn_cast<StoreInst>(I)) {
        if (SI->getValueOperand() == O || SI->isVolatile())
          continue;
        Dst = SI->getPointerOperand();
        TypeSize TS = DL.getTypeStoreSize(SI->getValueOperand()->getType());
        if (!TS.isScalable())
          Sz = TS.getFixedValue();
      } else if (auto *CB2 = dyn_cast<CallBase>(I)) {
        unsigned ID = CB2->getIntrinsicID();
        if (ID == Intrinsic::memset || ID == Intrinsic::memset_inline ||
            ID == Intrinsic::memcpy || ID == Intrinsic::memmove ||
            ID == Intrinsic::memcpy_inline) {
          if (CB2->getArgOperand(0) != O)
            continue;
          Dst = CB2->getArgOperand(0);
          Sz = A.accessSize(CB2, Dst);
        }
      }
      if (!Dst)
        continue;
      auto Off = OffsetOf(Dst);
      // A memset of the whole block by a dynamic length: the length operand
      // is the same value as the bound's length.
      if (!Sz && Off && *Off == 0)
        if (auto *CB2 = dyn_cast<CallBase>(I))
          if (CB2->getArgOperand(2) == Bound->getArgOperand(1))
            if (auto *C = dyn_cast<ConstantInt>(Bound->getArgOperand(1)))
              Sz = C->getZExtValue();
      if (!Sz && Off && *Off == 0)
        if (auto *CB2 = dyn_cast<CallBase>(I))
          if (CB2->arg_size() > 2 &&
              CB2->getArgOperand(2) == Bound->getArgOperand(1) &&
              !isa<ConstantInt>(Bound->getArgOperand(1))) {
            // Same dynamic length as the bound: the whole block is written.
            R = initsite::Bytes::all();
            continue;
          }
      if (!Sz)
        continue;
      if (!Off || *Off < 0)
        continue;
      R.add((uint64_t)*Off, (uint64_t)*Off + *Sz);
    }
  }
  return R;
}

// [LLM-generated] Initialization facts carried through struct fields.
// A pointer field paired with a length field (mem.fields "p=P,n=@L",
// FK_LenField, proved) holds a buffer whose bytes [0, len) are initialized:
// safe Rust keeps Vec/String/RawVec contents initialized below len, and the
// spatial contracts bound reads through the field by len. Storing a fresh
// allocation into such a field is therefore not a read of the allocation,
// provided every later use of the field is followed here. When the length
// field is raised, the bytes [old_len, new_len) must already be written, or
// exactly that gap is zeroed (the Vec::set_len obligation).
struct LenFieldPairs {
  // pointer-field offset -> length-field offsets and element size
  SmallVector<std::pair<uint64_t, std::pair<uint64_t, uint64_t>>, 4> P;
  bool has(uint64_t PtrOff) const {
    for (auto &X : P)
      if (X.first == PtrOff)
        return true;
    return false;
  }
};

static LenFieldPairs collectLenFieldPairs(const Module &M) {
  LenFieldPairs R;
  auto AddAttr = [&](Attribute A) {
    if (!A.isStringAttribute() || A.getKindAsString() != memannot::FieldsAttr)
      return;
    SmallVector<memannot::FieldItem, 4> Items;
    if (!memannot::parseFieldItems(A.getValueAsString(), Items))
      return;
    for (auto &It : Items) {
      if (It.K != memannot::FieldItem::FK_LenField ||
          It.Status != memannot::FS_Proved || It.ElemSizeOff)
        continue;
      bool Seen = false;
      for (auto &X : R.P)
        if (X.first == It.PtrOff && X.second.first == It.Val)
          Seen = true;
      if (!Seen)
        R.P.push_back({It.PtrOff, {It.Val, It.ElemSize}});
    }
  };
  for (const Function &F : M) {
    for (const Argument &A : F.args())
      for (Attribute At : F.getAttributes().getParamAttrs(A.getArgNo()))
        AddAttr(At);
    for (Attribute At : F.getAttributes().getRetAttrs())
      AddAttr(At);
  }
  return R;
}

// Base object and constant byte offset of a pointer.
static const Value *fieldBaseOf(const Value *P, const DataLayout &DL, int64_t &Off) {
  Off = 0;
  const Value *V = P;
  for (unsigned Step = 0; Step < 32; ++Step) {
    const Value *S = V->stripPointerCasts();
    if (auto *G = dyn_cast<GEPOperator>(S)) {
      APInt O(DL.getIndexTypeSizeInBits(G->getType()), 0);
      if (!G->accumulateConstantOffset(DL, O))
        return nullptr;
      Off += O.getSExtValue();
      V = G->getPointerOperand();
      continue;
    }
    if (auto *CB = dyn_cast<CallBase>(S)) {
      if (initsite::isPassThrough(CB) || memannot::isMemClaim(CB)) {
        V = CB->getArgOperand(0);
        continue;
      }
    }
    return S;
  }
  return nullptr;
}

// Follow the pointer stored in a len-paired pointer field. Returns false if
// the struct, or the loaded pointer, escapes in a way this function cannot
// follow; the store then stays an escape.
static bool followLenField(const LenFieldPairs &LF, Function &F, StoreInst *SI,
                           const SmallPtrSetImpl<const Value *> &AllocPtrs,
                           SmallPtrSetImpl<const Value *> &Ptrs,
                           SmallVectorImpl<initsite::Use> &NewUses,
                           const DataLayout &DL) {
  int64_t Off = 0;
  const Value *Obj = fieldBaseOf(SI->getPointerOperand(), DL, Off);
  if (!Obj || Off < 0 || !LF.has((uint64_t)Off))
    return false;
  uint64_t PtrOff = (uint64_t)Off;
  SmallVector<uint64_t, 2> LenOffs;
  uint64_t Esz = 1;
  for (auto &X : LF.P)
    if (X.first == PtrOff) {
      LenOffs.push_back(X.second.first);
      Esz = X.second.second;
    }
  // Objects that hold the struct, with the byte offset of the struct inside.
  SmallVector<std::pair<const Value *, int64_t>, 4> Objs{{Obj, 0}};
  SmallVector<const Value *, 8> Loaded;
  auto SameAlloc = [&](const Value *V) {
    return AllocPtrs.contains(V) || AllocPtrs.contains(V->stripPointerCasts());
  };
  for (unsigned OI = 0; OI < Objs.size(); ++OI) {
    const Value *O = Objs[OI].first;
    int64_t SO = Objs[OI].second;
    SmallVector<const Value *, 8> OW{O};
    SmallPtrSet<const Value *, 8> OS{O};
    for (unsigned WI = 0; WI < OW.size(); ++WI) {
      const Value *V = OW[WI];
      for (const User *U : V->users()) {
        if (isa<GEPOperator, CastInst>(U) ||
            (isa<CallBase>(U) && (initsite::isPassThrough(U) || memannot::isMemClaim(U)) &&
             cast<CallBase>(U)->getArgOperand(0) == V)) {
          if (OS.insert(U).second)
            OW.push_back(U);
          continue;
        }
        const auto *I = dyn_cast<Instruction>(U);
        if (!I || I->getFunction() != &F)
          return false;
        if (auto *LI = dyn_cast<LoadInst>(I)) {
          int64_t LO = 0;
          const Value *LB = fieldBaseOf(LI->getPointerOperand(), DL, LO);
          if (LB != O)
            return false;
          int64_t Rel = LO - SO;
          if (Rel == (int64_t)PtrOff) {
            if (!LI->getType()->isPointerTy())
              return false;
            Loaded.push_back(LI);
          }
          continue;
        }
        if (auto *ST = dyn_cast<StoreInst>(I)) {
          if (ST->getValueOperand() == V)
            return false; // the struct address itself is stored
          int64_t XO = 0;
          const Value *XB = fieldBaseOf(ST->getPointerOperand(), DL, XO);
          if (XB != O)
            return false;
          if (XO - SO == (int64_t)PtrOff && ST != SI && !SameAlloc(ST->getValueOperand()))
            return false; // another pointer is stored into the field
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(I)) {
          if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB))
            continue;
          if (CB->getCalledFunction() && CB->getCalledFunction()->isIntrinsic() &&
              (CB->doesNotAccessMemory() || CB->onlyAccessesInaccessibleMemory()))
            continue;
          unsigned ID = CB->getIntrinsicID();
          if (ID == Intrinsic::memset || ID == Intrinsic::memset_inline)
            continue;
          if (ID == Intrinsic::memcpy || ID == Intrinsic::memmove ||
              ID == Intrinsic::memcpy_inline) {
            auto *MT = cast<MemTransferInst>(CB);
            std::optional<uint64_t> Len;
            if (auto *C = dyn_cast<ConstantInt>(MT->getLength()))
              Len = C->getZExtValue();
            int64_t DO = 0, SrcO = 0;
            const Value *DB = fieldBaseOf(MT->getRawDest(), DL, DO);
            const Value *SB = fieldBaseOf(MT->getRawSource(), DL, SrcO);
            if (SB == O && DB && DB != O && isa<AllocaInst>(DB) && Len &&
                SrcO == SO && DO == 0) {
              // Whole struct copied into a local: follow the copy.
              uint64_t Need = PtrOff + DL.getPointerSize();
              for (uint64_t L : LenOffs)
                Need = std::max(Need, L + 8);
              if (*Len < Need)
                return false;
              bool Known = false;
              for (auto &E : Objs)
                if (E.first == DB)
                  Known = true;
              if (!Known)
                Objs.push_back({DB, 0});
              continue;
            }
            if (DB == O)
              continue; // writes into the struct; field overwrite checked below
            return false;
          }
          return false; // struct passed to a call
        }
        return false;
      }
    }
  }
  // Length raises: new_len > old_len exposes [old_len, new_len).
  for (auto &OE : Objs) {
    const Value *O = OE.first;
    int64_t SO = OE.second;
    for (const User *U : O->users()) {
      SmallVector<const User *, 4> UU{U};
      if (isa<GEPOperator, CastInst>(U))
        for (const User *U2 : U->users())
          UU.push_back(U2);
      for (const User *W : UU) {
        auto *ST = dyn_cast<StoreInst>(W);
        if (!ST || ST->getFunction() != &F || !ST->getValueOperand()->getType()->isIntegerTy(64))
          continue;
        int64_t XO = 0;
        if (fieldBaseOf(ST->getPointerOperand(), DL, XO) != O)
          continue;
        bool IsLen = false;
        for (uint64_t L : LenOffs)
          if (XO - SO == (int64_t)L)
            IsLen = true;
        if (!IsLen)
          continue;
        // Old length: the nearest preceding load of the same length field in
        // this block, with no other store to it in between.
        const LoadInst *Old = nullptr;
        for (const Instruction *P = ST->getPrevNode(); P; P = P->getPrevNode()) {
          if (auto *PL = dyn_cast<LoadInst>(P)) {
            int64_t PO = 0;
            if (fieldBaseOf(PL->getPointerOperand(), DL, PO) == O && PO - SO == XO - SO &&
                PL->getType()->isIntegerTy(64)) {
              Old = PL;
              break;
            }
          }
          if (auto *PS = dyn_cast<StoreInst>(P)) {
            int64_t PO = 0;
            if (fieldBaseOf(PS->getPointerOperand(), DL, PO) == O && PO - SO == XO - SO)
              break;
          }
        }
        if (!Old)
          return false; // cannot tell whether the length grows
        // The gap is discharged only if a dominating write covers it; that is
        // checked by the caller through the recorded obligation. Here, record
        // the raise as a read of the whole buffer unless the new length is
        // not larger: compare constants.
        auto *NC = dyn_cast<ConstantInt>(ST->getValueOperand());
        auto *OC = dyn_cast<ConstantInt>(Old->getOperand(0));
        (void)OC;
        if (NC && NC->isZero())
          continue; // length set to 0 exposes nothing
        NewUses.push_back({ST, SI->getValueOperand(), initsite::UseKind::Escape});
      }
    }
  }
  // Uses of the loaded field pointers.
  SmallVector<const Value *, 8> LW(Loaded.begin(), Loaded.end());
  SmallPtrSet<const Value *, 8> LS(Loaded.begin(), Loaded.end());
  while (!LW.empty()) {
    const Value *V = LW.pop_back_val();
    for (const Use &U : V->uses()) {
      const User *Usr = U.getUser();
      if (initsite::isPassThrough(Usr) || isa<PHINode, SelectInst>(Usr) ||
          isa<GEPOperator>(Usr)) {
        if (LS.insert(Usr).second) {
          LW.push_back(Usr);
          Ptrs.insert(Usr);
        }
        continue;
      }
      const auto *I = dyn_cast<Instruction>(Usr);
      if (!I)
        return false;
      if (const auto *LI = dyn_cast<LoadInst>(I)) {
        if (LI->getPointerOperand() == V)
          NewUses.push_back({I, V, initsite::UseKind::Read});
        continue;
      }
      if (const auto *S2 = dyn_cast<StoreInst>(I)) {
        if (S2->getPointerOperand() == V)
          NewUses.push_back({I, V, initsite::UseKind::Write});
        if (S2->getValueOperand() == V)
          return false;
        continue;
      }
      if (isa<ICmpInst, PtrToAddrInst>(I))
        continue;
      if (const auto *CB = dyn_cast<CallBase>(I)) {
        if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB))
          continue;
        unsigned ID = CB->getIntrinsicID();
        if (ID == Intrinsic::memset || ID == Intrinsic::memset_inline) {
          if (CB->getArgOperand(0) == V)
            NewUses.push_back({I, V, initsite::UseKind::Write});
          continue;
        }
        if (ID == Intrinsic::memcpy || ID == Intrinsic::memmove ||
            ID == Intrinsic::memcpy_inline) {
          if (CB->getArgOperand(0) == V)
            NewUses.push_back({I, V, initsite::UseKind::Write});
          if (CB->getArgOperand(1) == V)
            NewUses.push_back({I, V, initsite::UseKind::Read});
          continue;
        }
        if (CB->getCalledFunction() && CB->getCalledFunction()->isIntrinsic() &&
            (CB->doesNotAccessMemory() || CB->onlyAccessesInaccessibleMemory()))
          continue;
        for (unsigned J = 0; J < CB->arg_size(); ++J)
          if (CB->getArgOperand(J) == V)
            NewUses.push_back({I, V, initsite::UseKind::Call, J});
        continue;
      }
      return false;
    }
  }
  (void)Esz;
  return true;
}

// True if every use of a pointer returned by F, in every caller, ends in a
// store into a len-paired pointer field (through claims, narrows, phis and
// null checks). Such a return hands the block to a container whose length
// field bounds reads, so the return is not itself a read of the block.
static bool returnedOnlyIntoLenField(Function &F, const LenFieldPairs &LF, unsigned Depth = 0) {
  if (Depth > 3 || F.use_empty())
    return false;
  auto FieldStore = [&](const StoreInst *ST) {
    int64_t Off = 0;
    const Value *Obj = fieldBaseOf(ST->getPointerOperand(), F.getParent()->getDataLayout(), Off);
    return Obj && Off >= 0 && LF.has((uint64_t)Off);
  };
  SmallVector<const Value *, 8> W;
  for (const User *U : F.users()) {
    auto *CB = dyn_cast<CallBase>(U);
    if (!CB || CB->getCalledFunction() != &F || CB->getType()->isVoidTy())
      return false;
    W.push_back(CB);
  }
  SmallPtrSet<const Value *, 8> Seen;
  bool AnyStore = false;
  while (!W.empty()) {
    const Value *V = W.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    for (const User *U : V->users()) {
      if (isa<ICmpInst>(U))
        continue;
      if (isa<PHINode, SelectInst>(U) || initsite::isPassThrough(U) ||
          (isa<CallBase>(U) && memannot::isMemClaim(U) && cast<CallBase>(U)->getArgOperand(0) == V) ||
          (isa<CallBase>(U) && cast<CallBase>(U)->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set &&
           cast<CallBase>(U)->getArgOperand(0) == V)) {
        W.push_back(U);
        continue;
      }
      if (auto *ST = dyn_cast<StoreInst>(U)) {
        if (ST->getValueOperand() == V && FieldStore(ST)) {
          AnyStore = true;
          continue;
        }
        return false;
      }
      if (isa<ReturnInst>(U)) {
        const Function *CF = cast<Instruction>(U)->getFunction();
        if (!returnedOnlyIntoLenField(*const_cast<Function *>(CF), LF, Depth + 1))
          return false;
        AnyStore = true;
        continue;
      }
      return false;
    }
  }
  return AnyStore;
}

// Result of analyzing one source.
struct SiteResult {
  bool HasSink = false;
  bool Unsafe = false;
  bool Unknown = false; // some access offset/size unknown
  initsite::Bytes EverWritten = initsite::Bytes::none();
  std::string Reasons; // diagnostic: sinks that read uninitialized bytes
  void noteReason(std::string R) {
    if (Reasons.find(R) != std::string::npos)
      return;
    if (!Reasons.empty())
      Reasons += ",";
    Reasons += R;
  }
};

// Forward must-initialized dataflow over F for one source Base.
// Size is the constant size of the source, or nullopt if dynamic.
static SiteResult analyzeSite(AllocSiteAnalysis &A, Function &F, const Value *Base,
                              const Instruction *SourceStart,
                              std::optional<uint64_t> Size, const DataLayout &DL,
                              const initsite::Bytes *PreInit = nullptr) {
  SiteResult Res;
  SmallPtrSet<const Value *, 16> Ptrs;
  SmallVector<initsite::Use, 16> Uses;
  bool Esc = false;
  A.collectDerived(Base, Ptrs, Uses, Esc);
  // Stores of the allocation into a len-paired pointer field are not reads
  // when every later use of that field is followed inside this function.
  {
    LenFieldPairs LF = collectLenFieldPairs(*F.getParent());
    if (!LF.P.empty()) {
      SmallVector<initsite::Use, 8> Kept;
      for (auto &U : Uses) {
        auto *SI = dyn_cast<StoreInst>(const_cast<Instruction *>(U.I));
        if (U.K == initsite::UseKind::Escape && SI && SI->getValueOperand() == U.Ptr) {
          SmallVector<initsite::Use, 4> NewUses;
          if (followLenField(LF, F, SI, Ptrs, Ptrs, NewUses, DL)) {
            for (auto &N : NewUses)
              Kept.push_back(N);
            continue;
          }
        }
        Kept.push_back(U);
      }
      Uses = std::move(Kept);
    }
  }
  if (Uses.empty())
    return Res;
  // Bytes written before the allocation's bound stay initialized on every
  // path that carries this allocation. A join with a path that does not
  // allocate (for example the empty-Vec dangling pointer) must not forget
  // them, so a fully initialized pre-bound state discharges every sink.
  if (PreInit && PreInit->Top)
    return Res;

  // Map instruction -> uses.
  DenseMap<const Instruction *, SmallVector<initsite::Use, 2>> ByInst;
  for (auto &U : Uses)
    ByInst[U.I].push_back(U);

  auto rangeOf = [&](const initsite::Use &U, std::optional<uint64_t> Sz)
      -> std::optional<std::pair<uint64_t, uint64_t>> {
    auto Off = initsite::offsetFromBase(U.Ptr, Base, DL);
    if (!Off || *Off < 0 || !Sz)
      return std::nullopt;
    return std::make_pair((uint64_t)*Off, (uint64_t)*Off + *Sz);
  };

  // Ever-written bytes, and whether any access is unknown.
  for (auto &U : Uses) {
    if (U.K == initsite::UseKind::Write) {
      auto R = rangeOf(U, A.accessSize(U.I, U.Ptr));
      if (R)
        Res.EverWritten.add(R->first, R->second);
      else
        Res.Unknown = true;
    }
  }

  DominatorTree DT(F);
  DenseMap<const BasicBlock *, initsite::Bytes> In, Out;
  SmallVector<const BasicBlock *, 32> Order;
  ReversePostOrderTraversal<const Function *> RPOT(&F);
  for (const BasicBlock *BB : RPOT)
    Order.push_back(BB);

  auto transfer = [&](const BasicBlock *BB, initsite::Bytes S, bool Check) {
    for (const Instruction &I : *BB) {
      // The source itself starts uninitialized right after it, except for
      // bytes written before an inlined allocation's bound.
      if (&I == SourceStart) {
        S = PreInit ? *PreInit : initsite::Bytes::none();
        continue;
      }
      // Uses of the allocation result can sit after a join that also has
      // paths not passing through the allocation (e.g. the result is stored
      // to the caller's return slot after the null check). Those uses still
      // observe this allocation, so only uses that precede the allocation in
      // its own block are ignored; dominance is not required.
      if (SourceStart && SourceStart->getParent() == BB &&
          I.comesBefore(SourceStart))
        continue;
      auto It = ByInst.find(&I);
      if (It == ByInst.end())
        continue;
      // Reads first, then writes (a memcpy of a buffer onto itself is not a concern).
      for (auto &U : It->second) {
        bool IsRead = U.K == initsite::UseKind::Read || U.K == initsite::UseKind::Escape;
        if (U.K == initsite::UseKind::Call) {
          auto *CB = cast<CallBase>(&I);
          int R = A.calleeReads(CB, U.ArgNo);
          if (R == 0)
            continue;
          // A proved initialized argument (span init=all, st=proved) at the
          // call discharges the callee's read requirement.
          if (U.ArgNo < CB->arg_size() &&
              spanProvedInitAll(CB->getAttributes().getParamAttrs(U.ArgNo)))
            continue;
          IsRead = true;
        }
        if (!IsRead)
          continue;
        if (Check)
          Res.HasSink = true;
        std::optional<uint64_t> Sz;
        if (U.K == initsite::UseKind::Read)
          Sz = A.accessSize(&I, U.Ptr);
        // A proved type-initialization range on the callee parameter (rustc
        // org=type, st=proved) names the bytes of the pointee that are part of
        // the value; padding outside them is not read. Only proved facts may
        // narrow the requirement.
        std::optional<SmallVector<std::pair<uint64_t, uint64_t>, 4>> ReqRanges;
        if (U.K == initsite::UseKind::Call) {
          auto *CB = cast<CallBase>(&I);
          if (const Function *CF = CB->getCalledFunction();
              CF && U.ArgNo < CF->arg_size()) {
            if (auto SF = memannot::getSpan(CF->getAttributes().getParamAttrs(U.ArgNo)))
              if (SF->Status == memannot::FS_Proved &&
                  SF->Init == memannot::SpanFact::IK_Ranges &&
                  !SF->InitRanges.empty()) {
                SmallVector<std::pair<uint64_t, uint64_t>, 4> RR;
                bool Ok = true;
                for (auto &IR : SF->InitRanges) {
                  if (IR.Lo.Symbolic || IR.Hi.Symbolic) { Ok = false; break; }
                  RR.push_back({IR.Lo.Value, IR.Hi.Value});
                }
                if (Ok)
                  ReqRanges = RR;
              }
          }
        }
        auto R = Sz ? rangeOf(U, Sz) : std::nullopt;
        bool Covered;
        if (ReqRanges) {
          auto Off = initsite::offsetFromBase(U.Ptr, Base, DL);
          Covered = Off && *Off >= 0;
          if (Covered)
            for (auto &RR : *ReqRanges)
              if (RR.first < RR.second &&
                  !S.covers((uint64_t)*Off + RR.first, (uint64_t)*Off + RR.second))
                Covered = false;
        } else if (U.K == initsite::UseKind::Escape || !R) {
          // Escape or unknown extent: the whole source must be initialized.
          Covered = Size ? S.covers(0, *Size) : S.Top;
          if (!Size && !S.Top) {
            // Dynamic size: covered only if everything ever written covers it.
            Covered = false;
          }
          if (Check && !R)
            Res.Unknown = true;
        } else {
          Covered = S.covers(R->first, R->second);
        }
        if (!Covered && Check) {
          Res.Unsafe = true;
          if (AbiInitSiteReasons) {
            std::string Why;
            if (U.K == initsite::UseKind::Escape) {
              if (isa<StoreInst>(&I)) {
                Why = "escape-store";
                const Value *Dst = cast<StoreInst>(&I)->getPointerOperand()->stripPointerCasts();
                if (const auto *G = dyn_cast<GEPOperator>(Dst))
                  Dst = G->getPointerOperand()->stripPointerCasts();
                if (isa<AllocaInst>(Dst))
                  Why += "(into-alloca)";
                else if (isa<GlobalValue>(Dst))
                  Why += "(into-global)";
                else if (isa<Argument>(Dst))
                  Why += "(into-arg)";
                else
                  Why += "(into-other)";
              } else if (isa<ReturnInst>(&I))
                Why = "escape-return";
              else if (isa<PtrToIntInst>(&I))
                Why = "escape-ptrtoint";
              else if (const auto *CB = dyn_cast<CallBase>(&I); CB && CB->isInlineAsm())
                Why = "escape-inline-asm";
              else
                Why = "escape-unknown-use";
            } else if (U.K == initsite::UseKind::Call) {
              auto *CB = cast<CallBase>(&I);
              int CR = A.calleeReads(CB, U.ArgNo);
              const Function *CF = CB->getCalledFunction();
              Why = CR == 1 ? "call-reads" : "call-no-fact";
              Why += "(";
              Why += CF ? CF->getName().str() : std::string("indirect");
              Why += ")";
            } else {
              Why = isa<LoadInst>(&I) ? "read-load" : "read-memcpy-src";
            }
            if (!R)
              Why += "[whole]";
            Res.noteReason(Why);
          }
        }
      }
      for (auto &U : It->second) {
        if (U.K == initsite::UseKind::Write) {
          auto R = rangeOf(U, A.accessSize(&I, U.Ptr));
          if (R)
            S.add(R->first, R->second);
        } else if (U.K == initsite::UseKind::Call) {
          auto *CB = cast<CallBase>(&I);
          if (auto N = A.calleeProvedInitBytes(CB, U.ArgNo)) {
            auto Off = initsite::offsetFromBase(U.Ptr, Base, DL);
            if (Off && *Off >= 0)
              S.add((uint64_t)*Off, (uint64_t)*Off + *N);
          }
        }
      }
    }
    return S;
  };

  // Iterate to fixpoint.
  for (const BasicBlock *BB : Order) {
    In[BB] = (&F.getEntryBlock() == BB) ? initsite::Bytes::none() : initsite::Bytes::all();
    Out[BB] = initsite::Bytes::all();
  }
  bool Changed = true;
  unsigned Guard = 0;
  while (Changed && Guard++ < 10000) {
    Changed = false;
    for (const BasicBlock *BB : Order) {
      if (BB != &F.getEntryBlock()) {
        initsite::Bytes M = initsite::Bytes::all();
        bool Any = false;
        for (const BasicBlock *P : predecessors(BB)) {
          if (!Any) {
            M = Out[P];
            Any = true;
          } else
            M.meet(Out[P]);
        }
        if (!Any)
          M = initsite::Bytes::none();
        In[BB] = M;
      }
      initsite::Bytes O = transfer(BB, In[BB], false);
      if (!(O == Out[BB])) {
        Out[BB] = O;
        Changed = true;
      }
    }
  }
  for (const BasicBlock *BB : Order)
    transfer(BB, In[BB], true);
  return Res;
}

static bool isZeroingAllocName(StringRef N) {
  return N == "calloc" || N == "__rust_alloc_zeroed" ||
         N.ends_with("___rust_alloc_zeroed");
}

static bool moduleHasMemAnnot(const Module &M) {
  if (M.getNamedMetadata("cheri.contracts.abi"))
    return true;
  for (const Function &F : M) {
    if (F.getName().starts_with("llvm.mem.claim") ||
        F.getName().starts_with("llvm.mem.fact"))
      return true;
    AttributeList AL = F.getAttributes();
    for (AttributeSet AS : AL) {
      for (Attribute A : AS) {
        if (A.isStringAttribute() && A.getKindAsString().starts_with("mem."))
          return true;
      }
    }
  }
  return false;
}

static Value *dynAllocaSize(AllocaInst *AI, const DataLayout &DL, Instruction *IP) {
  TypeSize TS = DL.getTypeAllocSize(AI->getAllocatedType());
  if (TS.isScalable())
    return nullptr;
  IRBuilder<> B(IP);
  Value *N = AI->getArraySize();
  if (N->getType() != B.getInt64Ty())
    N = B.CreateZExtOrTrunc(N, B.getInt64Ty());
  if (TS.getFixedValue() != 1)
    N = B.CreateMul(N, ConstantInt::get(B.getInt64Ty(), TS.getFixedValue()));
  return N;
}

static void printSiteReason(const Module &M, const Function &F, const Value *Site,
                           StringRef Kind, StringRef Decision,
                           std::optional<uint64_t> Size, const SiteResult &R) {
  if (!AbiInitSiteReasons)
    return;
  std::string Name;
  raw_string_ostream OS(Name);
  Site->printAsOperand(OS, false);
  errs() << "cheri-abi-init-site-reason: " << M.getModuleIdentifier() << " fn="
         << F.getName() << " kind=" << Kind << " site=" << Name << " size="
         << (Size ? std::to_string(*Size) : std::string("dyn"))
         << " decision=" << Decision
         << " reasons=" << (R.Reasons.empty() ? "-" : R.Reasons) << "\n";
}

// True if every sink of this allocation site is a return of the pointer.
static bool onlyReturnSink(AllocSiteAnalysis &A, Function &F, const Value *Base,
                           const DataLayout &DL) {
  SmallPtrSet<const Value *, 16> Ptrs;
  SmallVector<initsite::Use, 16> Uses;
  bool Esc = false;
  A.collectDerived(Base, Ptrs, Uses, Esc);
  bool Any = false;
  for (auto &U : Uses) {
    if (U.K == initsite::UseKind::Write)
      continue;
    if (U.K == initsite::UseKind::Call) {
      auto *CB = cast<CallBase>(U.I);
      if (A.calleeReads(CB, U.ArgNo) == 0)
        continue;
      return false;
    }
    if (U.K != initsite::UseKind::Escape || !isa<ReturnInst>(U.I))
      return false;
    Any = true;
  }
  (void)DL;
  return Any;
}

static unsigned lowerAllocSiteInit(
    Module &M, AllocSiteStats &St, bool PolicyActive,
    const SmallPtrSetImpl<const CallBase *> *PreExistingBoundsExact) {
  if (!AbiInitAllocSite || !AbiInitLowering)
    return 0;
  // Do not silently zero unannotated stock modules when llc runs
  // RISCVCheriBoundsLowering with policy=off and no explicit flag.
  if (!PolicyActive && AbiInitAllocSite.getNumOccurrences() == 0 &&
      !moduleHasMemAnnot(M))
    return 0;
  const DataLayout &DL = M.getDataLayout();
  AllocSiteAnalysis A(M, St);
  unsigned N = 0;

  // 1. Stack allocations.
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<AllocaInst *, 8> Allocas;
    for (Instruction &I : instructions(F))
      if (auto *AI = dyn_cast<AllocaInst>(&I))
        Allocas.push_back(AI);
    for (AllocaInst *AI : Allocas) {
      ++St.StackSeen;
      std::optional<uint64_t> Size;
      if (AI->isStaticAlloca())
        if (std::optional<TypeSize> Sz = AI->getAllocationSize(DL))
          if (!Sz->isScalable())
            Size = Sz->getFixedValue();
      if (Size && *Size == 0) {
        ++St.StackNoSink;
        continue;
      }
      SiteResult R = analyzeSite(A, F, AI, AI, Size, DL);
      if (!R.HasSink) {
        ++St.StackNoSink;
        printSiteReason(M, F, AI, "stack", "no-sink", Size, R);
        continue;
      }
      if (!R.Unsafe) {
        ++St.StackProvedSkip;
        printSiteReason(M, F, AI, "stack", "proved-skip", Size, R);
        continue;
      }
      printSiteReason(M, F, AI, "stack", "zeroed", Size, R);
      Instruction *IP = AI->getNextNode();
      if (!IP)
        continue;
      IRBuilder<> IRB(IP);
      // Partial: if the never-written bytes are a suffix [K, Size), zero only
      // that suffix. Otherwise zero the whole allocation.
      bool Partial = false;
      if (Size && !R.EverWritten.Top && !R.EverWritten.R.empty()) {
        uint64_t K = 0;
        bool Prefix = true;
        for (auto &X : R.EverWritten.R) {
          if (X.Lo == 0)
            K = X.Hi;
          else
            Prefix = false;
        }
        if (Prefix && K > 0 && K < *Size) {
          Value *P = IRB.CreateInBoundsGEP(IRB.getInt8Ty(), AI, ConstantInt::get(IRB.getInt64Ty(), K));
          IRB.CreateMemSet(P, IRB.getInt8(0), *Size - K, Align(1));
          Partial = true;
        }
      }
      if (!Partial) {
        Value *Sz = Size ? ConstantInt::get(IRB.getInt64Ty(), *Size) : dynAllocaSize(AI, DL, IP);
        if (!Sz)
          continue;
        IRB.CreateMemSet(AI, IRB.getInt8(0), Sz, AI->getAlign());
      }
      ++N;
      ++St.StackZeroed;
      if (Partial)
        ++St.StackZeroedPartial;
    }
  }

  // 2. Heap allocations whose call is still present (C malloc, and Rust
  //    __rust_alloc when it was not inlined).
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<CallBase *, 8> Allocs;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      const Function *CF = CB->getCalledFunction();
      if (!CF)
        continue;
      StringRef Nm = CF->getName();
      if ((Nm == "malloc" && CF->isDeclaration()) || isRustAllocName(Nm))
        Allocs.push_back(CB);
    }
    for (CallBase *CB : Allocs) {
      ++St.HeapSeen;
      const Function *CF = CB->getCalledFunction();
      bool IsMalloc = CF->getName() == "malloc";
      if (CB->arg_size() < (IsMalloc ? 1u : 1u))
        continue;
      Value *SizeV = CB->getArgOperand(0);
      std::optional<uint64_t> Size;
      if (auto *C = dyn_cast<ConstantInt>(SizeV))
        Size = C->getZExtValue();
      SiteResult R = analyzeSite(A, F, CB, CB, Size, DL);
      if (!R.HasSink) {
        ++St.HeapNoSink;
        printSiteReason(M, F, CB, "heap-call", "no-sink", Size, R);
        continue;
      }
      if (!R.Unsafe) {
        ++St.HeapProvedSkip;
        printSiteReason(M, F, CB, "heap-call", "proved-skip", Size, R);
        continue;
      }
      printSiteReason(M, F, CB, "heap-call", "zeroed", Size, R);
      Instruction *IP = afterCall(CB);
      if (!IP)
        continue;
      // Request zeroed memory: the bare-metal and freestanding runtimes used
      // here provide malloc but not necessarily calloc, so zero the result
      // right after the allocation instead of switching to calloc. A null
      // result is left alone.
      {
        IRBuilder<> IRB(IP);
        Value *Sz = SizeV;
        if (Sz->getType() != IRB.getInt64Ty())
          Sz = IRB.CreateZExtOrTrunc(Sz, IRB.getInt64Ty());
        Value *IsNull = IRB.CreateIsNull(CB);
        Instruction *Then = SplitBlockAndInsertIfThen(IRB.CreateNot(IsNull), IP, false);
        IRBuilder<> TB(Then);
        TB.CreateMemSet(CB, TB.getInt8(0), Sz, Align(1));
      }
      ++N;
      ++St.HeapZeroed;
    }
  }

  // 3. Rust heap allocations whose __rust_alloc was inlined by O2/LTO.
  //    On this purecap target, library/alloc's cheri_heap::bound wraps each
  //    fresh or resized heap block in llvm.cheri.cap.bounds.set.exact(p, len),
  //    and that intrinsic is the only compiler/library emitter of
  //    bounds.set.exact before CheriBoundsLowering runs. Restricting to
  //    PreExistingBoundsExact (collected before CheriBoundsLowering inserts
  //    any narrows or loop-versioning bounds checks), plus skipping any narrow
  //    metadata and any pointer tracing back to a caller argument, alloca, or
  //    prior bounds.set.exact, ensures bounds-lowering narrows and versioning
  //    can never be mistaken for heap allocations.
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<CallBase *, 4> Bounds;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (CB && CB->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact &&
          CB->arg_size() == 2 && CB->getType()->isPointerTy() &&
          (!PreExistingBoundsExact || PreExistingBoundsExact->contains(CB)) &&
          !CB->getMetadata("cheri.access_narrow") &&
          !CB->getMetadata("cheri.entry_narrow") &&
          !CB->getMetadata("cheri.contract_narrow"))
        Bounds.push_back(CB);
    }
    for (CallBase *CB : Bounds) {
      Value *In = CB->getArgOperand(0)->stripPointerCasts();
      if (auto *Prev = dyn_cast<CallBase>(In)) {
        if (Prev->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact)
          continue;
        if (const Function *PF = Prev->getCalledFunction())
          if (isZeroingAllocName(PF->getName()))
            continue;
      }
      const Value *Root = In;
      if (isa<AllocaInst>(Root) || isa<GlobalValue>(Root))
        continue;
      // A narrow inserted by the bounds lowering (or written by hand) bounds
      // a pointer derived from a parameter, an alloca or a global. A fresh
      // heap block comes from the allocator: a load, a call, or a phi of
      // those. Reject anything that traces back to a parameter, alloca or
      // global.
      {
        SmallVector<const Value *, 8> W{In};
        SmallPtrSet<const Value *, 8> Seen{In};
        bool FromCaller = false;
        while (!W.empty() && !FromCaller) {
          const Value *V = W.pop_back_val()->stripPointerCasts();
          if (isa<Argument, AllocaInst>(V)) { FromCaller = true; break; }
          if (auto *PN = dyn_cast<PHINode>(V)) {
            for (const Value *I : PN->incoming_values())
              if (Seen.insert(I).second) W.push_back(I);
          } else if (auto *SI = dyn_cast<SelectInst>(V)) {
            for (const Value *I : {SI->getTrueValue(), SI->getFalseValue()})
              if (Seen.insert(I).second) W.push_back(I);
          } else if (auto *G = dyn_cast<GEPOperator>(V)) {
            if (Seen.insert(G->getPointerOperand()).second) W.push_back(G->getPointerOperand());
          } else if (auto *CB2 = dyn_cast<CallBase>(V)) {
            if (CB2->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set_exact ||
                CB2->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
                CB2->getIntrinsicID() == Intrinsic::cheri_cap_perms_and ||
                memannot::isMemClaim(CB2))
              if (Seen.insert(CB2->getArgOperand(0)).second) W.push_back(CB2->getArgOperand(0));
          }
        }
        if (FromCaller)
          continue;
      }
      // A block that is the destination of a memcpy before it is bounded is
      // a grown block (resize/realloc copies the old contents), not fresh.
      // Its copied prefix is initialized by the copy; the bytes past the
      // copied length are new and uninitialized. Zero only that tail, and
      // only when the grown block may be read uninitialized.
      Value *CopiedLen = nullptr;
      {
        SmallPtrSet<const Value *, 8> Objs{In};
        SmallVector<const Value *, 8> W{In};
        while (!W.empty()) {
          const Value *V = W.pop_back_val();
          auto AddObj = [&](const Value *X) {
            if (Objs.insert(X).second) W.push_back(X);
          };
          if (auto *PN = dyn_cast<PHINode>(V)) {
            for (const Value *I : PN->incoming_values())
              AddObj(I);
          } else if (auto *SI = dyn_cast<SelectInst>(V)) {
            AddObj(SI->getTrueValue());
            AddObj(SI->getFalseValue());
          }
          // Derived pointers of this block: GEPs, casts, and the narrows
          // that bounds lowering puts on a memcpy destination.
          for (const User *U : V->users()) {
            if (isa<GEPOperator, CastInst>(U)) {
              AddObj(U);
            } else if (auto *CB2 = dyn_cast<CallBase>(U)) {
              if ((CB2->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set ||
                   CB2->getIntrinsicID() == Intrinsic::cheri_cap_perms_and ||
                   memannot::isMemClaim(CB2)) &&
                  CB2->getArgOperand(0) == V)
                AddObj(CB2);
            }
          }
        }
        for (const Value *O : Objs)
          for (const User *U : O->users())
            if (auto *MC = dyn_cast<MemTransferInst>(U))
              if (MC->getRawDest()->stripPointerCasts() == O ||
                  Objs.contains(MC->getRawDest()))
                CopiedLen = MC->getLength();
      }
      if (CopiedLen) {
        ++St.HeapSeen;
        ++St.HeapGrown;
        Value *SizeV = CB->getArgOperand(1);
        std::optional<uint64_t> Size;
        if (auto *C = dyn_cast<ConstantInt>(SizeV))
          Size = C->getZExtValue();
        initsite::Bytes Pre = preBoundInit(A, CB, DL);
        SiteResult R = analyzeSite(A, F, CB, CB, Size, DL, &Pre);
        if (!R.HasSink) {
          ++St.HeapNoSink;
          printSiteReason(M, F, CB, "heap-grown", "no-sink", Size, R);
          continue;
        }
        if (!R.Unsafe) {
          ++St.HeapProvedSkip;
          printSiteReason(M, F, CB, "heap-grown", "proved-skip", Size, R);
          continue;
        }
        // The grown tail is spare capacity when the only sink is the return
        // and every caller stores the result into a len-paired pointer field.
        if (onlyReturnSink(A, F, CB, DL)) {
          LenFieldPairs LF = collectLenFieldPairs(M);
          if (!LF.P.empty() && returnedOnlyIntoLenField(F, LF)) {
            ++St.HeapProvedSkip;
            printSiteReason(M, F, CB, "heap-grown", "proved-skip", Size, R);
            continue;
          }
        }
        printSiteReason(M, F, CB, "heap-grown", "zeroed", Size, R);
        Instruction *IP = CB->getNextNode();
        if (!IP)
          continue;
        IRBuilder<> IRB(IP);
        Type *I64 = IRB.getInt64Ty();
        Value *NewLen = SizeV->getType() == I64 ? SizeV : IRB.CreateZExtOrTrunc(SizeV, I64);
        Value *OldLen = CopiedLen->getType() == I64 ? CopiedLen : IRB.CreateZExtOrTrunc(CopiedLen, I64);
        Value *Grows = IRB.CreateICmpUGT(NewLen, OldLen);
        Instruction *Then = SplitBlockAndInsertIfThen(Grows, IP, false);
        IRBuilder<> TB(Then);
        Value *Tail = TB.CreateInBoundsGEP(TB.getInt8Ty(), CB, OldLen);
        TB.CreateMemSet(Tail, TB.getInt8(0), TB.CreateSub(NewLen, OldLen), Align(1));
        ++N;
        ++St.HeapZeroed;
        ++St.HeapGrownZeroed;
        continue;
      }
      ++St.HeapSeen;
      Value *SizeV = CB->getArgOperand(1);
      std::optional<uint64_t> Size;
      if (auto *C = dyn_cast<ConstantInt>(SizeV))
        Size = C->getZExtValue();
      initsite::Bytes Pre = preBoundInit(A, CB, DL);
      SiteResult R = analyzeSite(A, F, CB, CB, Size, DL, &Pre);
      if (!R.HasSink) {
        ++St.HeapNoSink;
        printSiteReason(M, F, CB, "heap-inlined", "no-sink", Size, R);
        continue;
      }
      if (!R.Unsafe) {
        ++St.HeapProvedSkip;
        printSiteReason(M, F, CB, "heap-inlined", "proved-skip", Size, R);
        continue;
      }
      printSiteReason(M, F, CB, "heap-inlined", "zeroed", Size, R);
      Instruction *IP = CB->getNextNode();
      if (!IP)
        continue;
      IRBuilder<> IRB(IP);
      Value *Sz = SizeV;
      if (Sz->getType() != IRB.getInt64Ty())
        Sz = IRB.CreateZExtOrTrunc(Sz, IRB.getInt64Ty());
      IRB.CreateMemSet(CB, IRB.getInt8(0), Sz, Align(1));
      ++N;
      ++St.HeapZeroed;
    }
  }

  return N;
}

// [LLM-generated] M7.1d B3a. rustc marks cap arguments of an extern "C"
// call with "mem.own"="k=borrow,..." (callee must not stash) or
// "mem.own"="k=retain,..." (hand-off); RC-63: the old "mem.ffi_borrow" /
// "mem.ffi_retain" are still read (memannot::getOwn). This pass drops Global
// on borrow arguments with candperm immediately before the call. No dest
// wipe, no ra/sp clear, no seal.
// Off with -cheri-invalidate-ffi-narrow=false, or when the whole pass
// is in "none" mode.
static void insertFfiNarrow(Module &M) {
  if (!InvFfiNarrow)
    return;
  Type *I64 = Type::getInt64Ty(M.getContext());
  // ~CHERI_PERM_GLOBAL; GLOBAL is bit 0 (__CHERI_CAP_PERMISSION_GLOBAL__ == 1).
  Constant *Mask = ConstantInt::get(I64, (uint64_t)-2);
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm())
        continue;
      for (unsigned i = 0, e = CB->arg_size(); i != e; ++i) {
        Value *Arg = CB->getArgOperand(i);
        auto *PTy = dyn_cast<PointerType>(Arg->getType());
        if (!PTy || PTy->getAddressSpace() != 200)
          continue;
        std::optional<memannot::OwnFact> Own =
            memannot::getOwn(CB->getAttributes().getParamAttrs(i));
        // [LLM-generated] RC-64: an assumed fact only adds protection. A
        // proved retain (Box::into_raw) is a hand-off and keeps Global; an
        // assumed one (a source attribute such as #[cheri::ffi_retain]) is a
        // claim nothing checks, so the argument is narrowed as a borrow.
        if (Own && Own->K == memannot::OwnFact::K_Retain) {
          if (Own->Status == memannot::FS_Proved) {
            ++FfiRetainSkipped;
            continue;
          }
          ++FfiRetainAssumedNarrowed;
        } else if (!Own || Own->K != memannot::OwnFact::K_Borrow)
          continue;
        else
          ++FfiBorrowFacts;
        IRBuilder<> B(CB);
        // Overload is only the integer mask type; the cap type is fixed.
        Function *And = Intrinsic::getOrInsertDeclaration(
            &M, Intrinsic::cheri_cap_perms_and, {I64});
        Value *Narrowed = B.CreateCall(And, {Arg, Mask}, "ffi_borrow");
        CB->setArgOperand(i, Narrowed);
        ++FfiNarrows;
      }
    }
  }
}

// [LLM-generated] M7.2g: lower callee store marks at direct calls (see
// InvStoresIntoMarks). A mark "<key>:<off>" on parameter P, paired with the
// parameter Q that carries "mem.stores_into_dst" with the same key, becomes
//   call @llvm.mem.fact() [ "mem.store_into_slot"(argQ, i64 off, argP) ]
// right after the call. With ":*<d>" the stored value is the pointer read at
// byte offset d through argP (a shared reference in the callee, so the value
// read after the call is the one it stored); that load is added after the call
// and is only used by the fact. Indirect calls, non-capability arguments and
// null destinations are skipped. M7.2h: an invoke gets the fact (and load) at
// the start of its normal destination when the invoke is that block's single
// predecessor, and is skipped otherwise (and with
// -cheri-invalidate-stores-into-marks-invoke=false). No clear is planted here.
// Each added fact carries !mem.stores_into.mark, so the store_into plan can
// apply the extra rule for caller-side facts (the destination base must not be
// freed before the free that triggers the clear). Counts are returned, not kept
// in globals: rustc runs this pass on several codegen units at once.
static constexpr StringRef StoresIntoMarkMD = "mem.stores_into.mark";
static constexpr StringRef StoresIntoAtCallMD = "mem.stores_into.at_call";

// [LLM-generated] M7.2j: is there a rustc at-call fact for the same mark (same
// destination and offset, and the same source for a mark without ":*d") from
// From to the end of its block? Then lowerStoresIntoMarks adds nothing.
static bool hasAtCallFact(Instruction *From, Value *Dst, int64_t Off,
                          Value *Src, bool Deref) {
  for (Instruction *I = From; I; I = I->getNextNode()) {
    auto *CI = dyn_cast<CallInst>(I);
    if (!CI || !CI->getMetadata(StoresIntoAtCallMD))
      continue;
    auto OB = CI->getOperandBundle(memannot::TagStoreIntoSlot);
    if (!OB || OB->Inputs.size() != 3)
      continue;
    auto *C = dyn_cast<ConstantInt>(OB->Inputs[1].get());
    if (!C || C->getSExtValue() != Off ||
        OB->Inputs[0]->stripPointerCasts() != Dst->stripPointerCasts())
      continue;
    if (Deref || OB->Inputs[2]->stripPointerCasts() == Src->stripPointerCasts())
      return true;
  }
  return false;
}

// [LLM-generated] M7.2j: -cheri-invalidate-stores-into-marks-at-call=false.
static unsigned dropAtCallFacts(Module &M) {
  SmallVector<Instruction *, 16> Dead;
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (auto *CI = dyn_cast<CallInst>(&I))
        if (CI->getMetadata(StoresIntoAtCallMD))
          Dead.push_back(CI);
  for (Instruction *I : Dead)
    I->eraseFromParent();
  return Dead.size();
}

static unsigned countAtCallFacts(Module &M) {
  unsigned N = 0;
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (auto *CI = dyn_cast<CallInst>(&I))
        if (CI->getMetadata(StoresIntoAtCallMD))
          ++N;
  return N;
}

static std::pair<unsigned, unsigned> lowerStoresIntoMarks(Module &M,
                                                          unsigned &Deduped) {
  const DataLayout &DL = M.getDataLayout();
  unsigned StoresIntoMarkCalls = 0, StoresIntoMarkFacts = 0;
  Function *FactFn = nullptr;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<CallBase *, 8> Calls;
    for (Instruction &I : instructions(F)) {
      auto *CI = dyn_cast<CallBase>(&I);
      if (!CI || !(isa<CallInst>(CI) ||
                   (InvStoresIntoMarksInvoke && isa<InvokeInst>(CI))))
        continue;
      if (Function *Callee = CI->getCalledFunction())
        if (!Callee->isIntrinsic() && !CI->isInlineAsm() &&
            !CI->isMustTailCall())
          Calls.push_back(CI);
    }
    for (CallBase *CI : Calls) {
      Function *Callee = CI->getCalledFunction();
      AttributeList AL = Callee->getAttributes();
      unsigned N = std::min<unsigned>(Callee->arg_size(), CI->arg_size());
      bool Any = false;
      // New instructions go before InsertPt, in order: right after a call, or
      // at the start of an invoke's normal destination.
      Instruction *InsertPt = CI->getNextNode();
      if (auto *II = dyn_cast<InvokeInst>(CI)) {
        BasicBlock *Normal = II->getNormalDest();
        if (Normal->getSinglePredecessor() != II->getParent())
          continue;
        InsertPt = &*Normal->getFirstInsertionPt();
      }
      for (unsigned P = 0; P != N; ++P) {
        Attribute A = AL.getParamAttr(P, memannot::StoresIntoAttr);
        if (!A.isValid() || !A.isStringAttribute())
          continue;
        SmallVector<StringRef, 4> Items;
        A.getValueAsString().split(Items, ';', -1, false);
        for (StringRef Item : Items) {
          SmallVector<StringRef, 3> Parts;
          Item.split(Parts, ':', -1, false);
          if (Parts.size() < 2 || Parts.size() > 3)
            continue;
          StringRef Key = Parts[0];
          int64_t Off = 0, Deref = -1;
          if (Parts[1].getAsInteger(10, Off) || Off < 0)
            continue;
          if (Parts.size() == 3) {
            if (!Parts[2].consume_front("*") ||
                Parts[2].getAsInteger(10, Deref) || Deref < 0)
              continue;
          }
          int Q = -1;
          for (unsigned J = 0; J != N && Q < 0; ++J) {
            if (J == P)
              continue;
            Attribute D = AL.getParamAttr(J, memannot::StoresIntoDstAttr);
            if (!D.isValid() || !D.isStringAttribute())
              continue;
            SmallVector<StringRef, 4> Keys;
            D.getValueAsString().split(Keys, ';', -1, false);
            if (llvm::is_contained(Keys, Key))
              Q = J;
          }
          if (Q < 0)
            continue;
          Value *Dst = CI->getArgOperand(Q);
          Value *Src = CI->getArgOperand(P);
          if (!Dst->getType()->isPointerTy() || !DL.isFatPointer(Dst->getType()) ||
              !Src->getType()->isPointerTy() || !DL.isFatPointer(Src->getType()))
            continue;
          if (isa<ConstantPointerNull>(Dst) || isa<UndefValue>(Dst) ||
              isa<ConstantPointerNull>(Src) || isa<UndefValue>(Src))
            continue;
          if (InvStoresIntoMarksAtCall &&
              hasAtCallFact(InsertPt, Dst, Off, Src, Deref >= 0)) {
            ++Deduped;
            continue;
          }
          IRBuilder<> B(InsertPt);
          Value *Cap = Src;
          if (Deref >= 0) {
            Value *Addr = Src;
            if (Deref)
              Addr = B.CreateInBoundsGEP(B.getInt8Ty(), Src,
                                         B.getInt64(Deref), "storesinto.addr");
            Cap = B.CreateAlignedLoad(Src->getType(), Addr, Align(16),
                                      "storesinto.cap");
          }
          if (!FactFn)
            FactFn = Intrinsic::getOrInsertDeclaration(&M, Intrinsic::mem_fact);
          OperandBundleDef OB(memannot::TagStoreIntoSlot.str(),
                              std::vector<Value *>{Dst, B.getInt64(Off), Cap});
          CallInst *FactCI = B.CreateCall(FactFn, {}, {OB});
          FactCI->setMetadata(StoresIntoMarkMD,
                              MDNode::get(M.getContext(), {}));
          ++StoresIntoMarkFacts;
          Any = true;
        }
      }
      if (Any)
        ++StoresIntoMarkCalls;
    }
  }
  return {StoresIntoMarkCalls, StoresIntoMarkFacts};
}

// [LLM-generated] M7.2a-w1-opt. Outlined non-volatile helper: for every
// cap-sized slot wholly in [ptr, ptr+len), store a null capability.
// len==0 returns before the pointer is used. llvm.sideeffect plus unknown
// memory effects keep DSE from deleting the stores just because a mem.free
// follows in the caller. No ra/sp access. Internal noinline.
//
// Loop is unrolled by two and uses a pointer-end compare, targeting
// ~2 insts/word in the even body (csc, csc, cincoffset 32, bne). One
// odd word is peeled. Prolog still aligns start up and end down so a
// partially filled slot is not touched; rustc already passes a
// cap-aligned Layout length, so the align math is a short no-op add/and
// on the common path, not a second walk.
static Function *getOrCreateWipeCapWordsFn(Module &M, unsigned PtrAS) {
  constexpr StringRef Name = "__cheri_wipe_cap_words";
  if (Function *Existing = M.getFunction(Name))
    return Existing;
  LLVMContext &C = M.getContext();
  const DataLayout &DL = M.getDataLayout();
  Type *Void = Type::getVoidTy(C);
  Type *I64 = Type::getInt64Ty(C);
  Type *I8 = Type::getInt8Ty(C);
  PointerType *PTy = PointerType::get(C, PtrAS);
  FunctionType *FT = FunctionType::get(Void, {PTy, I64}, false);
  Function *F = Function::Create(FT, GlobalValue::InternalLinkage,
                                 DL.getProgramAddressSpace(), Name, &M);
  F->setDoesNotThrow();
  F->addFnAttr(Attribute::NoInline);
  F->addFnAttr(Attribute::NoRecurse);
  F->setMemoryEffects(MemoryEffects::unknown());
  Argument *Ptr = F->getArg(0);
  Ptr->setName("ptr");
  Argument *Len = F->getArg(1);
  Len->setName("len");

  BasicBlock *Entry = BasicBlock::Create(C, "entry", F);
  BasicBlock *Setup = BasicBlock::Create(C, "setup", F);
  BasicBlock *Dispatch = BasicBlock::Create(C, "dispatch", F);
  BasicBlock *Peel = BasicBlock::Create(C, "peel", F);
  BasicBlock *Loop = BasicBlock::Create(C, "loop", F);
  BasicBlock *Ret = BasicBlock::Create(C, "ret", F);

  uint64_t CapBytes = DL.getTypeAllocSize(PTy);
  if (CapBytes == 0)
    CapBytes = 16;

  IRBuilder<> B(Entry);
  Function *Side = Intrinsic::getOrInsertDeclaration(&M, Intrinsic::sideeffect);
  B.CreateCall(Side);
  Value *IsZero = B.CreateICmpEQ(Len, ConstantInt::get(I64, 0), "len_is_zero");
  B.CreateCondBr(IsZero, Ret, Setup);

  B.SetInsertPoint(Setup);
  Value *Addr = B.CreatePtrToInt(Ptr, I64, "addr");
  Value *CapImm = ConstantInt::get(I64, CapBytes);
  Value *TwoCap = ConstantInt::get(I64, CapBytes * 2);
  Value *Mask = ConstantInt::get(I64, ~(CapBytes - 1));
  Value *Sum = B.CreateAdd(Addr, ConstantInt::get(I64, CapBytes - 1), "sum");
  Value *Aligned = B.CreateAnd(Sum, Mask, "aligned");
  Value *EndAddr = B.CreateAdd(Addr, Len, "endaddr");
  Value *EndAl = B.CreateAnd(EndAddr, Mask, "endal");
  Value *Empty = B.CreateICmpUGE(Aligned, EndAl, "empty");
  Value *Off = B.CreateSub(Aligned, Addr, "off");
  Value *Cur0 = B.CreateInBoundsGEP(I8, Ptr, Off, "cur0");
  Value *EndOff = B.CreateSub(EndAl, Addr, "endoff");
  Value *EndPtr = B.CreateInBoundsGEP(I8, Ptr, EndOff, "endptr");
  Value *NBytes = B.CreateSub(EndAl, Aligned, "nbytes");
  Value *Odd = B.CreateICmpNE(B.CreateAnd(NBytes, CapImm),
                              ConstantInt::get(I64, 0), "odd");
  B.CreateCondBr(Empty, Ret, Dispatch);

  B.SetInsertPoint(Dispatch);
  B.CreateCondBr(Odd, Peel, Loop);

  B.SetInsertPoint(Peel);
  B.CreateAlignedStore(ConstantPointerNull::get(PTy), Cur0, Align(CapBytes),
                       /*IsVolatile=*/false);
  Value *Cur1 = B.CreateInBoundsGEP(I8, Cur0, CapImm, "cur1");
  Value *PeelDone = B.CreateICmpEQ(Cur1, EndPtr, "peel_done");
  B.CreateCondBr(PeelDone, Ret, Loop);

  B.SetInsertPoint(Loop);
  PHINode *Cur = B.CreatePHI(PTy, 3, "cur");
  Cur->addIncoming(Cur0, Dispatch);
  Cur->addIncoming(Cur1, Peel);
  B.CreateAlignedStore(ConstantPointerNull::get(PTy), Cur, Align(CapBytes),
                       /*IsVolatile=*/false);
  Value *CurLo = B.CreateInBoundsGEP(I8, Cur, CapImm, "cur_lo");
  B.CreateAlignedStore(ConstantPointerNull::get(PTy), CurLo, Align(CapBytes),
                       /*IsVolatile=*/false);
  Value *Next = B.CreateInBoundsGEP(I8, Cur, TwoCap, "next");
  Cur->addIncoming(Next, Loop);
  Value *Done = B.CreateICmpEQ(Next, EndPtr, "done");
  B.CreateCondBr(Done, Ret, Loop);

  B.SetInsertPoint(Ret);
  B.CreateRetVoid();
  return F;
}

// Emit N unrolled non-volatile null stores at ptr+i*CapBytes, then
// llvm.sideeffect so DSE cannot delete them in front of allockind free.
static void emitUnrolledWipe(IRBuilder<> &B, Module &M, Value *Ptr,
                             unsigned AS, uint64_t CapBytes, uint64_t Words) {
  Type *I8 = Type::getInt8Ty(M.getContext());
  PointerType *PTy = PointerType::get(M.getContext(), AS);
  Value *P = Ptr;
  if (P->getType() != PTy)
    P = B.CreatePointerCast(P, PTy);
  for (uint64_t I = 0; I < Words; ++I) {
    Value *Slot = P;
    if (I != 0)
      Slot = B.CreateInBoundsGEP(I8, P, B.getInt64(I * CapBytes),
                                 "wipe_slot");
    B.CreateAlignedStore(ConstantPointerNull::get(PTy), Slot, Align(CapBytes),
                         /*IsVolatile=*/false);
  }
  Function *Side = Intrinsic::getOrInsertDeclaration(&M, Intrinsic::sideeffect);
  B.CreateCall(Side);
}

// Collect and erase mem.wipe_cap_words facts without lowering them to
// stores. Used when the LLVM wipe half is off (the dedicated flag, or
// -cheri-invalidate=none). The rustc typic path is a separate rustc
// flag; leaving the fact in the IR is not a substitute for turning
// that path off, and would let a later viewer treat the fact as live.
static void collectWipeCapWordsFacts(Module &M, SmallVectorImpl<CallBase *> &Facts) {
  for (Function &Fn : M) {
    if (Fn.isDeclaration() || Fn.getName() == "__cheri_wipe_cap_words")
      continue;
    for (Instruction &I : instructions(Fn)) {
      if (memannot::isMemWipeCapWordsFact(&I))
        Facts.push_back(cast<CallBase>(&I));
    }
  }
}

static void dropWipeCapWordsFacts(Module &M) {
  SmallVector<CallBase *, 16> Facts;
  collectWipeCapWordsFacts(M, Facts);
  WipeCapWordsFacts += Facts.size();
  for (CallBase *CB : Facts)
    CB->eraseFromParent();
}

static void lowerWipeCapWords(Module &M) {
  SmallVector<CallBase *, 16> Facts;
  collectWipeCapWordsFacts(M, Facts);
  if (!InvWipeCapWords) {
    // M7.2c fix 1: keep the facts through Inv so a loan_into scan can be
    // anchored at the wipe; runCheriInvalidate erases them afterwards.
    if (InvLoanIntoWipeFree)
      return;
    WipeCapWordsFacts += Facts.size();
    for (CallBase *CB : Facts)
      CB->eraseFromParent();
    return;
  }
  const DataLayout &DL = M.getDataLayout();
  Function *Helper = nullptr;
  for (CallBase *CB : Facts) {
    ++WipeCapWordsFacts;
    auto OB = CB->getOperandBundle(memannot::TagWipeCapWords);
    if (!OB || OB->Inputs.size() < 2) {
      ++WipeCapWordsSkipped;
      continue;
    }
    Value *Ptr = OB->Inputs[0];
    Value *Len = OB->Inputs[1];
    if (!Ptr->getType()->isPointerTy() || isa<UndefValue>(Ptr) ||
        isa<PoisonValue>(Ptr)) {
      ++WipeCapWordsSkipped;
      continue;
    }
    unsigned AS = Ptr->getType()->getPointerAddressSpace();
    uint64_t CapBytes = DL.getTypeAllocSize(Ptr->getType());
    if (CapBytes == 0)
      CapBytes = 16;

    IRBuilder<> B(CB->getParent(), std::next(CB->getIterator()));

    // Constant zero: no-op, and must not touch ptr.
    if (auto *CLen = dyn_cast<ConstantInt>(Len)) {
      uint64_t Bytes = CLen->getZExtValue();
      if (Bytes == 0) {
        ++WipeCapWordsInlined;
        continue;
      }
      if (InvWipeCapWordsUnroll > 0 && Bytes % CapBytes == 0) {
        uint64_t Words = Bytes / CapBytes;
        if (Words <= InvWipeCapWordsUnroll) {
          emitUnrolledWipe(B, M, Ptr, AS, CapBytes, Words);
          ++WipeCapWordsInlined;
          continue;
        }
      }
    }

    if (!Helper)
      Helper = getOrCreateWipeCapWordsFn(M, AS);
    Value *P = Ptr;
    Type *WantP = Helper->getArg(0)->getType();
    if (P->getType() != WantP)
      P = B.CreatePointerCast(P, WantP);
    Value *N = Len;
    Type *WantN = Helper->getArg(1)->getType();
    if (N->getType() != WantN)
      N = B.CreateIntCast(N, WantN, /*isSigned=*/false);
    B.CreateCall(Helper, {P, N});
    ++WipeCapWordsCalls;
  }
}

// [LLM-generated] M7.2n: lower (On) or drop every mem.escape_unknown fact.
// Runs after the invalidation planning, so the inserted calls do not change
// any clear decision. Returns {notes, global notes, dropped}.
// [LLM-generated] M7.2o: Slots lowers the two-operand form to
// cheri_note_escape_slot(cap, slot) (SlotNotes counts them).
static std::array<unsigned, 3> lowerEscapeUnknown(Module &M, bool On,
                                                  bool Slots,
                                                  unsigned &SlotNotes) {
  SmallVector<CallBase *, 16> Facts;
  for (Function &Fn : M) {
    if (Fn.isDeclaration())
      continue;
    for (Instruction &I : instructions(Fn))
      if (memannot::isMemEscapeUnknownFact(&I))
        Facts.push_back(cast<CallBase>(&I));
  }
  std::array<unsigned, 3> N = {0, 0, 0};
  if (Facts.empty())
    return N;
  // The runtime's own module (it defines cheri_note_escape) is never noted:
  // its indirect calls hand it the arena and list heads, not escaping caps.
  if (Function *RT = M.getFunction("cheri_note_escape"); RT && !RT->isDeclaration())
    On = false;
  // [LLM-generated] M7.2o: likewise for the slot note.
  if (Function *RT = M.getFunction("cheri_note_escape_slot");
      RT && !RT->isDeclaration())
    On = Slots = false;
  LLVMContext &C = M.getContext();
  Type *Void = Type::getVoidTy(C);
  for (CallBase *CB : Facts) {
    // [LLM-generated] M7.2o: the (cap, slot) form. A lost slot keeps the block
    // note on cap (below); a lost cap keeps the global note.
    Value *SCap = nullptr, *SSlot = nullptr;
    if (auto OB = CB->getOperandBundle(memannot::TagEscapeUnknown))
      if (OB->Inputs.size() == 2) {
        SCap = OB->Inputs[0];
        SSlot = OB->Inputs[1];
      }
    if (auto OB = CB->getOperandBundle(memannot::TagEscapeUnknownLost))
      if (OB->Inputs.size() == 2 && !isa<UndefValue>(OB->Inputs[0]))
        SCap = OB->Inputs[0];
    bool CapOk = SCap && SCap->getType()->isPointerTy() && !isa<UndefValue>(SCap);
    if (Slots && CapOk && SSlot && SSlot->getType()->isPointerTy() &&
        !isa<UndefValue>(SSlot)) {
      IRBuilder<> B(CB);
      FunctionCallee F = M.getOrInsertFunction(
          "cheri_note_escape_slot", Void, SCap->getType(), SSlot->getType());
      B.CreateCall(F, {SCap, SSlot});
      ++SlotNotes;
      CB->eraseFromParent();
      continue;
    }
    if (!On) {
      ++N[2];
      CB->eraseFromParent();
      continue;
    }
    Value *Cap = nullptr;
    if (auto OB = CB->getOperandBundle(memannot::TagEscapeUnknown))
      if (OB->Inputs.size() == 1)
        Cap = OB->Inputs[0];
    if (CapOk)
      Cap = SCap;
    IRBuilder<> B(CB);
    if (!Cap || !Cap->getType()->isPointerTy() || isa<UndefValue>(Cap)) {
      FunctionCallee F =
          M.getOrInsertFunction("cheri_note_escape_anywhere", Void);
      B.CreateCall(F);
      ++N[1];
    } else {
      FunctionCallee F =
          M.getOrInsertFunction("cheri_note_escape", Void, Cap->getType());
      B.CreateCall(F, {Cap});
      ++N[0];
    }
    CB->eraseFromParent();
  }
  return N;
}


// [LLM-generated] C "escape" contract facts as no-reuse notes. A parameter
// whose contract record says "escape" (proved or assumed) may be kept by the
// callee past the call, so each capability argument passed for it gets the
// cheri_note_escape(cap) note rustc's mem.escape_unknown facts lower to, at
// the call (the escape site the caller sees). A callee parameter without an
// escape fact gets no note. Runs with the mem.escape_unknown lowering, only
// under -cheri-invalidate-noreuse. Returns the number of notes.
static unsigned lowerContractEscapeNotes(Module &M) {
  if (!AbiTemporalLowering)
    return 0;
  if (Function *RT = M.getFunction("cheri_note_escape");
      RT && !RT->isDeclaration())
    return 0;
  AbiContractFacts Contracts = readAbiContractFacts(M);
  if (Contracts.Escape.empty())
    return 0;
  unsigned N = 0;
  SmallVector<std::pair<CallBase *, unsigned>, 16> Work;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm() || CB->isMustTailCall())
        continue;
      Function *Callee = CB->getCalledFunction();
      if (!Callee || Callee->isIntrinsic())
        continue;
      for (unsigned i = 0,
                    e = std::min<unsigned>(CB->arg_size(), Callee->arg_size());
           i != e; ++i) {
        if (!Contracts.Escape.count({Callee->getName().str(), i}))
          continue;
        Value *Arg = CB->getArgOperand(i);
        if (!Arg->getType()->isPointerTy() || isa<ConstantPointerNull>(Arg) ||
            isa<UndefValue>(Arg))
          continue;
        Work.push_back({CB, i});
      }
    }
  }
  Type *Void = Type::getVoidTy(M.getContext());
  for (auto &[CB, i] : Work) {
    Value *Arg = CB->getArgOperand(i);
    IRBuilder<> B(CB);
    FunctionCallee Note =
        M.getOrInsertFunction("cheri_note_escape", Void, Arg->getType());
    B.CreateCall(Note, {Arg});
    ++N;
  }
  return N;
}

// [LLM-generated] M7.2o: each store_into / store_into_slot fact not marked
// "mem.store_into.planned" by the planning becomes
// cheri_note_escape_slot(cap, slot) at the fact (slot = dest, or
// GEP(i8, base, off)). Not for a slot in a frame alloca of this function, a
// lost or non-pointer operand, or the runtime's own module. Runs after the
// planning, so the calls change no clear decision. Returns {notes, frame,
// planned, lost}.
static std::array<unsigned, 4> lowerUnplannedStoreInto(Module &M) {
  std::array<unsigned, 4> N = {0, 0, 0, 0};
  if (Function *RT = M.getFunction("cheri_note_escape_slot");
      RT && !RT->isDeclaration())
    return N;
  SmallVector<CallBase *, 16> Facts;
  for (Function &Fn : M) {
    if (Fn.isDeclaration())
      continue;
    for (Instruction &I : instructions(Fn))
      if (memannot::isMemStoreIntoFact(&I) || memannot::isMemStoreIntoSlotFact(&I))
        Facts.push_back(cast<CallBase>(&I));
  }
  LLVMContext &C = M.getContext();
  Type *Void = Type::getVoidTy(C);
  Type *I8 = Type::getInt8Ty(C);
  for (CallBase *CB : Facts) {
    if (CB->getMetadata("mem.store_into.planned")) {
      ++N[2];
      continue;
    }
    Value *Cap = nullptr, *Dest = nullptr, *Base = nullptr, *Off = nullptr;
    if (auto OB = CB->getOperandBundle(memannot::TagStoreIntoSlot)) {
      if (OB->Inputs.size() >= 3) {
        Base = OB->Inputs[0];
        Off = OB->Inputs[1];
        Cap = OB->Inputs[2];
      }
    } else if (auto OB = CB->getOperandBundle(memannot::TagStoreInto)) {
      if (OB->Inputs.size() >= 2) {
        Dest = OB->Inputs[0];
        Cap = OB->Inputs[1];
      }
    }
    Value *Root = Dest ? Dest : Base;
    if (!Cap || !Root || !Cap->getType()->isPointerTy() ||
        !Root->getType()->isPointerTy() || isa<UndefValue>(Cap) ||
        isa<UndefValue>(Root) || isa<ConstantPointerNull>(Cap) ||
        (Off && (!Off->getType()->isIntegerTy() || isa<UndefValue>(Off)))) {
      ++N[3];
      continue;
    }
    if (isa<AllocaInst>(getUnderlyingObject(Root))) {
      ++N[1];
      continue;
    }
    IRBuilder<> B(CB);
    Value *Slot = Dest ? Dest : B.CreateGEP(I8, Base, Off, "cheri.note.slot");
    FunctionCallee F = M.getOrInsertFunction("cheri_note_escape_slot", Void,
                                             Cap->getType(), Slot->getType());
    B.CreateCall(F, {Cap, Slot});
    ++N[0];
  }
  return N;
}

// [LLM-generated] M7.2o: weak no-op fallbacks for the runtime note hooks. A
// module where the pass lowered at least one call to cheri_note_escape,
// cheri_note_escape_anywhere or cheri_note_escape_slot gets a weak definition
// of that hook whose body only returns, so a program that does not link the
// cheri_revoke runtime still links (the notes then do nothing; without the
// runtime no freed block is reused, so there is nothing to protect). When the
// runtime object is linked, its strong definition wins and the stub's section
// is dropped by --gc-sections. Weak (interposable) linkage keeps every caller
// from inlining or dropping the call. Only hooks the pass itself called get a
// stub: a module that declares and calls a hook on its own, or lowered no
// note, is left as is (no new symbol), and the runtime's module (which defines
// the hooks) never gets here as a declaration.
static void emitWeakNoteStub(Module &M, StringRef Name) {
  Function *F = M.getFunction(Name);
  if (!F || !F->isDeclaration() || F->isIntrinsic())
    return;
  LLVMContext &C = M.getContext();
  F->setLinkage(GlobalValue::WeakAnyLinkage);
  F->addFnAttr(Attribute::NoUnwind);
  // Same code generation settings as the module's own functions.
  for (Function &Fn : M) {
    if (Fn.isDeclaration() || &Fn == F)
      continue;
    for (StringRef A : {"target-cpu", "target-features", "frame-pointer"})
      if (Fn.hasFnAttribute(A) && !F->hasFnAttribute(A))
        F->addFnAttr(Fn.getFnAttribute(A));
    break;
  }
  BasicBlock *BB = BasicBlock::Create(C, "entry", F);
  ReturnInst::Create(C, BB);
}

bool memannot::runCheriInvalidate(
    Module &M, bool PolicyActive,
    const SmallPtrSetImpl<const CallBase *> *PreExistingBoundsExact) {
  // [LLM-generated] ABI v0.3 2.14, RC-63: legacy spellings read for this
  // module (deprecation counters; their own stats line only when one was read).
  unsigned Legacy0[memannot::LS_NumSpellings];
  for (unsigned L = 0; L != memannot::LS_NumSpellings; ++L)
    Legacy0[L] = memannot::legacyReads(memannot::LegacySpelling(L));
  const unsigned CrootLegacy0 = CrootLegacy;
  // [LLM-generated] ABI u0.2 5.1/5.5: library free facts (assumed, spec) and
  // the allocator family check, before anything here reads "mem.free".
  if (memannot::freeFactsEnabled())
    memannot::addLibraryFreeFacts(M);
  if (unsigned FM = memannot::allocFamilyCheckMode())
    memannot::checkAllocFamilies(M, /*Warn=*/true, /*Trap=*/FM >= 2);
  // [LLM-generated] M7.1c. An out-of-line "mem.free" call is the end of that
  // free: zero after it returns. A helper that only inherited the bundle
  // (a wipe inside an inlined allocator) carries "cheri-free-inner" and is
  // not that point; the inliner plants llvm.riscv.cheri.free.zero at the
  // inlined returns instead. The attribute survives strip and is visible to
  // LowerCall. !pcsections on the call is not: SelectionDAG asserts when the
  // call has no SDNode.
  //
  // A tail call never returns, so the zero after it would be dead. Clearing
  // the tail marker makes this call return into the existing zero. musttail
  // is left alone: lowering rejects a musttail that is not a tail call, and
  // nothing may be placed after it, so it gets no zero either. Off skips
  // this whole loop, so the call stays a tail call and gains no attribute.
  if (memannot::cheriFreeZeroRegsEnabled()) {
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || CB->isInlineAsm() || !CB->getOperandBundle(memannot::TagFree))
          continue;
        if (CB->hasFnAttr("cheri-free-inner"))
          continue;
        if (const Function *Callee = CB->getCalledFunction())
          if (Callee->isIntrinsic())
            continue;
        if (auto *CI = dyn_cast<CallInst>(CB)) {
          if (CI->isMustTailCall())
            continue;
          if (CI->isTailCall())
            CI->setTailCallKind(CallInst::TCK_None);
        }
        CB->addFnAttr(Attribute::get(CB->getContext(), "cheri-free-regs"));
      }
    }
  }
  // [LLM-generated] calls to proved freeing consumers (C k=consume) become
  // mem.free events before free-regs marking and invalidation planning.
  if (StringRef(InvalidateOpt) != "none")
    addConsumeFreeFacts(M);
  StringRef Mode = InvalidateOpt;
  std::pair<unsigned, unsigned> MarkCounts = {0, 0};
  unsigned AtCallFacts = 0, AtCallDropped = 0, AtCallDeduped = 0;
  if (Mode == "none") {
    // None disables every LLVM invalidation half, including wipe:
    // drop the fact, do not lower it to stores. rustc typic/grow
    // still needs -Zcheri-wipe-cap-words=no in the ablation harness.
    dropWipeCapWordsFacts(M);
  } else {
    insertFfiNarrow(M);
    // [LLM-generated] C/hybrid temporal signature facts, same Global drop.
    lowerAbiTemporal(M);
    lowerWipeCapWords(M);
    if (!InvStoresIntoMarksAtCall)
      AtCallDropped = dropAtCallFacts(M);
    else
      AtCallFacts = countAtCallFacts(M);
    if (InvStoresIntoMarks && InvStoreInto)
      MarkCounts = lowerStoresIntoMarks(M, AtCallDeduped);
  }
  bool All = Mode == "all";
  // [LLM-generated] R10 (D73 default): "slite" = scope without own nulls.
  bool SLite = Mode.contains("slite");
  bool Scope = All || Mode.contains("scope") || SLite;
  InvOwnNullEff = InvOwnNull && !(SLite && !Mode.contains("scope") && !All);
  bool Free = All || Mode.contains("free");
  bool Loan = All || Mode.contains("loan");
  bool FLogOn = Mode.contains("flog");
  // CR-1: walk a non-empty typic C-root table at mem.free. -cheri-invalidate=none
  // already skipped this path; InvCroot=false plants nothing even if a table is
  // present. Official KPI crates have no table, so this is a no-op there.
  if (Mode != "none" && Free)
    insertCrootWalk(M);
  if (Scope || Free || Loan || FLogOn || !InvStatsOut.empty()) {
    Inv I(M, Scope, Free, Loan);
    I.FLog = FLogOn;
    I.AFLog = Mode.contains("aflog");
    I.run();
  }
  // [LLM-generated] M7.2g: a separate line, only when a mark fired, so stats
  // files of builds without marks stay unchanged.
  if (MarkCounts.second)
    memannot::appendInvalidateStatsLine(
        ("cheri-stores-into-marks: " + M.getModuleIdentifier() +
         " calls=" + Twine(MarkCounts.first) +
         " facts=" + Twine(MarkCounts.second))
            .str());
  // [LLM-generated] M7.2j: likewise only when the module had at-call facts.
  if (AtCallFacts || AtCallDropped)
    memannot::appendInvalidateStatsLine(
        ("cheri-stores-into-marks-at-call: " + M.getModuleIdentifier() +
         " facts=" + Twine(AtCallFacts) + " dropped=" + Twine(AtCallDropped) +
         " deduped=" + Twine(AtCallDeduped))
            .str());
  // M7.2c fix 1: wipe lowering off kept the facts for Inv; drop them now,
  // exactly as lowerWipeCapWords would have.
  if (Mode != "none" && !InvWipeCapWords && InvLoanIntoWipeFree)
    dropWipeCapWordsFacts(M);
  // [LLM-generated] M7.2n: after planning, before the strip. -cheri-invalidate=none
  // drops the facts like every other LLVM half. Stats line only when a fact existed.
  bool Slots = InvNoReuseSlots && Mode != "none";
  unsigned EscSlotNotes = 0;
  std::array<unsigned, 3> NR =
      lowerEscapeUnknown(M, InvNoReuse && Mode != "none", Slots, EscSlotNotes);
  // [LLM-generated] C escape contract facts, same note and counter.
  unsigned ContractEscNotes = 0;
  if (InvNoReuse && Mode != "none")
    ContractEscNotes = lowerContractEscapeNotes(M);
  NR[0] += ContractEscNotes;
  if (NR[0] || NR[1] || NR[2])
    memannot::appendInvalidateStatsLine(
        ("cheri-noreuse: " + M.getModuleIdentifier() + " notes=" + Twine(NR[0]) +
         " global=" + Twine(NR[1]) + " dropped=" + Twine(NR[2]))
            .str());
  // [LLM-generated] M7.2o: store facts are only planned when Inv ran its
  // store_into planning (loan or free); otherwise nothing is noted. Its own
  // stats line, only when something was counted.
  std::array<unsigned, 4> SN = {0, 0, 0, 0};
  if (Slots && InvStoreInto && (Loan || Free))
    SN = lowerUnplannedStoreInto(M);
  // [LLM-generated] M7.2o: weak no-op fallbacks, only for hooks lowered here.
  if (NR[0])
    emitWeakNoteStub(M, "cheri_note_escape");
  if (NR[1])
    emitWeakNoteStub(M, "cheri_note_escape_anywhere");
  if (EscSlotNotes || SN[0])
    emitWeakNoteStub(M, "cheri_note_escape_slot");
  if (EscSlotNotes || SN[0] || SN[1] || SN[3])
    memannot::appendInvalidateStatsLine(
        ("cheri-noreuse-slots: " + M.getModuleIdentifier() +
         " escape_slot_notes=" + Twine(EscSlotNotes) +
         " store_notes=" + Twine(SN[0]) + " store_frame=" + Twine(SN[1]) +
         " store_planned=" + Twine(SN[2]) + " store_lost=" + Twine(SN[3]))
            .str());
  // After invalidation, before stripAnnotations drops mem.free bundles and
  // mem.move facts. The attribute is copied when a bundled call is rebuilt.
  if (cheriDeadCapMode() == CheriDeadCapMode::MayFree)
    tagMayFreeCalls(M);
  // [LLM-generated] C/hybrid initialization facts: zero unproved
  // uninitialized bytes of mem.inits out-parameters and of inputs of read
  // requirements. Independent of the invalidation mode.
  lowerAbiInit(M);
  {
    AllocSiteStats SiteSt;
    lowerAllocSiteInit(M, SiteSt, PolicyActive, PreExistingBoundsExact);
    if (AbiInitAllocStats)
      errs() << "cheri-abi-init-site: " << M.getModuleIdentifier()
             << " stack_seen=" << SiteSt.StackSeen
             << " stack_zeroed=" << SiteSt.StackZeroed
             << " stack_zeroed_partial=" << SiteSt.StackZeroedPartial
             << " stack_proved_skip=" << SiteSt.StackProvedSkip
             << " stack_no_sink=" << SiteSt.StackNoSink
             << " heap_seen=" << SiteSt.HeapSeen
             << " heap_zeroed=" << SiteSt.HeapZeroed
             << " heap_proved_skip=" << SiteSt.HeapProvedSkip
             << " heap_no_sink=" << SiteSt.HeapNoSink
             << " heap_grown=" << SiteSt.HeapGrown
             << " heap_grown_zeroed=" << SiteSt.HeapGrownZeroed << "\n";
  }
  if (!InvStatsOut.empty()) {
    // RC-63: the signature facts no pass reads yet are read here, so that
    // their old spellings are counted too (census only).
    for (Function &F : M) {
      AttributeList AL = F.getAttributes();
      auto ReadSet = [](AttributeSet A) {
        (void)memannot::getSpan(A);
        (void)memannot::getOwn(A);
      };
      ReadSet(AL.getRetAttrs());
      for (unsigned I = 0, E = F.arg_size(); I != E; ++I)
        ReadSet(AL.getParamAttrs(I));
      for (Instruction &I : instructions(F))
        if (auto *CB = dyn_cast<CallBase>(&I)) {
          AttributeList CAL = CB->getAttributes();
          ReadSet(CAL.getRetAttrs());
          for (unsigned A = 0, E = CB->arg_size(); A != E; ++A)
            ReadSet(CAL.getParamAttrs(A));
        }
    }
    auto D = [&](memannot::LegacySpelling L) {
      return memannot::legacyReads(L) - Legacy0[L];
    };
    unsigned CT = CrootLegacy - CrootLegacy0;
    bool Any = CT != 0;
    for (unsigned L = 0; L != memannot::LS_NumSpellings; ++L)
      Any |= D(memannot::LegacySpelling(L)) != 0;
    if (Any)
      memannot::appendInvalidateStatsLine(
          ("cheri-memsafety-legacy: " + M.getModuleIdentifier() +
           " box_family=" + Twine(D(memannot::LS_BoxFamily)) +
           " dealloc_names=" + Twine(D(memannot::LS_DeallocName)) +
           " croot_table=" + Twine(CT) +
           " range=" + Twine(D(memannot::LS_Range)) +
           " cstr=" + Twine(D(memannot::LS_CStr)) +
           " claim_attr=" + Twine(D(memannot::LS_ClaimAttr)) +
           " untrusted=" + Twine(D(memannot::LS_Untrusted)) +
           " contract_annot=" + Twine(D(memannot::LS_ContractAnnot)) +
           " ffi_borrow=" + Twine(D(memannot::LS_FfiBorrow)) +
           " ffi_retain=" + Twine(D(memannot::LS_FfiRetain)) +
           " alloc_family_param=" + Twine(D(memannot::LS_AllocFamilyParam)))
              .str());
  }
  return Scope || Free || Loan || FLogOn;
}

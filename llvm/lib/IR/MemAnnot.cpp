//===- MemAnnot.cpp - Memory-safety annotation vocabulary (M5r) -----------===//
// [LLM-generated]
#include "llvm/IR/MemAnnot.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"
#include <atomic>

using namespace llvm;

bool memannot::isMemFact(const Instruction *I) {
  if (auto *II = dyn_cast<IntrinsicInst>(I))
    return II->getIntrinsicID() == Intrinsic::mem_fact;
  return false;
}

bool memannot::isMemMoveFact(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  return CB && isMemFact(CB) && CB->getOperandBundle(TagMove);
}

bool memannot::isMemLoanIntoFact(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  return CB && isMemFact(CB) && CB->getOperandBundle(TagLoanInto);
}

bool memannot::isMemLoanIntoValFact(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  return CB && isMemFact(CB) && CB->getOperandBundle(TagLoanIntoVal);
}

bool memannot::isMemStoreIntoFact(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  return CB && isMemFact(CB) && CB->getOperandBundle(TagStoreInto);
}

bool memannot::isMemStoreIntoSlotFact(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  return CB && isMemFact(CB) && CB->getOperandBundle(TagStoreIntoSlot);
}

bool memannot::isMemWipeCapWordsFact(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  return CB && isMemFact(CB) && CB->getOperandBundle(TagWipeCapWords);
}

bool memannot::isMemEscapeUnknownFact(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  return CB && isMemFact(CB) &&
         (CB->getOperandBundle(TagEscapeUnknown) ||
          CB->getOperandBundle(TagEscapeUnknownLost));
}

const Value *memannot::slotClobber(const Instruction *I) {
  auto *CB = dyn_cast<CallBase>(I);
  if (!CB || !isMemFact(CB))
    return nullptr;
  auto SlotOf = [&](StringRef Tag) -> const Value * {
    auto OB = CB->getOperandBundle(Tag);
    if (OB && !OB->Inputs.empty() && OB->Inputs[0]->getType()->isPointerTy())
      return OB->Inputs[0];
    return nullptr;
  };
  if (const Value *S = SlotOf(TagMove))
    return S;
  return SlotOf(TagLoanInto);
}

void memannot::appendLoanIntoRefs(const CallBase &CB,
                                  SmallVectorImpl<LoanRef> &Out) {
  auto Add = [&](StringRef Tag) {
    auto OB = CB.getOperandBundle(Tag);
    if (!OB || OB->Inputs.size() < 3)
      return;
    auto *C = dyn_cast<ConstantInt>(OB->Inputs[2]);
    if (!C || C->getBitWidth() != 64)
      return;
    uint64_t Id = C->getZExtValue();
    Out.push_back(LoanRef{Id & LoanKeyMask, Id, 0});
  };
  // A fact carries one bundle, so at most one of these adds an id.
  Add(TagLoanInto);
  Add(TagLoanIntoVal);
}

bool memannot::hasMemCheck(const CallBase &CB) {
  return CB.getOperandBundle(TagCheck).has_value();
}

bool memannot::onlyMemBundles(const CallBase &CB) {
  for (unsigned I = 0, E = CB.getNumOperandBundles(); I != E; ++I)
    if (!isMemTag(CB.getOperandBundleAt(I).getTagName()))
      return false;
  return true;
}

bool memannot::isMemClaim(const Value *V) {
  if (auto *II = dyn_cast<IntrinsicInst>(V))
    return II->getIntrinsicID() == Intrinsic::mem_claim;
  return false;
}

// [LLM-generated] ABI v0.3 2.14, RC-63: legacy-spelling counters
// (deprecation). They count reads, not sites, and are atomic because rustc
// runs codegen units on several threads.
#define DEBUG_TYPE "mem-annot"
STATISTIC(NumLegacySpellingReads,
          "Old memory-safety fact spellings read (one-release compatibility)");

static cl::opt<bool> WarnLegacy(
    "mem-annot-warn-legacy", cl::init(false), cl::Hidden,
    cl::desc("RC-63: print one warning per old memory-safety fact spelling "
             "(mem.range, mem.cstr, mem.claim, mem.untrusted, mem.contract.*, "
             "mem.ffi_borrow, mem.ffi_retain, mem.box_family, parameter "
             "alloc-family, legacy dealloc names) the first time it is read"));

static std::atomic<unsigned> LegacyHits[memannot::LS_NumSpellings];
static std::atomic<bool> LegacyWarned[memannot::LS_NumSpellings];

StringRef memannot::legacySpellingName(LegacySpelling L) {
  switch (L) {
  case LS_BoxFamily: return "mem.box_family";
  case LS_DeallocName: return "dealloc names";
  case LS_Range: return "mem.range";
  case LS_CStr: return "mem.cstr";
  case LS_ClaimAttr: return "mem.claim attribute";
  case LS_Untrusted: return "mem.untrusted";
  case LS_ContractAnnot: return "mem.contract.<kind> annotation";
  case LS_FfiBorrow: return "mem.ffi_borrow";
  case LS_FfiRetain: return "mem.ffi_retain";
  case LS_AllocFamilyParam: return "alloc-family on a parameter or return";
  case LS_NumSpellings: break;
  }
  llvm_unreachable("legacy spelling");
}

static StringRef legacyReplacement(memannot::LegacySpelling L) {
  using namespace memannot;
  switch (L) {
  case LS_BoxFamily:
  case LS_AllocFamilyParam: return "\"mem.own\"=\"k=consume,fam=...\"";
  case LS_DeallocName: return "allockind(\"free\")";
  case LS_Range:
  case LS_CStr:
  case LS_ClaimAttr:
  case LS_Untrusted: return "\"mem.span\"";
  case LS_ContractAnnot:
    return "annotate(\"mem.span.<kind>\" / \"mem.own.<kind>\")";
  case LS_FfiBorrow:
  case LS_FfiRetain: return "\"mem.own\"";
  case LS_NumSpellings: break;
  }
  llvm_unreachable("legacy spelling");
}

unsigned memannot::legacyReads(LegacySpelling L) {
  return LegacyHits[L].load(std::memory_order_relaxed);
}

void memannot::noteLegacyRead(LegacySpelling L) {
  LegacyHits[L].fetch_add(1, std::memory_order_relaxed);
  ++NumLegacySpellingReads;
  if (WarnLegacy && !LegacyWarned[L].exchange(true))
    errs() << "warning: old memory-safety fact spelling read: "
           << legacySpellingName(L) << " (accepted for one release; use "
           << legacyReplacement(L) << ")\n";
}

unsigned memannot::legacyBoxFamilyReads() { return legacyReads(LS_BoxFamily); }
unsigned memannot::legacyDeallocNameReads() {
  return legacyReads(LS_DeallocName);
}

StringRef memannot::factOriginName(FactOrigin O) {
  switch (O) {
  case FO_None: return "";
  case FO_Infer: return "infer";
  case FO_Alloc: return "alloc";
  case FO_Spec: return "spec";
  case FO_Type: return "type";
  case FO_Src: return "src";
  case FO_Caller: return "caller";
  case FO_Sum: return "sum";
  }
  return "";
}

std::optional<memannot::FactOrigin> memannot::parseFactOrigin(StringRef S) {
  if (S == "infer") return FO_Infer;
  if (S == "alloc") return FO_Alloc;
  if (S == "spec") return FO_Spec;
  if (S == "type") return FO_Type;
  if (S == "src") return FO_Src;
  if (S == "caller") return FO_Caller;
  if (S == "sum") return FO_Sum; // RC-84: imported contract record fact
  return std::nullopt;
}

// One "key=value" or bare-flag item of a span / own value.
static bool parseStatusOrigin(StringRef K, StringRef V, bool &HasSt,
                              memannot::FactStatus &St,
                              memannot::FactOrigin &Org) {
  using namespace memannot;
  if (K == "st") {
    if (V == "proved")
      St = FS_Proved;
    else if (V == "assumed")
      St = FS_Assumed;
    else
      return false;
    HasSt = true;
    return true;
  }
  if (K == "org") {
    std::optional<FactOrigin> O = parseFactOrigin(V);
    if (!O)
      return false;
    Org = *O;
    return true;
  }
  return false;
}

// [LLM-generated] RC-82 (unified u0.2 6.3): init byte ranges.
// One end: a decimal constant, or "a<ARG>*<ESZ>".
static bool parseInitBound(StringRef V, memannot::InitBound &B) {
  B = memannot::InitBound();
  if (V.consume_front("a")) {
    auto [Arg, Esz] = V.split('*');
    if (Arg.empty() || Esz.empty() || Arg.getAsInteger(10, B.Value) ||
        Esz.getAsInteger(10, B.ElemSize) || B.ElemSize == 0)
      return false;
    B.Symbolic = true;
    return true;
  }
  return !V.empty() && !V.getAsInteger(10, B.Value);
}

// "<lo>:<hi>[+<lo>:<hi>...]" (also the value of a span's "init=", where
// "all" is handled by the caller). Constant ranges must be non-empty
// (lo < hi) and listed in increasing order without overlap
// (adjacent ranges such as 0:8+8:16 are accepted); symbolic ends are not
// compared.
static bool parseInitRanges(StringRef V,
                           std::vector<memannot::InitRange> &Out) {
  if (V.empty())
    return false;
  SmallVector<StringRef, 4> Rs;
  V.split(Rs, '+', -1, /*KeepEmpty=*/true);
  for (StringRef R : Rs) {
    auto [L, H] = R.split(':');
    memannot::InitRange IR;
    if (H.empty() || !parseInitBound(L, IR.Lo) || !parseInitBound(H, IR.Hi))
      return false;
    if (!IR.Lo.Symbolic && !IR.Hi.Symbolic && IR.Lo.Value >= IR.Hi.Value)
      return false;
    if (!Out.empty() && !Out.back().Hi.Symbolic && !IR.Lo.Symbolic &&
        IR.Lo.Value < Out.back().Hi.Value)
      return false;
    Out.push_back(IR);
  }
  return true;
}

static void printInitBound(std::string &R, const memannot::InitBound &B) {
  if (B.Symbolic)
    R += "a" + utostr(B.Value) + "*" + utostr(B.ElemSize);
  else
    R += utostr(B.Value);
}

static void printInitRanges(std::string &R,
                            ArrayRef<memannot::InitRange> Rs) {
  for (size_t I = 0; I < Rs.size(); ++I) {
    if (I)
      R += "+";
    printInitBound(R, Rs[I].Lo);
    R += ":";
    printInitBound(R, Rs[I].Hi);
  }
}

std::optional<memannot::SpanFact> memannot::parseSpan(StringRef Val) {
  SpanFact S;
  bool HasN = false, HasEsz = false, HasSt = false;
  SmallVector<StringRef, 8> Items;
  Val.split(Items, ',', -1, /*KeepEmpty=*/false);
  for (StringRef It : Items) {
    auto [K, V] = It.split('=');
    if (K == "n") {
      if (V == "z") {
        S.Extent = SpanFact::EK_CStr;
      } else {
        if (V.empty())
          return std::nullopt;
        char C = V.front();
        S.Extent = C == 'a'   ? SpanFact::EK_Arg
                   : C == 'b' ? SpanFact::EK_Bytes
                   : C == 'e' ? SpanFact::EK_End
                   : C == 'c' ? SpanFact::EK_Const
                              : SpanFact::EK_CStr;
        if (C != 'a' && C != 'b' && C != 'e' && C != 'c')
          return std::nullopt;
        if (V.drop_front().getAsInteger(10, S.N))
          return std::nullopt;
      }
      HasN = true;
    } else if (K == "esz") {
      if (V.getAsInteger(10, S.ElemSize))
        return std::nullopt;
      HasEsz = true;
    } else if (K == "acc") {
      S.Access = V == "r" ? 1 : V == "w" ? 2 : V == "rw" ? 3 : 0;
      if (!S.Access)
        return std::nullopt;
    } else if (K == "nn" && V.empty()) {
      S.NonNull = true;
    } else if (K == "ornull" && V.empty()) {
      S.OrNull = true;
    } else if (K == "al") {
      if (V.getAsInteger(10, S.Align))
        return std::nullopt;
    } else if (K == "init") {
      // [LLM-generated] RC-82 (unified u0.2 6.3): init=all or init=<ranges>
      if (S.Init != SpanFact::IK_None)
        return std::nullopt;
      if (V == "all") {
        S.Init = SpanFact::IK_All;
      } else {
        if (!parseInitRanges(V, S.InitRanges))
          return std::nullopt;
        S.Init = SpanFact::IK_Ranges;
      }
    } else if (!parseStatusOrigin(K, V, HasSt, S.Status, S.Origin)) {
      return std::nullopt;
    }
  }
  if (!HasN || !HasEsz || !HasSt)
    return std::nullopt;
  return S;
}

std::string memannot::printSpan(const SpanFact &S) {
  std::string R = "n=";
  switch (S.Extent) {
  case SpanFact::EK_Arg: R += "a" + utostr(S.N); break;
  case SpanFact::EK_Bytes: R += "b" + utostr(S.N); break;
  case SpanFact::EK_End: R += "e" + utostr(S.N); break;
  case SpanFact::EK_Const: R += "c" + utostr(S.N); break;
  case SpanFact::EK_CStr: R += "z"; break;
  }
  R += ",esz=" + utostr(S.ElemSize);
  R += S.Access == 3 ? ",acc=rw" : S.Access == 2 ? ",acc=w" : ",acc=r";
  if (S.NonNull)
    R += ",nn";
  if (S.OrNull)
    R += ",ornull";
  if (S.Align > 1)
    R += ",al=" + utostr(S.Align);
  if (S.Init == SpanFact::IK_All)
    R += ",init=all";
  else if (S.Init == SpanFact::IK_Ranges) {
    R += ",init=";
    printInitRanges(R, S.InitRanges);
  }
  R += S.Status == FS_Proved ? ",st=proved" : ",st=assumed";
  if (S.Origin != FO_None)
    R += ",org=" + factOriginName(S.Origin).str();
  return R;
}

std::optional<memannot::SpanFact> memannot::getSpan(const AttributeSet &A) {
  if (Attribute At = A.getAttribute(SpanAttr);
      At.isValid() && At.isStringAttribute())
    return parseSpan(At.getValueAsString());
  // Legacy spellings (one release): no status was written; they read as
  // assumed, which no pass decides on yet.
  if (Attribute At = A.getAttribute(LegacyRangeAttr); At.isValid()) {
    noteLegacyRead(LS_Range);
    auto [K, E] = At.getValueAsString().split(':');
    SpanFact S;
    S.Extent = SpanFact::EK_Arg;
    S.Legacy = true;
    if (K.getAsInteger(10, S.N) || E.getAsInteger(10, S.ElemSize))
      return std::nullopt;
    return S;
  }
  if (A.hasAttribute(LegacyCStrAttr)) {
    noteLegacyRead(LS_CStr);
    SpanFact S;
    S.Extent = SpanFact::EK_CStr;
    S.Legacy = true;
    return S;
  }
  if (Attribute At = A.getAttribute(LegacyClaimAttr); At.isValid()) {
    noteLegacyRead(LS_ClaimAttr);
    SpanFact S;
    S.Legacy = true;
    if (At.getValueAsString().getAsInteger(10, S.N))
      return std::nullopt;
    return S;
  }
  if (A.hasAttribute(LegacyUntrustedAttr)) {
    noteLegacyRead(LS_Untrusted);
    SpanFact S;
    S.Legacy = true;
    S.N = A.getDereferenceableBytes();
    return S;
  }
  return std::nullopt;
}

static std::optional<memannot::OwnFact::Cond> parseOwnCond(StringRef V) {
  memannot::OwnFact::Cond C;
  auto [Place, Rest] = V.split(':');
  if (Place == "ret") {
    C.W = memannot::OwnFact::Cond::W_Ret;
  } else if (Place.consume_front("ret@")) {
    C.W = memannot::OwnFact::Cond::W_RetAt;
    if (Place.getAsInteger(10, C.Off))
      return std::nullopt;
  } else if (Place.consume_front("out@")) {
    C.W = memannot::OwnFact::Cond::W_OutAt;
    if (Place.getAsInteger(10, C.Off))
      return std::nullopt;
  } else {
    return std::nullopt;
  }
  size_t Op = Rest.find_first_of("=!");
  if (Op == StringRef::npos || Op + 2 > Rest.size() || Rest[Op + 1] != '=')
    return std::nullopt;
  StringRef Ty = Rest.take_front(Op);
  C.Eq = Rest[Op] == '=';
  StringRef Num = Rest.drop_front(Op + 2);
  if (!Ty.consume_front("i") || Ty.getAsInteger(10, C.Bits) ||
      (C.Bits != 1 && C.Bits != 8 && C.Bits != 16 && C.Bits != 32 &&
       C.Bits != 64 && C.Bits != 128) ||
      Num.getAsInteger(10, C.Val))
    return std::nullopt;
  return C;
}

static std::optional<memannot::OwnFact> parseOwnEntry(StringRef Val) {
  using namespace memannot;
  OwnFact O;
  bool HasK = false, HasSt = false;
  SmallVector<StringRef, 8> Items;
  Val.split(Items, ',', -1, /*KeepEmpty=*/false);
  for (StringRef It : Items) {
    auto [K, V] = It.split('=');
    if (K == "k") {
      if (V == "borrow")
        O.K = OwnFact::K_Borrow;
      else if (V == "consume")
        O.K = OwnFact::K_Consume;
      else if (V == "retain")
        O.K = OwnFact::K_Retain;
      else if (V == "own")
        O.K = OwnFact::K_Own;
      else if (V == "borrowed")
        O.K = OwnFact::K_Borrowed;
      else
        return std::nullopt;
      HasK = true;
    } else if (K == "from") {
      unsigned N = 0;
      if (!V.consume_front("a") || V.getAsInteger(10, N))
        return std::nullopt;
      O.FromArg = N;
    } else if (K == "fam") {
      if (V.empty())
        return std::nullopt;
      O.Family = V.str();
    } else if (K == "uniq" && V.empty()) {
      O.Uniq = true;
    } else if (K == "mut" && V.empty()) {
      // [LLM-generated] RC-67 (temporal t0.3): exclusive borrow only
      O.Mut = true;
    } else if (K == "once" && V.empty()) {
      O.Once = true;
    } else if (K == "at") {
      // [LLM-generated] RC-67 (t0.4 3.4, 3.5)
      uint64_t Off = 0;
      bool Out = V.consume_front("out@");
      if (!Out && !V.consume_front("@"))
        return std::nullopt;
      if (V.getAsInteger(10, Off))
        return std::nullopt;
      O.At = Off;
      O.AtOut = Out;
    } else if (K == "inout" && V.empty()) {
      O.InOut = true;
    } else if (K == "when") {
      O.When = parseOwnCond(It.split('=').second);
      if (!O.When)
        return std::nullopt;
    } else if (!parseStatusOrigin(K, V, HasSt, O.Status, O.Origin)) {
      return std::nullopt;
    }
  }
  if (!HasK || !HasSt || (O.Mut && O.K != OwnFact::K_Borrow))
    return std::nullopt;
  // t0.4: output entries are own or borrowed; inout only on a slot; when=
  // only on an output entry
  if (O.At && O.K != OwnFact::K_Own && O.K != OwnFact::K_Borrowed)
    return std::nullopt;
  if ((O.InOut && !(O.At && O.AtOut)) || (O.When && !O.At))
    return std::nullopt;
  return O;
}

bool memannot::parseOwnEntries(StringRef Val, SmallVectorImpl<OwnFact> &Out) {
  SmallVector<StringRef, 4> Es;
  Val.split(Es, ';', -1, /*KeepEmpty=*/true);
  bool Self = false;
  for (StringRef E : Es) {
    std::optional<OwnFact> O = parseOwnEntry(E);
    if (!O || (!O->At && Self))
      return false;
    Self |= !O->At;
    Out.push_back(*O);
  }
  return true;
}

std::optional<memannot::OwnFact> memannot::parseOwn(StringRef Val) {
  if (!Val.contains(';') && !Val.contains("at="))
    return parseOwnEntry(Val);
  SmallVector<OwnFact, 4> Es;
  if (!parseOwnEntries(Val, Es))
    return std::nullopt;
  for (const OwnFact &O : Es)
    if (!O.At)
      return O;
  return std::nullopt;
}

std::string memannot::printOwnEntries(ArrayRef<OwnFact> Es) {
  std::string R;
  for (const OwnFact &O : Es) {
    if (!R.empty())
      R += ";";
    R += printOwn(O);
  }
  return R;
}

std::string memannot::printOwn(const OwnFact &O) {
  static const char *const Kinds[] = {"borrow", "consume", "retain", "own",
                                      "borrowed"};
  std::string R = std::string("k=") + Kinds[O.K];
  if (O.Mut)
    R += ",mut";
  if (O.FromArg)
    R += ",from=a" + utostr(*O.FromArg);
  if (!O.Family.empty())
    R += ",fam=" + O.Family;
  if (O.Uniq)
    R += ",uniq";
  if (O.Once)
    R += ",once";
  if (O.At)
    R += std::string(",at=") + (O.AtOut ? "out@" : "@") + utostr(*O.At);
  if (O.InOut)
    R += ",inout";
  if (O.When) {
    static const char *const W[] = {"ret", "ret@", "out@"};
    R += std::string(",when=") + W[O.When->W];
    if (O.When->W != OwnFact::Cond::W_Ret)
      R += utostr(O.When->Off);
    R += ":i" + utostr(O.When->Bits) + (O.When->Eq ? "==" : "!=") +
         itostr(O.When->Val);
  }
  R += O.Status == FS_Proved ? ",st=proved" : ",st=assumed";
  if (O.Origin != FO_None)
    R += ",org=" + factOriginName(O.Origin).str();
  return R;
}

std::optional<memannot::OwnFact> memannot::getOwn(const AttributeSet &A) {
  if (Attribute At = A.getAttribute(OwnAttr);
      At.isValid() && At.isStringAttribute())
    return parseOwn(At.getValueAsString());
  // Legacy spellings (one release). A family and an FFI decision could sit
  // on the same argument; the kind is the FFI decision (what the FFI narrow
  // reads) and the family is kept (what the may-free rule reads).
  std::optional<OwnFact> O;
  auto Fam = [&](StringRef Name, LegacySpelling L) {
    Attribute At = A.getAttribute(Name);
    if (!At.isValid())
      return;
    noteLegacyRead(L);
    if (!O)
      O.emplace();
    O->K = OwnFact::K_Consume;
    O->Family = At.getValueAsString().str();
    O->Legacy = true;
  };
  Fam(AllocFamilyAttr, LS_AllocFamilyParam);
  if (!O)
    Fam(LegacyBoxFamilyAttr, LS_BoxFamily);
  if (A.hasAttribute(LegacyFfiRetainAttr)) {
    noteLegacyRead(LS_FfiRetain);
    if (!O)
      O.emplace();
    O->K = OwnFact::K_Retain;
    O->Legacy = true;
  } else if (A.hasAttribute(LegacyFfiBorrowAttr)) {
    noteLegacyRead(LS_FfiBorrow);
    if (!O)
      O.emplace();
    O->K = OwnFact::K_Borrow;
    O->Legacy = true;
  }
  return O;
}

std::optional<memannot::InitsFact> memannot::parseInits(StringRef Val) {
  InitsFact I;
  bool HasR = false, HasSt = false, HasAt = false, HasWhen = false,
       HasOrg = false, HasVia = false;
  SmallVector<StringRef, 8> Items;
  Val.split(Items, ',', -1, /*KeepEmpty=*/true);
  for (StringRef It : Items) {
    auto [K, V] = It.split('=');
    if (It.empty() || K == It)
      return std::nullopt;
    if (K == "r") {
      if (HasR || !parseInitRanges(V, I.Ranges))
        return std::nullopt;
      HasR = true;
    } else if (K == "at") {
      uint64_t Off = 0;
      if (HasAt || !V.consume_front("out@") || V.getAsInteger(10, Off))
        return std::nullopt;
      I.AtOut = Off;
      HasAt = true;
    } else if (K == "when") {
      if (HasWhen)
        return std::nullopt;
      // V stops at the first '='; the guard itself contains "==" / "!=".
      StringRef Guard = It.split('=').second;
      SmallVector<StringRef, 2> Parts;
      Guard.split(Parts, '&', -1, /*KeepEmpty=*/true);
      if (Parts.empty() || Parts.size() > 2)
        return std::nullopt;
      for (StringRef Part : Parts) {
        if (Part.empty())
          return std::nullopt;
        StringRef ArgS = Part;
        if (ArgS.consume_front("arg") && ArgS.consume_back("!=0")) {
          unsigned ArgIdx = 0;
          if (I.WhenNonNullArg || ArgS.getAsInteger(10, ArgIdx))
            return std::nullopt;
          I.WhenNonNullArg = ArgIdx;
        } else {
          if (I.When)
            return std::nullopt;
          I.When = parseOwnCond(Part);
          if (!I.When)
            return std::nullopt;
        }
      }
      HasWhen = true;
    } else if (K == "via") {
      if (HasVia || V.empty())
        return std::nullopt;
      I.Via = V.str();
      HasVia = true;
    } else if (K == "st" || K == "org") {
      bool &Seen = K == "st" ? HasSt : HasOrg;
      if (Seen)
        return std::nullopt;
      Seen = true;
      bool Dummy = false;
      if (!parseStatusOrigin(K, V, Dummy, I.Status, I.Origin))
        return std::nullopt;
    } else {
      return std::nullopt;
    }
  }
  if (!HasR || !HasSt)
    return std::nullopt;
  return I;
}

std::string memannot::printInits(const InitsFact &I) {
  std::string R = "r=";
  printInitRanges(R, I.Ranges);
  if (I.AtOut)
    R += ",at=out@" + utostr(*I.AtOut);
  if (I.When || I.WhenNonNullArg) {
    R += ",when=";
    if (I.When) {
      static const char *const W[] = {"ret", "ret@", "out@"};
      R += W[I.When->W];
      if (I.When->W != OwnFact::Cond::W_Ret)
        R += utostr(I.When->Off);
      R += ":i" + utostr(I.When->Bits) + (I.When->Eq ? "==" : "!=") +
           itostr(I.When->Val);
    }
    if (I.WhenNonNullArg) {
      if (I.When)
        R += "&";
      R += "arg" + utostr(*I.WhenNonNullArg) + "!=0";
    }
  }
  R += I.Status == FS_Proved ? ",st=proved" : ",st=assumed";
  if (I.Origin != FO_None)
    R += ",org=" + factOriginName(I.Origin).str();
  if (!I.Via.empty())
    R += ",via=" + I.Via;
  return R;
}

std::optional<memannot::InitsFact> memannot::getInits(const AttributeSet &A) {
  if (Attribute At = A.getAttribute(InitsAttr);
      At.isValid() && At.isStringAttribute())
    return parseInits(At.getValueAsString());
  return std::nullopt;
}

bool memannot::hasOwnedFamilyParam(const AttributeList &AL, unsigned ArgNo) {
  std::optional<OwnFact> O = getOwn(AL.getParamAttrs(ArgNo));
  return O && !O->Family.empty();
}

std::optional<uint64_t> memannot::bundleFactInfo(const CallBase &CB,
                                                 StringRef Tag) {
  std::optional<OperandBundleUse> OB = CB.getOperandBundle(Tag);
  if (!OB || OB->Inputs.size() < 2)
    return std::nullopt;
  if (auto *C = dyn_cast<ConstantInt>(OB->Inputs[1]))
    if (C->getBitWidth() == 64)
      return C->getZExtValue();
  return std::nullopt;
}
#undef DEBUG_TYPE

bool memannot::isLibraryFreeName(StringRef N) {
  if (N == "free")
    return true;
  // Itanium operator delete / delete[]: _ZdlPv, _ZdaPv and their sized
  // (m/j), aligned (St11align_val_t), nothrow (RKSt9nothrow_t) and
  // __hot_cold_t variants. Every one takes the freed pointer first. The
  // placement forms (_ZdlPvS_, _ZdaPvS_) free nothing.
  if (N == "_ZdlPvS_" || N == "_ZdaPvS_")
    return false;
  return N.starts_with("_ZdlPv") || N.starts_with("_ZdaPv");
}

// [LLM-generated] Allocator families by library name (u0.2 5.2), matching
// LLVM's MemoryBuiltins (mangledNameForMallocFamily): the aligned new/delete
// forms and the array forms are separate families.
std::optional<StringRef> memannot::libraryAllocFamily(StringRef N) {
  if (N == "free" || N == "malloc" || N == "calloc" || N == "realloc" ||
      N == "reallocf" || N == "aligned_alloc" || N == "posix_memalign" ||
      N == "memalign" || N == "valloc" || N == "strdup" || N == "strndup")
    return StringRef("malloc");
  bool Aligned = N.contains("St11align_val_t");
  if (N.starts_with("_Znwm") || N.starts_with("_Znwj") ||
      (N.starts_with("_ZdlPv") && N != "_ZdlPvS_"))
    return Aligned ? StringRef("_ZnwmSt11align_val_t") : StringRef("_Znwm");
  if (N.starts_with("_Znam") || N.starts_with("_Znaj") ||
      (N.starts_with("_ZdaPv") && N != "_ZdaPvS_"))
    return Aligned ? StringRef("_ZnamSt11align_val_t") : StringRef("_Znam");
  return std::nullopt;
}

std::optional<StringRef> memannot::callAllocFamily(const CallBase &CB) {
  Attribute A = CB.getFnAttr("alloc-family");
  if (A.isValid() && A.isStringAttribute())
    return A.getValueAsString();
  if (const Function *F = CB.getCalledFunction()) {
    if (F->hasFnAttribute("alloc-family"))
      return F->getFnAttribute("alloc-family").getValueAsString();
    return libraryAllocFamily(F->getName());
  }
  return std::nullopt;
}

static cl::opt<bool> CheriFreeFacts(
    "cheri-free-facts", cl::init(false), cl::Hidden,
    cl::desc("Give every deallocation call (free, operator delete and "
             "delete[] in every form, allockind(\"free\")) without a "
             "\"mem.free\" bundle an assumed one, origin spec (ABI u0.2 5.1); "
             "the late stage then clears copies of the freed pointer"));

bool memannot::freeFactsEnabled() { return CheriFreeFacts; }

// realloc is left out on purpose: when it fails it returns null and the old
// block stays live, and correct C keeps using the old pointer on that path.
// A "mem.free" on the call would clear those copies on both paths; the late
// stage has no "freed only when the result is non-null" form. Its spec entry
// (consume + own, same family) still records the ownership.
unsigned memannot::addLibraryFreeFacts(Module &M) {
  SmallVector<CallBase *, 16> Work;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm() || CB->getOperandBundle(TagFree))
        continue;
      if (const Function *Callee = CB->getCalledFunction())
        if (Callee->isIntrinsic())
          continue;
      if (!isDeallocCall(*CB) || CB->arg_size() == 0)
        continue;
      Work.push_back(CB);
    }
  }
  unsigned N = 0;
  for (CallBase *CB : Work) {
    unsigned Idx = 0;
    for (unsigned I = 0, E = CB->arg_size(); I != E; ++I)
      if (CB->paramHasAttr(I, Attribute::AllocatedPointer)) {
        Idx = I;
        break;
      }
    Value *P = CB->getArgOperand(Idx);
    if (!P->getType()->isPointerTy() || isa<ConstantPointerNull>(P) ||
        isa<UndefValue>(P))
      continue;
    SmallVector<OperandBundleDef, 2> Defs;
    CB->getOperandBundlesAsDefs(Defs);
    Type *I64 = Type::getInt64Ty(CB->getContext());
    Value *Ops[] = {P, ConstantInt::get(I64, factInfo(FS_Assumed, FO_Spec))};
    Defs.emplace_back(std::string(TagFree), Ops);
    CallBase *NB = CallBase::Create(CB, Defs, CB->getIterator());
    NB->copyMetadata(*CB);
    NB->takeName(CB);
    CB->replaceAllUsesWith(NB);
    CB->eraseFromParent();
    ++N;
  }
  return N;
}

using namespace llvm::memannot;

static cl::opt<unsigned> CheriAllocFamilyCheck(
    "cheri-alloc-family-check", cl::init(0), cl::Hidden,
    cl::desc("Allocator family check (ABI u0.2 5.5): 0 off, 1 warn on a "
             "pointer of one family reaching a free / consume of another, "
             "2 also trap just before that call"));

unsigned memannot::allocFamilyCheckMode() { return CheriAllocFamilyCheck; }

// Family of an ownership entry, if it has one.
static std::optional<std::string> ownFam(const AttributeSet &AS,
                                         OwnFact::Kind K) {
  std::optional<OwnFact> O = getOwn(AS);
  if (O && O->K == K && !O->Family.empty())
    return O->Family;
  return std::nullopt;
}

// Is the callee of CB an allocation (not a free)?
static bool isAllocCall(const CallBase &CB) {
  auto IsAlloc = [](AllocFnKind K) {
    return (K & (AllocFnKind::Alloc | AllocFnKind::Realloc)) !=
           AllocFnKind::Unknown;
  };
  Attribute A = CB.getFnAttr(Attribute::AllocKind);
  if (A.isValid())
    return IsAlloc(A.getAllocKind());
  if (const Function *F = CB.getCalledFunction()) {
    if (F->hasFnAttribute(Attribute::AllocKind))
      return IsAlloc(F->getFnAttribute(Attribute::AllocKind).getAllocKind());
    StringRef N = F->getName();
    return libraryAllocFamily(N) && N != "free" && !isLibraryFreeName(N);
  }
  return false;
}

// Family of the value V (allocation that made it), "" when unknown or when
// the paths disagree.
static std::string valueFam(const Value *V, unsigned Depth = 0) {
  if (Depth > 8)
    return "";
  V = V->stripPointerCasts();
  if (const auto *CB = dyn_cast<CallBase>(V)) {
    if (isMemClaim(CB))
      return valueFam(CB->getArgOperand(0), Depth + 1);
    if (auto F = ownFam(CB->getAttributes().getRetAttrs(), OwnFact::K_Own))
      return *F;
    if (const Function *Callee = CB->getCalledFunction())
      if (auto F = ownFam(Callee->getAttributes().getRetAttrs(),
                          OwnFact::K_Own))
        return *F;
    if (isAllocCall(*CB))
      if (auto F = callAllocFamily(*CB))
        return F->str();
    return "";
  }
  if (const auto *A = dyn_cast<Argument>(V)) {
    if (auto F = ownFam(A->getParent()->getAttributes().getParamAttrs(
                            A->getArgNo()),
                        OwnFact::K_Consume))
      return *F;
    return "";
  }
  SmallVector<const Value *, 4> In;
  if (const auto *P = dyn_cast<PHINode>(V))
    In.append(P->incoming_values().begin(), P->incoming_values().end());
  else if (const auto *S = dyn_cast<SelectInst>(V))
    In = {S->getTrueValue(), S->getFalseValue()};
  std::string R;
  for (const Value *I : In) {
    if (isa<ConstantPointerNull>(I->stripPointerCasts()))
      continue;
    std::string F = valueFam(I, Depth + 1);
    if (F.empty() || (!R.empty() && R != F))
      return "";
    R = F;
  }
  return R;
}

memannot::AllocFamilyCounts memannot::checkAllocFamilies(Module &M,
                                                         bool Warn,
                                                         bool Trap) {
  AllocFamilyCounts C;
  auto NoFam = [](const AttributeSet &AS) {
    SmallVector<OwnFact, 2> Es;
    Attribute At = AS.getAttribute(OwnAttr);
    if (!At.isValid() || !parseOwnEntries(At.getValueAsString(), Es))
      return 0u;
    unsigned N = 0;
    for (const OwnFact &O : Es)
      if ((O.K == OwnFact::K_Consume || O.K == OwnFact::K_Retain ||
           O.K == OwnFact::K_Own) &&
          O.Family.empty())
        ++N;
    return N;
  };
  SmallVector<CallBase *, 4> ToTrap;
  for (Function &F : M) {
    AttributeList FAL = F.getAttributes();
    C.NoFamSig += NoFam(FAL.getRetAttrs());
    for (unsigned I = 0; I < F.arg_size(); ++I)
      C.NoFamSig += NoFam(FAL.getParamAttrs(I));
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || CB->isInlineAsm())
        continue;
      AttributeList AL = CB->getAttributes();
      C.NoFamSite += NoFam(AL.getRetAttrs());
      for (unsigned J = 0; J < CB->arg_size(); ++J)
        C.NoFamSite += NoFam(AL.getParamAttrs(J));
      const Function *Callee = CB->getCalledFunction();
      if (!Callee || Callee->isIntrinsic())
        continue;
      bool Dealloc = isDeallocCall(*CB) || Callee->getName() == "realloc" ||
                     Callee->getName() == "reallocf";
      for (unsigned J = 0; J < CB->arg_size(); ++J) {
        if (!CB->getArgOperand(J)->getType()->isPointerTy())
          continue;
        std::string Dst;
        if (auto Fm = ownFam(AL.getParamAttrs(J), OwnFact::K_Consume))
          Dst = *Fm;
        else if (J < Callee->arg_size())
          if (auto Fm = ownFam(Callee->getAttributes().getParamAttrs(J),
                               OwnFact::K_Consume))
            Dst = *Fm;
        if (Dst.empty() && Dealloc && J == 0)
          if (auto Fm = callAllocFamily(*CB))
            Dst = Fm->str();
        if (Dst.empty())
          continue;
        std::string Src;
        // the caller's own entry on this argument (rustc: into_raw ->
        // k=retain,fam=__rust_alloc)
        std::optional<OwnFact> O = getOwn(AL.getParamAttrs(J));
        if (O && O->K != OwnFact::K_Consume && !O->Family.empty())
          Src = O->Family;
        if (Src.empty())
          Src = valueFam(CB->getArgOperand(J));
        if (Src.empty())
          continue;
        ++C.Checked;
        if (Src == Dst)
          continue;
        ++C.Mismatch;
        if (Warn || Trap)
          errs() << "warning: allocator family mismatch in " << F.getName()
                 << ": argument " << J << " of " << Callee->getName()
                 << " is fam=" << Src << ", released as fam=" << Dst
                 << (Trap ? " (trap planted)" : "") << "\n";
        if (Trap && (ToTrap.empty() || ToTrap.back() != CB))
          ToTrap.push_back(CB);
      }
    }
  }
  for (CallBase *CB : ToTrap) {
    Function *T = Intrinsic::getOrInsertDeclaration(&M, Intrinsic::trap);
    CallInst::Create(T, {}, "", CB->getIterator());
    ++C.Trapped;
  }
  return C;
}

bool memannot::isDeallocCall(const CallBase &CB) {
  if (CB.getFnAttr(Attribute::AllocKind).isValid() &&
      (CB.getFnAttr(Attribute::AllocKind).getAllocKind() & AllocFnKind::Free) !=
          AllocFnKind::Unknown)
    return true;
  if (const Function *F = CB.getCalledFunction()) {
    if (F->hasFnAttribute(Attribute::AllocKind) &&
        (F->getFnAttribute(Attribute::AllocKind).getAllocKind() &
         AllocFnKind::Free) != AllocFnKind::Unknown)
      return true;
    StringRef N = F->getName();
    if (isLibraryFreeName(N))
      return true;
    // Legacy (one release): pre-ABI names. rustc's allocator shims carry
    // allockind("free") and are mangled (_RNv..___rustc14___rust_dealloc),
    // so these exact names only match hand-written IR.
    if (N == "c_free" || N == "__rust_dealloc" || N == "__rdl_dealloc" ||
        N == "__rg_dealloc") {
      noteLegacyRead(LS_DeallocName);
      return true;
    }
  }
  return false;
}

// [LLM-generated] M5r R1.
bool memannot::isClaimObjectExact(const CallBase &Claim, const DataLayout &DL) {
  if (!isMemClaim(&Claim))
    return false;
  auto *N = dyn_cast<ConstantInt>(Claim.getArgOperand(1));
  if (!N)
    return false;
  // [LLM-generated] An init claim (CF_Init) says more than the allocation: the
  // bytes hold an initialised value. Never fold it, or its tag check is lost.
  if (auto *F = dyn_cast<ConstantInt>(Claim.getArgOperand(2));
      F && (F->getZExtValue() & CF_Init))
    return false;
  const Value *P = Claim.getArgOperand(0);
  APInt Off(DL.getIndexTypeSizeInBits(P->getType()), 0);
  const Value *Base = P->stripAndAccumulateConstantOffsets(
      DL, Off, /*AllowNonInbounds=*/true);
  if (!Off.isZero())
    return false;
  std::optional<uint64_t> Size;
  if (auto *AI = dyn_cast<AllocaInst>(Base)) {
    if (auto TS = AI->getAllocationSize(DL); TS && !TS->isScalable())
      Size = TS->getFixedValue();
  } else if (auto *GV = dyn_cast<GlobalVariable>(Base)) {
    if (GV->hasDefinitiveInitializer())
      Size = DL.getTypeAllocSize(GV->getValueType()).getFixedValue();
  }
  return Size && *Size == N->getZExtValue();
}

// [LLM-generated] M5r R1.
bool memannot::isTriviallyAllocInbounds(const Value *V, const DataLayout &DL) {
  if (!V->getType()->isPointerTy())
    return false;
  APInt Off(DL.getIndexTypeSizeInBits(V->getType()), 0);
  const Value *Base =
      V->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/false);
  std::optional<uint64_t> Size;
  if (auto *AI = dyn_cast<AllocaInst>(Base)) {
    if (auto TS = AI->getAllocationSize(DL); TS && !TS->isScalable())
      Size = TS->getFixedValue();
  } else if (auto *GV = dyn_cast<GlobalVariable>(Base)) {
    if (!GV->isDeclaration() || GV->getValueType()->isSized())
      Size = DL.getTypeAllocSize(GV->getValueType()).getFixedValue();
  }
  return Size && !Off.isNegative() && Off.ule(*Size);
}

// [LLM-generated] M5r R16: one loan copy. A packed id uses bits 42..62.
// Those bits are never 0 after a remap (0 would alias an unrekeyed rustc id).
// If every non-zero value is already live, the copy is (orig, disambiguator).
// If that space is exhausted too, compilation stops. Reusing disambiguator 1
// would clear a different copy.
memannot::LoanRef memannot::allocateLoanCopy(uint64_t Orig, uint64_t OldHigh, uint64_t Salt,
                                  function_ref<bool(uint64_t)> PackedTaken,
                                  function_ref<bool(uint64_t)> DisambigTaken,
                                  unsigned HighBits, uint64_t DisambigLimit) {
  unsigned Bits = HighBits;
  if (Bits == 0 || Bits > LoanHighBits)
    Bits = LoanHighBits;
  uint64_t HighMask = (uint64_t(1) << Bits) - 1;
  uint64_t Low = Orig & LoanKeyMask;
  uint64_t Prefer = (OldHigh ^ (Salt & HighMask)) & HighMask;
  auto TryH = [&](uint64_t H, LoanRef &Out) {
    if (H == 0 || H > HighMask)
      return false;
    uint64_t Packed = Low | (H << 42);
    if (PackedTaken(Packed))
      return false;
    Out = LoanRef{Low, Packed, 0};
    return true;
  };
  LoanRef R;
  if (TryH(Prefer, R))
    return R;
  for (uint64_t H = 1; H <= HighMask; ++H) {
    if (H == Prefer)
      continue;
    if (TryH(H, R))
      return R;
  }
  auto GiveUp = [&]() -> LoanRef {
    reportFatalUsageError("mem-inline-loan: no free copy id for census key " +
                          Twine(Low));
  };
  if (DisambigLimit != 0) {
    for (uint64_t D = 1; D <= DisambigLimit; ++D)
      if (!DisambigTaken(D))
        return LoanRef{Low, 0, D};
    return GiveUp();
  }
  uint64_t D = 1;
  while (D && DisambigTaken(D))
    ++D;
  if (D == 0)
    return GiveUp();
  return LoanRef{Low, 0, D};
}

static bool constInt64(const Metadata *M, uint64_t &Out) {
  auto *C = mdconst::dyn_extract_or_null<ConstantInt>(M);
  if (!C || C->getBitWidth() != 64)
    return false;
  Out = C->getZExtValue();
  return true;
}

bool memannot::decodeLoanRef(const Metadata *M, LoanRef &R) {
  uint64_t V = 0;
  if (constInt64(M, V)) {
    R = LoanRef{V & LoanKeyMask, V, 0};
    return true;
  }
  // A !{i64, i64} node is a multi-loan list, not one extended copy. The
  // extended operand is tagged so the two shapes cannot be swapped.
  auto *N = dyn_cast<MDNode>(M);
  if (!N || N->getNumOperands() != 3)
    return false;
  auto *Tag = dyn_cast<MDString>(N->getOperand(0));
  if (!Tag || Tag->getString() != LoanExtTag)
    return false;
  uint64_t Orig = 0, D = 0;
  if (!constInt64(N->getOperand(1).get(), Orig) ||
      !constInt64(N->getOperand(2).get(), D) || D == 0)
    return false;
  R = LoanRef{Orig & LoanKeyMask, 0, D};
  return true;
}

void memannot::appendLoanRefs(const MDNode *N, SmallVectorImpl<LoanRef> &Out) {
  if (!N)
    return;
  for (const MDOperand &Op : N->operands()) {
    LoanRef R;
    if (decodeLoanRef(Op.get(), R))
      Out.push_back(R);
  }
}

void memannot::appendBundleLoanRefs(const CallBase &CB,
                                    SmallVectorImpl<LoanRef> &Out) {
  if (auto OB = CB.getOperandBundle(LastUseMD))
    for (Value *V : OB->Inputs)
      if (auto *C = dyn_cast<ConstantInt>(V))
        if (C->getBitWidth() == 64) {
          uint64_t Id = C->getZExtValue();
          Out.push_back(LoanRef{Id & LoanKeyMask, Id, 0});
        }
  if (auto OB = CB.getOperandBundle(LastUseExt)) {
    auto In = OB->Inputs;
    for (unsigned I = 0; I + 1 < In.size(); I += 2) {
      auto *A = dyn_cast<ConstantInt>(In[I]);
      auto *B = dyn_cast<ConstantInt>(In[I + 1]);
      if (!A || !B || A->getBitWidth() != 64 || B->getBitWidth() != 64)
        continue;
      uint64_t D = B->getZExtValue();
      if (!D)
        continue;
      Out.push_back(LoanRef{A->getZExtValue() & LoanKeyMask, 0, D});
    }
  }
}

Metadata *memannot::encodeLoanRef(LLVMContext &Ctx, const LoanRef &R) {
  Type *I64 = Type::getInt64Ty(Ctx);
  if (R.extended())
    return MDNode::get(
        Ctx, {MDString::get(Ctx, LoanExtTag),
              ConstantAsMetadata::get(ConstantInt::get(I64, R.Orig)),
              ConstantAsMetadata::get(ConstantInt::get(I64, R.Disambig))});
  return ConstantAsMetadata::get(ConstantInt::get(I64, R.Packed));
}

void memannot::insertLastUseAnchors(Instruction &InsertBefore, const MDNode *LU) {
  SmallVector<LoanRef, 4> Refs;
  appendLoanRefs(LU, Refs);
  Module *M = InsertBefore.getModule();
  if (Refs.empty() || !M)
    return;
  LLVMContext &Ctx = InsertBefore.getContext();
  Type *I64 = Type::getInt64Ty(Ctx);
  SmallVector<Value *, 4> Packed, Ext;
  for (const LoanRef &R : Refs) {
    if (R.extended()) {
      Ext.push_back(ConstantInt::get(I64, R.Orig));
      Ext.push_back(ConstantInt::get(I64, R.Disambig));
    } else
      Packed.push_back(ConstantInt::get(I64, R.Packed));
  }
  Function *Fact = Intrinsic::getOrInsertDeclaration(M, Intrinsic::mem_fact);
  auto Emit = [&](StringRef Tag, ArrayRef<Value *> Ids) {
    if (Ids.empty())
      return;
    OperandBundleDef OB(Tag.str(), std::vector<Value *>(Ids.begin(), Ids.end()));
    CallInst::Create(Fact, {}, {OB}, "", InsertBefore.getIterator());
  };
  Emit(LastUseMD, Packed);
  Emit(LastUseExt, Ext);
}

// [LLM-generated] Bounds-expression annotations: parser and printer.
namespace {
struct SpanExprParser {
  StringRef S;
  size_t I = 0;
  void skip() { while (I < S.size() && S[I] == ' ') ++I; }
  bool eat(char C) { skip(); if (I < S.size() && S[I] == C) { ++I; return true; } return false; }
  bool num(uint64_t &N) {
    skip(); size_t B = I;
    while (I < S.size() && isDigit(S[I])) ++I;
    if (B == I) return false;
    return !S.substr(B, I - B).getAsInteger(10, N);
  }
  bool ptrAtom(memannot::SpanPtrExpr &P) {
    skip();
    if (I >= S.size()) return false;
    char C = S[I];
    if (C == 'a' || C == 'f') {
      ++I; uint64_t K;
      if (!num(K)) return false;
      P.A = K;
      if (C == 'a') { P.K = memannot::SpanPtrExpr::P_Arg; return true; }
      if (!eat('.')) return false;
      if (!num(P.Off)) return false;
      P.K = memannot::SpanPtrExpr::P_Field;
      return true;
    }
    if (C == 'r') { ++I; P.K = memannot::SpanPtrExpr::P_Ret; return true; }
    if (C == 'p') { ++I; P.K = memannot::SpanPtrExpr::P_Self; return true; }
    return false;
  }
  bool expr(memannot::SpanExpr &E, int Depth = 0);
  bool term(memannot::SpanExpr &E, int Depth) {
    using memannot::SpanExpr;
    skip();
    if (I >= S.size() || Depth > 16) return false;
    SpanExpr T;
    if (S[I] == '(') {
      ++I; skip();
      size_t Save = I;
      memannot::SpanPtrExpr A, Bp;
      bool IsDiff = false;
      if (ptrAtom(A) && eat('-')) {
        if (ptrAtom(Bp) && eat(')')) IsDiff = true;
      }
      if (IsDiff) {
        T.O = SpanExpr::E_PDiff;
        T.Kids.resize(2);
        auto conv = [](const memannot::SpanPtrExpr &P, SpanExpr &X) {
          if (P.K == memannot::SpanPtrExpr::P_Field) { X.O = SpanExpr::E_Field; X.K = P.A; X.Off = P.Off; }
          else if (P.K == memannot::SpanPtrExpr::P_Arg) { X.O = SpanExpr::E_Arg; X.K = P.A; }
          else if (P.K == memannot::SpanPtrExpr::P_Ret) { X.O = SpanExpr::E_Ret; }
          else return false;
          return true;
        };
        if (!conv(A, T.Kids[0]) || !conv(Bp, T.Kids[1])) return false;
      } else {
        I = Save;
        if (!expr(T, Depth + 1) || !eat(')')) return false;
      }
    } else if (S[I] == 'a') {
      ++I; if (!num(T.K)) return false; T.O = SpanExpr::E_Arg;
    } else if (S[I] == 'c') {
      ++I; if (!num(T.K)) return false; T.O = SpanExpr::E_Const;
    } else if (S[I] == 'r') {
      ++I; T.O = SpanExpr::E_Ret;
    } else if (S[I] == 'f') {
      ++I; if (!num(T.K) || !eat('.') || !num(T.Off)) return false; T.O = SpanExpr::E_Field;
    } else return false;
    if (eat('*')) {
      skip();
      SpanExpr K;
      if (I < S.size() && S[I] == 'a') {
        ++I; if (!num(K.K)) return false; K.O = SpanExpr::E_Arg;
      } else {
        if (I < S.size() && S[I] == 'c') ++I;
        uint64_t C; if (!num(C)) return false;
        K.O = SpanExpr::E_Const; K.K = C;
      }
      SpanExpr M; M.O = SpanExpr::E_Mul; M.Kids.push_back(T);
      M.Kids.push_back(K);
      T = M;
    }
    E = T;
    return true;
  }
  bool pexpr(memannot::SpanPtrExpr &P) {
    if (!ptrAtom(P)) return false;
    if (eat('+')) {
      memannot::SpanExpr X;
      if (!term(X, 0)) return false;
      P.Plus = X;
    }
    return true;
  }
};
bool SpanExprParser::expr(memannot::SpanExpr &E, int Depth) {
  using memannot::SpanExpr;
  if (!term(E, Depth)) return false;
  for (;;) {
    skip();
    if (I < S.size() && (S[I] == '+' || S[I] == '-')) {
      char C = S[I++];
      SpanExpr R;
      if (!term(R, Depth)) return false;
      SpanExpr N; N.O = C == '+' ? SpanExpr::E_Add : SpanExpr::E_Sub;
      N.Kids.push_back(E); N.Kids.push_back(R);
      E = N;
    } else break;
  }
  return true;
}
} // namespace

static memannot::SpanExpr argExpr(uint64_t K) { memannot::SpanExpr E; E.O = memannot::SpanExpr::E_Arg; E.K = K; return E; }
static memannot::SpanExpr constExpr(uint64_t K) { memannot::SpanExpr E; E.O = memannot::SpanExpr::E_Const; E.K = K; return E; }

std::optional<std::vector<memannot::SpanRel>> memannot::parseSpanRels(StringRef Val) {
  std::vector<SpanRel> Out;
  SmallVector<StringRef, 4> Rels;
  Val.split(Rels, ';', -1, /*KeepEmpty=*/false);
  if (Rels.empty()) return std::nullopt;
  std::optional<FactStatus> StAll; std::optional<FactOrigin> OrgAll;
  for (StringRef RV : Rels) {
    SpanRel R; bool HasForm = false;
    SmallVector<StringRef, 10> Items;
    RV.split(Items, ',', -1, /*KeepEmpty=*/false);
    for (StringRef It : Items) {
      auto [K, V] = It.split('=');
      K = K.trim(); V = V.trim();
      if (K == "n") {
        HasForm = true; R.OldSpelling = true; R.F = SpanRel::RF_Len;
        if (V == "z") { R.F = SpanRel::RF_CStr; continue; }
        if (V.empty()) return std::nullopt;
        char C = V.front(); uint64_t N;
        if (V.drop_front().getAsInteger(10, N)) return std::nullopt;
        if (C == 'a') R.Len = argExpr(N);
        else if (C == 'b') { R.Len = argExpr(N); R.Bytes = true; }
        else if (C == 'c') R.Len = constExpr(N);
        else if (C == 'e') { R.F = SpanRel::RF_Range; R.End.K = SpanPtrExpr::P_Arg; R.End.A = N; }
        else return std::nullopt;
      } else if (K == "len") {
        SpanExprParser P; P.S = V;
        if (!P.expr(R.Len)) return std::nullopt;
        P.skip(); if (P.I != V.size()) return std::nullopt;
        HasForm = true; R.F = SpanRel::RF_Len;
      } else if (K == "unit") {
        if (V == "b") R.Bytes = true; else if (V == "n") R.Bytes = false; else return std::nullopt;
      } else if (K == "rng") {
        SpanExprParser P; P.S = V;
        if (!P.pexpr(R.End)) return std::nullopt;
        P.skip(); if (P.I != V.size()) return std::nullopt;
        HasForm = true; R.F = SpanRel::RF_Range;
      } else if (K == "in") {
        auto [A, B] = V.split("..");
        if (B.empty()) return std::nullopt;
        R.Incl = B.ends_with(":incl");
        if (R.Incl) B = B.drop_back(5);
        SpanExprParser P; P.S = A;
        if (!P.pexpr(R.Lo)) return std::nullopt;
        P.skip(); if (P.I != A.size()) return std::nullopt;
        SpanExprParser Q; Q.S = B;
        if (!Q.pexpr(R.Hi)) return std::nullopt;
        Q.skip(); if (Q.I != B.size()) return std::nullopt;
        HasForm = true; R.F = SpanRel::RF_In;
      } else if (K == "whole" && V.empty()) {
        R.Whole = true;
      } else if (K == "esz") {
        if (V.getAsInteger(10, R.ElemSize)) return std::nullopt;
      } else if (K == "acc") {
        R.Access = V == "r" ? 1 : V == "w" ? 2 : V == "rw" ? 3 : 0;
        if (!R.Access) return std::nullopt;
      } else if (K == "nn" && V.empty()) R.NonNull = true;
      else if (K == "ornull" && V.empty()) R.OrNull = true;
      else if (K == "al") { if (V.getAsInteger(10, R.Align)) return std::nullopt; }
      else if (K == "init") {
        if (R.Init != SpanFact::IK_None) return std::nullopt;
        if (V == "all") R.Init = SpanFact::IK_All;
        else if (parseInitRanges(V, R.InitRanges)) R.Init = SpanFact::IK_Ranges;
        else return std::nullopt;
      }
      else if (K == "st" || K == "org") {
        bool H = false;
        if (!parseStatusOrigin(K, V, H, R.Status, R.Origin)) return std::nullopt;
        if (K == "st") StAll = R.Status;
        else OrgAll = R.Origin;
      } else return std::nullopt;
    }
    if (!HasForm) return std::nullopt;
    Out.push_back(R);
  }
  for (SpanRel &R : Out) {
    if (StAll) R.Status = *StAll;
    if (OrgAll) R.Origin = *OrgAll;
  }
  return Out;
}

std::string memannot::printSpanExpr(const SpanExpr &E) {
  switch (E.O) {
  case SpanExpr::E_Arg: return "a" + utostr(E.K);
  case SpanExpr::E_Ret: return "r";
  case SpanExpr::E_Const: return "c" + utostr(E.K);
  case SpanExpr::E_Field: return "f" + utostr(E.K) + "." + utostr(E.Off);
  case SpanExpr::E_PDiff: return "(" + printSpanExpr(E.Kids[0]) + "-" + printSpanExpr(E.Kids[1]) + ")";
  case SpanExpr::E_Add: return printSpanExpr(E.Kids[0]) + "+" + printSpanExpr(E.Kids[1]);
  case SpanExpr::E_Sub: return printSpanExpr(E.Kids[0]) + "-" + printSpanExpr(E.Kids[1]);
  case SpanExpr::E_Mul: return printSpanExpr(E.Kids[0]) + "*" + printSpanExpr(E.Kids[1]);
  }
  return "?";
}

std::string memannot::printSpanPtrExpr(const SpanPtrExpr &P) {
  std::string R;
  switch (P.K) {
  case SpanPtrExpr::P_Arg: R = "a" + utostr(P.A); break;
  case SpanPtrExpr::P_Ret: R = "r"; break;
  case SpanPtrExpr::P_Self: R = "p"; break;
  case SpanPtrExpr::P_Field: R = "f" + utostr(P.A) + "." + utostr(P.Off); break;
  case SpanPtrExpr::P_Add: R = "p"; break;
  }
  if (P.Plus) R += "+" + printSpanExpr(*P.Plus);
  return R;
}

std::string memannot::printSpanRels(ArrayRef<SpanRel> Rs) {
  std::string Out;
  for (const SpanRel &R : Rs) {
    std::string S;
    switch (R.F) {
    case SpanRel::RF_Len: S = "len=" + printSpanExpr(R.Len) + (R.Bytes ? ",unit=b" : ",unit=n"); break;
    case SpanRel::RF_Range: S = "rng=" + printSpanPtrExpr(R.End); break;
    case SpanRel::RF_In: S = "in=" + printSpanPtrExpr(R.Lo) + ".." + printSpanPtrExpr(R.Hi) + (R.Incl ? ":incl" : ""); break;
    case SpanRel::RF_CStr: S = "n=z"; break;
    }
    if (R.Whole) S += ",whole";
    S += ",esz=" + utostr(R.ElemSize);
    S += R.Access == 3 ? ",acc=rw" : R.Access == 2 ? ",acc=w" : ",acc=r";
    if (R.NonNull) S += ",nn";
    if (R.OrNull) S += ",ornull";
    if (R.Align) S += ",al=" + utostr(R.Align);
    if (R.Init == SpanFact::IK_All) S += ",init=all";
    else if (R.Init == SpanFact::IK_Ranges) { S += ",init="; printInitRanges(S, R.InitRanges); }
    if (!Out.empty()) Out += ";";
    Out += S;
  }
  if (!Rs.empty()) {
    Out += Rs.front().Status == FS_Proved ? ",st=proved" : ",st=assumed";
    if (Rs.front().Origin != FO_None)
      Out += ",org=" + factOriginName(Rs.front().Origin).str();
  }
  return Out;
}


// [LLM-generated] Parse and print "mem.fields" struct-field contract items.
bool memannot::parseFieldItems(StringRef S, SmallVectorImpl<FieldItem> &Out) {
  SmallVector<StringRef, 4> Parts;
  S.split(Parts, ';', -1, false);
  bool Any = false;
  for (StringRef Part : Parts) {
    Part = Part.trim();
    if (Part.empty())
      continue;
    FieldItem Item;
    Item.OrNull = false;
    Item.Status = FS_Assumed;
    Item.Origin = FO_None;
    bool HaveP = false, IsTail = false, HaveV = false, Bad = false;
    SmallVector<StringRef, 8> Ks;
    Part.split(Ks, ',');
    for (StringRef K : Ks) {
      K = K.trim();
      if (K.empty())
        continue;
      if (K.consume_front("p=")) {
        if (HaveP || K.getAsInteger(10, Item.PtrOff))
          Bad = true;
        else
          HaveP = true;
      } else if (K.consume_front("tail=")) {
        if (HaveP || K.getAsInteger(10, Item.PtrOff))
          Bad = true;
        else {
          HaveP = true;
          IsTail = true;
        }
      } else if (K.consume_front("n=c")) {
        if (HaveV || IsTail || K.getAsInteger(10, Item.Val))
          Bad = true;
        else {
          Item.K = FieldItem::FK_Const;
          HaveV = true;
        }
      } else if (K.consume_front("n=@")) {
        if (HaveV || K.getAsInteger(10, Item.Val))
          Bad = true;
        else {
          Item.K = IsTail ? FieldItem::FK_TailLen : FieldItem::FK_LenField;
          HaveV = true;
        }
      } else if (K.consume_front("e=@")) {
        if (HaveV || K.getAsInteger(10, Item.Val))
          Bad = true;
        else {
          Item.K = IsTail ? FieldItem::FK_TailEnd : FieldItem::FK_EndField;
          HaveV = true;
        }
      } else if (K.consume_front("esz=@")) {
        uint64_t EOff = 0;
        if (K.getAsInteger(10, EOff))
          Bad = true;
        else {
          Item.ElemSizeOff = EOff;
          Item.ElemSize = 1;
        }
      } else if (K.consume_front("esz=")) {
        if (K.getAsInteger(10, Item.ElemSize) || Item.ElemSize == 0)
          Bad = true;
      } else if (K == "ornull") {
        Item.OrNull = true;
      } else if (K == "nn" || K.starts_with("acc=")) {
        // accepted
      } else if (K == "st=proved") {
        Item.Status = FS_Proved;
      } else if (K == "st=assumed") {
        Item.Status = FS_Assumed;
      } else if (K.consume_front("org=")) {
        if (auto O = parseFactOrigin(K))
          Item.Origin = *O;
      } else {
        // Unknown key on this item (e.g. if=, r=, b=): skip this item cleanly.
        Bad = true;
      }
    }
    if (!Bad && HaveP && HaveV) {
      Out.push_back(Item);
      Any = true;
    }
  }
  return Any;
}

std::string memannot::printFieldItems(ArrayRef<FieldItem> Items) {
  std::string Out;
  for (const FieldItem &It : Items) {
    if (!Out.empty())
      Out += ";";
    bool IsTail =
        It.K == FieldItem::FK_TailLen || It.K == FieldItem::FK_TailEnd;
    Out += (IsTail ? "tail=" : "p=") + utostr(It.PtrOff);
    switch (It.K) {
    case FieldItem::FK_Const:
      Out += ",n=c" + utostr(It.Val);
      break;
    case FieldItem::FK_LenField:
    case FieldItem::FK_TailLen:
      Out += ",n=@" + utostr(It.Val);
      break;
    case FieldItem::FK_EndField:
    case FieldItem::FK_TailEnd:
      Out += ",e=@" + utostr(It.Val);
      break;
    }
    if (It.ElemSizeOff)
      Out += ",esz=@" + utostr(*It.ElemSizeOff);
    else
      Out += ",esz=" + utostr(It.ElemSize);
    Out += ",acc=rw";
    if (It.OrNull)
      Out += ",ornull";
    Out += It.Status == FS_Proved ? ",st=proved" : ",st=assumed";
    if (It.Origin != FO_None)
      Out += ",org=" + factOriginName(It.Origin).str();
  }
  return Out;
}

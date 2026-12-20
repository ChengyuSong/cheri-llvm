//===- CheriSafetyClaims.cpp - Prove source SAFETY claims at call sites ---===//
//
// LLM-generated research prototype (local branch only; not for upstream).
// See CheriSafetyClaims.h.
//
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Utils/CheriSafetyClaims.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/DiagnosticPrinter.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Transforms/Utils/CheriInferBoundsChecks.h"

using namespace llvm;
using namespace llvm::safetyclaims;
using namespace llvm::PatternMatch;

#define DEBUG_TYPE "cheri-safety-claims"

namespace {
enum ClaimMode { CM_Warn, CM_Error };
} // namespace

static cl::opt<ClaimMode> SafetyClaimsMode(
    "cheri-safety-claims", cl::init(CM_Warn),
    cl::desc("RC-64: how an unproven source SAFETY claim is reported (it is "
             "enforced by a bounds narrow either way)"),
    cl::values(clEnumValN(CM_Warn, "warn", "warning (default)"),
               clEnumValN(CM_Error, "error", "error")));

static cl::opt<bool> SafetyClaimsNarrow(
    "cheri-safety-claims-narrow", cl::init(true), cl::Hidden,
    cl::desc("RC-64: hand an unproven claim to the late CHERI lowering as an "
             "untrusted parameter claim (narrowed)"));

static cl::opt<bool> SafetyClaimsShowLib(
    "cheri-safety-claims-show-lib", cl::init(false),
    cl::desc("RC-64: also report unproven claims at calls inside the standard "
             "library's own code (\"mem.claim.lib\"); they are counted and "
             "enforced either way"));

// rustc marks a claim at a call inside core/alloc/std's own code (also when
// instantiated in a user crate).
static constexpr StringLiteral ClaimLibAttr = "mem.claim.lib";

// Item 3: on an llvm.mem.claim this pass inserted for an unproven claim:
// !{!"<claim text>", i64 esz, i64 align, i64 nonnull, i64 lib}.
static constexpr StringLiteral ClaimReqMD = "mem.claim.req";

static cl::opt<bool> SafetyClaimsQuiet(
    "cheri-safety-claims-quiet", cl::init(false), cl::Hidden,
    cl::desc("RC-64: count unproven claims without a diagnostic per claim "
             "(-cheri-safety-claims=error still fails)"));

static unsigned getSpanFromAttrs(const AttributeSet &A,
                                 std::optional<memannot::SpanFact> &Out) {
  Attribute At = A.getAttribute(memannot::SpanAttr);
  if (!At.isValid() || !At.isStringAttribute())
    return 0;
  Out = memannot::parseSpan(At.getValueAsString());
  return Out ? 1 : 0;
}

// A proved "mem.span" (never a legacy spelling, which reads as assumed) or a
// dereferenceable(N) attribute on a parameter / return.
// [LLM-generated] RC-71: dereferenceable(N) is not only written for
// language-proved references: clang emits it from assumptions too (C
// `int a[static N]`, C++ references), so it is an assumed premise (unified
// u0.2 3.1 P5). It is used here only to report whether a source SAFETY claim
// looks discharged; the claim is enforced by a bounds narrow either way, so
// no protection depends on it.
static void extentsFromAttrs(const AttributeSet &A, Function *F,
                             SmallVectorImpl<ProvedExtent> &Out) {
  std::optional<memannot::SpanFact> S;
  if (getSpanFromAttrs(A, S) && S->Status == memannot::FS_Proved) {
    ProvedExtent E;
    E.NonNull = S->NonNull;
    E.Align = std::max<uint64_t>(1, S->Align);
    E.ElemSize = S->ElemSize;
    switch (S->Extent) {
    case memannot::SpanFact::EK_Const:
      E.ConstBytes = S->N * S->ElemSize;
      Out.push_back(E);
      break;
    case memannot::SpanFact::EK_Arg:
    case memannot::SpanFact::EK_Bytes:
      if (F && S->N < F->arg_size()) {
        E.Count = F->getArg(S->N);
        if (S->Extent == memannot::SpanFact::EK_Bytes)
          E.ElemSize = 1;
        Out.push_back(E);
      }
      break;
    case memannot::SpanFact::EK_CStr:
      E.CStr = true;
      Out.push_back(E);
      break;
    default:
      break;
    }
  }
  if (uint64_t N = A.getDereferenceableBytes()) {
    ProvedExtent E;
    E.ConstBytes = N;
    E.NonNull = true;
    if (MaybeAlign Al = A.getAlignment())
      E.Align = Al->value();
    Out.push_back(E);
  }
}

// Built-in source 1: the caller's proved parameter facts.
static void paramSource(Value *Base, CallBase &, SmallVectorImpl<ProvedExtent> &Out) {
  auto *A = dyn_cast<Argument>(Base);
  if (!A)
    return;
  Function *F = A->getParent();
  extentsFromAttrs(F->getAttributes().getParamAttrs(A->getArgNo()), F, Out);
}

// Built-in source 2: the caller's own stack or global object.
static void allocSource(Value *Base, CallBase &CB,
                        SmallVectorImpl<ProvedExtent> &Out) {
  const DataLayout &DL = CB.getDataLayout();
  ProvedExtent E;
  E.NonNull = true;
  if (auto *AI = dyn_cast<AllocaInst>(Base)) {
    std::optional<TypeSize> Sz = AI->getAllocationSize(DL);
    if (!Sz || Sz->isScalable())
      return;
    E.ConstBytes = Sz->getFixedValue();
    E.Align = AI->getAlign().value();
  } else if (auto *GV = dyn_cast<GlobalVariable>(Base)) {
    if (GV->hasExternalWeakLinkage() || !GV->getValueType()->isSized() ||
        GV->isInterposable())
      return;
    E.ConstBytes = DL.getTypeAllocSize(GV->getValueType()).getFixedValue();
    E.Align = GV->getPointerAlignment(DL).value();
  } else {
    return;
  }
  Out.push_back(E);
}

// Built-in source 3: a proved return fact of the call that produced it.
static void retSource(Value *Base, CallBase &, SmallVectorImpl<ProvedExtent> &Out) {
  auto *C = dyn_cast<CallBase>(Base);
  if (!C || memannot::isMemClaim(C))
    return;
  extentsFromAttrs(C->getAttributes().getRetAttrs(), nullptr, Out);
  if (Function *F = C->getCalledFunction())
    extentsFromAttrs(F->getAttributes().getRetAttrs(), nullptr, Out);
}

// Readable caller name for a diagnostic: demangle (Itanium, Rust v0, ...) and
// drop the "::h<16 hex>" hash that legacy Rust symbols end with.
static std::string readableName(StringRef Name) {
  std::string D = demangle(Name);
  StringRef R(D);
  size_t H = R.rfind("::h");
  if (H != StringRef::npos && R.size() == H + 19 &&
      R.substr(H + 3).find_if_not(isHexDigit) == StringRef::npos)
    D.resize(H);
  return D;
}

// RC-64: a value reloaded from a stack slot that holds exactly one value
// (a debug build spills parameters and temporaries): the slot is an entry
// block alloca whose only uses are loads, constant-offset GEPs, lifetime
// markers and stores INTO it; exactly one store covers the loaded bytes, it is
// in the entry block, and it comes before the load. The load then returns the
// stored value. Anything else (another overlapping store, an escape, a
// memcpy) keeps the load. This adds no fact; it only lets a proved fact of the
// stored value reach the claim.
static Value *resolveSlot(Value *V, const DataLayout &DL, unsigned Depth = 0) {
  auto *LI = dyn_cast<LoadInst>(V);
  if (!LI || !LI->isSimple() || Depth > 4)
    return V;
  int64_t LOff = 0;
  auto *A = dyn_cast<AllocaInst>(
      GetPointerBaseWithConstantOffset(LI->getPointerOperand(), LOff, DL));
  if (!A || A->getParent() != &A->getFunction()->getEntryBlock())
    return V;
  uint64_t LSize = DL.getTypeStoreSize(LI->getType()).getFixedValue();
  StoreInst *Only = nullptr;
  SmallVector<std::pair<Value *, int64_t>, 8> Work = {{A, 0}};
  SmallPtrSet<Value *, 8> Seen;
  while (!Work.empty()) {
    auto [Ptr, Off] = Work.pop_back_val();
    if (!Seen.insert(Ptr).second)
      continue;
    for (User *U : Ptr->users()) {
      if (isa<LoadInst>(U))
        continue;
      if (auto *II = dyn_cast<IntrinsicInst>(U))
        if (II->isLifetimeStartOrEnd() || II->isDebugOrPseudoInst())
          continue;
      if (auto *GEP = dyn_cast<GetElementPtrInst>(U)) {
        APInt GO(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
        if (!GEP->accumulateConstantOffset(DL, GO))
          return V;
        Work.push_back({GEP, Off + GO.getSExtValue()});
        continue;
      }
      auto *SI = dyn_cast<StoreInst>(U);
      if (!SI || SI->getValueOperand() == Ptr || !SI->isSimple())
        return V;
      int64_t SSize =
          DL.getTypeStoreSize(SI->getValueOperand()->getType()).getFixedValue();
      bool Overlaps = Off < LOff + (int64_t)LSize && LOff < Off + SSize;
      if (!Overlaps)
        continue;
      if (Only || Off != LOff || SSize != (int64_t)LSize ||
          SI->getValueOperand()->getType() != LI->getType())
        return V;
      Only = SI;
    }
  }
  if (!Only || Only->getParent() != A->getParent())
    return V;
  if (LI->getParent() == Only->getParent() && !Only->comesBefore(LI))
    return V;
  return resolveSlot(Only->getValueOperand(), DL, Depth + 1);
}

static Value *stripCount(Value *V) {
  while (isa<ZExtInst, TruncInst>(V))
    V = cast<Instruction>(V)->getOperand(0);
  return V;
}

namespace {
struct Requirement {
  Value *Count = nullptr;          // element count (callee argument)
  Value *ProofCount = nullptr;     // the same, through single-store stack slots
  uint64_t ElemSize = 1;
  std::optional<uint64_t> ConstBytes;
  bool CStr = false;
  bool NonNull = false;
  uint64_t Align = 1;
};
} // namespace

static bool covers(const ProvedExtent &E, const Requirement &R, int64_t Off) {
  if (R.CStr)
    return E.CStr && Off == 0;
  if (E.CStr)
    return false;
  if (R.ConstBytes) {
    if (*R.ConstBytes == 0)
      return true;
    if (!E.ConstBytes || Off < 0)
      return false;
    return (uint64_t)Off <= *E.ConstBytes &&
           *E.ConstBytes - Off >= *R.ConstBytes;
  }
  // A count that is an SSA value: the same count, no larger elements.
  return Off == 0 && E.Count &&
         stripCount(E.Count) == stripCount(R.ProofCount) &&
         R.ElemSize <= E.ElemSize;
}

static std::string debugLocText(const Instruction &I) {
  if (const DebugLoc &DL = I.getDebugLoc())
    return (DL->getFilename() + ":" + Twine(DL.getLine()) + ":" +
            Twine(DL.getCol()))
        .str();
  return "";
}

PreservedAnalyses CheriSafetyClaimsPass::run(Module &M, ModuleAnalysisManager &) {
  if (At != Sites)
    return runLTO(M);
  SmallVector<std::pair<std::string, FactSource>, 6> Sources = {
      {"param", paramSource}, {"alloc", allocSource}, {"ret", retSource}};
  for (auto &E : Extra)
    Sources.push_back(E);

  unsigned Claims = 0, Unproven = 0, Narrowed = 0, Checked = 0, Unenforced = 0,
           UnprovenLib = 0;
  StringMap<unsigned> ProvedBy;
  bool Changed = false;
  for (Function &F : M) {
    SmallVector<CallBase *, 8> Calls;
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        Calls.push_back(CB);
    for (CallBase *CB : Calls) {
      const DataLayout &DL = CB->getDataLayout();
      for (unsigned I = 0, E = CB->arg_size(); I != E; ++I) {
        AttributeSet A = CB->getAttributes().getParamAttrs(I);
        Attribute Src = A.getAttribute(memannot::ClaimSrcAttr);
        if (!Src.isValid() || !Src.isStringAttribute())
          continue;
        std::optional<memannot::SpanFact> S;
        if (!getSpanFromAttrs(A, S) || S->Status != memannot::FS_Assumed)
          continue;
        Requirement R;
        R.NonNull = S->NonNull;
        R.Align = std::max<uint64_t>(1, S->Align);
        R.ElemSize = S->ElemSize;
        switch (S->Extent) {
        case memannot::SpanFact::EK_Const:
          R.ConstBytes = S->N * S->ElemSize;
          break;
        case memannot::SpanFact::EK_Arg:
        case memannot::SpanFact::EK_Bytes:
          if (S->N >= CB->arg_size())
            continue;
          R.Count = CB->getArgOperand(S->N);
          R.ProofCount = resolveSlot(R.Count, CB->getDataLayout());
          if (S->Extent == memannot::SpanFact::EK_Bytes)
            R.ElemSize = 1;
          if (auto *CI = dyn_cast<ConstantInt>(R.ProofCount))
            R.ConstBytes = CI->getZExtValue() * R.ElemSize;
          break;
        case memannot::SpanFact::EK_CStr:
          R.CStr = true;
          break;
        default:
          continue;
        }
        ++Claims;
        Value *P = CB->getArgOperand(I);
        int64_t Off = 0;
        Value *PV = resolveSlot(P, DL);
        Value *Base = GetPointerBaseWithConstantOffset(PV, Off, DL);
        bool NonNullOK = !R.NonNull || isKnownNonZero(PV, SimplifyQuery(DL));
        bool AlignOK =
            R.Align <= 1 || PV->getPointerAlignment(DL).value() >= R.Align;
        std::string ProvedWith;
        for (auto &[Name, Fn] : Sources) {
          SmallVector<ProvedExtent, 2> Ext;
          Fn(Base, *CB, Ext);
          for (const ProvedExtent &X : Ext) {
            if (!covers(X, R, Off))
              continue;
            bool NN = NonNullOK || X.NonNull;
            bool AL = AlignOK ||
                      (Off >= 0 && X.Align >= R.Align && Off % R.Align == 0);
            if (NN && AL) {
              ProvedWith = Name;
              break;
            }
          }
          if (!ProvedWith.empty())
            break;
        }
        if (!ProvedWith.empty()) {
          memannot::SpanFact NS = *S;
          NS.Status = memannot::FS_Proved;
          CB->removeParamAttr(I, memannot::SpanAttr);
          CB->addParamAttr(I, Attribute::get(M.getContext(), memannot::SpanAttr,
                                             memannot::printSpan(NS)));
          CB->addParamAttr(I, Attribute::get(M.getContext(),
                                             memannot::ClaimProofAttr,
                                             ProvedWith));
          ++ProvedBy[ProvedWith];
          Changed = true;
          continue;
        }
        // Unproven: stays assumed; reported, and its extent is handed to the
        // late CHERI lowering as an untrusted parameter claim (narrowed).
        ++Unproven;
        bool Enforced = false;
        // A narrowed argument changes the provenance of whatever the callee
        // derives from it; when the callee returns a pointer (ptr::add,
        // offset, ...) the result would be bounded to the claimed extent and
        // later in-bounds uses of the original object would fault. Such a
        // claim is reported but left to the pointer's own bounds.
        bool RetPtr = CB->getType()->isPtrOrPtrVectorTy() ||
                      (CB->getType()->isStructTy() &&
                       any_of(cast<StructType>(CB->getType())->elements(),
                              [](Type *T) { return T->isPointerTy(); }));
        // Such a claim (and a C string claim, whose extent is unknown; its
        // first byte is checked) is instead checked against the capability's
        // bounds by the late lowering, which leaves the pointer unchanged.
        bool CheckOnly = RetPtr || R.CStr;
        if (SafetyClaimsNarrow && P->getType()->isPointerTy()) {
          IRBuilder<> B(CB);
          Value *Bytes;
          if (R.CStr)
            Bytes = B.getInt64(1);
          else if (R.ConstBytes)
            Bytes = B.getInt64(*R.ConstBytes);
          else
            Bytes = B.CreateMul(B.CreateZExtOrTrunc(R.Count, B.getInt64Ty()),
                                B.getInt64(R.ElemSize));
          uint64_t Flags = memannot::CK_Param | memannot::CF_Untrusted |
                           (CheckOnly ? memannot::CF_CheckOnly : 0);
          auto *C = cast<CallInst>(B.CreateIntrinsic(Intrinsic::mem_claim, {P->getType()},
                                          {P, Bytes, B.getInt64(Flags)}));
          // Item 3: what the claim needs, so a full-LTO run can prove it
          // later from whole-program facts (the call site may be inlined).
          if (!R.CStr) {
            LLVMContext &Ctx = M.getContext();
            auto I64 = [&](uint64_t V) {
              return ConstantAsMetadata::get(
                  ConstantInt::get(Type::getInt64Ty(Ctx), V));
            };
            C->setMetadata(ClaimReqMD,
                           MDNode::get(Ctx, {MDString::get(Ctx, Src.getValueAsString()),
                                             I64(R.ElemSize), I64(R.Align),
                                             I64(R.NonNull),
                                             I64(A.hasAttribute(ClaimLibAttr))}));
          }
          CB->setArgOperand(I, C);
          Enforced = true;
          ++(CheckOnly ? Checked : Narrowed);
          Changed = true;
        } else {
          ++Unenforced;
        }
        bool Lib = A.hasAttribute(ClaimLibAttr);
        if (Lib)
          ++UnprovenLib;
        if ((!Lib || SafetyClaimsShowLib) &&
            (!SafetyClaimsQuiet || SafetyClaimsMode == CM_Error)) {
          std::string Where = debugLocText(*CB);
          std::string Msg =
              ("SAFETY claim " + Src.getValueAsString() +
               " is not proved at the call in '" + readableName(F.getName()) + "'" +
               (Where.empty() ? "" : " (" + Where + ")") +
               (!Enforced ? "; not enforced beyond the pointer's own bounds"
                : CheckOnly ? "; enforced by a bounds check"
                            : "; enforced by a bounds narrow"))
                  .str();
          M.getContext().diagnose(DiagnosticInfoGeneric(
              Msg, SafetyClaimsMode == CM_Error ? DS_Error : DS_Warning));
        }
      }
    }
  }
  if (Claims) {
    std::string Line;
    raw_string_ostream OS(Line);
    unsigned Proved = Claims - Unproven;
    OS << "cheri-safety-claims: " << M.getName() << " claims=" << Claims
       << " proved=" << Proved << " unproven=" << Unproven;
    for (const char *N : {"param", "alloc", "ret"})
      OS << " proved_" << N << "=" << ProvedBy.lookup(N);
    for (auto &E : Extra)
      OS << " proved_" << E.first << "=" << ProvedBy.lookup(E.first);
    OS << " narrowed=" << Narrowed << " checked=" << Checked
       << " unenforced=" << Unenforced << " unproven_lib=" << UnprovenLib;
    memannot::appendInvalidateStatsLine(OS.str());
  }
  return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

// ---- Item 3: full-LTO re-proof from the C/C++ inference facts ------------

// The pointer a caller passes for parameter \p ArgNo at one call: nonnull when
// it is the caller's own stack or global object, or when the value is known
// nonzero at the call (dominating null checks included).
static bool callArgNonNull(CallBase &CB, unsigned ArgNo) {
  Value *V = CB.getArgOperand(ArgNo);
  const DataLayout &DL = CB.getDataLayout();
  Value *U = getUnderlyingObject(V);
  if (isa<AllocaInst>(U))
    return true;
  if (auto *GV = dyn_cast<GlobalVariable>(U))
    if (!GV->hasExternalWeakLinkage())
      return true;
  DominatorTree DT(*CB.getFunction());
  return isKnownNonZero(V, SimplifyQuery(DL, &DT, nullptr, &CB));
}

// Source "c_contract": the claim's pointer is the caller's parameter p, and
// the contract prover proved for every call of the caller that [p, p + n *
// esz) (count) or [p, p + K) (extent) lies in p's object. Nonnull and
// alignment come from every call of the caller (all of them direct calls the
// module sees). Read from !cheri.contracts, which only holds proved contracts
// (the prover runs with its assumption switches off).
static void cContractExtents(Argument *A, SmallVectorImpl<ProvedExtent> &Out) {
  Function *F = A->getParent();
  MDNode *N = F->getMetadata("cheri.contracts");
  if (!N || !F->hasLocalLinkage())
    return;
  bool NonNull = true;
  uint64_t Align = 0;
  for (const Use &U : F->uses()) {
    auto *CB = dyn_cast<CallBase>(U.getUser());
    if (!CB || !CB->isCallee(&U) || CB->getFunctionType() != F->getFunctionType())
      return;
    NonNull &= callArgNonNull(*CB, A->getArgNo());
    uint64_t Al =
        CB->getArgOperand(A->getArgNo())->getPointerAlignment(CB->getDataLayout())
            .value();
    Align = Align ? std::min(Align, Al) : Al;
  }
  if (!Align)
    return; // never called: nothing to prove from
  for (const MDOperand &Op : N->operands()) {
    auto *E = dyn_cast<MDNode>(Op);
    if (!E || E->getNumOperands() < 3)
      continue;
    auto *K = dyn_cast<MDString>(E->getOperand(0));
    if (!K)
      continue;
    auto Int = [&](unsigned I) {
      return mdconst::extract<ConstantInt>(E->getOperand(I))->getZExtValue();
    };
    ProvedExtent X;
    X.NonNull = NonNull;
    X.Align = Align;
    if (K->getString() == "count" && E->getNumOperands() == 4 &&
        Int(1) == A->getArgNo() && Int(2) < F->arg_size()) {
      X.Count = F->getArg(Int(2));
      X.ElemSize = Int(3);
    } else if (K->getString() == "extent" && E->getNumOperands() == 3 &&
               Int(1) == A->getArgNo()) {
      X.ConstBytes = Int(2);
    } else {
      continue;
    }
    Out.push_back(X);
  }
}

static void cContractSource(Value *Base, CallBase &,
                            SmallVectorImpl<ProvedExtent> &Out) {
  if (auto *A = dyn_cast<Argument>(Base))
    cContractExtents(A, Out);
}

// RC-65: one claim against the proved-fact sources, at the instruction At
// (the claim, or a call that passes its pointer). Two extensions over the
// call-site run:
//  * a prefix: a claim of k elements is covered by a proved fact of n
//    elements when a checked k <= n (unsigned compare, branch edge)
//    dominates At;
//  * the visible callers ("caller"): the claim's pointer is a parameter of
//    an internal function whose every use is a direct call; the claim, with
//    its count mapped to the call's operand, is proved at every call (one
//    level, from the same sources; nonnull and alignment per call).
// Only proved facts take part, so an assumed fact still proves nothing.
namespace {
struct ClaimProver {
  ArrayRef<std::pair<std::string, FactSource>> Sources;
  bool Callers;
  unsigned ViaLE = 0;
  DenseMap<Function *, std::unique_ptr<DominatorTree>> DTs;
  ClaimProver(ArrayRef<std::pair<std::string, FactSource>> S, bool C)
      : Sources(S), Callers(C) {}

  DominatorTree &dt(Function &F) {
    auto &D = DTs[&F];
    if (!D)
      D = std::make_unique<DominatorTree>(F);
    return *D;
  }

  // A checked K <= N on a branch edge that dominates At.
  bool countLE(Value *K, Value *N, Instruction &At) {
    K = stripCount(K);
    N = stripCount(N);
    if (K == N)
      return true;
    Function &F = *At.getFunction();
    DominatorTree &DT = dt(F);
    for (BasicBlock &BB : F) {
      auto *Br = dyn_cast<BranchInst>(BB.getTerminator());
      if (!Br || !Br->isConditional())
        continue;
      CmpPredicate Pred;
      Value *A, *B;
      if (!match(Br->getCondition(), m_ICmp(Pred, m_Value(A), m_Value(B))))
        continue;
      A = stripCount(A);
      B = stripCount(B);
      // the edge on which K <= N holds: 0 = true edge, 1 = false edge
      int Edge = -1;
      if (A == K && B == N &&
          (Pred == ICmpInst::ICMP_ULE || Pred == ICmpInst::ICMP_ULT))
        Edge = 0;
      else if (A == N && B == K &&
               (Pred == ICmpInst::ICMP_UGE || Pred == ICmpInst::ICMP_UGT))
        Edge = 0;
      else if (A == K && B == N && Pred == ICmpInst::ICMP_UGT)
        Edge = 1;
      else if (A == N && B == K && Pred == ICmpInst::ICMP_ULT)
        Edge = 1;
      if (Edge < 0)
        continue;
      BasicBlock *Succ = Br->getSuccessor(Edge);
      if (Succ == Br->getSuccessor(1 - Edge))
        continue;
      if (DT.dominates(BasicBlockEdge(&BB, Succ), At.getParent()))
        return true;
    }
    return false;
  }

  bool coversAt(const ProvedExtent &E, const Requirement &R, int64_t Off,
                Instruction &At, bool &LE) {
    LE = false;
    if (covers(E, R, Off))
      return true;
    // a prefix of a proved count
    if (Off == 0 && !R.CStr && !E.CStr && !R.ConstBytes && E.Count &&
        R.ProofCount && R.ElemSize <= E.ElemSize &&
        countLE(R.ProofCount, E.Count, At)) {
      LE = true;
      return true;
    }
    return false;
  }

  std::string prove(Value *P, const Requirement &RIn, CallBase &At,
                    unsigned Depth) {
    Requirement R = RIn;
    if (!R.CStr && !R.ConstBytes && R.ProofCount)
      if (auto *CI = dyn_cast<ConstantInt>(R.ProofCount))
        R.ConstBytes = CI->getZExtValue() * R.ElemSize;
    const DataLayout &DL = At.getDataLayout();
    int64_t Off = 0;
    Value *PV = resolveSlot(P, DL);
    Value *Base = GetPointerBaseWithConstantOffset(PV, Off, DL);
    bool NonNullOK = !R.NonNull || isKnownNonZero(PV, SimplifyQuery(DL));
    bool AlignOK =
        R.Align <= 1 || PV->getPointerAlignment(DL).value() >= R.Align;
    for (auto &[Name, Fn] : Sources) {
      SmallVector<ProvedExtent, 2> Ext;
      Fn(Base, At, Ext);
      for (const ProvedExtent &E : Ext) {
        bool LE;
        if (coversAt(E, R, Off, At, LE) && (NonNullOK || E.NonNull) &&
            (AlignOK ||
             (Off >= 0 && E.Align >= R.Align && Off % R.Align == 0))) {
          ViaLE += LE && Depth == 0;
          return Name;
        }
      }
    }
    auto *A = dyn_cast<Argument>(Base);
    if (!Callers || Depth || Off != 0 || !A)
      return "";
    Function *F = A->getParent();
    if (!F->hasLocalLinkage() || F->isVarArg() || F->use_empty())
      return "";
    for (const Use &U : F->uses()) {
      auto *CB = dyn_cast<CallBase>(U.getUser());
      if (!CB || !CB->isCallee(&U) ||
          CB->getFunctionType() != F->getFunctionType())
        return "";
    }
    for (const Use &U : F->uses()) {
      auto *CB = cast<CallBase>(U.getUser());
      Requirement RC = R;
      if (R.ProofCount && !isa<ConstantInt>(R.ProofCount)) {
        auto *NA = dyn_cast<Argument>(stripCount(R.ProofCount));
        if (!NA || NA->getParent() != F)
          return "";
        RC.Count = CB->getArgOperand(NA->getArgNo());
        RC.ProofCount = resolveSlot(RC.Count, DL);
      }
      if (prove(CB->getArgOperand(A->getArgNo()), RC, *CB, Depth + 1).empty())
        return "";
    }
    return "caller";
  }
};
} // namespace

PreservedAnalyses CheriSafetyClaimsPass::runLTO(Module &M) {
  SmallVector<CallInst *, 16> Pending;
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      if (I.getMetadata(ClaimReqMD) && memannot::isMemClaim(&I))
        Pending.push_back(cast<CallInst>(&I));
  // Item 3 piece 2: assumed source contracts on parameters (C: mem_contract.h
  // through mem-contract-c) that a proved contract may upgrade.
  SmallVector<Argument *, 8> Assumed;
  for (Function &F : M)
    if (At == LTO && !F.isDeclaration())
      for (Argument &A : F.args()) {
        std::optional<memannot::SpanFact> S;
        if (getSpanFromAttrs(F.getAttributes().getParamAttrs(A.getArgNo()), S) &&
            S->Status == memannot::FS_Assumed)
          Assumed.push_back(&A);
      }
  if (Pending.empty() && Assumed.empty())
    return PreservedAnalyses::all();
  // The whole-program contracts, unless the module carries spec records the
  // prover would assume (then no C fact is used at all).
  bool UseC = At != PostInline && !memannot::moduleHasContractSpec(M);
  if (UseC)
    memannot::runCheriContractFacts(M);
  // An assumed span becomes proved when a proved contract covers its extent
  // and every call passes a nonnull (if required), aligned pointer. Its
  // origin becomes "caller" (proved at every call site).
  unsigned Upgraded = 0;
  for (Argument *A : UseC ? Assumed : SmallVector<Argument *, 8>()) {
    Function *F = A->getParent();
    std::optional<memannot::SpanFact> S;
    getSpanFromAttrs(F->getAttributes().getParamAttrs(A->getArgNo()), S);
    Requirement R;
    R.NonNull = S->NonNull;
    R.Align = std::max<uint64_t>(1, S->Align);
    R.ElemSize = S->ElemSize;
    if (S->Extent == memannot::SpanFact::EK_Const) {
      R.ConstBytes = S->N * S->ElemSize;
    } else if ((S->Extent == memannot::SpanFact::EK_Arg ||
                S->Extent == memannot::SpanFact::EK_Bytes) &&
               S->N < F->arg_size()) {
      R.Count = R.ProofCount = F->getArg(S->N);
      if (S->Extent == memannot::SpanFact::EK_Bytes)
        R.ElemSize = 1;
    } else {
      continue; // C strings and other kinds: no contract covers them
    }
    SmallVector<ProvedExtent, 2> Ext;
    cContractExtents(A, Ext);
    bool Ok = any_of(Ext, [&](const ProvedExtent &E) {
      return covers(E, R, 0) && (!R.NonNull || E.NonNull) && E.Align >= R.Align;
    });
    if (!Ok)
      continue;
    memannot::SpanFact NS = *S;
    NS.Status = memannot::FS_Proved;
    NS.Origin = memannot::FO_Caller;
    F->removeParamAttr(A->getArgNo(), memannot::SpanAttr);
    F->addParamAttr(A->getArgNo(),
                    Attribute::get(M.getContext(), memannot::SpanAttr,
                                   memannot::printSpan(NS)));
    ++Upgraded;
  }
  if (!Assumed.empty()) {
    std::string L;
    raw_string_ostream LS(L);
    LS << "cheri-contract-upgrades: " << M.getName()
       << " assumed=" << Assumed.size() << " upgraded=" << Upgraded
       << " c_facts=" << (UseC ? 1 : 0);
    memannot::appendInvalidateStatsLine(LS.str());
  }
  if (Pending.empty())
    return Upgraded ? PreservedAnalyses::none() : PreservedAnalyses::all();
  SmallVector<std::pair<std::string, FactSource>, 6> Sources = {
      {"param", paramSource}, {"alloc", allocSource}, {"ret", retSource}};
  for (auto &E : Extra)
    Sources.push_back(E);
  if (UseC)
    Sources.push_back({"c_contract", cContractSource});

  ClaimProver PV(Sources, /*Callers=*/true);
  unsigned Unproven = 0, UnprovenLib = 0;
  StringMap<unsigned> ProvedBy;
  for (CallInst *C : Pending) {
    MDNode *MD = C->getMetadata(ClaimReqMD);
    auto Int = [&](unsigned I) {
      return mdconst::extract<ConstantInt>(MD->getOperand(I))->getZExtValue();
    };
    Requirement R;
    R.Align = std::max<uint64_t>(1, Int(2));
    R.NonNull = Int(3);
    bool Lib = Int(4);
    // The bytes operand this pass wrote: K, zext(n) * esz (or a shift).
    Value *Bytes = C->getArgOperand(1);
    const APInt *K;
    Value *X;
    if (match(Bytes, m_APInt(K))) {
      R.ConstBytes = K->getZExtValue();
    } else if (match(Bytes, m_Mul(m_Value(X), m_APInt(K)))) {
      R.ElemSize = K->getZExtValue();
      R.Count = X;
    } else if (match(Bytes, m_Shl(m_Value(X), m_APInt(K))) && K->ult(32)) {
      R.ElemSize = uint64_t(1) << K->getZExtValue();
      R.Count = X;
    } else {
      R.ElemSize = 1;
      R.Count = Bytes;
    }
    if (R.Count)
      R.ProofCount = resolveSlot(R.Count, C->getDataLayout());
    Value *P = C->getArgOperand(0);
    std::string ProvedWith = PV.prove(P, R, *C, 0);
    if (ProvedWith.empty()) {
      ++Unproven;
      UnprovenLib += Lib;
      continue;
    }
    // Proved from proved facts: the claim needs no enforcement.
    ++ProvedBy[ProvedWith];
    C->replaceAllUsesWith(P);
    C->eraseFromParent();
  }
  std::string Line;
  raw_string_ostream OS(Line);
  unsigned Proved = Pending.size() - Unproven;
  OS << (At == PostInline ? "cheri-safety-claims-post-inline: "
         : At == LTOLate  ? "cheri-safety-claims-lto-late: "
                          : "cheri-safety-claims-lto: ")
     << M.getName()
     << " pending=" << Pending.size() << " proved=" << Proved
     << " unproven=" << Unproven;
  for (const char *N : {"param", "alloc", "ret", "c_contract", "caller"})
    OS << " proved_" << N << "=" << ProvedBy.lookup(N);
  OS << " via_bound_check=" << PV.ViaLE << " unproven_lib=" << UnprovenLib
     << " c_facts=" << (UseC ? 1 : 0);
  memannot::appendInvalidateStatsLine(OS.str());
  return Proved || Upgraded ? PreservedAnalyses::none()
                            : PreservedAnalyses::all();
}

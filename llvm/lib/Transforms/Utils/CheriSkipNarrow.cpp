//===- CheriSkipNarrow.cpp - Skip per-access narrowing proven unnecessary -===//
//
// LLM-generated research prototype (local branch only; not for upstream).
// See CheriSkipNarrow.h for the annotation contract.
//
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Utils/CheriSkipNarrow.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/IR/Argument.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/ModRef.h"

using namespace llvm;

#define DEBUG_TYPE "cheri-skip-narrow"

STATISTIC(NumAccessNarrow, "Access-narrow calls seen");
STATISTIC(NumSkipped, "Access-narrow calls removed (checked + alloc_inbounds)");
STATISTIC(NumKept, "Access-narrow calls kept (no proof, or skipping disabled)");
STATISTIC(NumCLowered, "C __mem_checked_narrow calls lowered");
STATISTIC(NumCParams, "C mem.alloc_inbounds parameter annotations lowered");

static cl::opt<bool> EnableSkipNarrow(
    "cheri-skip-narrow", cl::init(true), cl::Hidden,
    cl::desc("Remove !cheri.access_narrow capability narrowing proven "
             "redundant by a \"mem.checked\" bundle and mem.alloc_inbounds "
             "(default on; =false is the stronger keep-all-narrows mode)"));

static const char *const CheckedTag = "mem.checked";

static bool isAllocInboundsBase(const Value *V) {
  // Propagate through inbounds GEPs to the root.
  for (unsigned Depth = 0; Depth < 16; ++Depth) {
    if (const auto *A = dyn_cast<Argument>(V))
      return A->getParent()->getAttributes().hasParamAttr(
          A->getArgNo(), "mem.alloc_inbounds");
    if (const auto *I = dyn_cast<Instruction>(V))
      if (I->getMetadata("mem.alloc_inbounds"))
        return true;
    if (const auto *GEP = dyn_cast<GEPOperator>(V)) {
      if (!GEP->isInBounds())
        return false;
      V = GEP->getPointerOperand();
      continue;
    }
    return false;
  }
  return false;
}

// ---------------------------------------------------------------------------
// M3.3 conversion narrows (LLM-generated). rustc emits a raw->typed conversion
// (from_raw_parts, &*p, Box::from_raw, C return values, ...) as
//   %q = llvm.cheri.cap.bounds.set(%p, bytes), !cheri.contract_narrow, !mem.alloc_inbounds
// The narrow is redundant -- *discharged* -- when %p is provably bounded to one
// allocation already (allocation-level threat model): then %q is replaced by %p.
// Proof sources (rustc-proven only; a stated `requires` is not one):
//  - an argument with "mem.alloc_inbounds" (typed Rust-ABI parameter),
//  - an instruction rustc tagged !mem.alloc_inbounds (access/entry/conversion
//    narrows, trusted call results),
//  - an alloca or a global variable (bounded by the CHERI backend / capreloc),
// propagated through GEPs, phis, selects and bounds-preserving cheri intrinsics.
// Loads and untagged call results are never proofs.
// ---------------------------------------------------------------------------
STATISTIC(NumContractSeen, "Conversion narrows seen");
STATISTIC(NumContractDischarged, "Conversion narrows discharged from provenance");

static cl::opt<bool> EnableContractDischarge(
    "cheri-contract-discharge", cl::init(true), cl::Hidden,
    cl::desc("Remove !cheri.contract_narrow conversion narrows whose operand is "
             "provably allocation-bounded (also off with -cheri-skip-narrow=false)"));

static bool isAllocBoundedCap(const Value *V, SmallPtrSetImpl<const Value *> &Seen,
                              unsigned Depth) {
  if (Depth > 32)
    return false;
  V = V->stripPointerCasts();
  if (!Seen.insert(V).second)
    return true; // a cycle through phis: optimistic, every other input is checked
  if (const auto *A = dyn_cast<Argument>(V))
    return A->getParent()->getAttributes().hasParamAttr(A->getArgNo(),
                                                        "mem.alloc_inbounds");
  if (isa<AllocaInst>(V) || isa<GlobalVariable>(V))
    return true;
  if (const auto *I = dyn_cast<Instruction>(V))
    if (I->getMetadata("mem.alloc_inbounds"))
      return true;
  if (const auto *GEP = dyn_cast<GEPOperator>(V))
    return isAllocBoundedCap(GEP->getPointerOperand(), Seen, Depth + 1);
  if (const auto *PN = dyn_cast<PHINode>(V)) {
    for (const Value *In : PN->incoming_values())
      if (!isAllocBoundedCap(In, Seen, Depth + 1))
        return false;
    return true;
  }
  if (const auto *SI = dyn_cast<SelectInst>(V))
    return isAllocBoundedCap(SI->getTrueValue(), Seen, Depth + 1) &&
           isAllocBoundedCap(SI->getFalseValue(), Seen, Depth + 1);
  if (const auto *II = dyn_cast<IntrinsicInst>(V)) {
    switch (II->getIntrinsicID()) {
    case Intrinsic::cheri_cap_address_set:
    case Intrinsic::cheri_cap_offset_set:
    case Intrinsic::ptrmask:
      return isAllocBoundedCap(II->getArgOperand(0), Seen, Depth + 1);
    case Intrinsic::cheri_cap_bounds_set:
    case Intrinsic::cheri_cap_bounds_set_exact:
      // The result of setbounds is itself allocation-bounded (bounds have been
      // established). A later contract_narrow on a GEP of it is redundant under
      // the allocation-level threat model. Do NOT look through to the operand:
      // that may be an untrusted alloc/load, but the setbounds result is not.
      return true;
    default:
      return false;
    }
  }
  return false;
}

/// Discharge the conversion narrows of F. Returns whether anything changed.
static bool dischargeContractNarrows(Function &F) {
  SmallVector<IntrinsicInst *, 8> ToRemove;
  for (BasicBlock &BB : F)
    for (Instruction &I : BB) {
      auto *II = dyn_cast<IntrinsicInst>(&I);
      if (!II || !II->getMetadata("cheri.contract_narrow"))
        continue;
      Intrinsic::ID ID = II->getIntrinsicID();
      if (ID != Intrinsic::cheri_cap_bounds_set &&
          ID != Intrinsic::cheri_cap_bounds_set_exact)
        continue;
      ++NumContractSeen;
      SmallPtrSet<const Value *, 16> Seen;
      Seen.insert(II); // a phi cycle back through the narrow itself proves nothing
      if (isAllocBoundedCap(II->getArgOperand(0), Seen, 0))
        ToRemove.push_back(II);
    }
  for (IntrinsicInst *II : ToRemove) {
    LLVM_DEBUG(dbgs() << "cheri-contract-discharge: removing " << *II << "\n");
    II->replaceAllUsesWith(II->getArgOperand(0));
    II->eraseFromParent();
    ++NumContractDischarged;
  }
  return !ToRemove.empty();
}

PreservedAnalyses CheriContractDischargePass::run(Function &F,
                                                  FunctionAnalysisManager &) {
  if (!EnableSkipNarrow || !EnableContractDischarge || !dischargeContractNarrows(F))
    return PreservedAnalyses::all();
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

/// The "mem.checked"(B, L) bundle, if present and consistent with the narrow.
static bool hasConsistentChecked(const CallBase &CB) {
  auto B = CB.getOperandBundle(CheckedTag);
  if (!B || B->Inputs.size() != 2)
    return false;
  return B->Inputs[0].get() == CB.getArgOperand(0) &&
         B->Inputs[1].get() == CB.getArgOperand(1);
}

PreservedAnalyses CheriSkipNarrowPass::run(Function &F,
                                           FunctionAnalysisManager &) {
  bool Discharged =
      EnableSkipNarrow && EnableContractDischarge && dischargeContractNarrows(F);
  SmallVector<IntrinsicInst *, 8> ToRemove, ToStrip;
  for (BasicBlock &BB : F)
    for (Instruction &I : BB) {
      auto *II = dyn_cast<IntrinsicInst>(&I);
      if (!II)
        continue;
      Intrinsic::ID ID = II->getIntrinsicID();
      if (ID != Intrinsic::cheri_cap_bounds_set &&
          ID != Intrinsic::cheri_cap_bounds_set_exact)
        continue;
      if (!II->getMetadata("cheri.access_narrow"))
        continue; // allocation-level or user bounds: never touched
      ++NumAccessNarrow;
      // Only a narrow that duplicates a retained software check is redundant.
      // A narrow without the bundle may be the sole check (rustc `elide`).
      bool Proven = hasConsistentChecked(*II) &&
                    (II->getMetadata("mem.alloc_inbounds") ||
                     isAllocInboundsBase(II->getArgOperand(0)));
      if (EnableSkipNarrow && Proven) {
        ToRemove.push_back(II);
      } else {
        ++NumKept;
        if (II->getOperandBundle(CheckedTag))
          ToStrip.push_back(II);
      }
    }
  for (IntrinsicInst *II : ToRemove) {
    LLVM_DEBUG(dbgs() << "cheri-skip-narrow: removing " << *II << "\n");
    II->replaceAllUsesWith(II->getArgOperand(0));
    II->eraseFromParent();
    ++NumSkipped;
  }
  if (!ToStrip.empty()) {
    LLVMContext &Ctx = F.getContext();
    uint32_t Tag = Ctx.getOrInsertBundleTag(CheckedTag)->getValue();
    for (IntrinsicInst *II : ToStrip) {
      CallBase *New = CallBase::removeOperandBundle(II, Tag, II->getIterator());
      New->copyMetadata(*II);
      New->setMetadata(CheckedTag, MDNode::get(Ctx, {}));
      New->takeName(II);
      II->replaceAllUsesWith(New);
      II->eraseFromParent();
    }
  }
  if (ToRemove.empty() && ToStrip.empty() && !Discharged)
    return PreservedAnalyses::all();
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

/// The string a llvm.var.annotation call carries, if it is a constant global.
static StringRef annotationString(const CallBase &CB) {
  const Value *S = CB.getArgOperand(1)->stripPointerCasts();
  if (const auto *GV = dyn_cast<GlobalVariable>(S))
    if (GV->hasInitializer())
      if (const auto *CDA = dyn_cast<ConstantDataArray>(GV->getInitializer()))
        if (CDA->isCString())
          return CDA->getAsCString();
  return {};
}

PreservedAnalyses MemAnnotateCPass::run(Function &F,
                                        FunctionAnalysisManager &) {
  SmallVector<CallBase *, 8> Narrows;
  SmallVector<IntrinsicInst *, 4> Annots;
  for (BasicBlock &BB : F)
    for (Instruction &I : BB) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
        if (II->getIntrinsicID() == Intrinsic::var_annotation &&
            annotationString(*II) == "mem.alloc_inbounds")
          Annots.push_back(II);
        continue;
      }
      Function *Callee = CB->getCalledFunction();
      if (Callee && Callee->getName() == "__mem_checked_narrow" &&
          CB->arg_size() == 2 && CB->getType()->isPointerTy() &&
          CB->getArgOperand(0)->getType() == CB->getType() &&
          CB->getArgOperand(1)->getType()->isIntegerTy())
        Narrows.push_back(CB);
    }
  if (Narrows.empty() && Annots.empty())
    return PreservedAnalyses::all();

  // Parameter annotations: clang spills a parameter to an alloca and puts
  // llvm.var.annotation on the alloca. Move the fact to the argument.
  for (IntrinsicInst *II : Annots) {
    Value *Slot = II->getArgOperand(0)->stripPointerCasts();
    Argument *Arg = nullptr;
    for (User *U : Slot->users())
      if (auto *SI = dyn_cast<StoreInst>(U))
        if (SI->getPointerOperand() == Slot)
          if (auto *A = dyn_cast<Argument>(SI->getValueOperand())) {
            if (Arg && Arg != A) {
              Arg = nullptr; // ambiguous: drop the fact
              break;
            }
            Arg = A;
          }
    if (Arg && Arg->getType()->isPointerTy()) {
      F.addParamAttr(Arg->getArgNo(),
                     Attribute::get(F.getContext(), "mem.alloc_inbounds"));
      ++NumCParams;
    }
    II->eraseFromParent();
  }

  LLVMContext &Ctx = F.getContext();
  for (CallBase *CB : Narrows) {
    Value *Base = CB->getArgOperand(0);
    Value *Len = CB->getArgOperand(1);
    auto *PT = cast<PointerType>(Base->getType());
    Value *Repl = Base;
    if (PT->getAddressSpace() != 0) {
      // CHERI purecap: a capability narrow the retained C check makes
      // redundant when the base is alloc_inbounds.
      IRBuilder<> B(CB);
      Function *Decl = Intrinsic::getOrInsertDeclaration(
          F.getParent(), Intrinsic::cheri_cap_bounds_set, {Len->getType()});
      OperandBundleDef Bundle(CheckedTag, std::vector<Value *>{Base, Len});
      CallInst *N = B.CreateCall(Decl, {Base, Len}, {Bundle});
      N->setMetadata("cheri.access_narrow", MDNode::get(Ctx, {}));
      Repl = N;
    }
    // Elsewhere (e.g. a Fil-C-style or plain target) the narrow is the
    // identity; the C-level check stays in the source.
    CB->replaceAllUsesWith(Repl);
    CB->eraseFromParent();
    ++NumCLowered;
  }
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

//===----------------------------------------------------------------------===//
// M3.1: C header mirror of the Rust type contracts (mem_contract.h).
//===----------------------------------------------------------------------===//

STATISTIC(NumContracts, "C mem.contract annotations lowered");

static cl::opt<bool> ContractSpatialOnly(
    "mem-contract-spatial-only", cl::init(false), cl::Hidden,
    cl::desc("Lower only the spatial (CHERI-enforceable) part of each "
             "mem.contract; drop the ownership fact (mem.own). RC-64: the "
             "trusted standard attributes are never emitted"));

namespace {
enum class CKind { Slice, SliceMut, Ref, RefMut, Box, CStr, Keep, RetBorrows, ChecksTag };

struct Contract {
  CKind Kind;
  SmallVector<uint64_t, 4> Args; // as written in C (1-based, 0 = return)
  // [LLM-generated] ABI u0.2 5.5: allocator family of an ownership form
  // (RS_BOX: "__rust_alloc"; RS_OWN(p, T, fam): a C allocator), a string
  // argument after the integers. Empty: none written.
  std::string Family;
};

// [LLM-generated] RC-63: the annotation names of mem_contract.h. Spatial
// contracts are "mem.span.<kind>", ownership modifiers "mem.own.<kind>"
// (temporal ABI t0.2 3.1: box = consume, keep = retain, ret_borrows =
// borrowed). The old "mem.contract.<kind>" names are read for one release.
std::optional<CKind> parseSpanKind(StringRef S) {
  return StringSwitch<std::optional<CKind>>(S)
      .Case("slice", CKind::Slice)
      .Case("slice_mut", CKind::SliceMut)
      .Case("ref", CKind::Ref)
      .Case("ref_mut", CKind::RefMut)
      .Case("cstr", CKind::CStr)
      .Case("checks_tag", CKind::ChecksTag)
      .Default(std::nullopt);
}

std::optional<CKind> parseOwnKind(StringRef S) {
  return StringSwitch<std::optional<CKind>>(S)
      .Case("consume", CKind::Box)
      .Case("retain", CKind::Keep)
      .Case("borrowed", CKind::RetBorrows)
      .Default(std::nullopt);
}

std::optional<CKind> parseKind(StringRef S) {
  return StringSwitch<std::optional<CKind>>(S)
      .Case("slice", CKind::Slice)
      .Case("slice_mut", CKind::SliceMut)
      .Case("ref", CKind::Ref)
      .Case("ref_mut", CKind::RefMut)
      .Case("box", CKind::Box)
      .Case("cstr", CKind::CStr)
      .Case("keep", CKind::Keep)
      .Case("ret_borrows", CKind::RetBorrows)
      .Case("checks_tag", CKind::ChecksTag)
      .Default(std::nullopt);
}

const char *kindName(CKind K) {
  switch (K) {
  case CKind::Slice: return "slice";
  case CKind::SliceMut: return "slice_mut";
  case CKind::Ref: return "ref";
  case CKind::RefMut: return "ref_mut";
  case CKind::Box: return "box";
  case CKind::CStr: return "cstr";
  case CKind::Keep: return "keep";
  case CKind::RetBorrows: return "ret_borrows";
  case CKind::ChecksTag: return "checks_tag";
  }
  llvm_unreachable("kind");
}

unsigned expectedArgs(CKind K) {
  switch (K) {
  case CKind::Slice:
  case CKind::SliceMut: return 4; // ip, ilen, size, align
  case CKind::Ref:
  case CKind::RefMut:
  case CKind::Box: return 3; // ip, size, align
  case CKind::CStr:
  case CKind::Keep:
  case CKind::RetBorrows: return 1; // ip
  case CKind::ChecksTag: return 4; // ip, tag offset, tag size, expected value
  }
  llvm_unreachable("kind");
}

std::optional<StringRef> annotString(Value *V) {
  auto *GV = dyn_cast<GlobalVariable>(V->stripPointerCasts());
  if (!GV || !GV->hasInitializer())
    return std::nullopt;
  auto *CDA = dyn_cast<ConstantDataArray>(GV->getInitializer());
  if (!CDA || !CDA->isCString())
    return std::nullopt;
  return CDA->getAsCString();
}

// Adds attribute A at LLVM attribute index Idx (ReturnIndex or a param).
void addAt(Function &F, unsigned ArgNoOrRet, bool IsRet, Attribute A) {
  if (IsRet)
    F.addRetAttr(A);
  else
    F.addParamAttr(ArgNoOrRet, A);
}
} // namespace

PreservedAnalyses MemContractCPass::run(Module &M, ModuleAnalysisManager &) {
  GlobalVariable *GA = M.getGlobalVariable("llvm.global.annotations");
  if (!GA || !GA->hasInitializer())
    return PreservedAnalyses::all();
  auto *Arr = dyn_cast<ConstantArray>(GA->getInitializer());
  if (!Arr)
    return PreservedAnalyses::all();
  LLVMContext &Ctx = M.getContext();

  MapVector<Function *, SmallVector<Contract, 4>> PerFn;
  SmallVector<Constant *, 8> Kept;
  for (Use &U : Arr->operands()) {
    auto *E = cast<Constant>(U.get());
    auto *CS = dyn_cast<ConstantStruct>(E);
    std::optional<StringRef> Str =
        CS && CS->getNumOperands() >= 5 ? annotString(CS->getOperand(1))
                                        : std::nullopt;
    std::optional<CKind> K;
    if (Str && Str->starts_with(memannot::SpanAnnotPrefix)) {
      K = parseSpanKind(Str->drop_front(memannot::SpanAnnotPrefix.size()));
    } else if (Str && Str->starts_with(memannot::OwnAnnotPrefix)) {
      K = parseOwnKind(Str->drop_front(memannot::OwnAnnotPrefix.size()));
    } else if (Str && Str->starts_with(memannot::LegacyContractAnnotPrefix)) {
      memannot::noteLegacyRead(memannot::LS_ContractAnnot);
      K = parseKind(
          Str->drop_front(memannot::LegacyContractAnnotPrefix.size()));
    } else {
      Kept.push_back(E);
      continue;
    }
    auto *F = dyn_cast<Function>(CS->getOperand(0)->stripPointerCasts());
    if (!F || !K) {
      Ctx.emitError("mem.contract: unknown contract '" + *Str + "'");
      continue;
    }
    Contract C{*K, {}};
    if (auto *AG = dyn_cast<GlobalVariable>(
            CS->getOperand(4)->stripPointerCasts()))
      if (Constant *AI = AG->getInitializer()) {
        // An all-zero args struct (e.g. RS_RET_CSTR's {i32 0}) folds to
        // zeroinitializer, so read elements generically.
        unsigned N = 0;
        if (auto *ST = dyn_cast<StructType>(AI->getType()))
          N = ST->getNumElements();
        for (unsigned I = 0; I < N; ++I) {
          Constant *E = AI->getAggregateElement(I);
          if (auto *CI = dyn_cast_or_null<ConstantInt>(E))
            C.Args.push_back(CI->getZExtValue());
          else if (E && E->getType()->isPointerTy())
            if (std::optional<StringRef> FS = annotString(E))
              C.Family = FS->str();
        }
      }
    if (C.Args.size() != expectedArgs(*K)) {
      Ctx.emitError(*Str + " on " + F->getName() + ": expected " +
                    Twine(expectedArgs(*K)) + " integer arguments");
      continue;
    }
    PerFn[F].push_back(std::move(C));
  }
  if (PerFn.empty())
    return PreservedAnalyses::all();

  bool Trusted = !ContractSpatialOnly;
  for (auto &KV : PerFn) {
    Function *F = KV.first;
    auto &Cs = KV.second;
    FunctionType *FT = F->getFunctionType();
    bool HasChecksTag = false;
    for (const Contract &C : Cs)
      if (C.Kind == CKind::ChecksTag)
        HasChecksTag = true;
    std::string Canon;
    auto badIdx = [&](const Twine &Why) {
      Ctx.emitError("mem.contract on " + F->getName() + ": " + Why);
    };
    for (const Contract &C : Cs) {
      uint64_t Ip = C.Args[0];
      bool IsRet = Ip == 0;
      unsigned ArgNo = IsRet ? 0 : Ip - 1;
      Type *PT = IsRet ? FT->getReturnType()
                       : (ArgNo < FT->getNumParams() ? FT->getParamType(ArgNo)
                                                     : nullptr);
      if (!PT || !PT->isPointerTy()) {
        badIdx(Twine(kindName(C.Kind)) + " index " + Twine(Ip) +
               " is not a pointer parameter/return");
        continue;
      }
      if (!Canon.empty())
        Canon += ";";
      Canon += kindName(C.Kind);
      Canon += "(";
      Canon += IsRet ? std::string("ret") : std::to_string(ArgNo);
      if (C.Kind == CKind::ChecksTag) {
        // M4.0 typed accessor: the function reads the tag at (param + off,
        // size bytes) and returns its typed pointer only when it equals the
        // expected value (else NULL / trap). A claim about the body, verified
        // by mc-check --verify-tag; no IR facts.
        Canon += "," + std::to_string(C.Args[1]) + "," +
                 std::to_string(C.Args[2]) + "," + std::to_string(C.Args[3]) +
                 ")";
        continue;
      }
      if (C.Kind == CKind::Keep || C.Kind == CKind::RetBorrows) {
        Canon += ")";
        continue; // modifiers: census only (RC-64: no captures claim)
      }
      ++NumContracts;
      bool IsSlice = C.Kind == CKind::Slice || C.Kind == CKind::SliceMut;
      bool IsMut = C.Kind == CKind::SliceMut || C.Kind == CKind::RefMut;
      uint64_t Size = 0, Align = 1;
      std::optional<unsigned> LenNo;
      if (IsSlice) {
        uint64_t Il = C.Args[1];
        if (Il == 0 || Il - 1 >= FT->getNumParams() ||
            !FT->getParamType(Il - 1)->isIntegerTy()) {
          badIdx("slice length index " + Twine(Il) +
                 " is not an integer parameter");
          continue;
        }
        LenNo = Il - 1;
        Size = C.Args[2];
        Align = C.Args[3];
        Canon += "," + std::to_string(*LenNo);
      } else if (C.Kind != CKind::CStr) {
        Size = C.Args[1];
        Align = C.Args[2];
      }
      if (C.Kind != CKind::CStr)
        Canon += "," + std::to_string(Size) + "," + std::to_string(Align);
      Canon += ")";

      // RC-64 (spatial ABI s0.3 rule 4): a C contract is a source annotation
      // the caller must establish, so it is an assumed fact and may only add
      // protection. It becomes our own "mem.span" (extent, nullness and
      // alignment live in the span) and, for a box, an assumed "mem.own";
      // no standard attribute LLVM would trust (nonnull, align,
      // dereferenceable, range, noundef, noalias, readonly, nofree,
      // captures) and no "mem.alloc_inbounds", which let the late pass skip
      // narrows.
      memannot::SpanFact Span;
      Span.Access = IsMut ? 3 : 1;
      Span.NonNull = !(IsRet && HasChecksTag);
      Span.OrNull = !Span.NonNull;
      Span.Status = memannot::FS_Assumed;
      Span.Origin = memannot::FO_Src;
      Span.Align = Align > 1 && isPowerOf2_64(Align) ? Align : 0;
      bool HasSpan = true;
      if (C.Kind == CKind::CStr) {
        Span.Extent = memannot::SpanFact::EK_CStr;
        Span.ElemSize = 1;
        Span.Align = 0;
      } else if (IsSlice) {
        Span.Extent = memannot::SpanFact::EK_Arg;
        Span.N = *LenNo;
        Span.ElemSize = Size;
      } else if (C.Kind == CKind::Box || IsRet) {
        // A box is freed by its owner through this pointer, and a returned
        // reference may be null-checked by the caller: ownership only / no
        // extent (as before, when they got no dereferenceable either).
        HasSpan = false;
      } else {
        Span.Extent = memannot::SpanFact::EK_Const;
        Span.N = 1;
        Span.ElemSize = Size;
        HasSpan = Size > 0;
      }
      if (HasSpan)
        addAt(*F, ArgNo, IsRet,
              Attribute::get(Ctx, memannot::SpanAttr,
                             memannot::printSpan(Span)));
      if (!Trusted || C.Kind != CKind::Box)
        continue;
      // RC-63: ownership as an assumed "mem.own" (temporal ABI t0.2 3.1; was
      // "alloc-family"): the callee consumes a Box parameter, the caller owns
      // a Box return. Assumed: it only adds may-free clears.
      memannot::OwnFact O;
      O.K = IsRet ? memannot::OwnFact::K_Own : memannot::OwnFact::K_Consume;
      // The family comes from the header form (RS_BOX names "__rust_alloc",
      // RS_OWN names a C allocator). An old header wrote none; its RS_BOX
      // meant a Rust Box, so "__rust_alloc" stays the default.
      O.Family = C.Family.empty() ? "__rust_alloc" : C.Family;
      O.Status = memannot::FS_Assumed;
      O.Origin = memannot::FO_Src;
      addAt(*F, ArgNo, IsRet,
            Attribute::get(Ctx, memannot::OwnAttr, memannot::printOwn(O)));
    }
    F->addFnAttr("mem.contract", Canon);
  }

  // Drop the consumed annotation entries (and the array if now empty).
  SmallSetVector<GlobalVariable *, 8> MaybeDead;
  for (Use &U : Arr->operands())
    if (auto *CS = dyn_cast<ConstantStruct>(U.get()))
      for (unsigned I : {1u, 2u, 4u})
        if (I < CS->getNumOperands())
          if (auto *G = dyn_cast<GlobalVariable>(
                  CS->getOperand(I)->stripPointerCasts()))
            MaybeDead.insert(G);
  if (Kept.empty()) {
    GA->eraseFromParent();
  } else {
    auto *NewTy = ArrayType::get(Arr->getType()->getElementType(), Kept.size());
    auto *NewGA = new GlobalVariable(M, NewTy, GA->isConstant(),
                                     GA->getLinkage(),
                                     ConstantArray::get(NewTy, Kept), "",
                                     GA, GA->getThreadLocalMode(),
                                     GA->getAddressSpace());
    NewGA->setSection(GA->getSection());
    NewGA->takeName(GA);
    GA->eraseFromParent();
  }
  for (GlobalVariable *G : MaybeDead) {
    G->removeDeadConstantUsers();
    if (G->use_empty() && G->getSection() == "llvm.metadata" &&
        G->hasLocalLinkage())
      G->eraseFromParent();
  }
  return PreservedAnalyses::none();
}

bool llvm::cheriSkipNarrowEnabled() { return EnableSkipNarrow; }
bool llvm::cheriContractDischargeEnabled() { return EnableContractDischarge; }

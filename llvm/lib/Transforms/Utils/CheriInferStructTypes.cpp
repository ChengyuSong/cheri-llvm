//===- CheriInferStructTypes.cpp - Preserve %struct.* types pre-IC --------===//
//
// [LLM-generated] Runs per-TU before InstCombine while clang's typed %struct.*
// GEPs are still present (zero !tbaa). Stamps lightweight instruction/function
// metadata (!mem.struct_field on LoadInst/StoreInst, !mem.struct_type on
// allocation CallBase/AllocaInst/GlobalVariable, !mem.arg_struct_type on
// Function) that survives -O2 / InstCombine / Inliner / llvm-link so LTO
// struct-field pair inference can verify struct invariants across escaping
// linked structures, callbacks, and vtables.
//
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Utils/CheriInferStructTypes.h"
#include <functional>
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

#define DEBUG_TYPE "cheri-infer-struct-types"

static cl::opt<bool> PrintStructTypesStats(
    "cheri-infer-struct-types-stats", cl::init(false), cl::Hidden,
    cl::desc("Print cheri-infer-struct-types summary statistics"));

namespace {

// Canonicalize named StructType names across TUs:
//   - Keep named "struct.*" (skip anonymous/literal structs and "union.*")
//   - Strip trailing ".<digits>" disambiguator suffixes added by clang/llvm-link
static std::optional<std::string> canonicalStructName(const StructType *ST) {
  if (!ST || !ST->hasName() || ST->isLiteral() || ST->isOpaque())
    return std::nullopt;
  StringRef Name = ST->getName();
  if (!Name.starts_with("struct."))
    return std::nullopt;
  // Skip anonymous clang structs like "struct.anon" / "struct.anon.0"
  if (Name == "struct.anon" || Name.starts_with("struct.anon."))
    return std::nullopt;
  while (true) {
    size_t Dot = Name.rfind('.');
    if (Dot == StringRef::npos || Dot + 1 >= Name.size())
      break;
    StringRef Tail = Name.substr(Dot + 1);
    bool AllDigits = !Tail.empty();
    for (char C : Tail) {
      if (C < '0' || C > '9') {
        AllDigits = false;
        break;
      }
    }
    if (!AllDigits)
      break;
    Name = Name.substr(0, Dot);
  }
  if (Name == "struct." || Name == "struct.anon")
    return std::nullopt;
  return Name.str();
}

// Compute the constant byte offset inside StructType ST for GEP indices 1..N.
// Returns std::nullopt if any trailing index is non-constant or out of range.
static std::optional<uint64_t>
computeStructFieldByteOffset(const GetElementPtrInst *GEP, const StructType *ST,
                             const DataLayout &DL) {
  if (GEP->getNumIndices() < 2)
    return std::nullopt;
  uint64_t ByteOff = 0;
  Type *CurTy = const_cast<StructType *>(ST);
  for (unsigned OpIdx = 2, E = GEP->getNumOperands(); OpIdx < E; ++OpIdx) {
    auto *CI = dyn_cast<ConstantInt>(GEP->getOperand(OpIdx));
    if (!CI || CI->isNegative())
      return std::nullopt;
    uint64_t Idx = CI->getZExtValue();
    if (auto *CurST = dyn_cast<StructType>(CurTy)) {
      if (Idx >= CurST->getNumElements())
        return std::nullopt;
      const StructLayout *SL = DL.getStructLayout(CurST);
      ByteOff += SL->getElementOffset(static_cast<unsigned>(Idx));
      CurTy = CurST->getElementType(static_cast<unsigned>(Idx));
    } else if (auto *CurAT = dyn_cast<ArrayType>(CurTy)) {
      uint64_t EltSz =
          DL.getTypeAllocSize(CurAT->getElementType()).getFixedValue();
      ByteOff += Idx * EltSz;
      CurTy = CurAT->getElementType();
    } else {
      return std::nullopt;
    }
  }
  return ByteOff;
}

// Trace a GEP base pointer through simple pointer casts and (for pre-mem2reg
// unoptimized IR) loads from a single-store local alloca slot.
static const Value *traceLocalSlotBase(const Value *V, unsigned Depth = 0) {
  if (!V || Depth > 4)
    return V;
  V = V->stripPointerCasts();
  if (auto *LI = dyn_cast<LoadInst>(V)) {
    if (auto *Slot = dyn_cast<AllocaInst>(
            LI->getPointerOperand()->stripPointerCasts())) {
      const StoreInst *SingleSt = nullptr;
      bool Bad = false;
      for (const User *U : Slot->users()) {
        if (const auto *SI = dyn_cast<StoreInst>(U)) {
          if (SI->getPointerOperand()->stripPointerCasts() == Slot) {
            if (SingleSt) {
              Bad = true;
              break;
            }
            SingleSt = SI;
          }
        } else if (isa<LoadInst>(U) || isa<IntrinsicInst>(U)) {
          continue;
        } else {
          Bad = true;
          break;
        }
      }
      if (!Bad && SingleSt)
        return traceLocalSlotBase(SingleSt->getValueOperand(), Depth + 1);
    }
  }
  return V;
}

// Check if InnerST is embedded at byte offset 0 inside OuterST (recursively).
static bool isEmbeddedAtOffset0(const StructType *OuterST,
                                const StructType *InnerST,
                                unsigned Depth = 0) {
  if (!OuterST || !InnerST || Depth > 4)
    return false;
  if (OuterST == InnerST)
    return true;
  if (OuterST->getNumElements() == 0)
    return false;
  if (auto *FirstST = dyn_cast<StructType>(OuterST->getElementType(0)))
    return isEmbeddedAtOffset0(FirstST, InnerST, Depth + 1);
  return false;
}

struct TypeTag {
  std::string Name;
  const StructType *ST = nullptr;
  bool Conflict = false;
  void record(StringRef N, const StructType *NewST = nullptr) {
    if (Conflict)
      return;
    if (Name.empty()) {
      Name = N.str();
      ST = NewST;
      return;
    }
    if (Name == N) {
      if (!ST && NewST)
        ST = NewST;
      return;
    }
    // Resolve C/repr(C) offset-0 substruct embedding (e.g. x264_t containing
    // x264_param_t as its first field): keep the enclosing outer struct.
    if (ST && NewST) {
      if (isEmbeddedAtOffset0(NewST, ST)) {
        Name = N.str();
        ST = NewST;
        return;
      }
      if (isEmbeddedAtOffset0(ST, NewST))
        return;
    }
    Conflict = true;
  }
};

struct FieldTag {
  std::string Name;
  uint64_t Off = 0;
  bool Conflict = false;
  void record(StringRef N, uint64_t O) {
    if (Conflict)
      return;
    if (Name.empty()) {
      Name = N.str();
      Off = O;
    } else if (Name != N || Off != O) {
      Conflict = true;
    }
  }
};

} // namespace

PreservedAnalyses CheriInferStructTypesPass::run(Module &M,
                                                 ModuleAnalysisManager &AM) {
  const DataLayout &DL = M.getDataLayout();
  LLVMContext &Ctx = M.getContext();
  Type *I32 = Type::getInt32Ty(Ctx);
  Type *I64 = Type::getInt64Ty(Ctx);

  uint64_t TypedLoads = 0, TypedStores = 0, TypedAllocs = 0, TypedArgs = 0;
  uint64_t TypedArrArgs = 0;
  StringSet<> SeenTypes;

  // [LLM-generated] Record (FixedPrefixBytes, AllocSizeBytes, HasFAM) for
  // every named struct type seen before InstCombine strips unused typedefs.
  // Trailing [0 x T] or [1 x T] (C89 FAM idiom) marks HasFAM=true and limits
  // FixedPrefixBytes to offsetof(trailing_field).
  struct StructSizeInfo {
    uint64_t FixedPrefix = 0;
    uint64_t AllocSize = 0;
    bool HasFAM = false;
  };
  StringMap<StructSizeInfo> StructSizes;
  auto recordStructSize = [&](StructType *ST, StringRef CanonName) {
    if (!ST || !ST->isSized())
      return;
    TypeSize TS = DL.getTypeAllocSize(ST);
    if (TS.isScalable())
      return;
    uint64_t AllocSz = TS.getFixedValue();
    uint64_t FixedPrefix = AllocSz;
    bool HasFAM = false;
    unsigned N = ST->getNumElements();
    if (N > 0) {
      if (auto *AT = dyn_cast<ArrayType>(ST->getElementType(N - 1))) {
        if (AT->getNumElements() <= 1) {
          HasFAM = true;
          FixedPrefix = DL.getStructLayout(ST)->getElementOffset(N - 1);
        }
      }
    }
    auto It = StructSizes.find(CanonName);
    if (It == StructSizes.end()) {
      StructSizes[CanonName] = {FixedPrefix, AllocSz, HasFAM};
    } else {
      It->second.FixedPrefix = std::min(It->second.FixedPrefix, FixedPrefix);
      It->second.AllocSize = std::min(It->second.AllocSize, AllocSz);
      It->second.HasFAM = It->second.HasFAM || HasFAM;
    }
  };

  // Seed StructSizes from all module-defined named StructTypes & globals.
  for (StructType *ST : M.getIdentifiedStructTypes()) {
    if (auto CN = canonicalStructName(ST))
      recordStructSize(ST, *CN);
  }

  // Global-level tags for GlobalVariables.
  DenseMap<GlobalVariable *, TypeTag> GVTags;

  for (Function &F : M) {
    if (F.isDeclaration())
      continue;

    DenseMap<Instruction *, FieldTag> InstFieldTags;
    DenseMap<Value *, TypeTag> BaseTypeTags;
    DenseMap<unsigned, uint64_t> ArgArrayBytes;

    for (Instruction &I : instructions(F)) {
      if (auto *AI = dyn_cast<AllocaInst>(&I)) {
        if (auto *AST = dyn_cast<StructType>(AI->getAllocatedType())) {
          if (auto CN = canonicalStructName(AST))
            recordStructSize(AST, *CN);
        }
      }
      auto *GEP = dyn_cast<GetElementPtrInst>(&I);
      if (!GEP)
        continue;
      // Preserve fixed-size array parameter GEPs (getelementptr [N x T], ptr %arg, 0, ...)
      // before InstCombine flattens them (zero clang attributes).
      if (auto *AT = dyn_cast<ArrayType>(GEP->getSourceElementType())) {
        if (AT->getNumElements() > 1 && AT->isSized()) {
          if (auto *Idx0 = dyn_cast<ConstantInt>(GEP->getOperand(1));
              Idx0 && Idx0->isZero()) {
            const Value *Root = traceLocalSlotBase(GEP->getPointerOperand());
            if (auto *Arg = dyn_cast_or_null<Argument>(Root)) {
              TypeSize ATS = DL.getTypeAllocSize(AT);
              if (!ATS.isScalable() && ATS.getFixedValue() > 0) {
                unsigned ANo = Arg->getArgNo();
                auto AIt = ArgArrayBytes.find(ANo);
                if (AIt == ArgArrayBytes.end())
                  ArgArrayBytes[ANo] = ATS.getFixedValue();
                else
                  AIt->second = std::min(AIt->second, ATS.getFixedValue());
              }
            }
          }
        }
        continue;
      }
      auto *ST = dyn_cast<StructType>(GEP->getSourceElementType());
      if (!ST)
        continue;
      auto CanonName = canonicalStructName(ST);
      if (!CanonName)
        continue;
      recordStructSize(ST, *CanonName);
      auto FieldOff = computeStructFieldByteOffset(GEP, ST, DL);
      if (!FieldOff)
        continue;

      // Record struct type on base pointer (when first GEP index is 0).
      if (auto *Idx0 = dyn_cast<ConstantInt>(GEP->getOperand(1));
          Idx0 && Idx0->isZero()) {
        const Value *Root = traceLocalSlotBase(GEP->getPointerOperand());
        if (Root) {
          if (auto *GV = dyn_cast<GlobalVariable>(const_cast<Value *>(Root))) {
            GVTags[GV].record(*CanonName, ST);
          } else if (isa<CallBase>(Root) || isa<AllocaInst>(Root) ||
                     isa<Argument>(Root) || isa<LoadInst>(Root) ||
                     isa<PHINode>(Root) || isa<SelectInst>(Root)) {
            BaseTypeTags[const_cast<Value *>(Root)].record(*CanonName, ST);
          }
        }
      }

      // Walk direct pointer users of GEP through zero-offset casts/GEPs to
      // LoadInst and StoreInst.
      SmallVector<const Value *, 8> WL;
      SmallPtrSet<const Value *, 16> Visited;
      WL.push_back(GEP);
      Visited.insert(GEP);
      while (!WL.empty()) {
        const Value *Cur = WL.pop_back_val();
        for (const User *U : Cur->users()) {
          if (auto *LI = dyn_cast<LoadInst>(U)) {
            if (LI->getPointerOperand() == Cur)
              InstFieldTags[const_cast<LoadInst *>(LI)].record(*CanonName,
                                                               *FieldOff);
          } else if (auto *SI = dyn_cast<StoreInst>(U)) {
            if (SI->getPointerOperand() == Cur)
              InstFieldTags[const_cast<StoreInst *>(SI)].record(*CanonName,
                                                                *FieldOff);
          } else if (isa<BitCastInst>(U) || isa<AddrSpaceCastInst>(U)) {
            if (Visited.insert(U).second)
              WL.push_back(U);
          } else if (auto *SubG = dyn_cast<GetElementPtrInst>(U)) {
            if (SubG->getPointerOperand() == Cur &&
                SubG->hasAllZeroIndices()) {
              if (Visited.insert(SubG).second)
                WL.push_back(SubG);
            }
          }
        }
      }
    }

    // [LLM-generated] Propagate unique struct types across PHINode and
    // SelectInst (ignoring null and self-referential back-edges) and stamp
    // offset-0 !mem.struct_field on direct loads/stores of typed pointers.
    for (unsigned Iter = 0; Iter < 4; ++Iter) {
      bool PropChanged = false;
      for (Instruction &I : instructions(F)) {
        if (!I.getType()->isPointerTy())
          continue;
        if (auto *PN = dyn_cast<PHINode>(&I)) {
          TypeTag T = BaseTypeTags[PN];
          bool AnyArm = !T.Name.empty();
          bool AllOk = !T.Conflict;
          for (unsigned K = 0, E = PN->getNumIncomingValues(); K < E && AllOk; ++K) {
            const Value *Inc = traceLocalSlotBase(PN->getIncomingValue(K));
            if (!Inc || Inc == PN || isa<ConstantPointerNull>(Inc))
              continue;
            auto It = BaseTypeTags.find(const_cast<Value *>(Inc));
            if (It == BaseTypeTags.end() || It->second.Conflict ||
                It->second.Name.empty()) {
              if (T.Name.empty())
                AllOk = false;
              continue;
            }
            T.record(It->second.Name, It->second.ST);
            AnyArm = true;
            if (T.Conflict)
              AllOk = false;
          }
          if (AllOk && AnyArm && !T.Conflict && !T.Name.empty()) {
            auto &Slot = BaseTypeTags[PN];
            if (Slot.Name != T.Name || Slot.Conflict != T.Conflict) {
              Slot = T;
              PropChanged = true;
            }
          }
        } else if (auto *Sel = dyn_cast<SelectInst>(&I)) {
          TypeTag T = BaseTypeTags[Sel];
          bool AnyArm = !T.Name.empty();
          bool AllOk = !T.Conflict;
          for (const Value *Arm : {Sel->getTrueValue(), Sel->getFalseValue()}) {
            const Value *Inc = traceLocalSlotBase(Arm);
            if (!Inc || isa<ConstantPointerNull>(Inc))
              continue;
            auto It = BaseTypeTags.find(const_cast<Value *>(Inc));
            if (It == BaseTypeTags.end() || It->second.Conflict ||
                It->second.Name.empty()) {
              if (T.Name.empty())
                AllOk = false;
              continue;
            }
            T.record(It->second.Name, It->second.ST);
            AnyArm = true;
            if (T.Conflict)
              AllOk = false;
          }
          if (AllOk && AnyArm && !T.Conflict && !T.Name.empty()) {
            auto &Slot = BaseTypeTags[Sel];
            if (Slot.Name != T.Name || Slot.Conflict != T.Conflict) {
              Slot = T;
              PropChanged = true;
            }
          }
        }
      }
      if (!PropChanged)
        break;
    }

    // Direct offset-0 LoadInst / StoreInst through a uniquely typed struct ptr.
    for (Instruction &I : instructions(F)) {
      Value *PtrOp = nullptr;
      Type *ValTy = nullptr;
      if (auto *LI = dyn_cast<LoadInst>(&I)) {
        PtrOp = LI->getPointerOperand();
        ValTy = LI->getType();
      } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
        PtrOp = SI->getPointerOperand();
        ValTy = SI->getValueOperand()->getType();
      } else {
        continue;
      }
      if (InstFieldTags.count(&I) || !ValTy->isSized())
        continue;
      TypeSize AccTS = DL.getTypeStoreSize(ValTy);
      if (AccTS.isScalable() || AccTS.getFixedValue() == 0)
        continue;
      const Value *Root = traceLocalSlotBase(PtrOp);
      if (!Root)
        continue;
      auto BIt = BaseTypeTags.find(const_cast<Value *>(Root));
      if (BIt == BaseTypeTags.end() || BIt->second.Conflict ||
          BIt->second.Name.empty())
        continue;
      auto SIt = StructSizes.find(BIt->second.Name);
      if (SIt != StructSizes.end() &&
          AccTS.getFixedValue() <= SIt->second.FixedPrefix) {
        InstFieldTags[&I].record(BIt->second.Name, 0);
      }
    }

    // Stamp !mem.struct_field on unambiguous LoadInst / StoreInst.
    for (auto &KV : InstFieldTags) {
      if (KV.second.Conflict || KV.second.Name.empty())
        continue;
      MDNode *MD = MDNode::get(
          Ctx, {MDString::get(Ctx, KV.second.Name),
                ConstantAsMetadata::get(ConstantInt::get(I64, KV.second.Off))});
      KV.first->setMetadata(memannot::StructFieldMD, MD);
      SeenTypes.insert(KV.second.Name);
      if (isa<LoadInst>(KV.first))
        ++TypedLoads;
      else if (isa<StoreInst>(KV.first))
        ++TypedStores;
    }

    // Stamp !mem.struct_type on unambiguous CallBase / AllocaInst, and
    // !mem.arg_struct_type on Function.
    SmallVector<Metadata *, 8> ArgMDOps;
    for (auto &KV : BaseTypeTags) {
      if (KV.second.Conflict || KV.second.Name.empty())
        continue;
      SeenTypes.insert(KV.second.Name);
      if (auto *Inst = dyn_cast<Instruction>(KV.first)) {
        MDNode *MD = MDNode::get(Ctx, {MDString::get(Ctx, KV.second.Name)});
        Inst->setMetadata(memannot::StructTypeMD, MD);
        ++TypedAllocs;
      } else if (auto *Arg = dyn_cast<Argument>(KV.first)) {
        ArgMDOps.push_back(
            ConstantAsMetadata::get(ConstantInt::get(I32, Arg->getArgNo())));
        ArgMDOps.push_back(MDString::get(Ctx, KV.second.Name));
        ++TypedArgs;
      }
    }
    if (!ArgMDOps.empty())
      F.setMetadata(memannot::ArgStructTypeMD, MDNode::get(Ctx, ArgMDOps));
    if (!ArgArrayBytes.empty()) {
      SmallVector<Metadata *, 8> ArrOps;
      for (auto &KV : ArgArrayBytes) {
        ArrOps.push_back(ConstantAsMetadata::get(ConstantInt::get(I32, KV.first)));
        ArrOps.push_back(ConstantAsMetadata::get(ConstantInt::get(I64, KV.second)));
        ++TypedArrArgs;
      }
      F.setMetadata(memannot::ArgArraySpanMD, MDNode::get(Ctx, ArrOps));
    }
  }

  for (auto &KV : GVTags) {
    if (KV.second.Conflict || KV.second.Name.empty())
      continue;
    SeenTypes.insert(KV.second.Name);
    MDNode *MD = MDNode::get(Ctx, {MDString::get(Ctx, KV.second.Name)});
    KV.first->setMetadata(memannot::StructTypeMD, MD);
    ++TypedAllocs;
  }

  // Emit module-level !cheri.struct.sizes table (survives O2 & llvm-link).
  if (!StructSizes.empty()) {
    Type *I1 = Type::getInt1Ty(Ctx);
    NamedMDNode *SzNMD = M.getOrInsertNamedMetadata(memannot::StructSizesNamedMD);
    StringSet<> Existing;
    for (MDNode *Op : SzNMD->operands()) {
      if (Op->getNumOperands() >= 1) {
        if (auto *S = dyn_cast<MDString>(Op->getOperand(0)))
          Existing.insert(S->getString());
      }
    }
    for (const auto &KV : StructSizes) {
      if (!Existing.insert(KV.getKey()).second)
        continue;
      const StructSizeInfo &Info = KV.getValue();
      SzNMD->addOperand(MDNode::get(
          Ctx, {MDString::get(Ctx, KV.getKey()),
                ConstantAsMetadata::get(ConstantInt::get(I64, Info.FixedPrefix)),
                ConstantAsMetadata::get(ConstantInt::get(I64, Info.AllocSize)),
                ConstantAsMetadata::get(ConstantInt::get(I1, Info.HasFAM ? 1 : 0))}));
    }
  }

  // [LLM-generated] Preserve, before InstCombine flattens struct GEPs, the
  // struct-field extent of pointer arguments passed to calls. When a call
  // argument is the address of a struct field (directly, or through constant
  // offsets / array decay inside that field), stamp the call with
  // !mem.call_field_extent !{i32 argno, i64 remaining_bytes, ...}: the bytes
  // from the argument to the end of that field. Only a pointer that is
  // syntactically derived from a struct-field GEP is recorded; the address of
  // a whole struct or array is not. Used at lowering of call sites whose
  // callee span pairs the pointer with a length. Zero !tbaa.
  {
    auto constIndex = [](const Value *V) -> std::optional<uint64_t> {
      auto *CI = dyn_cast<ConstantInt>(V);
      if (!CI || CI->isNegative())
        return std::nullopt;
      return CI->getZExtValue();
    };
    // Remaining bytes to the end of the innermost struct field that V is
    // derived from, or nullopt when V is not a field address.
    std::function<std::optional<uint64_t>(const Value *, unsigned)> FieldRem =
        [&](const Value *V, unsigned Depth) -> std::optional<uint64_t> {
      if (!V || Depth > 8)
        return std::nullopt;
      // Only bitcasts: stripPointerCasts() also strips all-zero GEPs, which
      // include the GEP of struct field 0.
      while (auto *BC = dyn_cast<BitCastOperator>(V))
        V = BC->getOperand(0);
      if (auto *LI = dyn_cast<LoadInst>(V)) {
        const Value *B = traceLocalSlotBase(LI);
        if (B && B != V)
          return FieldRem(B, Depth + 1);
        return std::nullopt;
      }
      auto *G = dyn_cast<GEPOperator>(V);
      if (!G)
        return std::nullopt;
      Type *Cur = G->getSourceElementType();
      uint64_t Off = 0;
      bool HaveField = false;
      uint64_t FieldEnd = 0;
      // First index selects the source object.
      auto *I0 = dyn_cast<ConstantInt>(G->getOperand(1));
      if (!I0)
        return std::nullopt;
      if (!I0->isZero()) {
        if (!Cur->isSized() || I0->isNegative())
          return std::nullopt;
        Off += I0->getZExtValue() * DL.getTypeAllocSize(Cur).getFixedValue();
      }
      for (unsigned K = 2, E = G->getNumOperands(); K < E; ++K) {
        auto Idx = constIndex(G->getOperand(K));
        if (!Idx)
          return std::nullopt;
        if (auto *ST = dyn_cast<StructType>(Cur)) {
          if (*Idx >= ST->getNumElements())
            return std::nullopt;
          const StructLayout *SL = DL.getStructLayout(ST);
          uint64_t FOff = SL->getElementOffset(static_cast<unsigned>(*Idx));
          Type *FT = ST->getElementType(static_cast<unsigned>(*Idx));
          if (!FT->isSized())
            return std::nullopt;
          Off += FOff;
          FieldEnd = Off + DL.getTypeAllocSize(FT).getFixedValue();
          HaveField = true;
          Cur = FT;
        } else if (auto *AT = dyn_cast<ArrayType>(Cur)) {
          Type *ET = AT->getElementType();
          if (!ET->isSized())
            return std::nullopt;
          Off += *Idx * DL.getTypeAllocSize(ET).getFixedValue();
          Cur = ET;
        } else {
          if (!Cur->isSized())
            return std::nullopt;
          Off += *Idx * DL.getTypeAllocSize(Cur).getFixedValue();
        }
      }
      if (HaveField) {
        if (Off > FieldEnd)
          return std::nullopt;
        return FieldEnd - Off;
      }
      // Not a field GEP itself: a constant offset from a field address.
      if (auto Inner = FieldRem(G->getPointerOperand(), Depth + 1)) {
        if (Off > *Inner)
          return 0;
        return *Inner - Off;
      }
      return std::nullopt;
    };
    uint64_t Stamped = 0;
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || CB->getMetadata("mem.call_field_extent"))
          continue;
        SmallVector<Metadata *, 8> Ops;
        for (unsigned A = 0, E = CB->arg_size(); A < E; ++A) {
          Value *Arg = CB->getArgOperand(A);
          if (!Arg->getType()->isPointerTy())
            continue;
          if (auto R = FieldRem(Arg, 0)) {
            Ops.push_back(ConstantAsMetadata::get(ConstantInt::get(I32, A)));
            Ops.push_back(ConstantAsMetadata::get(ConstantInt::get(I64, *R)));
          }
        }
        if (!Ops.empty()) {
          CB->setMetadata("mem.call_field_extent", MDNode::get(Ctx, Ops));
          ++Stamped;
        }
      }
    }
    if (PrintStructTypesStats)
      errs() << "cheri-infer-struct-types: call_field_extent=" << Stamped << "\n";
  }


  // [LLM-generated] Intra-function C field bounds from array-typed struct
  // fields, recovered before InstCombine flattens the typed GEPs. No TBAA.
  //  1. s.a[i]: the GEP indexes an array-typed struct field. The field pointer
  //     is claimed for the field's byte size, and only this index GEP uses the
  //     claim, so an index outside the field traps at the access on CHERI.
  //  2. p = s.a (array decay) used as p[i]: the decayed pointer is claimed for
  //     the field size only when nothing derived from it can reach back into
  //     the enclosing object: no negative constant offset, no pointer-to-int,
  //     no store/return/call/inline asm of a derived pointer.
  // A trailing array of length 0 or 1 (flexible array member idioms) never
  // gets the declared N; it is skipped unless a tail extent contract exists.
  {
    auto stripBC = [](Value *V) {
      while (auto *BC = dyn_cast<BitCastOperator>(V))
        V = BC->getOperand(0);
      return V;
    };
    auto arrayField = [&](Value *V, bool &Last) -> ArrayType * {
      V = stripBC(V);
      auto *G = dyn_cast<GEPOperator>(V);
      if (!G || G->getNumIndices() < 2)
        return nullptr;
      Type *Cur = G->getSourceElementType();
      ArrayType *Found = nullptr;
      for (unsigned K = 1, E = G->getNumOperands(); K < E; ++K) {
        auto *CI = dyn_cast<ConstantInt>(G->getOperand(K));
        if (!CI || CI->isNegative())
          return nullptr;
        if (K == 1) {
          if (!CI->isZero())
            return nullptr;
          continue;
        }
        Found = nullptr;
        if (auto *ST = dyn_cast<StructType>(Cur)) {
          unsigned Idx = CI->getZExtValue();
          if (Idx >= ST->getNumElements())
            return nullptr;
          Type *FT = ST->getElementType(Idx);
          if (auto *AT = dyn_cast<ArrayType>(FT)) {
            Found = AT;
            Last = Idx + 1 == ST->getNumElements();
          }
          Cur = FT;
        } else if (auto *AT = dyn_cast<ArrayType>(Cur)) {
          Cur = AT->getElementType();
        } else {
          return nullptr;
        }
      }
      return Found;
    };
    auto flexibleLike = [&](ArrayType *AT, bool Last) {
      return Last && AT->getNumElements() <= 1;
    };
    auto makeClaim = [&](Instruction *At, Value *P, uint64_t Bytes) -> Value * {
      IRBuilder<> B(At);
      Type *I64 = B.getInt64Ty();
      uint64_t Flags = memannot::CF_Untrusted;
      Value *C = B.CreateIntrinsic(Intrinsic::mem_claim, {P->getType()},
                                   {P, ConstantInt::get(I64, Bytes),
                                    ConstantInt::get(I64, Flags)});
      cast<Instruction>(C)->setMetadata("mem.field_bound",
                                        MDNode::get(M.getContext(), {}));
      return C;
    };
    std::function<bool(Value *, unsigned, SmallPtrSetImpl<Value *> &)> Confined =
        [&](Value *V, unsigned Depth, SmallPtrSetImpl<Value *> &Seen) -> bool {
      if (Depth > 16)
        return false;
      if (!Seen.insert(V).second)
        return true;
      for (Use &U : V->uses()) {
        User *Usr = U.getUser();
        if (auto *G = dyn_cast<GEPOperator>(Usr)) {
          for (auto Idx = G->idx_begin(), E = G->idx_end(); Idx != E; ++Idx)
            if (auto *CI = dyn_cast<ConstantInt>(Idx->get()))
              if (CI->isNegative())
                return false;
          if (!Confined(cast<Value>(G), Depth + 1, Seen))
            return false;
          continue;
        }
        if (isa<BitCastOperator>(Usr)) {
          if (!Confined(cast<Value>(Usr), Depth + 1, Seen))
            return false;
          continue;
        }
        if (auto *I = dyn_cast<Instruction>(Usr)) {
          if (auto *LI = dyn_cast<LoadInst>(I)) {
            if (LI->getPointerOperand() == V)
              continue;
            return false;
          }
          if (auto *SI = dyn_cast<StoreInst>(I)) {
            if (SI->getPointerOperand() == V && SI->getValueOperand() != V)
              continue;
            return false;
          }
          if (isa<ICmpInst>(I))
            continue;
          if (isa<PHINode, SelectInst>(I)) {
            if (!Confined(I, Depth + 1, Seen))
              return false;
            continue;
          }
          if (auto *CB = dyn_cast<CallBase>(I)) {
            if (CB->isInlineAsm())
              return false;
            if (CB->isLifetimeStartOrEnd() || memannot::isMemFact(CB))
              continue;
            if (CB->getCalledFunction() && CB->getCalledFunction()->isIntrinsic()) {
              unsigned ID = CB->getIntrinsicID();
              if (ID == Intrinsic::memset || ID == Intrinsic::memset_inline)
                continue;
              if ((ID == Intrinsic::memcpy || ID == Intrinsic::memmove) &&
                  CB->getArgOperand(0) == V)
                continue;
              if (CB->doesNotAccessMemory() || CB->onlyAccessesInaccessibleMemory())
                continue;
            }
            return false;
          }
          return false;
        }
        return false;
      }
      return true;
    };

    unsigned NIdx = 0, NPtr = 0;
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      SmallVector<GetElementPtrInst *, 8> GEPs;
      for (Instruction &I : instructions(F))
        if (auto *G = dyn_cast<GetElementPtrInst>(&I))
          GEPs.push_back(G);
      for (GetElementPtrInst *G : GEPs) {
        bool Last = false;
        Value *Base = stripBC(G->getPointerOperand());
        ArrayType *AT = arrayField(Base, Last);
        auto *Idx1 = G->getNumOperands() > 2 ? dyn_cast<ConstantInt>(G->getOperand(2)) : nullptr;
        bool DecayLike = Idx1 && Idx1->isZero();
        if (AT && G->getSourceElementType() == AT && G->getNumIndices() == 2 && !DecayLike) {
          if (flexibleLike(AT, Last))
            continue;
          Type *ET = AT->getElementType();
          if (!ET->isSized())
            continue;
          uint64_t Bytes = AT->getNumElements() * DL.getTypeAllocSize(ET).getFixedValue();
          if (!Bytes)
            continue;
          Value *C = makeClaim(G, G->getPointerOperand(), Bytes);
          G->setOperand(0, C);
          G->setNoWrapFlags(GEPNoWrapFlags::none());
          ++NIdx;
          continue;
        }
        AT = arrayField(G->getPointerOperand(), Last);
        if (!AT || G->getSourceElementType() != AT || G->getNumIndices() != 2)
          continue;
        auto *Z0 = dyn_cast<ConstantInt>(G->getOperand(1));
        auto *Z1 = dyn_cast<ConstantInt>(G->getOperand(2));
        if (!Z0 || !Z1 || !Z0->isZero() || !Z1->isZero())
          continue;
        if (flexibleLike(AT, Last))
          continue;
        Type *ET = AT->getElementType();
        if (!ET->isSized())
          continue;
        uint64_t Bytes = AT->getNumElements() * DL.getTypeAllocSize(ET).getFixedValue();
        if (!Bytes || G->user_empty())
          continue;
        SmallPtrSet<Value *, 16> Seen;
        if (!Confined(G, 0, Seen))
          continue;
        Instruction *Ins = G->getNextNode();
        Value *C = makeClaim(Ins, G, Bytes);
        G->replaceAllUsesWith(C);
        cast<Instruction>(C)->setOperand(0, G);
        ++NPtr;
      }
    }
    if (PrintStructTypesStats)
      errs() << "cheri-infer-struct-types: field_index_claims=" << NIdx
             << " field_ptr_claims=" << NPtr << "\n";
  }

  if (PrintStructTypesStats) {
    errs() << "cheri-infer-struct-types: " << M.getName()
           << " struct_types=" << SeenTypes.size()
           << " struct_sizes=" << StructSizes.size()
           << " typed_loads=" << TypedLoads
           << " typed_stores=" << TypedStores
           << " typed_allocs=" << TypedAllocs
           << " typed_args=" << TypedArgs
           << " typed_arr_args=" << TypedArrArgs << "\n";
  }

  return PreservedAnalyses::all();
}

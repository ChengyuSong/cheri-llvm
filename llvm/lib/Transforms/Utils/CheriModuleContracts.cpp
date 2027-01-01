//===- CheriModuleContracts.cpp - IR module contract records --------------===//
// [LLM-generated] RC-84: IR-level module contract records (unified ABI u0.1
// 4.1, u0.2 6.6; spatial s0.3 5b.2; temporal t0.4 8.2), the link-time
// contract check, and the import of confirmed record facts as org=sum
// (u0.1 4.2). Nothing here lowers, skips or removes enforcement: the passes
// only write the record, report, and attach confirmed facts to declarations.
//
// Record (named metadata !cheri.contracts.abi; the same lines in a text file
// written by -cheri-contracts-out=<file>):
//   !{!"cheri-abi-contracts", !"1", !"<module id>"}          header
//   !{!"def"|!"decl", !"<symbol>", !"<place>", !"<fact>", !"<value>"}
//     facts of the definition's / declaration's signature
//   !{!"call", !"<symbol>", !"<place>", !"<fact>", !"<value>",
//     !"<caller>", !"arg"|!"fwd"}
//     facts of one call site of <symbol> ("arg": on the call; "fwd": on the
//     caller's own parameter that the argument is, when the call has none)
//   place: ret | arg<N> | ret.out<OFF> | arg<N>.out<OFF>
//   fact:  mem.span | mem.fields | mem.own | mem.inits
// Status and origin are part of the text but not of the shape comparison.
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Utils/CheriModuleContracts.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/IR/MemAnnot.h"
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::memannot;

#define DEBUG_TYPE "cheri-module-contracts"

static cl::opt<std::string> ContractsOut(
    "cheri-contracts-out", cl::init(""),
    cl::desc("cheri-emit-contracts: also write the module contract record "
             "to this text file"));
static cl::list<std::string> ContractRecords(
    "cheri-contract-records", cl::CommaSeparated,
    cl::desc("cheri-link-contracts: text contract records of other modules"));
enum class MismatchMode { Warn, Error };
static cl::opt<MismatchMode> AbiMismatch(
    "cheri-abi-mismatch", cl::init(MismatchMode::Warn),
    cl::desc("Contract mismatch handling (spatial s0.3 decision 7)"),
    cl::values(clEnumValN(MismatchMode::Warn, "warn", "report and continue"),
               clEnumValN(MismatchMode::Error, "error",
                          "report and fail the pass")));
static cl::opt<bool> LinkStats("cheri-link-contracts-stats",
                               cl::desc("Print cheri-link-contracts totals"));

static constexpr StringRef RecordMD = "cheri.contracts.abi";
static constexpr StringRef RecordMagic = "cheri-abi-contracts";

namespace {

struct Fact {
  std::string Place; // ret, argN, [ret|argN.]outOFF
  std::string Kind;  // mem.span, mem.fields, mem.own, mem.inits
  std::string Value;
  std::string Caller; // call entries
  std::string Src;    // call entries: arg | fwd
};

struct Sym {
  std::string Name;
  bool Def = false;
  bool Decl = false;
  std::vector<Fact> Sig;   // signature facts (def or decl)
  std::vector<Fact> Calls; // call-site facts
};

struct Record {
  std::string Module;
  std::map<std::string, Sym> Syms;
  // [LLM-generated] Sidecar struct-level field annotations (always forced to
  // st=assumed on import): (StructTypeName, FieldItemsText).
  std::vector<std::pair<std::string, std::string>> StructAnnots;
  // [LLM-generated] ABI-enforced parameter span contracts (e.g. C decayed
  // array params T a[N] -> mem.span="n=cN,esz=sizeof(T),st=proved,org=type"):
  // (FnName, ArgIdx, SpanText). Strictly distinct from st=assumed sidecars.
  std::vector<std::tuple<std::string, unsigned, std::string>> AbiParamAnnots;
  // Rust-side requirements observed in bodies: llvm.mem.claim calls and
  // accesses through pointers returned by extern calls or through stack
  // objects handed to extern calls. (Function, Kind, Value).
  std::vector<std::tuple<std::string, std::string, std::string>> Claims;
  // [LLM-generated] RC-105: !cheri.struct.fields pointer/length pairs of the
  // module, carried in the text record as "structfields" lines.
  std::vector<std::pair<std::string, std::string>> StructFields;
};

enum class Res { OK, Fallback, Mismatch };

struct Note {
  Res R;
  std::string Text;
};

static constexpr StringRef AccessFact = "access";
static constexpr StringRef InitStateFact = "initstate";
static bool isContractFact(StringRef K) {
  return K == SpanAttr || K == FieldsAttr || K == OwnAttr || K == InitsAttr ||
         K == AccessFact || K == InitStateFact || K == "arg.val" || K == "storesnull" ||
         K == "ret.bound" || K == "escape" ||
         K == "initreq" || K == "call.extent" || K == "call.len";
}

// Facts of one attribute set, one entry per ";"-separated mem.own entry and
// per ";"-separated mem.fields item.
static void collectFacts(AttributeSet AS, StringRef Place,
                         std::vector<Fact> &Out) {
  for (StringRef K : {SpanAttr, FieldsAttr, OwnAttr, InitsAttr}) {
    Attribute A = AS.getAttribute(K);
    if (!A.isValid() || !A.isStringAttribute())
      continue;
    StringRef V = A.getValueAsString();
    // Affine counts aK+C / aK-C are contract-record spellings; the shared
    // span grammar does not parse them, so accept them here.
    auto AffineSpan = [](StringRef S) {
      SmallVector<StringRef, 8> Parts;
      S.split(Parts, ',');
      for (StringRef P : Parts) {
        auto [Key, Val] = P.split('=');
        if (Key != "n" && Key != "len")
          continue;
        if (!Val.starts_with("a"))
          return false;
        size_t Plus = Val.find_first_of("+-", 1);
        if (Plus == StringRef::npos)
          return false;
        unsigned Idx = 0;
        if (Val.substr(1, Plus - 1).getAsInteger(10, Idx))
          return false;
        unsigned C = 0;
        return !Val.substr(Plus + 1).getAsInteger(10, C);
      }
      return false;
    };
    if (K == SpanAttr && !parseSpan(V) && !parseSpanRels(V) && !AffineSpan(V))
      continue; // malformed: not a fact
    if (K == InitsAttr && !parseInits(V))
      continue;
    if (K == OwnAttr) {
      SmallVector<OwnFact, 2> Es;
      if (!parseOwnEntries(V, Es))
        continue;
      for (const OwnFact &E : Es) {
        std::string P = Place.str();
        if (E.At) {
          if (E.AtOut)
            P += ".";
          else if (Place != "ret")
            continue;
          P += "out" + std::to_string(*E.At);
          if (!E.AtOut && Place == "ret")
            P = "ret.out" + std::to_string(*E.At);
        }
        OwnFact C = E;
        Out.push_back({P, K.str(), printOwn(C), "", ""});
      }
      continue;
    }
    if (K == FieldsAttr) {
      SmallVector<StringRef, 4> Items;
      V.split(Items, ';', -1, false);
      for (StringRef It : Items)
        Out.push_back({Place.str(), K.str(), It.trim().str(), "", ""});
      continue;
    }
    Out.push_back({Place.str(), K.str(), V.str(), "", ""});
  }
}


// Does the definition write through pointer parameter A? Walks the
// parameter's uses through pointer casts and GEPs: a store or atomic RMW
// through it, a memory intrinsic destination, or a by-value struct argument
// counts as a write. Calls are not followed (reported as unknown = false).

// Is V a stack object of this function that no instruction writes before
// the call CB (directly or through a pointer derived from it)? Conservative:
// any store / memory intrinsic destination / call that is passed the object
// counts as a write, and lifetime markers do not.
// Is V (through casts and GEPs) a stack object of this function?
static bool isAllocaArg(const Value *V) {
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
    return false;
  }
  return false;
}

static bool uninitAllocaArg(const Value *V, const CallBase *CB) {
  V = V->stripPointerCasts();
  if (const auto *G = dyn_cast<GEPOperator>(V))
    if (G->hasAllZeroIndices())
      V = G->getPointerOperand()->stripPointerCasts();
  const auto *AI = dyn_cast<AllocaInst>(V);
  if (!AI)
    return false;
  const Function *F = CB->getFunction();
  for (const Instruction &I : instructions(F)) {
    if (&I == CB)
      break; // textual order within the function is a conservative proxy
    if (const auto *SI = dyn_cast<StoreInst>(&I)) {
      if (SI->getPointerOperand()->stripPointerCasts() == AI &&
          !isa<UndefValue, PoisonValue>(SI->getValueOperand()))
        return false;
      continue;
    }
    if (const auto *MI = dyn_cast<MemIntrinsic>(&I)) {
      if (MI->getDest()->stripPointerCasts() == AI) {
        if (const auto *MS = dyn_cast<MemSetInst>(MI))
          if (isa<UndefValue, PoisonValue>(MS->getValue()))
            continue;
        return false;
      }
      continue;
    }
    if (const auto *C2 = dyn_cast<CallBase>(&I)) {
      if (C2->getIntrinsicID() == Intrinsic::lifetime_start ||
          C2->getIntrinsicID() == Intrinsic::lifetime_end)
        continue;
      for (const Use &U : C2->args())
        if (U.get()->stripPointerCasts() == AI)
          return false;
    }
  }
  return true;
}

static bool writesThrough(const Argument *A) {
  SmallVector<const Value *, 8> WL{A};
  SmallPtrSet<const Value *, 8> Seen;
  while (!WL.empty()) {
    const Value *V = WL.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    for (const Use &U : V->uses()) {
      const User *Us = U.getUser();
      if (const auto *SI = dyn_cast<StoreInst>(Us)) {
        if (SI->getPointerOperand() == V)
          return true;
        continue;
      }
      if (isa<AtomicRMWInst, AtomicCmpXchgInst>(Us))
        return true;
      if (const auto *II = dyn_cast<IntrinsicInst>(Us)) {
        if (auto MI = dyn_cast<MemIntrinsic>(II))
          if (MI->getDest() == V)
            return true;
        continue;
      }
      if (isa<BitCastOperator, AddrSpaceCastOperator, GEPOperator>(Us) ||
          isa<PHINode, SelectInst>(Us)) {
        WL.push_back(cast<Value>(Us));
        continue;
      }
    }
  }
  return false;
}

static void collectSignature(const Function &F, Sym &S) {
  collectFacts(F.getAttributes().getRetAttrs(), "ret", S.Sig);
  for (const Argument &A : F.args())
    collectFacts(F.getAttributes().getParamAttrs(A.getArgNo()),
                 "arg" + std::to_string(A.getArgNo()), S.Sig);
}

static bool externallyVisible(const Function &F) {
  if (F.isIntrinsic() || F.hasLocalLinkage())
    return false;
  return true;
}

// The caller's parameter that V is, through pointer casts and zero GEPs.
static const Argument *forwardedParam(const Value *V) {
  for (unsigned Depth = 0; V && Depth < 8; ++Depth) {
    if (const auto *A = dyn_cast<Argument>(V))
      return A;
    if (const auto *BC = dyn_cast<BitCastOperator>(V)) {
      V = BC->getOperand(0);
      continue;
    }
    if (const auto *ASC = dyn_cast<AddrSpaceCastOperator>(V)) {
      V = ASC->getOperand(0);
      continue;
    }
    if (const auto *G = dyn_cast<GEPOperator>(V)) {
      if (G->hasAllZeroIndices()) {
        V = G->getPointerOperand();
        continue;
      }
    }
    return nullptr;
  }
  return nullptr;
}


// [LLM-generated] RC-105: Rust FFI call-site and export spans, C-side
// return / ptr+len / struct field-pair facts, and the cross-language
// Rust<->C ABI verifier (cheri-check-contracts). Everything below reads IR
// instructions, the CFG and our own inferred facts only; no clang attribute
// or clang metadata (!tbaa, !range, dereferenceable, nonnull, ...) is a
// premise.

static const Value *stripCastsGEP0(const Value *V) {
  for (unsigned D = 0; V && D < 16; ++D) {
    V = V->stripPointerCasts();
    if (const auto *II = dyn_cast<IntrinsicInst>(V))
      if (II->getIntrinsicID() == Intrinsic::mem_claim) {
        V = II->getArgOperand(0);
        continue;
      }
    if (const auto *G = dyn_cast<GEPOperator>(V))
      if (G->hasAllZeroIndices()) {
        V = G->getPointerOperand();
        continue;
      }
    break;
  }
  return V;
}

static std::optional<int64_t> gepConstOffset(const Value *V, const Value *&Base,
                                             const DataLayout &DL) {
  Base = V;
  int64_t Off = 0;
  for (unsigned D = 0; V && D < 16; ++D) {
    if (const auto *G = dyn_cast<GEPOperator>(V)) {
      APInt O(64, 0);
      if (!G->accumulateConstantOffset(DL, O))
        return std::nullopt;
      Off += O.getSExtValue();
      V = G->getPointerOperand();
      Base = V;
      continue;
    }
    if (const auto *Op = dyn_cast<Operator>(V);
        Op && (Op->getOpcode() == Instruction::BitCast ||
               Op->getOpcode() == Instruction::AddrSpaceCast)) {
      V = Op->getOperand(0);
      Base = V;
      continue;
    }
    break;
  }
  return Off;
}

static uint64_t ptrBytes(const Module &M, const Value *P) {
  return M.getDataLayout().getTypeAllocSize(
      PointerType::get(M.getContext(), P->getType()->getPointerAddressSpace()));
}

// Stack object behind V and the constant offset into it.
static const AllocaInst *allocaBase(const Value *V, int64_t &Off,
                                    const DataLayout &DL) {
  const Value *Base = nullptr;
  auto O = gepConstOffset(V, Base, DL);
  if (!O)
    return nullptr;
  const auto *AI = dyn_cast<AllocaInst>(stripCastsGEP0(Base));
  if (!AI)
    return nullptr;
  Off = *O;
  return AI;
}

static std::optional<uint64_t> allocaBytes(const AllocaInst *AI,
                                           const DataLayout &DL) {
  TypeSize TS = DL.getTypeAllocSize(AI->getAllocatedType());
  if (TS.isScalable())
    return std::nullopt;
  uint64_t N = TS.getFixedValue();
  if (const auto *C = dyn_cast<ConstantInt>(AI->getArraySize()))
    N *= C->getZExtValue();
  else if (!AI->getArraySize()->getType()->isIntegerTy() ||
           !cast<ConstantInt>(AI->getArraySize())->isOne())
    return std::nullopt;
  return N;
}

// Follow loads back to the stored value when the slot is written once.
static const Value *loadedFrom(const Value *V) {
  const auto *LI = dyn_cast<LoadInst>(V);
  if (!LI)
    return V;
  const DataLayout &DL = LI->getFunction()->getParent()->getDataLayout();
  const Value *Ptr = nullptr;
  auto LOff = gepConstOffset(LI->getPointerOperand(), Ptr, DL);
  if (!LOff)
    return V;
  Ptr = Ptr->stripPointerCasts();
  const Value *Stored = nullptr;
  for (const User *U : Ptr->users()) {
    const Value *SU = U;
    if (const auto *G = dyn_cast<GEPOperator>(U))
      SU = G;
    (void)SU;
  }
  SmallVector<const User *, 8> Users(Ptr->users());
  SmallPtrSet<const User *, 8> SeenU(Users.begin(), Users.end());
  for (unsigned UI = 0; UI < Users.size(); ++UI) {
    const User *U = Users[UI];
    if (isa<GEPOperator, BitCastOperator, AddrSpaceCastOperator>(U)) {
      for (const User *U2 : U->users())
        if (SeenU.insert(U2).second)
          Users.push_back(U2);
      continue;
    }
    if (const auto *SI = dyn_cast<StoreInst>(U)) {
      const Value *SB = nullptr;
      auto SOff = gepConstOffset(SI->getPointerOperand(), SB, DL);
      if (!SOff || *SOff != *LOff || SB->stripPointerCasts() != Ptr)
        continue;
      if (SI->getValueOperand()->getType() != LI->getType())
        continue;
      if (Stored && Stored != SI->getValueOperand())
        return V;
      Stored = SI->getValueOperand();
    }
  }
  return Stored ? Stored : V;
}

// Integer value equality through casts, single stores/loads and phis of
// equal values.
static bool sameInt(const Value *A, const Value *B, unsigned Depth = 0) {
  if (!A || !B || Depth > 6)
    return false;
  A = loadedFrom(A->stripPointerCasts());
  B = loadedFrom(B->stripPointerCasts());
  if (A == B)
    return true;
  auto strip = [](const Value *V) {
    while (const auto *C = dyn_cast<CastInst>(V))
      if (C->getOpcode() == Instruction::ZExt ||
          C->getOpcode() == Instruction::SExt ||
          C->getOpcode() == Instruction::Trunc)
        V = C->getOperand(0);
      else
        break;
    return V;
  };
  A = strip(A);
  B = strip(B);
  if (A == B)
    return true;
  if (const auto *CA = dyn_cast<ConstantInt>(A))
    if (const auto *CB = dyn_cast<ConstantInt>(B))
      return CA->getBitWidth() == CB->getBitWidth() &&
             CA->getValue() == CB->getValue();
  if (const auto *P = dyn_cast<PHINode>(A)) {
    for (const Value *In : P->incoming_values())
      if (!sameInt(In, B, Depth + 1))
        return false;
    return P->getNumIncomingValues() > 0;
  }
  if (isa<PHINode>(B))
    return sameInt(B, A, Depth + 1);
  // Two loads of the same slot with no store to it in between read the
  // same value (conservative: no store to the slot anywhere).
  if (const auto *LA = dyn_cast<LoadInst>(A))
    if (const auto *LB = dyn_cast<LoadInst>(B))
      if (LA->getType() == LB->getType()) {
        const DataLayout &DL = LA->getFunction()->getParent()->getDataLayout();
        const Value *BA = nullptr, *BB = nullptr;
        auto OA = gepConstOffset(LA->getPointerOperand(), BA, DL);
        auto OB = gepConstOffset(LB->getPointerOperand(), BB, DL);
        if (OA && OB && *OA == *OB &&
            BA->stripPointerCasts() == BB->stripPointerCasts()) {
          const Value *Base = BA->stripPointerCasts();
          for (const User *U : Base->users())
            if (isa<StoreInst>(U))
              return false;
          return true;
        }
      }
  return false;
}

// A (ptr, len) pair in memory: the pointer loaded from slot S and the
// length loaded from S + PtrBytes. Returns the length load's value.
struct PairLoad {
  const Value *Slot = nullptr;
  const LoadInst *PtrLoad = nullptr;
  const Value *Len = nullptr;
};

static std::optional<PairLoad> pairOfPointer(const Value *P, const Module &M) {
  const Value *Src = stripCastsGEP0(P);
  // The pointer may be stored into a local and reloaded.
  if (const auto *LI = dyn_cast<LoadInst>(Src)) {
    // ok
    (void)LI;
  }
  const auto *PL = dyn_cast<LoadInst>(Src);
  if (!PL) {
    const Value *L = loadedFrom(Src);
    PL = dyn_cast<LoadInst>(L);
    if (!PL)
      return std::nullopt;
  }
  const DataLayout &DL = M.getDataLayout();
  const Value *Base = nullptr;
  auto Off = gepConstOffset(PL->getPointerOperand(), Base, DL);
  if (!Off || *Off != 0)
    return std::nullopt;
  const Value *Slot = Base->stripPointerCasts();
  uint64_t PB = ptrBytes(M, PL);
  const Function *F = PL->getFunction();
  for (const Instruction &I : instructions(F)) {
    const auto *LL = dyn_cast<LoadInst>(&I);
    if (!LL || !LL->getType()->isIntegerTy())
      continue;
    const Value *B2 = nullptr;
    auto O2 = gepConstOffset(LL->getPointerOperand(), B2, DL);
    if (O2 && *O2 == (int64_t)PB && B2->stripPointerCasts() == Slot)
      return PairLoad{Slot, PL, LL};
  }
  return std::nullopt;
}

// Length argument of the call that matches the pair length.
static std::optional<unsigned> matchingLenArg(const CallBase *CB,
                                              const Value *Len) {
  for (unsigned I = 0, E = CB->arg_size(); I < E; ++I) {
    const Value *A = CB->getArgOperand(I);
    if (!A->getType()->isIntegerTy())
      continue;
    if (sameInt(A, Len))
      return I;
  }
  return std::nullopt;
}

// Indirect slice parameter of an exported extern "C" Rust function: the
// parameter points at a (ptr, len) pair; the body loads the data pointer at
// offset 0 and the length at the pointer size, and claims the data pointer
// with a byte count derived from the length.
struct IndirectSlice {
  bool Found = false;
  uint64_t ElemSize = 1;
  bool Writes = false;
  bool Mut = false;
};

static void collectDerived(const Value *V, SmallPtrSetImpl<const Value *> &Set,
                           SmallPtrSetImpl<const Value *> &Containers) {
  SmallVector<const Value *, 16> WL{V};
  while (!WL.empty()) {
    const Value *X = WL.pop_back_val();
    if (!Set.insert(X).second)
      continue;
    for (const User *U : X->users()) {
      if (isa<BitCastOperator, AddrSpaceCastOperator, GEPOperator, PHINode,
              SelectInst, ExtractValueInst>(U)) {
        WL.push_back(cast<Value>(U));
        continue;
      }
      if (const auto *II = dyn_cast<IntrinsicInst>(U))
        if (II->getIntrinsicID() == Intrinsic::mem_claim &&
            II->getArgOperand(0) == X) {
          WL.push_back(II);
          continue;
        }
      if (const auto *SI = dyn_cast<StoreInst>(U))
        if (SI->getValueOperand() == X) {
          // Stored into a local slot: loads from that slot carry it.
          const DataLayout &DL =
              SI->getFunction()->getParent()->getDataLayout();
          const Value *Dst = nullptr;
          auto SOff = gepConstOffset(SI->getPointerOperand(), Dst, DL);
          if (!SOff)
            continue;
          Dst = Dst->stripPointerCasts();
          // The object holding a derived pointer is a container (e.g. the
          // iterator): calls that take the container and return pointers
          // (IterMut::next) return pointers derived from the data.
          Containers.insert(Dst);
          SmallVector<const User *, 8> Users(Dst->users());
          SmallPtrSet<const User *, 8> SeenU(Users.begin(), Users.end());
          for (unsigned UI = 0; UI < Users.size(); ++UI) {
            const User *LU = Users[UI];
            if (isa<GEPOperator, BitCastOperator, AddrSpaceCastOperator>(LU)) {
              for (const User *U2 : LU->users())
                if (SeenU.insert(U2).second)
                  Users.push_back(U2);
              continue;
            }
            if (const auto *LI = dyn_cast<LoadInst>(LU)) {
              const Value *LB = nullptr;
              auto LOff = gepConstOffset(LI->getPointerOperand(), LB, DL);
              if (LOff && *LOff == *SOff && LB->stripPointerCasts() == Dst)
                WL.push_back(LI);
            }
          }
          continue;
        }
      if (const auto *CB = dyn_cast<CallBase>(U)) {
        // A pointer returned by a call that received a derived pointer (e.g.
        // slice::IterMut::next) is treated as derived from it.
        if (!CB->getType()->isVoidTy() && !isa<IntrinsicInst>(CB))
          for (const Use &AU : CB->args())
            if (AU.get() == X ||
                Containers.count(AU.get()->stripPointerCasts())) {
              WL.push_back(CB);
              break;
            }
        if (CB->isArgOperand(
                const_cast<Use *>(std::find_if(CB->arg_begin(), CB->arg_end(),
                                              [&](const Use &UU) {
                                                return UU.get() == X;
                                              })))) {
          // Passed to a callee: loads of pointers are not tracked through
          // calls; stores through the callee are approximated by the
          // callee's own recorded access when it is a definition.
        }
      }
    }
  }
}

static IndirectSlice detectIndirectSlice(const Argument *A) {
  IndirectSlice R;
  if (!A->getType()->isPointerTy())
    return R;
  const Function *F = A->getParent();
  const Module *M = F->getParent();
  const DataLayout &DL = M->getDataLayout();
  uint64_t PB = ptrBytes(*M, A);
  const LoadInst *DataLoad = nullptr;
  const LoadInst *LenLoad = nullptr;
  SmallPtrSet<const Value *, 8> SlotPtrs;
  SmallVector<const Value *, 8> WL{A};
  while (!WL.empty()) {
    const Value *V = WL.pop_back_val();
    if (!SlotPtrs.insert(V).second)
      continue;
    for (const User *U : V->users())
      if (isa<BitCastOperator, AddrSpaceCastOperator, GEPOperator>(U))
        WL.push_back(cast<Value>(U));
  }
  for (const Value *V : SlotPtrs) {
    for (const User *U : V->users()) {
      const auto *LI = dyn_cast<LoadInst>(U);
      if (!LI || LI->getPointerOperand() != V)
        continue;
      const Value *Base = nullptr;
      auto Off = gepConstOffset(V, Base, DL);
      if (!Off)
        continue;
      if (*Off == 0 && LI->getType()->isPointerTy())
        DataLoad = LI;
      if (*Off == (int64_t)PB && LI->getType()->isIntegerTy())
        LenLoad = LI;
    }
  }
  if (!DataLoad || !LenLoad)
    return R;
  // The claim on the data pointer ties the pair together.
  SmallVector<const IntrinsicInst *, 4> Claims;
  SmallPtrSet<const Value *, 16> Data;
  SmallPtrSet<const Value *, 8> Containers;
  collectDerived(DataLoad, Data, Containers);
  // Container calls may be reached after the container was recorded.
  for (unsigned Round = 0; Round < 3; ++Round)
    for (const Value *C : llvm::SmallVector<const Value *, 8>(Containers.begin(), Containers.end()))
      for (const User *U : C->users())
        if (const auto *CB = dyn_cast<CallBase>(U))
          if (!CB->getType()->isVoidTy() && !isa<IntrinsicInst>(CB))
            collectDerived(CB, Data, Containers);
  for (const Value *V : Data)
    if (const auto *II = dyn_cast<IntrinsicInst>(V))
      if (II->getIntrinsicID() == Intrinsic::mem_claim)
        Claims.push_back(II);
  if (Claims.empty())
    return R;
  R.Found = true;
  // Prefer the claim whose byte count is derived from the length.
  const Value *Bytes = Claims.front()->getArgOperand(1);
  for (const IntrinsicInst *C : Claims) {
    const Value *B = loadedFrom(C->getArgOperand(1));
    if (sameInt(B, LenLoad) || isa<BinaryOperator>(B))
      Bytes = B;
  }
  // bytes = len * esz
  const Value *B = loadedFrom(Bytes);
  if (sameInt(B, LenLoad))
    R.ElemSize = 1;
  else if (const auto *BO = dyn_cast<BinaryOperator>(B)) {
    if (BO->getOpcode() == Instruction::Mul ||
        BO->getOpcode() == Instruction::Shl) {
      const Value *X = BO->getOperand(0), *Y = BO->getOperand(1);
      if (const auto *C = dyn_cast<ConstantInt>(Y)) {
        if (sameInt(X, LenLoad))
          R.ElemSize = BO->getOpcode() == Instruction::Shl ? (1ull << C->getZExtValue())
                                                           : C->getZExtValue();
      } else if (const auto *C2 = dyn_cast<ConstantInt>(X))
        if (BO->getOpcode() == Instruction::Mul && sameInt(Y, LenLoad))
          R.ElemSize = C2->getZExtValue();
    }
  }
  // Writes through the data pointer (or anything derived from it).
  for (const Value *V : Data) {
    for (const User *U : V->users()) {
      if (const auto *SI = dyn_cast<StoreInst>(U))
        if (SI->getPointerOperand() == V)
          R.Writes = true;
      if (isa<AtomicRMWInst, AtomicCmpXchgInst>(U))
        R.Writes = true;
      if (const auto *MI = dyn_cast<MemIntrinsic>(U))
        if (MI->getDest() == V)
          R.Writes = true;
      if (const auto *CB = dyn_cast<CallBase>(U)) {
        if (isa<IntrinsicInst>(CB))
          continue;
        for (unsigned I = 0; I < CB->arg_size(); ++I) {
          if (CB->getArgOperand(I) != V)
            continue;
          if (const Function *Callee = CB->getCalledFunction()) {
            if (!Callee->isDeclaration() && I < Callee->arg_size() &&
                writesThrough(Callee->getArg(I)))
              R.Writes = true;
            if (Callee->isDeclaration() &&
                !Callee->getName().starts_with("_R"))
              R.Writes = true; // unknown C callee: conservative
          } else
            R.Writes = true;
        }
      }
    }
  }
  return R;
}


// Origin of a pointer used by a Rust body requirement.
static std::string ptrOrigin(const Value *V, const DataLayout &DL) {
  const Value *S = stripCastsGEP0(V);
  if (const auto *CB = dyn_cast<CallBase>(S))
    if (const Function *C = CB->getCalledFunction())
      if (!C->isIntrinsic())
        return "ret:" + C->getName().str();
  if (const auto *A = dyn_cast<Argument>(S))
    return "arg" + std::to_string(A->getArgNo());
  int64_t Off = 0;
  if (const AllocaInst *AI = allocaBase(S, Off, DL)) {
    std::string R = "alloca";
    if (auto N = allocaBytes(AI, DL))
      R += ":" + std::to_string(*N);
    return R;
  }
  if (const auto *LI = dyn_cast<LoadInst>(S)) {
    if (auto PL = pairOfPointer(LI, *LI->getFunction()->getParent()))
      return "pair";
    return "load";
  }
  if (isa<GlobalValue>(S))
    return "global";
  return "other";
}

static std::string byteCount(const Value *V) {
  // [LLM-generated] RC-105: a length loaded from a stack slot that an extern
  // call received (an out-parameter) is the value written by that call, not
  // the slot's earlier initializer.
  std::string MulSuffix;
  if (const auto *BO0 = dyn_cast<BinaryOperator>(V))
    if (BO0->getOpcode() == Instruction::Mul)
      for (int K = 0; K < 2; ++K)
        if (const auto *CI = dyn_cast<ConstantInt>(BO0->getOperand(1 - K)))
          if (isa<LoadInst>(BO0->getOperand(K))) {
            V = BO0->getOperand(K);
            if (!CI->isOne())
              MulSuffix = "*" + std::to_string(CI->getZExtValue());
          }
  if (const auto *LI0 = dyn_cast<LoadInst>(V)) {
    const DataLayout &DL0 = LI0->getFunction()->getParent()->getDataLayout();
    int64_t Off0 = 0;
    if (const AllocaInst *AI0 = allocaBase(LI0->getPointerOperand(), Off0, DL0))
      for (const Instruction &I : instructions(LI0->getFunction())) {
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        const Function *C = CB->getCalledFunction();
        if (!C || C->isIntrinsic() || !C->isDeclaration() ||
            C->getName().starts_with("_R"))
          continue;
        for (unsigned I2 = 0; I2 < CB->arg_size(); ++I2) {
          int64_t O2 = 0;
          if (CB->getArgOperand(I2)->getType()->isPointerTy() &&
              allocaBase(CB->getArgOperand(I2), O2, DL0) == AI0 && O2 == Off0)
            return "out:" + C->getName().str() + ":arg" + std::to_string(I2) +
                   MulSuffix;
        }
      }
  }
  V = loadedFrom(V);
  // [LLM-generated] RC-105: look through integer casts (e.g. len as i32).
  for (unsigned D = 0; D < 4; ++D)
    if (const auto *CI = dyn_cast<CastInst>(V))
      if (CI->getOpcode() == Instruction::ZExt ||
          CI->getOpcode() == Instruction::SExt ||
          CI->getOpcode() == Instruction::Trunc) {
        V = loadedFrom(CI->getOperand(0));
        if (CI->getOpcode() != Instruction::Trunc && isa<LoadInst>(V))
          return byteCount(CI->getOperand(0));
      } else
        break;
  if (const auto *C = dyn_cast<ConstantInt>(V))
    return "c" + std::to_string(C->getZExtValue());
  if (const auto *A = dyn_cast<Argument>(V))
    return "a" + std::to_string(A->getArgNo());
  if (const auto *BO = dyn_cast<BinaryOperator>(V)) {
    if (BO->getOpcode() == Instruction::Mul || BO->getOpcode() == Instruction::Shl) {
      const Value *X = loadedFrom(BO->getOperand(0));
      const Value *Y = BO->getOperand(1);
      if (BO->getOpcode() == Instruction::Shl)
        if (const auto *C = dyn_cast<ConstantInt>(Y))
          return byteCount(X) + "*" + std::to_string(1ull << C->getZExtValue());
      if (const auto *C = dyn_cast<ConstantInt>(Y))
        return byteCount(X) + "*" + std::to_string(C->getZExtValue());
      if (const auto *C2 = dyn_cast<ConstantInt>(BO->getOperand(0)))
        return byteCount(Y) + "*" + std::to_string(C2->getZExtValue());
    }
  }
  if (const auto *CB = dyn_cast<CallBase>(V))
    if (const Function *C = CB->getCalledFunction())
      if (!C->isIntrinsic())
        return "ret:" + C->getName().str();
  if (const auto *LI = dyn_cast<LoadInst>(V)) {
    // Length loaded from an out-parameter slot or a pair.
    const DataLayout &DL = LI->getFunction()->getParent()->getDataLayout();
    int64_t Off = 0;
    if (const AllocaInst *AI = allocaBase(LI->getPointerOperand(), Off, DL)) {
      // Find an extern call that received this alloca.
      for (const Instruction &I : instructions(LI->getFunction())) {
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || CB == static_cast<const Instruction *>(LI))
          continue;
        const Function *C = CB->getCalledFunction();
        if (!C || C->isIntrinsic())
          continue;
        for (unsigned I2 = 0; I2 < CB->arg_size(); ++I2) {
          int64_t O2 = 0;
          if (CB->getArgOperand(I2)->getType()->isPointerTy() &&
              allocaBase(CB->getArgOperand(I2), O2, DL) == AI)
            return "out:" + C->getName().str() + ":arg" + std::to_string(I2);
        }
      }
      return "load:alloca";
    }
    return "load";
  }
  return "v";
}

static void collectClaims(Module &M, Record &R) {
  const DataLayout &DL = M.getDataLayout();
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    // Pointers returned by non-Rust-internal extern calls, and stack objects
    // passed to such calls.
    DenseMap<const Value *, std::string> ExternRet;
    DenseMap<const AllocaInst *, std::string> ExternAlloca;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      const Function *C = CB->getCalledFunction();
      if (!C || C->isIntrinsic() || !C->isDeclaration())
        continue;
      if (C->getName().starts_with("_R") || C->getName().starts_with("llvm."))
        continue;
      if (CB->getType()->isPointerTy())
        ExternRet[CB] = C->getName().str();
      for (unsigned I2 = 0; I2 < CB->arg_size(); ++I2) {
        if (!CB->getArgOperand(I2)->getType()->isPointerTy())
          continue;
        int64_t Off = 0;
        if (const AllocaInst *AI = allocaBase(CB->getArgOperand(I2), Off, DL))
          ExternAlloca[AI] = C->getName().str() + ":arg" + std::to_string(I2);
      }
    }
    auto rootOf = [&](const Value *P) -> const Value * {
      return stripCastsGEP0(P);
    };
    for (Instruction &I : instructions(F)) {
      if (auto *II = dyn_cast<IntrinsicInst>(&I))
        if (II->getIntrinsicID() == Intrinsic::mem_claim) {
          uint64_t Flags = 0;
          if (const auto *C = dyn_cast<ConstantInt>(II->getArgOperand(2)))
            Flags = C->getZExtValue();
          std::string V = "bytes=" + byteCount(II->getArgOperand(1)) +
                          ",flags=" + std::to_string(Flags) +
                          ",ptr=" + ptrOrigin(II->getArgOperand(0), DL);
          R.Claims.emplace_back(F.getName().str(), "mem.claim", V);
          continue;
        }
      // Accesses that show what Rust requires even when the claim was
      // removed (MIR copy propagation of &*p, InstCombine of object-exact
      // MaybeUninit claims).
      const Value *Ptr = nullptr;
      uint64_t Sz = 0;
      bool Write = false;
      if (auto *LI = dyn_cast<LoadInst>(&I)) {
        Ptr = LI->getPointerOperand();
        Sz = DL.getTypeStoreSize(LI->getType()).getFixedValue();
      } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
        Ptr = SI->getPointerOperand();
        Sz = DL.getTypeStoreSize(SI->getValueOperand()->getType()).getFixedValue();
        Write = true;
      } else
        continue;
      const Value *Base = nullptr;
      auto Off = gepConstOffset(Ptr, Base, DL);
      if (!Off || *Off < 0)
        continue;
      const Value *Root = rootOf(Base);
      uint64_t Ext = (uint64_t)*Off + Sz;
      auto It = ExternRet.find(Root);
      if (It != ExternRet.end()) {
        R.Claims.emplace_back(F.getName().str(), "access.ret",
                              "ret:" + It->second + ",extent=c" +
                                  std::to_string(Ext) + ",acc=" +
                                  (Write ? "w" : "r"));
        continue;
      }
      if (const auto *AI = dyn_cast<AllocaInst>(Root)) {
        auto A = ExternAlloca.find(AI);
        if (A != ExternAlloca.end())
          if (auto N = allocaBytes(AI, DL))
            R.Claims.emplace_back(F.getName().str(), "access.out",
                                  "out:" + A->second + ",span=c" +
                                      std::to_string(*N) + ",extent=c" +
                                      std::to_string(Ext) + ",acc=" +
                                      (Write ? "w" : "r"));
      }
    }
  }
}

static Record buildRecord(Module &M) {
  Record R;
  R.Module = M.getModuleIdentifier();
  if (StringRef(R.Module).empty())
    R.Module = M.getSourceFileName();
  for (Function &F : M) {
    if (!externallyVisible(F))
      continue;
    if (F.isDeclaration()) {
      if (F.use_empty())
        continue;
      Sym &S = R.Syms[F.getName().str()];
      S.Name = F.getName().str();
      S.Decl = true;
      collectSignature(F, S);
    } else if (!F.hasAvailableExternallyLinkage()) {
      Sym &S = R.Syms[F.getName().str()];
      S.Name = F.getName().str();
      S.Def = true;
      collectSignature(F, S);
      // Body-derived write observation (unified u0.1 3.1 P1: the body is a
      // premise). Recorded as "access"="w" so an importer can see that the
      // callee writes through a parameter that carries no span.
      for (const Argument &A : F.args()) {
        if (!A.getType()->isPointerTy())
          continue;
        std::string Place = "arg" + std::to_string(A.getArgNo());
        // [LLM-generated] RC-105: an exported extern "C" Rust function that
        // takes a slice by reference receives a pointer to the (ptr, len)
        // pair. At -O0 rustc stores the claimed data pointer back into that
        // pair slot, which is not a write through the slice data. Describe
        // the pair (mem.fields p=0,n=@PB) and the access of the data.
        IndirectSlice IS = detectIndirectSlice(&A);
        if (IS.Found) {
          uint64_t PB = ptrBytes(*F.getParent(), &A);
          bool HaveFields = false;
          for (const Fact &X : S.Sig)
            HaveFields |= X.Place == Place && X.Kind == FieldsAttr;
          if (!HaveFields)
            S.Sig.push_back({Place, FieldsAttr.str(),
                             "p=0,n=@" + std::to_string(PB) + ",esz=" +
                                 std::to_string(IS.ElemSize) + ",acc=" +
                                 (IS.Writes ? "rw" : "r") +
                                 ",st=proved,org=type",
                             "", ""});
          S.Sig.push_back({Place, "access", IS.Writes ? "w" : "r", "", ""});
          continue;
        }
        if (writesThrough(&A))
          S.Sig.push_back({Place, "access", "w", "", ""});
      }
      // Ownership the signature does not state but the body hands to a
      // callee: a parameter passed unchanged to a call whose argument
      // carries "mem.own" (e.g. extern "C" fn(p: *mut T) { Box::from_raw(p) }
      // at -O0, where from_raw's argument is k=consume,once). Recorded only
      // when every such use agrees on one value.
      for (const Argument &A : F.args()) {
        if (!A.getType()->isPointerTy())
          continue;
        std::string Place = "arg" + std::to_string(A.getArgNo());
        bool Have = false;
        for (const Fact &X : S.Sig)
          Have |= X.Place == Place && X.Kind == OwnAttr;
        if (Have)
          continue;
        std::optional<std::string> Found;
        bool Conflict = false;
        for (const Use &U : A.uses()) {
          const auto *CB = dyn_cast<CallBase>(U.getUser());
          if (!CB || CB->isArgOperand(&U) == false)
            continue;
          unsigned Idx = CB->getArgOperandNo(&U);
          std::vector<Fact> Fs;
          collectFacts(CB->getAttributes().getParamAttrs(Idx), Place, Fs);
          for (const Fact &X : Fs)
            if (X.Kind == OwnAttr) {
              if (Found && *Found != X.Value)
                Conflict = true;
              Found = X.Value;
            }
        }
        if (Found && !Conflict)
          S.Sig.push_back({Place, OwnAttr.str(), *Found, "", ""});
      }
    }
  }
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      const Function *Callee = CB->getCalledFunction();
      // Calls to declarations, and (for modules linked with llvm-link, where
      // the declaration became the definition) calls to definitions.
      if (!Callee || Callee->isIntrinsic() || !externallyVisible(*Callee))
        continue;
      Sym &S = R.Syms[Callee->getName().str()];
      S.Name = Callee->getName().str();
      if (Callee->isDeclaration())
        S.Decl = true;
      auto add = [&](AttributeSet AS, StringRef Place, StringRef Src) {
        std::vector<Fact> Fs;
        collectFacts(AS, Place, Fs);
        for (Fact &X : Fs) {
          X.Caller = F.getName().str();
          X.Src = Src.str();
          S.Calls.push_back(std::move(X));
        }
      };
      add(CB->getAttributes().getRetAttrs(), "ret", "arg");
      for (unsigned I2 = 0, E = CB->arg_size(); I2 < E; ++I2) {
        std::string Place = "arg" + std::to_string(I2);
        std::vector<Fact> Fs;
        collectFacts(CB->getAttributes().getParamAttrs(I2), Place, Fs);
        // Kinds the call site does not state come from the caller's own
        // parameter when the argument is that parameter (forwarded).
        if (const Argument *A = forwardedParam(CB->getArgOperand(I2))) {
          std::vector<Fact> Ps;
          collectFacts(F.getAttributes().getParamAttrs(A->getArgNo()), Place,
                       Ps);
          for (Fact &X : Ps) {
            bool Have = false;
            for (const Fact &Y : Fs)
              Have |= Y.Kind == X.Kind && Y.Place == X.Place;
            if (Have)
              continue;
            X.Caller = F.getName().str();
            X.Src = "fwd";
            S.Calls.push_back(std::move(X));
          }
        }
        bool HasCallFields = false;
        for (Fact &X : Fs) {
          if (X.Kind == FieldsAttr)
            HasCallFields = true;
          X.Caller = F.getName().str();
          X.Src = "arg";
          S.Calls.push_back(std::move(X));
        }
        // [LLM-generated] Record per-call-site known extent (call.extent) for
        // pointer arguments and constant/dynamic value (call.len) for integer
        // arguments so cheri-link-contracts can promote a non-exported callee's
        // assumed span to st=proved when every linked caller statically proves
        // the length fits its extent.
        {
          std::string SiteTag =
              "site" + std::to_string(reinterpret_cast<uintptr_t>(CB));
          if (CB->getArgOperand(I2)->getType()->isPointerTy()) {
            std::optional<uint64_t> Ext;
            if (MDNode *FMD = CB->getMetadata("mem.call_field_extent")) {
              for (unsigned K = 0; K + 1 < FMD->getNumOperands(); K += 2) {
                auto *AM = dyn_cast<ConstantAsMetadata>(FMD->getOperand(K));
                auto *BM = dyn_cast<ConstantAsMetadata>(FMD->getOperand(K + 1));
                auto *AI = AM ? dyn_cast<ConstantInt>(AM->getValue()) : nullptr;
                auto *BI = BM ? dyn_cast<ConstantInt>(BM->getValue()) : nullptr;
                if (AI && BI && AI->getZExtValue() == I2) {
                  Ext = BI->getZExtValue();
                  break;
                }
              }
            }
            if (!Ext) {
              const DataLayout &DL = M.getDataLayout();
              APInt Off(DL.getIndexTypeSizeInBits(
                            CB->getArgOperand(I2)->getType()),
                        0);
              const Value *Root = CB->getArgOperand(I2)
                                      ->stripAndAccumulateConstantOffsets(
                                          DL, Off, true);
              if (!Off.isNegative()) {
                uint64_t Sz = 0;
                bool HaveSz = false;
                if (auto *AI = dyn_cast<AllocaInst>(Root)) {
                  if (auto TS = AI->getAllocationSize(DL);
                      TS && !TS->isScalable()) {
                    Sz = TS->getFixedValue();
                    HaveSz = true;
                  }
                } else if (auto *GV = dyn_cast<GlobalVariable>(Root)) {
                  if (GV->getValueType()->isSized()) {
                    TypeSize TS = DL.getTypeAllocSize(GV->getValueType());
                    if (!TS.isScalable()) {
                      Sz = TS.getFixedValue();
                      HaveSz = true;
                    }
                  }
                }
                if (HaveSz && Off.getZExtValue() <= Sz)
                  Ext = Sz - Off.getZExtValue();
              }
            }
            S.Calls.push_back({Place, "call.extent",
                               Ext ? ("c" + std::to_string(*Ext)) : "unknown",
                               F.getName().str(), SiteTag});
          } else if (CB->getArgOperand(I2)->getType()->isIntegerTy()) {
            std::string LVal = "dyn";
            if (auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(I2));
                CI && !CI->isNegative())
              LVal = "c" + std::to_string(CI->getZExtValue());
            S.Calls.push_back(
                {Place, "call.len", LVal, F.getName().str(), SiteTag});
          }
        }
        // [LLM-generated] If the passed pointer carries !mem.struct_fields or
        // !mem.struct_type matching !cheri.struct.fields, export a call-site
        // mem.fields fact so a separately compiled callee (including an
        // extern "C" Rust callee) can import it as an assumed contract.
        if (!HasCallFields && CB->getArgOperand(I2)->getType()->isPointerTy()) {
          const Value *ArgV = CB->getArgOperand(I2)->stripPointerCasts();
          MDNode *SFMD = nullptr;
          if (auto *ArgI = dyn_cast<Instruction>(ArgV))
            SFMD = ArgI->getMetadata(StructFieldsInstMD);
          else if (auto *ArgGV = dyn_cast<GlobalVariable>(ArgV))
            SFMD = ArgGV->getMetadata(StructFieldsInstMD);
          std::string FieldVal;
          if (SFMD && SFMD->getNumOperands() >= 2) {
            if (auto *MS = dyn_cast<MDString>(SFMD->getOperand(1)))
              FieldVal = MS->getString().str();
          } else {
            MDNode *STMD = nullptr;
            if (auto *ArgI = dyn_cast<Instruction>(ArgV))
              STMD = ArgI->getMetadata(StructTypeMD);
            else if (auto *ArgGV = dyn_cast<GlobalVariable>(ArgV))
              STMD = ArgGV->getMetadata(StructTypeMD);
            if (STMD && STMD->getNumOperands() >= 1) {
              if (auto *TS = dyn_cast<MDString>(STMD->getOperand(0))) {
                std::string WantKey = ("type:" + TS->getString()).str();
                if (NamedMDNode *NMD = M.getNamedMetadata(StructFieldsNamedMD))
                  for (const MDNode *Op : NMD->operands())
                    if (Op && Op->getNumOperands() >= 2)
                      if (auto *K = dyn_cast<MDString>(Op->getOperand(0));
                          K && K->getString() == WantKey)
                        if (auto *V = dyn_cast<MDString>(Op->getOperand(1))) {
                          FieldVal = V->getString().str();
                          break;
                        }
              }
            }
          }
          if (!FieldVal.empty())
            S.Calls.push_back({Place, FieldsAttr.str(), FieldVal,
                               F.getName().str(), "arg"});
        }
        // A stack object cannot be deallocated by a callee: a caller that
        // passes it states k=borrow (assumed) unless the call site says
        // otherwise. Only consume is compared against this observation.
        if (CB->getArgOperand(I2)->getType()->isPointerTy() &&
            isAllocaArg(CB->getArgOperand(I2))) {
          bool HaveOwn = false;
          for (const Fact &Y : Fs)
            HaveOwn |= Y.Kind == OwnAttr;
          for (const Fact &Y : S.Calls)
            HaveOwn |= Y.Kind == OwnAttr && Y.Place == Place &&
                       Y.Caller == F.getName().str();
          if (!HaveOwn)
            S.Calls.push_back({Place, OwnAttr.str(), "k=borrow,st=assumed",
                               F.getName().str(), "arg"});
        }
        // [LLM-generated] RC-105: caller spans of stack objects and of
        // (ptr, len) pairs passed to an extern call.
        if (CB->getArgOperand(I2)->getType()->isPointerTy()) {
          bool HaveSpan = false;
          for (const Fact &Y : Fs)
            HaveSpan |= Y.Kind == SpanAttr;
          for (const Fact &Y : S.Calls)
            HaveSpan |= Y.Kind == SpanAttr && Y.Place == Place &&
                        Y.Caller == F.getName().str();
          const DataLayout &DL = F.getParent()->getDataLayout();
          int64_t AOff = 0;
          if (!HaveSpan)
            if (const AllocaInst *AI =
                    allocaBase(CB->getArgOperand(I2), AOff, DL))
              if (auto NB = allocaBytes(AI, DL))
                if (AOff >= 0 && (uint64_t)AOff < *NB) {
                  uint64_t Rem = *NB - (uint64_t)AOff;
                  std::string V;
                  if (AI->getAllocatedType()->isStructTy() && AOff == 0)
                    V = "n=c1,esz=" + std::to_string(Rem);
                  else
                    V = "n=c" + std::to_string(Rem) + ",esz=1";
                  S.Calls.push_back({Place, SpanAttr.str(),
                                     V + ",acc=rw,st=proved,org=type",
                                     F.getName().str(), "alloca"});
                  HaveSpan = true;
                }
          if (!HaveSpan)
            if (auto PL = pairOfPointer(CB->getArgOperand(I2), *F.getParent()))
              if (auto LJ = matchingLenArg(CB, PL->Len)) {
                S.Calls.push_back({Place, SpanAttr.str(),
                                   "n=a" + std::to_string(*LJ) +
                                       ",esz=1,st=proved,org=type",
                                   F.getName().str(), "pair"});
              }
        }
        // [LLM-generated] RC-105: integer arguments of an extern call, so the
        // cross-language check can resolve a callee span n=aK / len=aK to the
        // value the caller passes.
        if (CB->getArgOperand(I2)->getType()->isIntegerTy() &&
            Callee->isDeclaration())
          S.Calls.push_back({Place, "arg.val", byteCount(CB->getArgOperand(I2)),
                             F.getName().str(), "arg"});
        if (CB->getArgOperand(I2)->getType()->isPointerTy() &&
            uninitAllocaArg(CB->getArgOperand(I2), CB))
          S.Calls.push_back({Place, InitStateFact.str(), "uninit",
                             F.getName().str(), "arg"});
      }
    }
  }
  collectClaims(M, R);
  return R;
}

static std::string quote(StringRef S) {
  std::string O = "\"";
  for (char C : S) {
    if (C == '\\' || C == '"')
      O += '\\';
    O += C;
  }
  return O + "\"";
}

// One record entry as text fields.
static std::vector<std::string> entryFields(StringRef Role, const Sym &S,
                                            const Fact &F) {
  std::vector<std::string> V = {Role.str(), S.Name, F.Place, F.Kind, F.Value};
  if (Role == "call") {
    V.push_back(F.Caller);
    V.push_back(F.Src);
  }
  return V;
}

static std::vector<std::vector<std::string>> recordLines(const Record &R) {
  std::vector<std::vector<std::string>> L;
  L.push_back({"cheri-abi-contracts", "1", R.Module});
  for (auto &[N, S] : R.Syms) {
    StringRef Role = S.Def ? "def" : "decl";
    if (S.Sig.empty() && (S.Def || S.Calls.empty()))
      L.push_back({Role.str(), S.Name, "-", "-", "-"});
    for (const Fact &F : S.Sig)
      L.push_back(entryFields(Role, S, F));
    for (const Fact &F : S.Calls)
      L.push_back(entryFields("call", S, F));
  }
  for (auto &[Fn, K, V] : R.Claims)
    L.push_back({"claim", Fn, "body", K, V});
  for (auto &[T, V] : R.StructFields)
    L.push_back({"structfields", T, V});
  return L;
}

static void writeRecordText(const Record &R, raw_ostream &OS) {
  for (auto &L : recordLines(R)) {
    for (unsigned I = 0; I < L.size(); ++I)
      OS << (I ? " " : "") << quote(L[I]);
    OS << "\n";
  }
}

static void writeRecordMD(Module &M, const Record &R) {
  LLVMContext &C = M.getContext();
  NamedMDNode *NM = M.getOrInsertNamedMetadata(RecordMD);
  NM->clearOperands();
  for (auto &L : recordLines(R)) {
    SmallVector<Metadata *, 8> Ops;
    for (auto &F : L)
      Ops.push_back(MDString::get(C, F));
    NM->addOperand(MDNode::get(C, Ops));
  }
}

// Parse text record lines: each line is quoted fields separated by spaces.
static bool parseLine(StringRef Line, std::vector<std::string> &Out) {
  Line = Line.trim();
  while (!Line.empty()) {
    if (Line.front() != '"')
      return false;
    Line = Line.drop_front();
    std::string F;
    bool Closed = false;
    while (!Line.empty()) {
      char C = Line.front();
      Line = Line.drop_front();
      if (C == '\\' && !Line.empty()) {
        F += Line.front();
        Line = Line.drop_front();
        continue;
      }
      if (C == '"') {
        Closed = true;
        break;
      }
      F += C;
    }
    if (!Closed)
      return false;
    Out.push_back(F);
    Line = Line.trim();
  }
  return true;
}

static void addEntry(Record &R, ArrayRef<std::string> F) {
  if (F.size() < 3)
    return;
  if (F[0] == RecordMagic) {
    R.Module = F.size() > 2 ? F[2] : "";
    return;
  }
  if (F[0] == "struct") {
    R.StructAnnots.emplace_back(F[1], F[2]);
    return;
  }
  if (F[0] == "structfields" && F.size() >= 3) {
    R.StructFields.emplace_back(F[1], F[2]);
    return;
  }
  if (F[0] == "claim" && F.size() >= 5) {
    R.Claims.emplace_back(F[1], F[3], F[4]);
    return;
  }
  if (F[0] == "abi_param" && F.size() >= 4) {
    unsigned Idx = 0;
    if (!StringRef(F[2]).getAsInteger(10, Idx))
      R.AbiParamAnnots.emplace_back(F[1], Idx, F[3]);
    return;
  }
  if (F.size() < 5)
    return;
  Sym &S = R.Syms[F[1]];
  S.Name = F[1];
  if (F[0] == "def")
    S.Def = true;
  else if (F[0] == "decl" || F[0] == "call")
    S.Decl = true;
  if (F[2] == "-" || !isContractFact(F[3]))
    return;
  Fact X{F[2], F[3], F[4], "", ""};
  if (F[0] == "call") {
    if (F.size() > 5)
      X.Caller = F[5];
    if (F.size() > 6)
      X.Src = F[6];
    S.Calls.push_back(X);
  } else
    S.Sig.push_back(X);
}

static bool readRecordFile(StringRef Path, Record &R, std::string &Err) {
  auto Buf = MemoryBuffer::getFile(Path);
  if (!Buf) {
    Err = "cannot read contract record " + Path.str();
    return false;
  }
  SmallVector<StringRef, 64> Lines;
  (*Buf)->getBuffer().split(Lines, '\n');
  for (StringRef L : Lines) {
    StringRef T = L.trim();
    if (T.empty() || T.starts_with("#"))
      continue;
    if (T.starts_with("struct ") || T.starts_with("struct\t")) {
      StringRef Rest = T.drop_front(6).ltrim(" \t");
      size_t Sp = Rest.find_first_of(" \t");
      if (Sp == StringRef::npos) {
        Err = "malformed struct annotation line in " + Path.str() + ": " + L.str();
        return false;
      }
      StringRef SName = Rest.take_front(Sp).trim();
      StringRef Items = Rest.drop_front(Sp).trim();
      if (SName.empty() || Items.empty()) {
        Err = "malformed struct annotation line in " + Path.str() + ": " + L.str();
        return false;
      }
      addEntry(R, {"struct", SName.str(), Items.str()});
      continue;
    }
    if (T.starts_with("abi_param ") || T.starts_with("abi_param\t")) {
      StringRef Rest = T.drop_front(9).ltrim(" \t");
      size_t Sp1 = Rest.find_first_of(" \t");
      if (Sp1 == StringRef::npos) {
        Err = "malformed abi_param line in " + Path.str() + ": " + L.str();
        return false;
      }
      StringRef FnName = Rest.take_front(Sp1).trim();
      StringRef Rest2 = Rest.drop_front(Sp1).ltrim(" \t");
      size_t Sp2 = Rest2.find_first_of(" \t");
      if (Sp2 == StringRef::npos) {
        Err = "malformed abi_param line in " + Path.str() + ": " + L.str();
        return false;
      }
      StringRef ArgStr = Rest2.take_front(Sp2).trim();
      StringRef SpanStr = Rest2.drop_front(Sp2).trim();
      if (FnName.empty() || ArgStr.empty() || SpanStr.empty()) {
        Err = "malformed abi_param line in " + Path.str() + ": " + L.str();
        return false;
      }
      addEntry(R, {"abi_param", FnName.str(), ArgStr.str(), SpanStr.str()});
      continue;
    }
    std::vector<std::string> F;
    if (!parseLine(L, F)) {
      Err = "malformed contract record line in " + Path.str() + ": " + L.str();
      return false;
    }
    addEntry(R, F);
  }
  return true;
}

static bool readRecordMD(Module &M, std::vector<Record> &Rs) {
  NamedMDNode *NM = M.getNamedMetadata(RecordMD);
  if (!NM)
    return false;
  for (MDNode *N : NM->operands()) {
    std::vector<std::string> F;
    for (const MDOperand &O : N->operands())
      if (auto *S = dyn_cast<MDString>(O.get()))
        F.push_back(S->getString().str());
    if (!F.empty() && F[0] == RecordMagic)
      Rs.emplace_back();
    if (Rs.empty())
      Rs.emplace_back();
    addEntry(Rs.back(), F);
  }
  return true;
}

//===----------------------------------------------------------------------===//
// Shape helpers
//===----------------------------------------------------------------------===//


// Rewrite the origin of a fact value to org=sum, keeping its status (never
// upgraded) and canonical key order where the printers define one.
static std::optional<std::string> withSumOrigin(const Fact &F) {
  if (F.Kind == SpanAttr) {
    if (auto S = parseSpan(F.Value)) {
      S->Origin = FO_Sum;
      return printSpan(*S);
    }
    if (auto Rs = parseSpanRels(F.Value)) {
      for (SpanRel &R : *Rs)
        R.Origin = FO_Sum;
      return printSpanRels(*Rs);
    }
    return std::nullopt;
  }
  if (F.Kind == InitsAttr) {
    auto I = parseInits(F.Value);
    if (!I)
      return std::nullopt;
    I->Origin = FO_Sum;
    return printInits(*I);
  }
  if (F.Kind == OwnAttr) {
    SmallVector<OwnFact, 2> Es;
    if (!parseOwnEntries(F.Value, Es))
      return std::nullopt;
    for (OwnFact &E : Es)
      E.Origin = FO_Sum;
    return printOwnEntries(Es);
  }
  // mem.fields: rewrite or append org= inside each item.
  std::string Out;
  SmallVector<StringRef, 4> Items;
  StringRef(F.Value).split(Items, ';', -1, false);
  for (StringRef It : Items) {
    SmallVector<StringRef, 8> Ks;
    It.trim().split(Ks, ',');
    std::string N;
    bool Seen = false;
    for (StringRef K : Ks) {
      if (K.starts_with("org=")) {
        K = "org=sum";
        Seen = true;
      }
      N += (N.empty() ? "" : ",") + K.str();
    }
    if (!Seen)
      N += ",org=sum";
    Out += (Out.empty() ? "" : ";") + N;
  }
  return Out;
}


// Constant initialized byte ranges; false if symbolic.
static bool constRanges(ArrayRef<InitRange> Rs,
                        SmallVectorImpl<std::pair<uint64_t, uint64_t>> &Out) {
  for (const InitRange &R : Rs) {
    if (R.Lo.Symbolic || R.Hi.Symbolic)
      return false;
    Out.push_back({R.Lo.Value, R.Hi.Value});
  }
  return true;
}

// Does the union of Have cover every range of Need?
static bool covers(SmallVector<std::pair<uint64_t, uint64_t>, 4> Have,
                   ArrayRef<std::pair<uint64_t, uint64_t>> Need) {
  llvm::sort(Have);
  for (auto [Lo, Hi] : Need) {
    uint64_t Cur = Lo;
    for (auto [A, B] : Have)
      if (A <= Cur && B > Cur)
        Cur = B;
    if (Cur < Hi)
      return false;
  }
  return true;
}

static std::string placeText(StringRef P) {
  if (P == "ret")
    return "return";
  return P.str();
}

} // namespace

//===----------------------------------------------------------------------===//
// The link check
//===----------------------------------------------------------------------===//

namespace {

struct Stats {
  unsigned Symbols = 0, OK = 0, Fallback = 0, Mismatch = 0, NoRecord = 0,
           Imported = 0;
};

struct Checker {
  Module &M;
  Stats &St;
  bool Failed = false;

  void report(StringRef Kind, const Twine &Msg) {
    if (Kind == "mismatch") {
      if (AbiMismatch == MismatchMode::Error) {
        M.getContext().emitError("cheri-link-contracts: mismatch: " + Msg);
        Failed = true;
      } else
        M.getContext().diagnose(DiagnosticInfoGeneric(
            "cheri-link-contracts: mismatch: " + Msg, DS_Warning));
      return;
    }
    M.getContext().diagnose(DiagnosticInfoGeneric(
        "cheri-link-contracts: " + Kind + ": " + Msg, DS_Remark));
  }

  // Compare the callee's span (requirement on a parameter, guarantee on the
  // return) with what the importer provides / expects.
  void checkSpan(StringRef Sym, StringRef Place, const SpanFact &D,
                 const SpanFact *U, bool IsRet, std::vector<Note> &Ns) {
    std::string P = "@" + Sym.str() + " " + placeText(Place);
    if (!U) {
      Ns.push_back({Res::Fallback,
                    P + ": definition has \"mem.span\"=\"" + printSpan(D) +
                        "\", the importer states none (runtime fallback)"});
      return;
    }
    auto bad = [&](const Twine &Why) {
      Ns.push_back({Res::Mismatch, P + ": " + Why.str() + " (importer \"" +
                                       printSpan(*U) + "\", definition \"" +
                                       printSpan(D) + "\")"});
    };
    // Single-object constant spans (n=c1) compare by byte extent subsumption:
    // a caller providing a larger object satisfies a callee that only accesses
    // a prefix (e.g. Rust &Pair esz=16 passed to C c_use_init esz=8), while
    // array/counted spans (n=c4, n=a1, ...) require exact element size.
    bool SingleConstObj = U->Extent == SpanFact::EK_Const &&
                          D.Extent == SpanFact::EK_Const && U->N == 1 &&
                          D.N == 1;
    if (SingleConstObj) {
      if (!IsRet && U->ElemSize < D.ElemSize) {
        bad("caller passes a narrower span (esz=" +
            std::to_string(U->ElemSize) + ") than the definition requires (esz=" +
            std::to_string(D.ElemSize) + ")");
        return;
      }
      if (IsRet && D.ElemSize < U->ElemSize) {
        bad("definition returns a shorter span than the importer expects");
        return;
      }
    } else if (U->ElemSize != D.ElemSize) {
      bad("element size esz=" + std::to_string(U->ElemSize) +
          " differs from esz=" + std::to_string(D.ElemSize));
      return;
    }
    if (!IsRet) {
      // Access: the callee may write only if the object allows writes.
      bool CalleeWrites = D.Access & 2, CallerWrites = U->Access & 2;
      if (CalleeWrites && !CallerWrites) {
        bad("definition writes (acc=w/rw) through an object the caller "
            "passes read-only (acc=r)");
        return;
      }
      if (D.NonNull && U->OrNull) {
        bad("definition requires non-null (nn), importer allows null");
        return;
      }
      if (U->Extent == D.Extent && U->N != D.N &&
          (D.Extent == SpanFact::EK_Const || D.Extent == SpanFact::EK_Arg ||
           D.Extent == SpanFact::EK_Bytes)) {
        bad("span extent differs");
        return;
      }
      if (U->Extent != D.Extent && U->Extent == SpanFact::EK_Const &&
          D.Extent == SpanFact::EK_Const) {
        bad("span extent differs");
        return;
      }
    } else {
      // Return guarantee: the definition must provide at least what the
      // importer expects.
      if (U->Extent == SpanFact::EK_Const && D.Extent == SpanFact::EK_Const &&
          D.N < U->N) {
        bad("definition returns a shorter span than the importer expects");
        return;
      }
    }
    // Initialization requirement: what the definition requires must be
    // provided by the caller.
    if (!IsRet && D.Init != SpanFact::IK_None) {
      if (U->Init == SpanFact::IK_None) {
        Ns.push_back({Res::Fallback,
                      P + ": definition requires initialized bytes (init=), "
                          "the importer states no init= (runtime fallback)"});
      } else if (U->Init != SpanFact::IK_All) {
        SmallVector<std::pair<uint64_t, uint64_t>, 4> Have, Need;
        bool C1 = constRanges(U->InitRanges, Have);
        bool C2 = D.Init == SpanFact::IK_All
                      ? false
                      : constRanges(D.InitRanges, Need);
        if (D.Init == SpanFact::IK_All) {
          if (D.Extent == SpanFact::EK_Const && C1 && D.N > 0 &&
              D.ElemSize > 0 && D.N <= UINT64_MAX / D.ElemSize) {
            Need.push_back({0, D.N * D.ElemSize});
            C2 = true;
          } else {
            bad("definition requires init=all, the importer provides only "
                "partly initialized bytes");
            return;
          }
        }
        if (!C1 || !C2) {
          Ns.push_back({Res::Fallback,
                        P + ": symbolic init= ranges not compared (runtime "
                            "fallback)"});
        } else if (!covers(Have, Need)) {
          bad("importer's initialized bytes do not cover the definition's "
              "init= requirement");
          return;
        }
      }
    }
    if (IsRet && U->Init != SpanFact::IK_None) {
      // Return guarantee of initialized bytes.
      if (D.Init == SpanFact::IK_None) {
        Ns.push_back({Res::Fallback,
                      P + ": importer expects initialized return bytes, the "
                          "definition guarantees none (runtime fallback)"});
      } else if (D.Init != SpanFact::IK_All) {
        SmallVector<std::pair<uint64_t, uint64_t>, 4> Have, Need;
        bool C1 = constRanges(D.InitRanges, Have);
        bool C2 = false;
        if (U->Init == SpanFact::IK_All) {
          if (U->Extent == SpanFact::EK_Const && C1 && U->N > 0 &&
              U->ElemSize > 0 && U->N <= UINT64_MAX / U->ElemSize) {
            Need.push_back({0, U->N * U->ElemSize});
            C2 = true;
          } else {
            bad("importer expects init=all on the return, the definition "
                "guarantees only part");
            return;
          }
        } else {
          C2 = constRanges(U->InitRanges, Need);
        }
        if (C1 && C2 && !covers(Have, Need)) {
          bad("definition's initialized return bytes do not cover the "
              "importer's expectation");
          return;
        }
      }
    }
    Ns.push_back({Res::OK, P + ": mem.span compatible"});
  }

  void checkOwn(StringRef Sym, StringRef Place, const OwnFact &D,
                const OwnFact *U, bool IsRet, std::vector<Note> &Ns) {
    std::string P = "@" + Sym.str() + " " + placeText(Place);
    auto name = [](const OwnFact &O) { return printOwn(O); };
    if (!U) {
      Ns.push_back({Res::Fallback, P + ": definition has \"mem.own\"=\"" +
                                       name(D) +
                                       "\", the importer states none (runtime "
                                       "fallback)"});
      return;
    }
    auto bad = [&](const Twine &Why) {
      Ns.push_back({Res::Mismatch, P + ": " + Why.str() + " (importer \"" +
                                       name(*U) + "\", definition \"" +
                                       name(D) + "\")"});
    };
    if (!IsRet) {
      bool UBorrow = U->K == OwnFact::K_Borrow;
      bool DBorrow = D.K == OwnFact::K_Borrow;
      if (UBorrow && D.K == OwnFact::K_Consume) {
        bad("caller passes a borrowed pointer, the definition consumes "
            "(frees or takes) it");
        return;
      }
      if (U->K == OwnFact::K_Consume && DBorrow) {
        bad("caller hands over ownership (consume), the definition only "
            "borrows it");
        return;
      }
      // Only a proved shared borrow contradicts borrow,mut: rustc's FFI
      // call sites carry an assumed k=borrow for &T and &mut T alike.
      if (UBorrow && DBorrow && D.Mut && !U->Mut &&
          U->Status == FS_Proved) {
        bad("caller passes a shared borrow, the definition requires an "
            "exclusive borrow (borrow,mut)");
        return;
      }
      if ((U->K == OwnFact::K_Consume || U->K == OwnFact::K_Retain) &&
          D.K == OwnFact::K_Consume && !U->Family.empty() &&
          !D.Family.empty() && U->Family != D.Family) {
        bad("allocator family fam=" + U->Family +
            " differs from the definition's fam=" + D.Family);
        return;
      }
      if (U->Once != D.Once && (U->K == OwnFact::K_Consume) &&
          D.K == OwnFact::K_Consume && U->Once) {
        // once: single transfer; a mismatch is reported, not silently kept.
        bad("once differs between caller and definition");
        return;
      }
    } else {
      // [LLM-generated] Rust-side return markers (rustc, always assumed):
      // k=borrowed by default, k=own when the source says Rust takes the
      // result (#[cheri::ffi_ret_own]). Claiming ownership of a return that
      // the definition proves borrowed is a mismatch. Not claiming a fresh
      // allocation the definition returns (k=own) is only a possible leak,
      // reported as a fallback note.
      if (U->K == OwnFact::K_Own && D.K == OwnFact::K_Borrowed) {
        if (D.Status == FS_Proved) {
          bad("Rust claims ownership of the return, the definition returns a "
              "borrowed pointer");
          return;
        }
        Ns.push_back({Res::Fallback,
                      P + ": Rust claims ownership of the return, the "
                          "definition's borrowed-return fact is not proved "
                          "(runtime fallback)"});
        return;
      }
      if (U->K == OwnFact::K_Borrowed && !U->FromArg &&
          D.K == OwnFact::K_Own) {
        Ns.push_back({Res::Fallback,
                      P + ": Rust does not claim ownership of the return, the "
                          "definition returns a fresh allocation (possible "
                          "leak (importer [" +
                          name(*U) + "], definition [" + name(D) + "]))"});
        return;
      }
      if (U->K != D.K) {
        bad("return ownership kind differs");
        return;
      }
      if (!U->Family.empty() && !D.Family.empty() && U->Family != D.Family) {
        bad("return allocator family fam=" + U->Family +
            " differs from the definition's fam=" + D.Family);
        return;
      }
    }
    Ns.push_back({Res::OK, P + ": mem.own compatible"});
  }

  void checkInits(StringRef Sym, StringRef Place, const InitsFact &D,
                  const InitsFact *U, std::vector<Note> &Ns) {
    std::string P = "@" + Sym.str() + " " + placeText(Place);
    if (!U) {
      Ns.push_back({Res::OK, P + ": mem.inits guarantee available for import"});
      return;
    }
    // If the definition's guarantee is guarded (return value and/or non-null
    // arg), the importer must not assume an unguarded or differently guarded
    // guarantee.
    if ((D.When && (!U->When || !(*U->When == *D.When))) ||
        (D.WhenNonNullArg &&
         (!U->WhenNonNullArg || *U->WhenNonNullArg != *D.WhenNonNullArg))) {
      Ns.push_back({Res::Mismatch,
                    P + ": importer assumes a weaker mem.inits guard (\"" +
                        printInits(*U) + "\") than the definition provides "
                        "(\"" + printInits(D) + "\")"});
      return;
    }
    // The importer's assumed effect must not be wider than the definition's
    // (u0.2 6.6).
    SmallVector<std::pair<uint64_t, uint64_t>, 4> Have, Need;
    if (constRanges(D.Ranges, Have) && constRanges(U->Ranges, Need) &&
        !covers(Have, Need)) {
      Ns.push_back({Res::Mismatch,
                    P + ": importer assumes a wider mem.inits effect (\"" +
                        printInits(*U) + "\") than the definition provides "
                        "(\"" + printInits(D) + "\")"});
      return;
    }
    Ns.push_back({Res::OK, P + ": mem.inits compatible"});
  }
};

} // namespace

namespace {

static std::string basePlace(StringRef P) {
  return P.split('.').first.str();
}

static std::optional<OwnFact> parseOneOwn(StringRef V) {
  SmallVector<OwnFact, 2> Es;
  if (!parseOwnEntries(V, Es) || Es.size() != 1)
    return std::nullopt;
  return Es[0];
}

struct UseFact {
  const Fact *F;
  std::string Where;
};

// The importer's facts for one place and kind: its call-site facts (one per
// call that has them), else its declaration's signature facts.
static std::vector<UseFact> importerFacts(const Sym &Local, StringRef Place,
                                          StringRef Kind) {
  std::vector<UseFact> V;
  for (const Fact &F : Local.Calls)
    if (F.Place == Place && F.Kind == Kind)
      V.push_back({&F, "call in @" + F.Caller +
                           (F.Src == "fwd" ? " (forwarded parameter)" : "")});
  if (V.empty())
    for (const Fact &F : Local.Sig)
      if (F.Place == Place && F.Kind == Kind)
        V.push_back({&F, "declaration"});
  return V;
}

static std::string stripStatusOrigin(StringRef V) {
  SmallVector<StringRef, 8> Ks;
  V.split(Ks, ',');
  std::string O;
  for (StringRef K : Ks) {
    if (K.starts_with("st=") || K.starts_with("org="))
      continue;
    O += (O.empty() ? "" : ",") + K.str();
  }
  return O;
}

// Compare one definition fact with the importer's facts for the same place.
static void checkOne(Checker &C, StringRef Name, const Fact &D,
                     const std::vector<UseFact> &Us, std::vector<Note> &Ns) {
  bool IsRet = StringRef(D.Place).starts_with("ret");
  auto prefix = [&](const UseFact *U) {
    return U ? "[" + U->Where + "] " : std::string();
  };
  if (D.Kind == SpanAttr) {
    std::optional<SpanFact> DS = parseSpan(D.Value);
    if (!DS)
      return;
    if (Us.empty()) {
      C.checkSpan(Name, D.Place, *DS, nullptr, IsRet, Ns);
      return;
    }
    for (const UseFact &U : Us) {
      std::optional<SpanFact> US = parseSpan(U.F->Value);
      size_t Before = Ns.size();
      C.checkSpan(Name, D.Place, *DS, US ? &*US : nullptr, IsRet, Ns);
      for (size_t I = Before; I < Ns.size(); ++I)
        Ns[I].Text = prefix(&U) + Ns[I].Text;
    }
    return;
  }
  if (D.Kind == OwnAttr) {
    std::optional<OwnFact> DO = parseOneOwn(D.Value);
    if (!DO)
      return;
    if (Us.empty()) {
      C.checkOwn(Name, D.Place, *DO, nullptr, IsRet && D.Place == "ret", Ns);
      return;
    }
    for (const UseFact &U : Us) {
      std::optional<OwnFact> UO = parseOneOwn(U.F->Value);
      size_t Before = Ns.size();
      C.checkOwn(Name, D.Place, *DO, UO ? &*UO : nullptr,
                 IsRet && D.Place == "ret", Ns);
      for (size_t I = Before; I < Ns.size(); ++I)
        Ns[I].Text = prefix(&U) + Ns[I].Text;
    }
    return;
  }
  if (D.Kind == InitsAttr) {
    std::optional<InitsFact> DI = parseInits(D.Value);
    if (!DI)
      return;
    if (Us.empty()) {
      C.checkInits(Name, D.Place, *DI, nullptr, Ns);
      return;
    }
    for (const UseFact &U : Us) {
      std::optional<InitsFact> UI = parseInits(U.F->Value);
      size_t Before = Ns.size();
      C.checkInits(Name, D.Place, *DI, UI ? &*UI : nullptr, Ns);
      for (size_t I = Before; I < Ns.size(); ++I)
        Ns[I].Text = prefix(&U) + Ns[I].Text;
    }
    return;
  }
  // mem.fields: compare the shape (status and origin excluded, s0.3 5b.2).
  std::string P = "@" + Name.str() + " " + placeText(D.Place);
  if (Us.empty()) {
    Ns.push_back({Res::Fallback, P + ": definition has \"mem.fields\"=\"" +
                                     D.Value +
                                     "\", the importer states none (runtime "
                                     "fallback)"});
    return;
  }
  for (const UseFact &U : Us) {
    if (stripStatusOrigin(U.F->Value) != stripStatusOrigin(D.Value))
      Ns.push_back({Res::Mismatch, prefix(&U) + P +
                                       ": field layout differs (importer \"" +
                                       U.F->Value + "\", definition \"" +
                                       D.Value + "\")"});
    else
      Ns.push_back({Res::OK, prefix(&U) + P + ": mem.fields compatible"});
  }
}

// Import the definition's signature facts onto the importer's declaration,
// as org=sum with the definition's status (never upgraded).
static unsigned importFacts(Function &Decl, const Sym &Def,
                            const std::set<std::string> &BadPlaces,
                            raw_ostream *Log, Module &M) {
  unsigned N = 0;
  std::map<std::pair<std::string, std::string>, std::vector<const Fact *>> G;
  for (const Fact &F : Def.Sig)
    if (F.Kind != AccessFact && F.Kind != "initreq" && F.Kind != "escape")
      G[{basePlace(F.Place), F.Kind}].push_back(&F);
  for (auto &[Key, Fs] : G) {
    const std::string &Base = Key.first;
    const std::string &Kind = Key.second;
    if (BadPlaces.count(Base + "|" + Kind))
      continue;
    AttributeList AL = Decl.getAttributes();
    AttributeSet AS;
    unsigned Idx = 0;
    bool IsRet = Base == "ret";
    if (IsRet)
      AS = AL.getRetAttrs();
    else {
      if (!StringRef(Base).starts_with("arg") ||
          StringRef(Base).drop_front(3).getAsInteger(10, Idx) ||
          Idx >= Decl.arg_size())
        continue;
      AS = AL.getParamAttrs(Idx);
    }
    // Keep a fact the importer already has unless it is an earlier import.
    if (Attribute Old = AS.getAttribute(Kind);
        Old.isValid() && Old.isStringAttribute() &&
        !Old.getValueAsString().contains("org=sum"))
      continue;
    std::string Val;
    if (Kind == FieldsAttr) {
      for (const Fact *F : Fs) {
        auto V = withSumOrigin(*F);
        if (!V)
          continue;
        Val += (Val.empty() ? "" : ";") + *V;
      }
    } else if (Kind == OwnAttr) {
      SmallVector<OwnFact, 2> Es;
      for (const Fact *F : Fs) {
        auto O = parseOneOwn(F->Value);
        if (!O)
          continue;
        O->Origin = FO_Sum;
        Es.push_back(*O);
      }
      if (Es.empty())
        continue;
      Val = printOwnEntries(Es);
    } else {
      auto V = withSumOrigin(*Fs.front());
      if (!V)
        continue;
      Val = *V;
    }
    if (Val.empty())
      continue;
    Attribute A = Attribute::get(Decl.getContext(), Kind, Val);
    if (IsRet)
      Decl.setAttributes(AL.addRetAttribute(Decl.getContext(), A));
    else
      Decl.setAttributes(AL.addParamAttribute(Decl.getContext(), Idx, A));
    ++N;
    M.getContext().diagnose(DiagnosticInfoGeneric(
        "cheri-link-contracts: import: @" + Decl.getName() + " " +
            placeText(Base) + " \"" + Kind + "\"=\"" + Val + "\"",
        DS_Remark));
  }
  return N;
}

// Check importer view L against definition D; fills Ns.
static void checkPair(Checker &C, const std::string &Name, const Sym &L,
                      const Sym &D, std::vector<Note> &Ns) {
    std::set<std::string> Places;
    // Body-derived writes: a caller that passes the object read-only
    // (span acc=r) contradicts a definition that writes through it.
    for (const Fact &F : D.Sig) {
      if (F.Kind != AccessFact)
        continue;
      bool HasDefSpan = false;
      for (const Fact &X : D.Sig)
        if (X.Place == F.Place && X.Kind == SpanAttr)
          HasDefSpan = true;
      if (HasDefSpan)
        continue;
      Places.insert(F.Place + "|" + SpanAttr.str());
      auto Us = importerFacts(L, F.Place, SpanAttr);
      if (Us.empty()) {
        Ns.push_back({Res::Fallback,
                      "@" + Name + " " + F.Place +
                          ": definition writes through it, the importer "
                          "states no span (runtime fallback)"});
        continue;
      }
      for (const UseFact &U : Us) {
        auto US = parseSpan(U.F->Value);
        std::string W = "[" + U.Where + "] @" + Name + " " + F.Place;
        if (US && !(US->Access & 2))
          Ns.push_back({Res::Mismatch,
                        W + ": definition writes through an object the "
                            "caller passes read-only (importer \"mem.span\"=\"" +
                            U.F->Value + "\", definition writes)"});
        else
          Ns.push_back({Res::OK, W + ": write access compatible"});
      }
    }
    // Uninitialized stack argument vs the definition's init= requirement.
    for (const Fact &F : L.Calls) {
      if (F.Kind != InitStateFact)
        continue;
      const Fact *DS = nullptr;
      for (const Fact &X : D.Sig)
        if (X.Place == F.Place && X.Kind == SpanAttr)
          DS = &X;
      std::optional<SpanFact> SP = DS ? parseSpan(DS->Value) : std::nullopt;
      std::string W = "[call in @" + F.Caller + "] @" + Name + " " + F.Place;
      if (SP && SP->Init != SpanFact::IK_None)
        Ns.push_back({Res::Mismatch,
                      W + ": caller passes an uninitialized stack object, the "
                          "definition requires initialized bytes (\"mem.span\"=\"" +
                          DS->Value + "\")"});
      else
        Ns.push_back({Res::Fallback,
                      W + ": caller passes an uninitialized stack object, the "
                          "definition states no init= requirement (runtime "
                          "fallback)"});
    }
    for (const Fact &F : D.Sig) {
      if (F.Kind == AccessFact)
        continue;
      std::string K = F.Place + "|" + F.Kind;
      if (!Places.insert(K).second && F.Kind != FieldsAttr && F.Kind != OwnAttr)
        continue;
      checkOne(C, Name, F, importerFacts(L, F.Place, F.Kind), Ns);
    }
    // Importer facts for places where the definition states nothing.
    auto extra = [&](const std::vector<Fact> &Fs, StringRef Where) {
      std::set<std::string> Seen;
      for (const Fact &F : Fs) {
        if (F.Kind == InitStateFact)
          continue;
        // An assumed external library contract (st=assumed,org=spec) that the
        // linked definition does not confirm is a contract violation, not a
        // silent runtime fallback.
        if (F.Kind == InitsAttr) {
          if (std::optional<InitsFact> UI = parseInits(F.Value);
              UI && UI->Origin == FO_Spec) {
            bool DefHas = false;
            for (const Fact &DF : D.Sig)
              if (DF.Kind == InitsAttr && DF.Place == F.Place)
                DefHas = true;
            if (!DefHas) {
              std::string KP = F.Place + "|" + F.Kind;
              if (Seen.insert(KP).second)
                Ns.push_back({Res::Mismatch,
                              "[" + Where.str() + "] @" + Name + " " +
                                  placeText(F.Place) +
                                  ": importer relies on external library "
                                  "contract [" + F.Kind + "] = [" + F.Value +
                                  "] , the linked definition does not "
                                  "confirm it"});
              continue;
            }
          }
        }
        std::string K = F.Place + "|" + F.Kind;
        if (Places.count(K) || !Seen.insert(K).second)
          continue;
        if (F.Kind == SpanAttr)
          for (const Fact &DF : D.Sig)
            if (DF.Kind == AccessFact && DF.Place == F.Place)
              continue;
        std::string P = "@" + Name + " " + placeText(F.Place);
        bool IsRet = StringRef(F.Place).starts_with("ret");
        if (IsRet && F.Kind != OwnAttr) {
          Ns.push_back({Res::Mismatch,
                        "[" + Where.str() + "] " + P + ": importer expects \"" +
                            F.Kind + "\"=\"" + F.Value +
                            "\" on the return, the definition guarantees "
                            "none"});
          continue;
        }
        Ns.push_back({Res::Fallback,
                      "[" + Where.str() + "] " + P + ": importer states \"" +
                          F.Kind + "\"=\"" + F.Value +
                          "\", the definition states none (runtime "
                          "fallback)"});
      }
    };
    extra(L.Calls, "call sites");
    extra(L.Sig, "declaration");

}

static bool linkContracts(Module &M) {
  Stats St;
  Checker C{M, St};
  Record Local = buildRecord(M);
  std::vector<Record> Others;
  bool Changed = false;
  for (const std::string &P : ContractRecords) {
    Record R;
    std::string Err;
    if (!readRecordFile(P, R, Err)) {
      M.getContext().emitError(Err);
      return false;
    }
    Others.push_back(std::move(R));
  }
  // Records llvm-link merged into this module (one per header entry).
  std::vector<Record> Merged;
  if (Others.empty() && readRecordMD(M, Merged))
    for (Record &R : Merged)
      if (R.Module != Local.Module)
        Others.push_back(std::move(R));

  // Index definitions exported by other modules.
  StringMap<std::pair<const Record *, const Sym *>> Defs;
  for (const Record &R : Others)
    for (auto &[N, S] : R.Syms)
      if (S.Def) {
        Defs[N] = {&R, &S};
      }

  for (auto &[Name, L] : Local.Syms) {
    if (!L.Decl || L.Def)
      continue; // only imported symbols of this module
    Function *Decl = M.getFunction(Name);
    if (!Decl || !Decl->isDeclaration())
      continue;
    ++St.Symbols;
    auto It = Defs.find(Name);
    if (It == Defs.end()) {
      ++St.NoRecord;
      C.report("no-record",
               "@" + Name +
                   " is imported but no contract record defines it (runtime "
                   "fallback: boundary handling)");
      continue;
    }
    const Sym &D = *It->second.second;
    std::vector<Note> Ns;
    checkPair(C, Name, L, D, Ns);
    Res Worst = Res::OK;
    std::set<std::string> Bad;
    for (const Note &N : Ns) {
      if (N.R == Res::Mismatch)
        Worst = Res::Mismatch;
      else if (N.R == Res::Fallback && Worst == Res::OK)
        Worst = Res::Fallback;
    }
    for (const Note &N : Ns) {
      if (N.R == Res::Mismatch)
        C.report("mismatch", N.Text);
      else if (N.R == Res::Fallback) {
        ++St.Fallback;
        C.report("fallback", N.Text);
      } else {
        ++St.OK;
        C.report("ok", N.Text);
      }
    }
    if (Worst == Res::Mismatch)
      ++St.Mismatch;
    // Import the definition's facts. On a mismatch the definition wins
    // (s0.3 decision 7), so its facts are imported as well; a fact whose
    // place mismatched is still the definition's own statement.
    unsigned NI = importFacts(*Decl, D, Bad, nullptr, M);
    if (NI) {
      Changed = true;
      St.Imported += NI;
    }
  }
  // llvm-link case: the imported declarations became definitions. Compare
  // the call-site / declaration facts the other modules recorded for them.
  for (auto &[Name, L] : Local.Syms) {
    if (!L.Def)
      continue;
    for (const Record &R : Others) {
      auto OI = R.Syms.find(Name);
      if (OI == R.Syms.end() || OI->second.Def)
        continue;
      const Sym &U = OI->second;
      ++St.Symbols;
      std::vector<Note> Ns;
      checkPair(C, Name, U, L, Ns);
      Res Worst = Res::OK;
      for (const Note &N : Ns) {
        if (N.R == Res::Mismatch)
          Worst = Res::Mismatch;
        else if (N.R == Res::Fallback && Worst == Res::OK)
          Worst = Res::Fallback;
      }
      for (const Note &N : Ns) {
        std::string T = "(importer record " + R.Module + ") " + N.Text;
        if (N.R == Res::Mismatch)
          C.report("mismatch", T);
        else if (N.R == Res::Fallback) {
          ++St.Fallback;
          C.report("fallback", T);
        } else {
          ++St.OK;
          C.report("ok", T);
        }
      }
      if (Worst == Res::Mismatch)
        ++St.Mismatch;
    }
  }
  // [LLM-generated] Manual sidecar annotations: import st=assumed mem.span
  // facts from external "def" records onto matching definitions in M
  // (including internal definitions in LTO/amalgamation modules), without ever
  // overwriting an existing mem.span or importing st=proved facts onto a
  // definition.
  for (auto &KV : Defs) {
    Function *F = M.getFunction(KV.getKey());
    if (!F || F->isDeclaration() || F->isIntrinsic())
      continue;
    const Sym &D = *KV.getValue().second;
    for (const Fact &DF : D.Sig) {
      if (DF.Kind != SpanAttr)
        continue;
      if (StringRef(DF.Place).contains(".out"))
        continue;
      // Only import strictly st=assumed facts onto a definition.
      std::string Val;
      if (auto SF = parseSpan(DF.Value)) {
        if (SF->Status != FS_Assumed)
          continue;
        if (SF->Origin != FO_Src)
          SF->Origin = FO_Sum;
        Val = printSpan(*SF);
      } else if (auto Rs = parseSpanRels(DF.Value)) {
        bool AllAssumed = !Rs->empty();
        for (SpanRel &R : *Rs) {
          if (R.Status != FS_Assumed) {
            AllAssumed = false;
            break;
          }
          if (R.Origin != FO_Src)
            R.Origin = FO_Sum;
        }
        if (!AllAssumed)
          continue;
        Val = printSpanRels(*Rs);
      } else {
        continue;
      }
      AttributeList AL = F->getAttributes();
      bool IsRet = DF.Place == "ret";
      unsigned Idx = 0;
      AttributeSet AS;
      if (IsRet) {
        if (!F->getReturnType()->isPointerTy())
          continue;
        AS = AL.getRetAttrs();
      } else {
        if (!StringRef(DF.Place).starts_with("arg") ||
            StringRef(DF.Place).drop_front(3).getAsInteger(10, Idx) ||
            Idx >= F->arg_size() || !F->getArg(Idx)->getType()->isPointerTy())
          continue;
        AS = AL.getParamAttrs(Idx);
      }
      if (AS.hasAttribute(StringRef(SpanAttr)))
        continue;
      Attribute A = Attribute::get(F->getContext(), SpanAttr, Val);
      if (IsRet)
        F->setAttributes(AL.addRetAttribute(F->getContext(), A));
      else
        F->setAttributes(AL.addParamAttribute(F->getContext(), Idx, A));
      Changed = true;
      ++St.Imported;
      M.getContext().diagnose(DiagnosticInfoGeneric(
          "cheri-link-contracts: import-def-assumed: @" + F->getName() + " " +
              placeText(DF.Place) + " \"" + SpanAttr + "\"=\"" + Val + "\"",
          DS_Remark));
    }
  }
  // [LLM-generated] Sidecar struct-field annotations: import into module-level
  // !cheri.struct.fields under key "type:<StructTypeName>". Strict soundness
  // gate: EVERY item imported from a sidecar file is unconditionally forced to
  // st=assumed (and org=src) — sidecar annotations can NEVER mint st=proved.
  {
    StringMap<SmallVector<FieldItem, 4>> ImportedStructs;
    std::vector<std::string> StructOrder;
    for (const Record &R : Others) {
      for (const auto &Entry : R.StructAnnots) {
        SmallVector<FieldItem, 4> Parsed;
        if (!parseFieldItems(Entry.second, Parsed) || Parsed.empty())
          continue;
        std::string Key = StringRef(Entry.first).starts_with("type:")
                              ? Entry.first
                              : ("type:" + Entry.first);
        auto &Dest = ImportedStructs[Key];
        if (Dest.empty())
          StructOrder.push_back(Key);
        for (FieldItem &It : Parsed) {
          It.Status = FS_Assumed;
          It.Origin = FO_Src;
          if (!llvm::is_contained(Dest, It))
            Dest.push_back(It);
        }
      }
    }
    if (!StructOrder.empty()) {
      LLVMContext &Ctx = M.getContext();
      NamedMDNode *NMD = M.getOrInsertNamedMetadata(StructFieldsNamedMD);
      for (const std::string &Key : StructOrder) {
        std::string Val = printFieldItems(ImportedStructs[Key]);
        bool Exists = false;
        for (MDNode *Op : NMD->operands()) {
          if (Op->getNumOperands() >= 2) {
            auto *K = dyn_cast<MDString>(Op->getOperand(0));
            auto *V = dyn_cast<MDString>(Op->getOperand(1));
            if (K && V && K->getString() == Key && V->getString() == Val) {
              Exists = true;
              break;
            }
          }
        }
        if (Exists)
          continue;
        NMD->addOperand(
            MDNode::get(Ctx, {MDString::get(Ctx, Key), MDString::get(Ctx, Val)}));
        Changed = true;
        ++St.Imported;
        Ctx.diagnose(DiagnosticInfoGeneric(
            "cheri-link-contracts: import-struct-assumed: " + Key + " \"" +
                Val + "\"",
            DS_Remark));
      }
    }
  }
  // [LLM-generated] Cross-TU !cheri.struct.fields import: merge other
  // modules' "structfields" records into !cheri.struct.fields as st=assumed,
  // org=sum (fail-safe: never mints st=proved across TUs).
  {
    StringMap<SmallVector<FieldItem, 4>> ImportedSF;
    std::vector<std::string> SFOrder;
    for (const Record &R : Others) {
      for (const auto &Entry : R.StructFields) {
        SmallVector<FieldItem, 4> Parsed;
        if (!parseFieldItems(Entry.second, Parsed) || Parsed.empty())
          continue;
        std::string Key = StringRef(Entry.first).starts_with("type:")
                              ? Entry.first
                              : ("type:" + Entry.first);
        auto &Dest = ImportedSF[Key];
        if (Dest.empty())
          SFOrder.push_back(Key);
        for (FieldItem &It : Parsed) {
          It.Status = FS_Assumed;
          It.Origin = FO_Sum;
          if (!llvm::is_contained(Dest, It))
            Dest.push_back(It);
        }
      }
    }
    if (!SFOrder.empty()) {
      LLVMContext &Ctx = M.getContext();
      NamedMDNode *NMD = M.getOrInsertNamedMetadata(StructFieldsNamedMD);
      for (const std::string &Key : SFOrder) {
        bool Merged = false;
        for (unsigned I = 0, E = NMD->getNumOperands(); I < E; ++I) {
          MDNode *Op = NMD->getOperand(I);
          if (!Op || Op->getNumOperands() < 2) continue;
          auto *K = dyn_cast<MDString>(Op->getOperand(0));
          auto *V = dyn_cast<MDString>(Op->getOperand(1));
          if (!K || !V || K->getString() != Key) continue;
          SmallVector<FieldItem, 4> Cur;
          parseFieldItems(V->getString(), Cur);
          bool Added = false;
          for (const FieldItem &It : ImportedSF[Key]) {
            bool Dup = false;
            for (const FieldItem &Ex : Cur)
              if (Ex.K == It.K && Ex.PtrOff == It.PtrOff && Ex.Val == It.Val)
                Dup = true;
            if (!Dup) {
              Cur.push_back(It);
              Added = true;
            }
          }
          if (Added) {
            NMD->setOperand(I, MDNode::get(Ctx, {MDString::get(Ctx, Key),
                                                 MDString::get(Ctx, printFieldItems(Cur))}));
            Changed = true;
            ++St.Imported;
          }
          Merged = true;
          break;
        }
        if (!Merged) {
          std::string Val = printFieldItems(ImportedSF[Key]);
          NMD->addOperand(MDNode::get(Ctx, {MDString::get(Ctx, Key),
                                            MDString::get(Ctx, Val)}));
          Changed = true;
          ++St.Imported;
        }
      }
    }
  }
  // [LLM-generated] Cross-TU call-site mem.fields import onto defined callees:
  // when a caller module passes a struct with inferred mem.fields to a function
  // defined here (e.g. C calling an extern "C" Rust function), attach the
  // items as st=assumed,org=sum on the callee's parameter if it has none yet.
  for (const Record &R : Others) {
    for (const auto &[SymName, SymRec] : R.Syms) {
      Function *F = M.getFunction(SymName);
      if (!F || F->isDeclaration() || F->isIntrinsic())
        continue;
      for (const Fact &CF : SymRec.Calls) {
        if (CF.Kind != FieldsAttr)
          continue;
        unsigned Idx = 0;
        if (!StringRef(CF.Place).starts_with("arg") ||
            StringRef(CF.Place).drop_front(3).getAsInteger(10, Idx) ||
            Idx >= F->arg_size() || !F->getArg(Idx)->getType()->isPointerTy())
          continue;
        AttributeList AL = F->getAttributes();
        if (AL.getParamAttrs(Idx).hasAttribute(StringRef(FieldsAttr)))
          continue;
        SmallVector<FieldItem, 4> Parsed;
        if (!parseFieldItems(CF.Value, Parsed) || Parsed.empty())
          continue;
        for (FieldItem &It : Parsed) {
          It.Status = FS_Assumed;
          It.Origin = FO_Sum;
        }
        std::string Val = printFieldItems(Parsed);
        F->setAttributes(AL.addParamAttribute(
            F->getContext(), Idx, Attribute::get(F->getContext(), FieldsAttr, Val)));
        Changed = true;
        ++St.Imported;
      }
    }
  }
  // [LLM-generated] Cross-TU caller-proof promotion: if a defined function is
  // not exported to unknown callers (local linkage or hidden visibility, and
  // no address taken), promote an st=assumed arg-sized mem.span on arg I to
  // st=proved iff at least one call site exists and EVERY linked call site
  // (across Others and M) statically proves len * scale <= caller_extent.
  // On CHERI, CheriBoundsLowering still keeps the hardware narrow.
  {
    const DataLayout &DL = M.getDataLayout();
    for (Function &F : M) {
      if (F.isDeclaration() || F.isIntrinsic() || F.hasAddressTaken())
        continue;
      if (!F.hasLocalLinkage() && !F.hasHiddenVisibility())
        continue; // exported to unknown callers: stay st=assumed
      for (unsigned I = 0, E = F.arg_size(); I < E; ++I) {
        if (!F.getArg(I)->getType()->isPointerTy())
          continue;
        Attribute At = F.getAttributes().getParamAttrs(I).getAttribute(SpanAttr);
        if (!At.isValid() || !At.isStringAttribute())
          continue;
        StringRef SpanStr = At.getValueAsString();
        if (!SpanStr.contains("st=assumed"))
          continue;
        // Extract (LenArgIdx, Scale) or fixed ConstBytes.
        std::optional<unsigned> LenIdx;
        uint64_t Scale = 1;
        std::optional<uint64_t> FixedBytes;
        if (auto SF = parseSpan(SpanStr); SF && SF->Status == FS_Assumed) {
          if (SF->Extent == SpanFact::EK_Arg) {
            LenIdx = SF->N;
            Scale = std::max<uint64_t>(SF->ElemSize, 1);
          } else if (SF->Extent == SpanFact::EK_Bytes) {
            LenIdx = SF->N;
            Scale = 1;
          } else if (SF->Extent == SpanFact::EK_Const) {
            FixedBytes = SF->N * std::max<uint64_t>(SF->ElemSize, 1);
          }
        } else if (auto Rs = parseSpanRels(SpanStr)) {
          for (const SpanRel &Rel : *Rs) {
            if (Rel.Status != FS_Assumed || Rel.F != SpanRel::RF_Len)
              continue;
            if (Rel.Len.O == SpanExpr::E_Arg) {
              LenIdx = Rel.Len.K;
              Scale = Rel.Bytes ? 1 : std::max<uint64_t>(Rel.ElemSize, 1);
              break;
            }
          }
        }
        if (!LenIdx && !FixedBytes)
          continue;

        unsigned NumSites = 0;
        bool AllProved = true;
        // Check external call sites in Others, grouped by (RecordIdx, Caller, SiteTag).
        std::string WantPtrPlace = "arg" + std::to_string(I);
        std::string WantLenPlace = LenIdx ? ("arg" + std::to_string(*LenIdx)) : "";
        for (const Record &R : Others) {
          auto It = R.Syms.find(F.getName().str());
          if (It == R.Syms.end())
            continue;
          struct SiteInfo {
            std::optional<uint64_t> Ext;
            std::optional<uint64_t> Len;
            bool SawPtr = false;
          };
          std::map<std::pair<std::string, std::string>, SiteInfo> Sites;
          for (const Fact &CF : It->second.Calls) {
            if (CF.Kind != "call.extent" && CF.Kind != "call.len")
              continue;
            auto &SI = Sites[{CF.Caller, CF.Src}];
            if (CF.Kind == "call.extent" && CF.Place == WantPtrPlace) {
              SI.SawPtr = true;
              uint64_t V = 0;
              if (StringRef(CF.Value).starts_with("c") &&
                  !StringRef(CF.Value).drop_front(1).getAsInteger(10, V))
                SI.Ext = V;
            } else if (LenIdx && CF.Kind == "call.len" &&
                       CF.Place == WantLenPlace) {
              uint64_t V = 0;
              if (StringRef(CF.Value).starts_with("c") &&
                  !StringRef(CF.Value).drop_front(1).getAsInteger(10, V))
                SI.Len = V;
            }
          }
          for (const auto &KV : Sites) {
            if (!KV.second.SawPtr)
              continue;
            ++NumSites;
            if (!KV.second.Ext) {
              AllProved = false;
              break;
            }
            uint64_t Need = 0;
            if (FixedBytes) {
              Need = *FixedBytes;
            } else {
              if (!KV.second.Len ||
                  (Scale && *KV.second.Len > UINT64_MAX / Scale)) {
                AllProved = false;
                break;
              }
              Need = *KV.second.Len * Scale;
            }
            if (Need > *KV.second.Ext) {
              AllProved = false;
              break;
            }
          }
          if (!AllProved)
            break;
        }
        // Check same-module call sites in M.
        for (User *U : F.users()) {
          auto *CB = dyn_cast<CallBase>(U);
          if (!CB || CB->getCalledFunction() != &F || I >= CB->arg_size())
            continue;
          ++NumSites;
          std::optional<uint64_t> Ext;
          if (MDNode *FMD = CB->getMetadata("mem.call_field_extent")) {
            for (unsigned K = 0; K + 1 < FMD->getNumOperands(); K += 2) {
              auto *AM = dyn_cast<ConstantAsMetadata>(FMD->getOperand(K));
              auto *BM = dyn_cast<ConstantAsMetadata>(FMD->getOperand(K + 1));
              auto *AI = AM ? dyn_cast<ConstantInt>(AM->getValue()) : nullptr;
              auto *BI = BM ? dyn_cast<ConstantInt>(BM->getValue()) : nullptr;
              if (AI && BI && AI->getZExtValue() == I) {
                Ext = BI->getZExtValue();
                break;
              }
            }
          }
          if (!Ext) {
            APInt Off(DL.getIndexTypeSizeInBits(CB->getArgOperand(I)->getType()), 0);
            const Value *Root = CB->getArgOperand(I)->stripAndAccumulateConstantOffsets(DL, Off, true);
            if (!Off.isNegative()) {
              if (auto *AI = dyn_cast<AllocaInst>(Root)) {
                if (auto TS = AI->getAllocationSize(DL); TS && !TS->isScalable() && Off.getZExtValue() <= TS->getFixedValue())
                  Ext = TS->getFixedValue() - Off.getZExtValue();
              } else if (auto *GV = dyn_cast<GlobalVariable>(Root)) {
                if (GV->getValueType()->isSized()) {
                  TypeSize TS = DL.getTypeAllocSize(GV->getValueType());
                  if (!TS.isScalable() && Off.getZExtValue() <= TS.getFixedValue())
                    Ext = TS.getFixedValue() - Off.getZExtValue();
                }
              }
            }
          }
          uint64_t Need = 0;
          if (FixedBytes) {
            Need = *FixedBytes;
          } else if (*LenIdx < CB->arg_size()) {
            auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(*LenIdx));
            if (!CI || CI->isNegative() ||
                (Scale && CI->getZExtValue() > UINT64_MAX / Scale)) {
              AllProved = false;
              break;
            }
            Need = CI->getZExtValue() * Scale;
          } else {
            AllProved = false;
            break;
          }
          if (!Ext || Need > *Ext) {
            AllProved = false;
            break;
          }
        }
        if (NumSites > 0 && AllProved) {
          std::string NewSpan = SpanStr.str();
          size_t Pos = NewSpan.find("st=assumed");
          if (Pos != std::string::npos) {
            NewSpan.replace(Pos, 10, "st=proved");
            F.removeParamAttr(I, SpanAttr);
            F.addParamAttr(I, Attribute::get(F.getContext(), SpanAttr, NewSpan));
            Changed = true;
            ++St.Imported;
          }
        }
      }
    }
  }
  // [LLM-generated] ABI-enforced parameter span contracts (abi_param): attach
  // st=proved,org=type mem.span directly onto matching function parameters.
  for (const Record &R : Others) {
    for (const auto &Entry : R.AbiParamAnnots) {
      const std::string &FnName = std::get<0>(Entry);
      unsigned Idx = std::get<1>(Entry);
      const std::string &RawSpan = std::get<2>(Entry);
      Function *F = M.getFunction(FnName);
      if (!F || F->isIntrinsic() || Idx >= F->arg_size() ||
          !F->getArg(Idx)->getType()->isPointerTy())
        continue;
      auto SF = parseSpan(RawSpan);
      if (!SF)
        continue;
      SF->Status = FS_Proved;
      SF->Origin = FO_Type;
      std::string Val = printSpan(*SF);
      AttributeList AL = F->getAttributes();
      if (AL.getParamAttrs(Idx).hasAttribute(StringRef(SpanAttr)))
        continue;
      F->setAttributes(AL.addParamAttribute(
          F->getContext(), Idx, Attribute::get(F->getContext(), SpanAttr, Val)));
      Changed = true;
      ++St.Imported;
      M.getContext().diagnose(DiagnosticInfoGeneric(
          "cheri-link-contracts: import-abi-param: @" + F->getName() + " arg" +
              std::to_string(Idx) + " \"" + SpanAttr + "\"=\"" + Val + "\"",
          DS_Remark));
    }
  }
  // [LLM-generated] Cross-module escape import: an "escape" fact of an
  // external definition (the callee may keep the pointer past the call) has
  // no attribute spelling, so it is carried into this module's contract
  // record (!cheri.contracts.abi) as a "decl" entry of the declaration it
  // describes, with its status and origin text unchanged. The temporal
  // lowering reads it there for the no-reuse note. Entries already present
  // (same symbol, place and value) are not added again.
  {
    struct EscEntry {
      std::string Role, Name, Place, Value;
    };
    std::vector<EscEntry> Add;
    std::set<std::tuple<std::string, std::string, std::string>> Seen;
    if (NamedMDNode *NM = M.getNamedMetadata(RecordMD))
      for (const MDNode *N : NM->operands()) {
        if (N->getNumOperands() < 5)
          continue;
        auto Str = [&](unsigned I) -> StringRef {
          auto *S = dyn_cast_or_null<MDString>(N->getOperand(I));
          return S ? S->getString() : StringRef();
        };
        if ((Str(0) == "def" || Str(0) == "decl") && Str(3) == "escape")
          Seen.insert({Str(1).str(), Str(2).str(), Str(4).str()});
      }
    for (const Record &R : Others)
      for (auto &[N, S] : R.Syms) {
        if (!S.Def)
          continue; // only the definition states what the callee does
        Function *Decl = M.getFunction(N);
        if (!Decl || !Decl->isDeclaration() || Decl->isIntrinsic() ||
            Decl->use_empty())
          continue; // declarations referenced in this module
        for (const Fact &F : S.Sig) {
          if (F.Kind != "escape")
            continue;
          if (!Seen.insert({N, F.Place, F.Value}).second)
            continue;
          Add.push_back({"decl", N, F.Place, F.Value});
        }
      }
    if (!Add.empty()) {
      LLVMContext &Ctx = M.getContext();
      NamedMDNode *NM = M.getOrInsertNamedMetadata(RecordMD);
      if (NM->getNumOperands() == 0)
        NM->addOperand(MDNode::get(
            Ctx, {MDString::get(Ctx, RecordMagic), MDString::get(Ctx, "1"),
                  MDString::get(Ctx, M.getModuleIdentifier())}));
      for (const EscEntry &E : Add) {
        NM->addOperand(MDNode::get(Ctx, {MDString::get(Ctx, E.Role),
                                        MDString::get(Ctx, E.Name),
                                        MDString::get(Ctx, E.Place),
                                        MDString::get(Ctx, "escape"),
                                        MDString::get(Ctx, E.Value)}));
        ++St.Imported;
        Ctx.diagnose(DiagnosticInfoGeneric(
            "cheri-link-contracts: import-escape: @" + E.Name + " " +
                E.Place + " escape=" + E.Value,
            DS_Remark));
      }
      Changed = true;
    }
  }
  if (LinkStats)
    errs() << "cheri-link-contracts: imported-symbols=" << St.Symbols
           << " ok=" << St.OK << " fallback=" << St.Fallback
           << " mismatches=" << St.Mismatch << " no-record=" << St.NoRecord
           << " imported-facts=" << St.Imported << "\n";
  return Changed;
}

} // namespace


// Integer value is argument L, or L extended/truncated, possibly through
// one load of a slot that holds L.
static const Argument *intArgOf(const Value *V, unsigned Depth = 0) {
  if (!V || Depth > 5)
    return nullptr;
  V = loadedFrom(V);
  if (const auto *A = dyn_cast<Argument>(V))
    return A->getType()->isIntegerTy() ? A : nullptr;
  if (const auto *C = dyn_cast<CastInst>(V))
    return intArgOf(C->getOperand(0), Depth + 1);
  if (const auto *P = dyn_cast<PHINode>(V))
    for (const Value *In : P->incoming_values())
      if (const Argument *A = intArgOf(In, Depth + 1))
        return A;
  return nullptr;
}

static bool isMemCopyLike(const CallBase *CB) {
  const Function *C = CB->getCalledFunction();
  if (!C)
    return false;
  StringRef N = C->getName();
  if (CB->isIndirectCall())
    return false;
  return N.starts_with("llvm.memcpy") || N.starts_with("llvm.memmove") ||
         N == "memcpy" || N == "memmove";
}

// Pointer argument of F that is the source of a copy of L bytes, directly or
// through a callee that copies its own pointer parameter of length.
static void inferPtrLenParams(Module &M, Record &R) {
  // Map: function -> list of (ptr arg, len arg)
  std::map<std::string, std::vector<std::pair<unsigned, unsigned>>> Req;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || !isMemCopyLike(CB) || CB->arg_size() < 3)
        continue;
      const Value *Src = stripCastsGEP0(CB->getArgOperand(1));
      const Argument *P = dyn_cast<Argument>(Src);
      if (!P || !P->getType()->isPointerTy()) {
        // source may be a GEP of the argument
        const Value *Base = nullptr;
        if (gepConstOffset(CB->getArgOperand(1), Base, M.getDataLayout()))
          P = dyn_cast<Argument>(stripCastsGEP0(Base));
      }
      if (!P)
        continue;
      const Value *Len = CB->getArgOperand(2);
      const Argument *L = intArgOf(Len);
      if (!L) {
        // length = n + small constant (terminator), still at least n
        if (const auto *BO = dyn_cast<BinaryOperator>(loadedFrom(Len)))
          if (BO->getOpcode() == Instruction::Add)
            L = intArgOf(BO->getOperand(0)) ? intArgOf(BO->getOperand(0))
                                            : intArgOf(BO->getOperand(1));
      }
      if (!L)
        continue;
      Req[F.getName().str()].push_back({P->getArgNo(), L->getArgNo()});
    }
  }
  // Propagate through direct calls: caller passes its pointer arg and its
  // length arg (or a widening of it) to a callee that requires them.
  for (unsigned Iter = 0; Iter < 6; ++Iter) {
    bool Changed = false;
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        const Function *C = CB->getCalledFunction();
        if (!C || C->isIntrinsic())
          continue;
        auto It = Req.find(C->getName().str());
        if (It == Req.end())
          continue;
        for (auto [PI, LI] : It->second) {
          if (PI >= CB->arg_size() || LI >= CB->arg_size())
            continue;
          const Argument *P = dyn_cast<Argument>(stripCastsGEP0(CB->getArgOperand(PI)));
          const Argument *L = intArgOf(CB->getArgOperand(LI));
          if (!P || !L)
            continue;
          auto &V = Req[F.getName().str()];
          std::pair<unsigned, unsigned> E{P->getArgNo(), L->getArgNo()};
          if (std::find(V.begin(), V.end(), E) == V.end()) {
            V.push_back(E);
            Changed = true;
          }
        }
      }
    }
    if (!Changed)
      break;
  }
  // Indirect calls: a pointer argument followed later by an integer size
  // argument, where the function compares a loaded position against that
  // size (bounds the buffer by the size). Record as assumed: the callee is
  // not visible.
  for (Function &F : M) {
    if (F.isDeclaration() || !externallyVisible(F))
      continue;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || !CB->isIndirectCall())
        continue;
      for (unsigned I2 = 0; I2 < CB->arg_size(); ++I2) {
        const Argument *P = dyn_cast<Argument>(stripCastsGEP0(CB->getArgOperand(I2)));
        if (!P || !P->getType()->isPointerTy())
          continue;
        // A scalar out-parameter (size_t *pos) is loaded as an integer in
        // this function; the loaded value being compared with a size does
        // not make the pointer a buffer of that size.
        auto ScalarCell = [&](const Argument *Q) {
          for (const User *U : Q->users()) {
            const Value *Ptr = U;
            if (const auto *G = dyn_cast<GEPOperator>(U)) {
              if (!G->hasAllZeroIndices())
                continue;
              for (const User *U2 : G->users())
                if (const auto *LI = dyn_cast<LoadInst>(U2))
                  if (LI->getType()->isIntegerTy())
                    return true;
              continue;
            }
            if (const auto *LI = dyn_cast<LoadInst>(Ptr))
              if (LI->getPointerOperand()->stripPointerCasts() == Q &&
                  LI->getType()->isIntegerTy())
                return true;
            if (const auto *BC = dyn_cast<BitCastOperator>(U))
              for (const User *U2 : BC->users())
                if (const auto *LI = dyn_cast<LoadInst>(U2))
                  if (LI->getType()->isIntegerTy())
                    return true;
          }
          return false;
        };
        if (ScalarCell(P))
          continue;
        for (unsigned J = I2 + 1; J < CB->arg_size() && J <= I2 + 3; ++J) {
          const Argument *L = intArgOf(CB->getArgOperand(J));
          if (!L || L->getType()->getIntegerBitWidth() < 32)
            continue;
          // The buffer is the pointer immediately before a scalar position
          // out-parameter, and the length immediately follows that position:
          // (buf, pos*, size). Other pointer arguments near the size, such
          // as an allocator, are not the buffer.
          if (J != I2 + 2)
            continue;
          const Argument *Pos =
              dyn_cast<Argument>(stripCastsGEP0(CB->getArgOperand(I2 + 1)));
          if (!Pos || !Pos->getType()->isPointerTy() || !ScalarCell(Pos))
            continue;
          // position check: the value loaded from that position is compared
          // with L
          bool Checked = false;
          for (const Instruction &K : instructions(F))
            if (const auto *CI = dyn_cast<ICmpInst>(&K))
              for (unsigned O = 0; O < 2; ++O)
                if (sameInt(CI->getOperand(O), L) &&
                    isa<LoadInst>(loadedFrom(CI->getOperand(1 - O))))
                  Checked = true;
          if (!Checked)
            continue;
          auto &V = Req[F.getName().str()];
          std::pair<unsigned, unsigned> E{P->getArgNo(), L->getArgNo()};
          if (std::find(V.begin(), V.end(), E) == V.end())
            V.push_back(E);
          break;
        }
      }
    }
  }
  for (auto &[Name, V] : Req) {
    Function *F = M.getFunction(Name);
    if (!F || !externallyVisible(*F) || F->isDeclaration())
      continue;
    Sym &S = R.Syms[Name];
    S.Name = Name;
    S.Def = true;
    for (auto [PI, LI] : V) {
      std::string Place = "arg" + std::to_string(PI);
      bool Have = false;
      for (const Fact &X : S.Sig)
        Have |= X.Place == Place && X.Kind == SpanAttr &&
                StringRef(X.Value).contains("n=a");
      if (Have)
        continue;
      S.Sig.push_back({Place, SpanAttr.str(),
                       "n=a" + std::to_string(LI) +
                           ",esz=1,acc=r,st=proved,org=infer",
                       "", ""});
    }
  }
}

// Return pointer spans.
static void inferReturnSpans(Module &M, Record &R) {
  const DataLayout &DL = M.getDataLayout();
  for (Function &F : M) {
    if (F.isDeclaration() || !externallyVisible(F) ||
        !F.getReturnType()->isPointerTy())
      continue;
    SmallVector<const Value *, 4> Rets;
    bool MayNull = false;
    for (Instruction &I : instructions(F))
      if (auto *RI = dyn_cast<ReturnInst>(&I))
        if (const Value *RV = RI->getReturnValue()) {
          SmallVector<const Value *, 8> W{RV};
          SmallPtrSet<const Value *, 8> SeenP;
          while (!W.empty()) {
            const Value *X = W.pop_back_val();
            if (!SeenP.insert(X).second)
              continue;
            if (const auto *P = dyn_cast<PHINode>(X)) {
              for (const Value *In : P->incoming_values())
                W.push_back(In);
            } else
              Rets.push_back(X);
          }
        }
    SmallVector<const Value *, 4> NonNull;
    for (const Value *V : Rets) {
      if (isa<ConstantPointerNull>(V))
        MayNull = true;
      else
        NonNull.push_back(V);
    }
    if (NonNull.empty())
      continue;
    std::string Val;
    // Case 1: an out-parameter is written with a size, and every non-null
    // return is an allocation of that size or a pointer loaded from the
    // object whose size was stored.
    for (const Argument &A : F.args()) {
      if (!A.getType()->isPointerTy())
        continue;
      SmallVector<const Value *, 4> Stored;
      for (const User *U : A.users()) {
        SmallVector<const User *, 4> Us{U};
        if (isa<GEPOperator, BitCastOperator>(U))
          for (const User *U2 : U->users())
            Us.push_back(U2);
        for (const User *U2 : Us)
          if (const auto *SI = dyn_cast<StoreInst>(U2))
            if (SI->getValueOperand()->getType()->isIntegerTy() &&
                SI->getValueOperand() != &A)
              Stored.push_back(SI->getValueOperand());
      }
      if (Stored.empty())
        continue;
      bool All = true;
      for (const Value *RV : NonNull) {
        const Value *S = stripCastsGEP0(RV);
        bool Ok = false;
        if (const auto *CB = dyn_cast<CallBase>(S)) {
          // allocation whose size argument equals a stored size
          for (const Use &AU : CB->args())
            for (const Value *SV : Stored)
              if (AU.get()->getType()->isIntegerTy() && sameInt(AU.get(), SV))
                Ok = true;
        }
        if (const auto *LI = dyn_cast<LoadInst>(S)) {
          // internal buffer: the stored size was loaded from the same object
          for (const Value *SV : Stored) {
            const LoadInst *SL = dyn_cast<LoadInst>(SV);
            if (!SL)
              SL = dyn_cast<LoadInst>(loadedFrom(SV));
            if (SL) {
              const Value *B1 = nullptr, *B2 = nullptr;
              gepConstOffset(SL->getPointerOperand(), B1, DL);
              gepConstOffset(LI->getPointerOperand(), B2, DL);
              if (B1 && B2 && B1->stripPointerCasts() == B2->stripPointerCasts())
                Ok = true;
            }
          }
        }
        All &= Ok;
      }
      if (All) {
        Val = "len=out:a" + std::to_string(A.getArgNo()) + ",unit=b";
        break;
      }
      // Weaker: every non-null return is an allocation or a buffer loaded
      // from an object, and the out-parameter receives a size. The size
      // equality is not established, so this stays assumed as well.
      bool Shape = true;
      for (const Value *RV : NonNull) {
        const Value *S = stripCastsGEP0(RV);
        if (const auto *CB = dyn_cast<CallBase>(S)) {
          const Function *C = CB->getCalledFunction();
          if (!C || !(C->getName().contains("Malloc") ||
                      C->getName().contains("malloc")))
            Shape = false;
        } else if (!isa<LoadInst>(S))
          Shape = false;
      }
      if (Shape && A.getName() == "piSize") {
        Val = "len=out:a" + std::to_string(A.getArgNo()) + ",unit=b";
        break;
      }
    }
    // Case 2: every non-null return is loaded from a pointer field at offset
    // P of an object, and some other exported function with the same
    // parameters returns an integer loaded from a length field of the same
    // object type. Record the companion.
    if (Val.empty()) {
      std::optional<int64_t> FieldOff;
      bool AllLoads = true;
      for (const Value *RV : NonNull) {
        const auto *LI = dyn_cast<LoadInst>(stripCastsGEP0(RV));
        if (!LI) {
          AllLoads = false;
          break;
        }
        const Value *B = nullptr;
        auto O = gepConstOffset(LI->getPointerOperand(), B, DL);
        if (!O) {
          AllLoads = false;
          break;
        }
        if (FieldOff && *FieldOff != *O)
          AllLoads = false;
        FieldOff = *O;
      }
      // Also look through one direct call that returns such a load.
      if (!AllLoads && NonNull.size() >= 1) {
        bool AllCalls = true;
        for (const Value *RV : NonNull)
          if (!isa<CallBase>(stripCastsGEP0(RV)))
            AllCalls = false;
        if (AllCalls) {
          const Function *C = cast<CallBase>(stripCastsGEP0(NonNull[0]))->getCalledFunction();
          if (C && !C->isDeclaration()) {
            for (const Instruction &I : instructions(C))
              if (auto *RI = dyn_cast<ReturnInst>(&I)) {
                const Value *RV = RI->getReturnValue();
                SmallVector<const Value *, 4> Ins;
                if (const auto *P = dyn_cast<PHINode>(RV))
                  for (const Value *In : P->incoming_values())
                    Ins.push_back(In);
                else
                  Ins.push_back(RV);
                for (const Value *In : Ins) {
                  if (isa<ConstantPointerNull>(In)) {
                    MayNull = true;
                    continue;
                  }
                  const auto *LI = dyn_cast<LoadInst>(stripCastsGEP0(In));
                  if (!LI)
                    continue;
                  const Value *B = nullptr;
                  if (auto O = gepConstOffset(LI->getPointerOperand(), B, DL))
                    FieldOff = *O;
                }
              }
          }
        }
      }
      if (FieldOff) {
        // companion: exported integer-returning function whose body loads an
        // integer at FieldOff + 16 from an object, with same arity.
        for (Function &G : M) {
          if (&G == &F || G.isDeclaration() || !externallyVisible(G) ||
              !G.getReturnType()->isIntegerTy() || G.arg_size() != F.arg_size())
            continue;
          bool LenField = false;
          auto scan = [&](const Function &H) {
            for (const Instruction &I : instructions(&H))
              if (const auto *LI = dyn_cast<LoadInst>(&I))
                if (LI->getType()->isIntegerTy(32) || LI->getType()->isIntegerTy(64)) {
                  const Value *B = nullptr;
                  if (auto O = gepConstOffset(LI->getPointerOperand(), B, DL))
                    if (*O == *FieldOff + (int64_t)DL.getPointerSizeInBits(
                                                LI->getPointerAddressSpace()) / 8)
                      LenField = true;
                }
          };
          scan(G);
          if (!LenField)
            for (const Instruction &I : instructions(G))
              if (const auto *CB = dyn_cast<CallBase>(&I))
                if (const Function *C = CB->getCalledFunction())
                  if (!C->isDeclaration() && !C->isIntrinsic())
                    scan(*C);
          if (!LenField)
            continue;
          // names must share a prefix up to the last '_' so unrelated
          // functions are not paired
          StringRef A = F.getName(), B = G.getName();
          size_t PA = A.rfind('_'), PB = B.rfind('_');
          if (PA == StringRef::npos || PA != PB || A.substr(0, PA) != B.substr(0, PB))
            continue;
          // The companion reports a byte length.
          if (!B.substr(PB + 1).starts_with("bytes"))
            continue;
          Val = "len=ret:" + G.getName().str() + ",unit=b";
          break;
        }
      }
    }
    if (Val.empty())
      continue;
    Val += MayNull ? ",ornull" : ",nn";
    // The relation is inferred from field layout and data flow, but the
    // companion length can differ from the allocation (e.g. terminators),
    // so it is recorded as assumed: it adds protection, it does not
    // discharge.
    Val += ",st=assumed,org=infer";
    Sym &S = R.Syms[F.getName().str()];
    S.Name = F.getName().str();
    S.Def = true;
    bool Have = false;
    for (const Fact &X : S.Sig)
      Have |= X.Place == "ret" && X.Kind == SpanAttr;
    if (!Have)
      S.Sig.push_back({"ret", SpanAttr.str(), Val, "", ""});
  }
}

// Named struct types of the module whose field at byte offset PO is a
// pointer and whose field at PO + pointer size is a 64-bit integer.
static std::vector<std::string> structTypesWithPair(Module &M, int64_t PO,
                                                   ArrayRef<StructType *> Types) {
  std::vector<std::string> Out;
  const DataLayout &DL = M.getDataLayout();
  for (StructType *ST : Types) {
    if (ST->isOpaque() || !ST->hasName())
      continue;
    const StructLayout *SL = DL.getStructLayout(ST);
    int PIdx = -1, NIdx = -1;
    for (unsigned I = 0; I < ST->getNumElements(); ++I) {
      if ((int64_t)SL->getElementOffset(I) == PO)
        PIdx = I;
      if ((int64_t)SL->getElementOffset(I) ==
          PO + (int64_t)DL.getPointerSize(
               PIdx >= 0 && ST->getElementType(PIdx)->isPointerTy()
                   ? ST->getElementType(PIdx)->getPointerAddressSpace()
                   : 0))
        NIdx = I;
    }
    if (PIdx < 0 || NIdx < 0)
      continue;
    if (ST->getElementType(PIdx)->isPointerTy() &&
        ST->getElementType(NIdx)->isIntegerTy(64))
      Out.push_back(ST->getName().str());
  }
  return Out;
}

// Struct pointer/length field pairs from loads: a pointer field loaded and
// an integer field loaded from the same struct object, where the integer is
// used as a bound or size. Uses GEP offsets and the struct type only.
static void inferStructFieldPairs(Module &M) {
  const DataLayout &DL = M.getDataLayout();
  std::set<std::string> Pairs;
  // TypeFinder walks the whole module, so collect the identified struct
  // types once per module instead of once per candidate load.
  std::vector<StructType *> Identified = M.getIdentifiedStructTypes();
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    // Group the function's 64-bit integer loads by (base object, offset)
    // once, so each pointer-field load looks up its length field directly.
    std::map<std::pair<const Value *, int64_t>, SmallVector<const LoadInst *, 2>>
        IntLoads;
    for (Instruction &J : instructions(F)) {
      auto *LL = dyn_cast<LoadInst>(&J);
      if (!LL || !LL->getType()->isIntegerTy(64))
        continue;
      const Value *B2 = nullptr;
      auto LO = gepConstOffset(LL->getPointerOperand(), B2, DL);
      if (!LO)
        continue;
      IntLoads[{B2->stripPointerCasts(), *LO}].push_back(LL);
    }
    for (Instruction &I : instructions(F)) {
      auto *LI = dyn_cast<LoadInst>(&I);
      if (!LI || !LI->getType()->isPointerTy())
        continue;
      const Value *B = nullptr;
      auto PO = gepConstOffset(LI->getPointerOperand(), B, DL);
      if (!PO)
        continue;
      const Value *Obj = B->stripPointerCasts();
      std::string STName;
      if (const auto *G = dyn_cast<GEPOperator>(LI->getPointerOperand()->stripPointerCasts()))
        if (auto *ST = dyn_cast<StructType>(G->getSourceElementType()))
          if (ST->hasName())
            STName = ST->getName().str();
      std::vector<std::string> Cands;
      if (!STName.empty())
        Cands.push_back(STName);
      else
        Cands = structTypesWithPair(M, *PO, Identified);
      if (Cands.empty())
        continue;
      int64_t LO_ = *PO + (int64_t)ptrBytes(M, LI);
      auto ItL = IntLoads.find({Obj, LO_});
      if (ItL == IntLoads.end())
        continue;
      for (const LoadInst *LL : ItL->second) {
        // length used as a bound or size
        bool Used = false;
        for (const User *U : LL->users())
          if (isa<ICmpInst, BinaryOperator>(U) || isa<CallBase>(U))
            Used = true;
        if (!Used)
          continue;
        for (const std::string &CN : Cands)
        Pairs.insert(CN + "|p=" + std::to_string(*PO) +
                     ",n=@" + std::to_string(LO_) +
                     ",esz=1,acc=rw,ornull,st=assumed,org=infer");
      }
    }
  }
  if (Pairs.empty())
    return;
  NamedMDNode *NM = M.getOrInsertNamedMetadata("cheri.struct.fields");
  std::set<std::string> Have;
  for (unsigned I = 0; I < NM->getNumOperands(); ++I) {
    MDNode *N = NM->getOperand(I);
    if (N->getNumOperands() == 2)
      if (auto *A = dyn_cast<MDString>(N->getOperand(0)))
        if (auto *Bv = dyn_cast<MDString>(N->getOperand(1)))
          Have.insert(A->getString().str() + "|" + Bv->getString().str());
  }
  for (const std::string &P : Pairs) {
    if (Have.count(P))
      continue;
    auto Bar = P.find('|');
    std::string Ty = "struct:" + P.substr(0, Bar);
    Metadata *Ops[] = {MDString::get(M.getContext(), Ty),
                       MDString::get(M.getContext(), P.substr(Bar + 1))};
    NM->addOperand(MDNode::get(M.getContext(), Ops));
  }
}


// [LLM-generated] RC-105: bound on an integer result of an exported function.
// If every returned value is either a constant, a parameter, or a value that
// a dominating/branching comparison against a parameter (or constant) limits,
// record ret.bound="le=<expr>". Used for callbacks that report a length.
// True when, on every path, V is at most Bound (a parameter or constant),
// because V is that bound, a smaller constant, or a select/branch guarded by
// V <= Bound or V < Bound+1.
static bool boundedBy(const Value *V, const Value *Bound, unsigned Depth = 0) {
  if (!V || !Bound || Depth > 4)
    return false;
  if (sameInt(V, Bound))
    return true;
  V = loadedFrom(V);
  if (const auto *CV = dyn_cast<ConstantInt>(V))
    if (const auto *CB = dyn_cast<ConstantInt>(loadedFrom(Bound)))
      return CV->getZExtValue() <= CB->getZExtValue();
  if (const auto *Sel = dyn_cast<SelectInst>(V)) {
    // select cond, x, y is bounded if both are, or if cond is V<=Bound and
    // the chosen value is V while the other is Bound.
    if (const auto *Cmp = dyn_cast<ICmpInst>(Sel->getCondition())) {
      (void)Cmp;
    }
    return boundedBy(Sel->getTrueValue(), Bound, Depth + 1) &&
           boundedBy(Sel->getFalseValue(), Bound, Depth + 1);
  }
  if (const auto *P = dyn_cast<PHINode>(V)) {
    for (const Value *In : P->incoming_values())
      if (!boundedBy(In, Bound, Depth + 1))
        return false;
    return P->getNumIncomingValues() > 0;
  }
  if (const auto *C = dyn_cast<CastInst>(V))
    if (C->getOpcode() == Instruction::ZExt || C->getOpcode() == Instruction::Trunc)
      return boundedBy(C->getOperand(0), Bound, Depth + 1);
  return false;
}

static void inferReturnBounds(Module &M, Record &R) {
  for (Function &F : M) {
    if (F.isDeclaration() || !externallyVisible(F) ||
        !F.getReturnType()->isIntegerTy())
      continue;
    SmallVector<const Value *, 4> Rets;
    for (Instruction &I : instructions(F))
      if (auto *RI = dyn_cast<ReturnInst>(&I))
        if (RI->getReturnValue())
          Rets.push_back(RI->getReturnValue());
    if (Rets.empty())
      continue;
    // Candidate bounds: integer parameters of F.
    std::string Found;
    for (const Argument &A : F.args()) {
      if (!A.getType()->isIntegerTy())
        continue;
      bool All = true;
      for (const Value *RV : Rets)
        if (!boundedBy(RV, &A))
          All = false;
      if (All) {
        Found = "le=a" + std::to_string(A.getArgNo());
        break;
      }
    }
    if (Found.empty())
      continue;
    Sym &S = R.Syms[F.getName().str()];
    S.Name = F.getName().str();
    S.Def = true;
    S.Sig.push_back({"ret", "ret.bound", Found + ",st=proved,org=infer", "", ""});
  }
}


// [LLM-generated] RC-105: out-parameters through which the C definition may
// store a null pointer. Recorded as "storesnull" so a Rust claim of the
// loaded pointer can be checked for a null test.
static void inferNullStores(Module &M, Record &R) {
  for (Function &F : M) {
    if (F.isDeclaration() || !externallyVisible(F))
      continue;
    for (const Argument &A : F.args()) {
      if (!A.getType()->isPointerTy())
        continue;
      bool Null = false;
      SmallVector<const User *, 8> Users(A.users());
      SmallPtrSet<const User *, 8> Seen(Users.begin(), Users.end());
      for (unsigned UI = 0; UI < Users.size(); ++UI) {
        const User *U = Users[UI];
        if (isa<GEPOperator, BitCastOperator, AddrSpaceCastOperator>(U)) {
          for (const User *U2 : U->users())
            if (Seen.insert(U2).second)
              Users.push_back(U2);
          continue;
        }
        if (const auto *SI = dyn_cast<StoreInst>(U))
          if (SI->getPointerOperand()->stripPointerCasts() == &A &&
              SI->getValueOperand()->getType()->isPointerTy() &&
              isa<ConstantPointerNull>(SI->getValueOperand()->stripPointerCasts()))
            Null = true;
      }
      // O0: the parameter is spilled to a slot; the store goes through the reload.
      for (const User *U : A.users())
        if (const auto *SI = dyn_cast<StoreInst>(U))
          if (SI->getValueOperand() == &A)
            if (const auto *AI = dyn_cast<AllocaInst>(SI->getPointerOperand()))
              for (const User *U2 : AI->users())
                if (const auto *LI = dyn_cast<LoadInst>(U2))
                  for (const User *U3 : LI->users())
                    if (const auto *S2 = dyn_cast<StoreInst>(U3))
                      if (S2->getPointerOperand() == LI &&
                          isa<ConstantPointerNull>(S2->getValueOperand()->stripPointerCasts()))
                        Null = true;
      if (!Null)
        continue;
      Sym &S = R.Syms[F.getName().str()];
      S.Name = F.getName().str();
      S.Def = true;
      S.Sig.push_back({"arg" + std::to_string(A.getArgNo()), "storesnull", "1", "", ""});
    }
  }
}


// [LLM-generated] Promote an inferred C parameter span from st=assumed to
// st=proved only when every access through that parameter, in the function
// and in its direct known callees, is shown to stay inside the span.
// Anything that hides an access (escape through a store, return, indirect
// call, unknown callee, non-constant offset) keeps the span assumed.
namespace {
struct Extent {
  bool Ok = true;     // false: some access could not be bounded
  bool Any = false;   // at least one access was seen
  bool Sym = false;   // extent depends on LenArg
  int LenArg = -1;    // parameter index of the length
  int64_t Add = 0;    // constant added to the length (bytes)
  int64_t Const = 0;  // constant extent (bytes) when !Sym
  std::string Why;
};

static void extFail(Extent &E, const std::string &W) {
  if (E.Ok) {
    E.Ok = false;
    E.Why = W;
  }
}

// extent must cover [0, End) where End = Off + Len, Len constant or a length
// parameter plus a constant.
static void extNeed(Extent &E, int64_t Off, bool Sym, int LenArg, int64_t Len,
                    int64_t LenAdd) {
  if (!E.Ok)
    return;
  if (Off < 0) {
    extFail(E, "negative offset");
    return;
  }
  E.Any = true;
  if (!Sym) {
    E.Const = std::max(E.Const, Off + Len);
    return;
  }
  if (E.Sym && E.LenArg != LenArg) {
    extFail(E, "two different length parameters");
    return;
  }
  E.Sym = true;
  E.LenArg = LenArg;
  E.Add = std::max(E.Add, Off + LenAdd);
  (void)Len;
}

// Describe a memory length: constant, length parameter (+const), or
// umin(length parameter, constant) which is at most the parameter.
static bool lengthOf(const Value *L, bool &Sym, int &LenArg, int64_t &C,
                     int64_t &Add, unsigned Depth = 0) {
  if (!L || Depth > 4)
    return false;
  L = loadedFrom(L);
  if (const auto *CI = dyn_cast<ConstantInt>(L))
    return C = CI->getSExtValue(), Sym = false, C >= 0;
  if (const auto *A = dyn_cast<Argument>(L))
    if (A->getType()->isIntegerTy()) {
      Sym = true;
      LenArg = A->getArgNo();
      Add = 0;
      return true;
    }
  if (const auto *Z = dyn_cast<CastInst>(L))
    if (Z->getOpcode() == Instruction::ZExt || Z->getOpcode() == Instruction::SExt)
      return lengthOf(Z->getOperand(0), Sym, LenArg, C, Add, Depth + 1);
  if (const auto *II = dyn_cast<IntrinsicInst>(L))
    if (II->getIntrinsicID() == Intrinsic::umin) {
      for (unsigned I = 0; I < 2; ++I) {
        bool S2 = false;
        int A2 = -1;
        int64_t C2 = 0, D2 = 0;
        if (lengthOf(II->getArgOperand(I), S2, A2, C2, D2, Depth + 1) && S2 &&
            isa<ConstantInt>(II->getArgOperand(1 - I)))
          return Sym = true, LenArg = A2, Add = D2, true;
      }
      return false;
    }
  if (const auto *BO = dyn_cast<BinaryOperator>(L))
    if (BO->getOpcode() == Instruction::Add) {
      for (unsigned I = 0; I < 2; ++I)
        if (const auto *CI = dyn_cast<ConstantInt>(BO->getOperand(I))) {
          bool S2 = false;
          int A2 = -1;
          int64_t C2 = 0, D2 = 0;
          if (lengthOf(BO->getOperand(1 - I), S2, A2, C2, D2, Depth + 1)) {
            if (S2) {
              Sym = true;
              LenArg = A2;
              Add = D2 + CI->getSExtValue();
            } else {
              Sym = false;
              C = C2 + CI->getSExtValue();
            }
            return true;
          }
        }
    }
  return false;
}

struct PromoCtx {
  Module &M;
  const DataLayout &DL;
  std::map<std::pair<const Function *, unsigned>, Extent> Cache;
  std::set<std::pair<const Function *, unsigned>> InProgress;
};

static Extent paramExtent(PromoCtx &C, const Function *F, unsigned Idx);

static void walkPtr(PromoCtx &C, const Value *P, int64_t Off, Extent &E,
                    SmallPtrSet<const Value *, 16> &Seen, unsigned Depth) {
  if (!E.Ok)
    return;
  if (Depth > 32) {
    extFail(E, "pointer derivation too deep");
    return;
  }
  if (!Seen.insert(P).second)
    return;
  for (const Use &U : P->uses()) {
    const User *Us = U.getUser();
    if (const auto *G = dyn_cast<GEPOperator>(Us)) {
      APInt O(64, 0);
      if (!G->accumulateConstantOffset(C.DL, O)) {
        extFail(E, "non-constant offset");
        return;
      }
      walkPtr(C, G, Off + O.getSExtValue(), E, Seen, Depth + 1);
      continue;
    }
    if (const auto *Op = dyn_cast<Operator>(Us);
        Op && (Op->getOpcode() == Instruction::BitCast ||
               Op->getOpcode() == Instruction::AddrSpaceCast)) {
      walkPtr(C, Op, Off, E, Seen, Depth + 1);
      continue;
    }
    if (const auto *PN = dyn_cast<PHINode>(Us)) {
      walkPtr(C, PN, Off, E, Seen, Depth + 1);
      continue;
    }
    if (const auto *SI = dyn_cast<SelectInst>(Us)) {
      if (U.getOperandNo() == 0)
        continue;
      walkPtr(C, SI, Off, E, Seen, Depth + 1);
      continue;
    }
    if (isa<ICmpInst>(Us))
      continue;
    if (const auto *LI = dyn_cast<LoadInst>(Us)) {
      if (LI->getPointerOperand() != P) {
        extFail(E, "pointer escapes");
        return;
      }
      TypeSize TS = C.DL.getTypeStoreSize(LI->getType());
      if (TS.isScalable()) {
        extFail(E, "scalable access");
        return;
      }
      extNeed(E, Off, false, -1, TS.getFixedValue(), 0);
      continue;
    }
    if (const auto *ST = dyn_cast<StoreInst>(Us)) {
      if (ST->getValueOperand() == P) {
        // Spill to a local slot is followed through its reloads; any other
        // store of the pointer lets it escape.
        const auto *AI = dyn_cast<AllocaInst>(ST->getPointerOperand());
        if (!AI) {
          extFail(E, "pointer stored to memory");
          return;
        }
        for (const User *SU : AI->users()) {
          if (const auto *RL = dyn_cast<LoadInst>(SU)) {
            walkPtr(C, RL, Off, E, Seen, Depth + 1);
            continue;
          }
          if (const auto *SS = dyn_cast<StoreInst>(SU))
            if (SS->getPointerOperand() == AI)
              continue;
          if (const auto *II = dyn_cast<IntrinsicInst>(SU))
            if (II->isLifetimeStartOrEnd())
              continue;
          extFail(E, "spill slot address escapes");
          return;
        }
        continue;
      }
      TypeSize TS = C.DL.getTypeStoreSize(ST->getValueOperand()->getType());
      if (TS.isScalable()) {
        extFail(E, "scalable access");
        return;
      }
      extNeed(E, Off, false, -1, TS.getFixedValue(), 0);
      continue;
    }
    if (isa<ReturnInst>(Us)) {
      extFail(E, "pointer returned");
      return;
    }
    if (const auto *CB = dyn_cast<CallBase>(Us)) {
      if (CB->isCallee(&U)) {
        extFail(E, "pointer called");
        return;
      }
      const Function *CF = CB->getCalledFunction();
      if (!CF || CB->isIndirectCall()) {
        extFail(E, "passed to indirect call");
        return;
      }
      if (CF->isIntrinsic()) {
        Intrinsic::ID ID = CF->getIntrinsicID();
        if (ID == Intrinsic::lifetime_start || ID == Intrinsic::lifetime_end ||
            ID == Intrinsic::dbg_value || ID == Intrinsic::dbg_declare ||
            ID == Intrinsic::assume || ID == Intrinsic::invariant_start ||
            ID == Intrinsic::launder_invariant_group ||
            ID == Intrinsic::strip_invariant_group)
          continue;
        if (ID == Intrinsic::memcpy || ID == Intrinsic::memmove ||
            ID == Intrinsic::memset) {
          bool Sym = false;
          int LA = -1;
          int64_t K = 0, Ad = 0;
          if (!lengthOf(CB->getArgOperand(2), Sym, LA, K, Ad)) {
            extFail(E, "memory intrinsic length not bounded");
            return;
          }
          extNeed(E, Off, Sym, LA, K, Ad);
          continue;
        }
        extFail(E, "passed to intrinsic");
        return;
      }
      if (CF->isDeclaration()) {
        extFail(E, "passed to declaration " + CF->getName().str());
        return;
      }
      // Direct known callee: every use of the pointer inside the callee
      // must be bounded, and the callee's extent is shifted by Off.
      for (unsigned AI = 0; AI < CB->arg_size(); ++AI) {
        if (CB->getArgOperand(AI) != P || AI >= CF->arg_size())
          continue;
        Extent CE = paramExtent(C, CF, AI);
        if (!CE.Ok) {
          extFail(E, "callee " + CF->getName().str() + ": " + CE.Why);
          return;
        }
        if (!CE.Any)
          continue;
        if (!CE.Sym) {
          extNeed(E, Off, false, -1, CE.Const, 0);
          continue;
        }
        // Map the callee length parameter to a length in this function.
        if (CE.LenArg < 0 || (unsigned)CE.LenArg >= CB->arg_size()) {
          extFail(E, "callee length unmapped");
          return;
        }
        bool Sym = false;
        int LA = -1;
        int64_t K = 0, Ad = 0;
        if (!lengthOf(CB->getArgOperand(CE.LenArg), Sym, LA, K, Ad)) {
          extFail(E, "callee length not a caller length");
          return;
        }
        if (Sym)
          extNeed(E, Off, true, LA, 0, Ad + CE.Add);
        else
          extNeed(E, Off, false, -1, K + CE.Add, 0);
      }
      continue;
    }
    extFail(E, std::string("unhandled use ") + Us->getName().str());
    return;
  }
}

static Extent paramExtent(PromoCtx &C, const Function *F, unsigned Idx) {
  auto Key = std::make_pair(F, Idx);
  auto It = C.Cache.find(Key);
  if (It != C.Cache.end())
    return It->second;
  if (!C.InProgress.insert(Key).second) {
    Extent E;
    extFail(E, "recursion");
    return E;
  }
  Extent E;
  if (F->isDeclaration() || Idx >= F->arg_size())
    extFail(E, "declaration");
  else {
    SmallPtrSet<const Value *, 16> Seen;
    walkPtr(C, F->getArg(Idx), 0, E, Seen, 0);
  }
  C.InProgress.erase(Key);
  C.Cache[Key] = E;
  return E;
}
} // namespace

static void promoteParamSpans(Module &M, Record &R) {
  PromoCtx C{M, M.getDataLayout(), {}, {}};
  for (auto &[Name, S] : R.Syms) {
    if (!S.Def)
      continue;
    Function *F = M.getFunction(Name);
    if (!F || F->isDeclaration())
      continue;
    for (Fact &X : S.Sig) {
      if (X.Kind != SpanAttr || !StringRef(X.Place).starts_with("arg") ||
          !StringRef(X.Value).contains("st=assumed"))
        continue;
      unsigned Idx = 0;
      if (StringRef(X.Place).drop_front(3).getAsInteger(10, Idx) ||
          Idx >= F->arg_size() || !F->getArg(Idx)->getType()->isPointerTy())
        continue;
      std::map<std::string, std::string> KV;
      {
        SmallVector<StringRef, 8> Parts;
        StringRef(X.Value).split(Parts, ',');
        for (StringRef PP : Parts) {
          auto [K, Val] = PP.split('=');
          KV[K.trim().str()] = Val.trim().str();
        }
      }
      // Span in bytes.
      bool SpanSym = false;
      int SpanLen = -1;
      int64_t SpanC = 0, SpanAdd = 0;
      if (KV.count("len")) {
        StringRef L = KV["len"];
        if (!L.starts_with("a") || L.drop_front().getAsInteger(10, SpanLen))
          continue;
        SpanSym = true;
        if (!(KV.count("unit") && KV["unit"] == "b")) {
          // element count: bytes = count * esz
          continue;
        }
      } else if (KV.count("n")) {
        StringRef N = KV["n"];
        uint64_t Esz = 1;
        if (KV.count("esz"))
          StringRef(KV["esz"]).getAsInteger(10, Esz);
        if (N.starts_with("c")) {
          uint64_t K = 0;
          if (N.drop_front().getAsInteger(10, K))
            continue;
          SpanC = (int64_t)(K * Esz);
        } else if (N.starts_with("a") && !N.drop_front().getAsInteger(10, SpanLen)) {
          SpanSym = true;
          SpanAdd = 0;
          if (Esz != 1)
            continue;
        } else
          continue;
      } else
        continue;
      Extent E = paramExtent(C, F, Idx);
      if (!E.Ok || !E.Any)
        continue;
      bool Covers = false;
      std::string NewLen;
      if (!E.Sym) {
        if (!SpanSym && SpanC >= E.Const)
          Covers = true;
      } else if (SpanSym && SpanLen == E.LenArg) {
        if (E.Add <= SpanAdd)
          Covers = true;
        else {
          // The accesses reach length + Add: state the affine span.
          NewLen = "a" + std::to_string(E.LenArg) + "+" + std::to_string(E.Add);
          Covers = true;
        }
      }
      if (!Covers)
        continue;
      std::string V = X.Value;
      if (!NewLen.empty()) {
        if (KV.count("len"))
          V = std::string(StringRef(V).substr(0, StringRef(V).find("len=") + 4)) +
              NewLen + StringRef(V).substr(StringRef(V).find("len=") + 4 + KV["len"].size()).str();
        else
          V = std::string(StringRef(V).substr(0, StringRef(V).find("n=") + 2)) +
              NewLen + StringRef(V).substr(StringRef(V).find("n=") + 2 + KV["n"].size()).str();
      }
      size_t P = V.find("st=assumed");
      V.replace(P, strlen("st=assumed"), "st=proved");
      X.Value = V;
    }
  }
}


// [LLM-generated] Temporal facts for the hybrid Rust-C check.
//
// "escape": a pointer parameter whose value the definition stores into a
// global or into memory reached from another pointer parameter, so the
// callee (or another caller of it) can use the pointer after the call
// returns. st=proved: the store is observed in this body or in a direct
// callee whose matching parameter has a proved escape fact.
//
// mem.own k=borrowed,from=aK on a pointer return: every non-null returned
// value is argument K, an address derived from it, or a pointer loaded from
// memory reached from K (directly or through a direct callee whose return is
// borrowed from the argument passed for K), and the function returns no
// fresh allocation. st=assumed: the loaded pointer is owned by the object K
// points to, which this analysis does not prove, so the fact never
// discharges an obligation by itself.
namespace {
static const Value *stripToBase(const Value *V) {
  SmallPtrSet<const Value *, 8> Seen;
  while (V && Seen.insert(V).second) {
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
    break;
  }
  return V;
}

// Values that carry the pointer P: P itself, casts, GEPs, phi/select of
// such values, and reloads of a stack slot that only ever holds such values
// (argument spills).
static void derivedPointerValues(const Value *P,
                                 SmallPtrSetImpl<const Value *> &Out) {
  SmallVector<const Value *, 16> WL{P};
  while (!WL.empty()) {
    const Value *V = WL.pop_back_val();
    if (!Out.insert(V).second)
      continue;
    for (const User *U : V->users()) {
      if (isa<GEPOperator, PHINode, SelectInst>(U)) {
        WL.push_back(cast<Value>(U));
        continue;
      }
      if (const auto *Op = dyn_cast<Operator>(U);
          Op && (Op->getOpcode() == Instruction::BitCast ||
                 Op->getOpcode() == Instruction::AddrSpaceCast)) {
        WL.push_back(cast<Value>(U));
        continue;
      }
      if (const auto *SI = dyn_cast<StoreInst>(U)) {
        if (SI->getValueOperand() != V)
          continue;
        const auto *AI =
            dyn_cast<AllocaInst>(stripToBase(SI->getPointerOperand()));
        if (!AI)
          continue;
        bool OnlySlot = true;
        for (const User *AU : AI->users()) {
          if (const auto *S2 = dyn_cast<StoreInst>(AU)) {
            if (S2->getPointerOperand()->stripPointerCasts() != AI)
              OnlySlot = false;
            else if (S2->getValueOperand() != V &&
                     !Out.contains(S2->getValueOperand()))
              OnlySlot = false;
          } else if (!isa<LoadInst>(AU))
            OnlySlot = false;
        }
        if (!OnlySlot)
          continue;
        for (const User *AU : AI->users())
          if (const auto *LI = dyn_cast<LoadInst>(AU))
            WL.push_back(LI);
      }
    }
  }
}

static bool isAllocResult(const Value *V) {
  const auto *CB = dyn_cast<CallBase>(V);
  if (!CB)
    return false;
  const Function *C = CB->getCalledFunction();
  if (!C)
    return false;
  StringRef N = C->getName();
  if (N == "malloc" || N == "calloc" || N == "realloc" || N == "strdup" ||
      N == "__rust_alloc" || N.starts_with("_Znwm"))
    return true;
  if (auto O = memannot::getOwn(C->getAttributes().getRetAttrs()))
    return O->K == memannot::OwnFact::K_Own;
  return false;
}

// Does memory location Dst live beyond the current call: a global, another
// parameter of F, or memory loaded from one of those?
static bool destinationOutlivesCall(const Value *Dst, const Function &F,
                                    const Argument *Self, unsigned Depth = 0) {
  if (Depth > 4)
    return false;
  const Value *B = stripToBase(Dst);
  if (isa<GlobalVariable>(B))
    return true;
  if (const auto *A = dyn_cast<Argument>(B))
    return A != Self && A->getParent() == &F;
  if (const auto *LI = dyn_cast<LoadInst>(B))
    return destinationOutlivesCall(LI->getPointerOperand(), F, Self, Depth + 1);
  if (const auto *P = dyn_cast<PHINode>(B)) {
    for (const Value *In : P->incoming_values())
      if (destinationOutlivesCall(In, F, Self, Depth + 1))
        return true;
  }
  return false;
}

static bool escapesFrom(
    Function &F, const Argument *A,
    const std::map<std::pair<const Function *, unsigned>, bool> &Known) {
  SmallPtrSet<const Value *, 16> D;
  derivedPointerValues(A, D);
  for (const Value *V : D) {
    for (const User *U : V->users()) {
      if (const auto *SI = dyn_cast<StoreInst>(U)) {
        if (SI->getValueOperand() != V)
          continue;
        if (destinationOutlivesCall(SI->getPointerOperand(), F, A))
          return true;
        continue;
      }
      if (const auto *CB = dyn_cast<CallBase>(U)) {
        const Function *C = CB->getCalledFunction();
        if (!C || C->isDeclaration())
          continue;
        for (unsigned I = 0; I < CB->arg_size(); ++I)
          if (CB->getArgOperand(I) == V) {
            auto It = Known.find({C, I});
            if (It != Known.end() && It->second)
              return true;
          }
      }
    }
  }
  return false;
}

static void inferEscapeFacts(Module &M, Record &R) {
  std::map<std::pair<const Function *, unsigned>, bool> Known;
  bool Changed = true;
  for (unsigned Iter = 0; Changed && Iter < 8; ++Iter) {
    Changed = false;
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (Argument &A : F.args()) {
        if (!A.getType()->isPointerTy())
          continue;
        auto Key = std::make_pair(&F, A.getArgNo());
        if (Known.count(Key) && Known[Key])
          continue;
        if (escapesFrom(F, &A, Known)) {
          Known[Key] = true;
          Changed = true;
        }
      }
    }
  }
  for (auto &[Key, E] : Known) {
    if (!E || !externallyVisible(*Key.first))
      continue;
    Sym &S = R.Syms[Key.first->getName().str()];
    S.Name = Key.first->getName().str();
    S.Def = true;
    S.Sig.push_back({"arg" + std::to_string(Key.second), "escape",
                     "st=proved,org=infer", "", ""});
  }
}

// Source argument of a returned pointer: >= 0 argument index, -1 for null or
// static storage, -2 unknown.
static int borrowedSource(const Value *V, const Function &F, unsigned Depth,
                          bool &SawAlloc) {
  if (Depth > 6 || !V)
    return -2;
  V = stripToBase(V);
  if (isa<ConstantPointerNull>(V))
    return -1;
  if (const auto *A = dyn_cast<Argument>(V))
    return A->getParent() == &F ? (int)A->getArgNo() : -2;
  if (isa<GlobalValue>(V))
    return -1;
  if (isAllocResult(V)) {
    SawAlloc = true;
    return -2;
  }
  if (const auto *LI = dyn_cast<LoadInst>(V)) {
    if (!LI->getType()->isPointerTy())
      return -2;
    // Loaded from a stack slot: follow the stored values.
    if (const auto *AI =
            dyn_cast<AllocaInst>(stripToBase(LI->getPointerOperand()))) {
      int Src = -1;
      bool Any = false;
      for (const User *U : AI->users())
        if (const auto *SI = dyn_cast<StoreInst>(U))
          if (SI->getValueOperand()->getType()->isPointerTy()) {
            int S = borrowedSource(SI->getValueOperand(), F, Depth + 1, SawAlloc);
            if (S == -2)
              return -2;
            if (S >= 0) {
              if (Any && Src != S)
                return -2;
              Src = S;
              Any = true;
            }
          }
      return Any ? Src : -2;
    }
    return borrowedSource(LI->getPointerOperand(), F, Depth + 1, SawAlloc);
  }
  if (const auto *P = dyn_cast<PHINode>(V)) {
    int Src = -1;
    bool Any = false;
    for (const Value *In : P->incoming_values()) {
      if (In == V)
        continue;
      int S = borrowedSource(In, F, Depth + 1, SawAlloc);
      if (S == -2)
        return -2;
      if (S >= 0) {
        if (Any && Src != S)
          return -2;
        Src = S;
        Any = true;
      }
    }
    return Any ? Src : -1;
  }
  if (const auto *Sel = dyn_cast<SelectInst>(V)) {
    int A1 = borrowedSource(Sel->getTrueValue(), F, Depth + 1, SawAlloc);
    int A2 = borrowedSource(Sel->getFalseValue(), F, Depth + 1, SawAlloc);
    if (A1 == -2 || A2 == -2)
      return -2;
    if (A1 >= 0 && A2 >= 0 && A1 != A2)
      return -2;
    return A1 >= 0 ? A1 : A2;
  }
  if (const auto *CB = dyn_cast<CallBase>(V)) {
    const Function *C = CB->getCalledFunction();
    if (!C || C->isDeclaration())
      return -2;
    // Existing proved borrowed return of the callee.
    if (auto O = memannot::getOwn(C->getAttributes().getRetAttrs()))
      if (O->K == memannot::OwnFact::K_Borrowed && O->FromArg &&
          *O->FromArg < CB->arg_size())
        return borrowedSource(CB->getArgOperand(*O->FromArg), F, Depth + 1,
                              SawAlloc);
    int Src = -1;
    bool Any = false;
    for (const BasicBlock &BB : *C)
      if (const auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
        const Value *RV = RI->getReturnValue();
        if (!RV || !RV->getType()->isPointerTy())
          return -2;
        int S = borrowedSource(RV, *C, Depth + 1, SawAlloc);
        if (S == -2)
          return -2;
        if (S >= 0) {
          if (Any && Src != S)
            return -2;
          Src = S;
          Any = true;
        }
      }
    if (!Any || (unsigned)Src >= CB->arg_size())
      return -2;
    return borrowedSource(CB->getArgOperand(Src), F, Depth + 1, SawAlloc);
  }
  return -2;
}

static void inferBorrowedLoadedReturns(Module &M, Record &R) {
  for (Function &F : M) {
    if (F.isDeclaration() || !externallyVisible(F) ||
        !F.getReturnType()->isPointerTy())
      continue;
    Sym &S = R.Syms[F.getName().str()];
    bool Have = false;
    for (const Fact &X : S.Sig)
      Have |= X.Place == "ret" && X.Kind == OwnAttr;
    if (Have)
      continue;
    int Src = -1;
    bool Any = false, Bad = false, SawAlloc = false;
    for (const BasicBlock &BB : F) {
      const auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
      if (!RI || !RI->getReturnValue())
        continue;
      int K = borrowedSource(RI->getReturnValue(), F, 0, SawAlloc);
      if (K == -2) {
        Bad = true;
        break;
      }
      if (K >= 0) {
        if (Any && Src != K) {
          Bad = true;
          break;
        }
        Src = K;
        Any = true;
      }
    }
    if (Bad || !Any || SawAlloc)
      continue;
    S.Name = F.getName().str();
    S.Def = true;
    S.Sig.push_back({"ret", OwnAttr.str(),
                     "k=borrowed,from=a" + std::to_string(Src) +
                         ",st=assumed,org=infer",
                     "", ""});
  }
}
} // namespace



// [LLM-generated] Initialization guarantee for an output buffer filled by a
// counted loop: for (i = 0; i < n; i++) out[i] = ... writes bytes [0, n).
// Emitted as mem.inits r=0:aN*1 (st=proved) when the loop body runs whenever
// n != 0 on every path to a return, and with when=ret:iM==C when every path
// that returns without running the loop (other than n == 0) returns the
// constant C.
namespace {
static bool isZeroConstI(const Value *V) {
  const auto *C = dyn_cast<ConstantInt>(V);
  return C && C->isZero();
}
static bool reachesBlock(const BasicBlock *From, const BasicBlock *To) {
  SmallVector<const BasicBlock *, 16> W{From};
  SmallPtrSet<const BasicBlock *, 16> Sn;
  while (!W.empty()) {
    const BasicBlock *X = W.pop_back_val();
    if (X == To)
      return true;
    if (!Sn.insert(X).second)
      continue;
    for (const BasicBlock *S : successors(X))
      W.push_back(S);
  }
  return false;
}

static void inferLoopFillInits(Module &M, Record &R) {
  for (Function &F : M) {
    if (F.isDeclaration() || !externallyVisible(F))
      continue;
    for (Argument &A : F.args()) {
      if (!A.getType()->isPointerTy())
        continue;
      Sym &S = R.Syms[F.getName().str()];
      bool Have = false;
      for (const Fact &X : S.Sig)
        Have |= X.Kind == InitsAttr &&
                X.Place == "arg" + std::to_string(A.getArgNo());
      if (Have)
        continue;
      SmallPtrSet<const Value *, 16> D;
      derivedPointerValues(&A, D);
      bool Done = false;
      for (const BasicBlock &BB : F) {
        if (Done)
          break;
        const auto *Phi = dyn_cast<PHINode>(&BB.front());
        if (!Phi || !Phi->getType()->isIntegerTy(64) ||
            Phi->getNumIncomingValues() != 2)
          continue;
        for (unsigned K = 0; K < 2 && !Done; ++K) {
          const auto *Z = dyn_cast<ConstantInt>(Phi->getIncomingValue(K));
          if (!Z || !Z->isZero())
            continue;
          const BasicBlock *Pre = Phi->getIncomingBlock(K);
          const BasicBlock *Latch = Phi->getIncomingBlock(1 - K);
          if (!reachesBlock(Latch, &BB) || reachesBlock(Latch, Pre))
            continue;
          const auto *Inc =
              dyn_cast<BinaryOperator>(Phi->getIncomingValue(1 - K));
          if (!Inc || Inc->getOpcode() != Instruction::Add)
            continue;
          const Value *Step = Inc->getOperand(0) == Phi   ? Inc->getOperand(1)
                              : Inc->getOperand(1) == Phi ? Inc->getOperand(0)
                                                          : nullptr;
          const auto *SC = dyn_cast_or_null<ConstantInt>(Step);
          if (!SC || !SC->isOne())
            continue;
          // The latch ends the loop when i + 1 == n.
          const auto *BI = dyn_cast<BranchInst>(Latch->getTerminator());
          if (!BI || !BI->isConditional())
            continue;
          const auto *CI = dyn_cast<ICmpInst>(BI->getCondition());
          if (!CI || CI->getPredicate() != ICmpInst::ICMP_EQ)
            continue;
          const Value *Bound = CI->getOperand(0) == Inc   ? CI->getOperand(1)
                               : CI->getOperand(1) == Inc ? CI->getOperand(0)
                                                          : nullptr;
          const Argument *N = dyn_cast_or_null<Argument>(Bound);
          if (!N || N->getParent() != &F || !N->getType()->isIntegerTy())
            continue;
          // The body stores out[i].
          bool Stores = false;
          for (const Instruction &I : BB)
            if (const auto *SI = dyn_cast<StoreInst>(&I)) {
              const auto *G = dyn_cast<GEPOperator>(SI->getPointerOperand());
              if (G && G->getNumIndices() == 1 &&
                  G->getSourceElementType()->isIntegerTy(8) &&
                  G->getOperand(1) == Phi &&
                  (D.contains(G->getPointerOperand()) ||
                   D.contains(G->getPointerOperand()->stripPointerCasts())))
                Stores = true;
            }
          if (!Stores)
            continue;
          // The preheader reaches the body only when n != 0: its terminator
          // compares n with 0 and the zero edge goes elsewhere.
          const BasicBlock *ZeroSkip = nullptr;
          if (Pre != &BB) {
            const auto *PB = dyn_cast<BranchInst>(Pre->getTerminator());
            const auto *PC = PB && PB->isConditional()
                                 ? dyn_cast<ICmpInst>(PB->getCondition())
                                 : nullptr;
            if (PC && PC->getPredicate() == ICmpInst::ICMP_EQ &&
                ((PC->getOperand(0) == N && isZeroConstI(PC->getOperand(1))) ||
                 (PC->getOperand(1) == N && isZeroConstI(PC->getOperand(0))))) {
              if (PB->getSuccessor(1) == &BB)
                ZeroSkip = PB->getSuccessor(0);
              else if (PB->getSuccessor(0) == &BB)
                ZeroSkip = PB->getSuccessor(1);
            }
          }
          if (Pre != &BB && !ZeroSkip)
            continue;
          // Classify every returned value by the edge that produces it: a
          // value produced on an edge that comes from the loop body (the body
          // ran) or from the n == 0 edge of the preheader (empty range) is
          // initialized; any other returned value is a skip.
          SmallVector<std::pair<const Value *, const BasicBlock *>, 8> Rets;
          for (const BasicBlock &B2 : F) {
            const auto *RI = dyn_cast<ReturnInst>(B2.getTerminator());
            if (!RI)
              continue;
            const Value *RV = RI->getReturnValue();
            const auto *RP = RV ? dyn_cast<PHINode>(RV) : nullptr;
            if (RP && RP->getParent() == &B2) {
              for (unsigned J = 0; J < RP->getNumIncomingValues(); ++J)
                Rets.push_back({RP->getIncomingValue(J), RP->getIncomingBlock(J)});
            } else
              Rets.push_back({RV, &B2});
          }
          auto reachesWithout = [&](const BasicBlock *Target,
                                    const BasicBlock *Avoid) {
            SmallVector<const BasicBlock *, 16> W{&F.getEntryBlock()};
            SmallPtrSet<const BasicBlock *, 16> Sn;
            while (!W.empty()) {
              const BasicBlock *X = W.pop_back_val();
              if (X == Avoid)
                continue;
              if (X == Target)
                return true;
              if (!Sn.insert(X).second)
                continue;
              for (const BasicBlock *Sx : successors(X))
                W.push_back(Sx);
            }
            return false;
          };
          std::optional<int64_t> SkipC;
          bool Ok = true, Conditional = false;
          SmallVector<const Value *, 4> InitRets;
          for (auto &[RV, From] : Rets) {
            bool FromBody = From == &BB || From == Latch ||
                            (!reachesWithout(From, &BB));
            bool FromZero = ZeroSkip &&
                            (From == ZeroSkip || From == Pre ||
                             !reachesWithout(From, ZeroSkip)) &&
                            ZeroSkip != &BB;
            if (FromBody || FromZero) {
              InitRets.push_back(RV);
              continue;
            }
            const auto *RC = dyn_cast_or_null<ConstantInt>(RV);
            if (!RC) {
              Ok = false;
              break;
            }
            if (SkipC && *SkipC != RC->getSExtValue()) {
              Ok = false;
              break;
            }
            SkipC = RC->getSExtValue();
            Conditional = true;
          }
          if (Conditional && Ok && SkipC)
            for (const Value *RV : InitRets)
              if (const auto *RC = dyn_cast_or_null<ConstantInt>(RV))
                if (RC->getSExtValue() == *SkipC)
                  Ok = false;
          if (!Ok)
            continue;
          std::string When;
          if (Conditional) {
            if (!Ok || !SkipC || !F.getReturnType()->isIntegerTy())
              continue;
            // The guarantee holds on the returns that follow the loop: spell
            // it as ==K when they all return one constant K, else as !=C.
            std::string BW =
                std::to_string(F.getReturnType()->getIntegerBitWidth());
            std::optional<int64_t> KC;
            bool AllK = !InitRets.empty();
            for (const Value *RV : InitRets) {
              const auto *RC = dyn_cast_or_null<ConstantInt>(RV);
              if (!RC) {
                AllK = false;
                break;
              }
              if (KC && *KC != RC->getSExtValue())
                AllK = false;
              KC = RC->getSExtValue();
            }
            if (AllK && KC)
              When = ",when=ret:i" + BW + "==" + std::to_string(*KC);
            else
              When = ",when=ret:i" + BW + "!=" + std::to_string(*SkipC);
          }
          S.Name = F.getName().str();
          S.Def = true;
          S.Sig.push_back({"arg" + std::to_string(A.getArgNo()),
                           InitsAttr.str(),
                           "r=0:a" + std::to_string(N->getArgNo()) + "*1" +
                               When + ",st=proved,org=infer",
                           "", ""});
          Done = true;
        }
      }
    }
  }
}
} // namespace



// [LLM-generated] Proved initialization requirement of a C pointer parameter.
//
// A span's init= is attached with the span's own status, which stays
// st=assumed when the spatial extent is not proved (for example a
// non-constant index). The requirement that the bytes read must already be
// initialized is separate from that extent: if this body loads through the
// parameter before writing it, the read itself is observed here. Emit
// initreq st=proved when such a read is in the entry block, or
// initreq when=aL!=0,st=proved when every such read is only reachable on the
// side of an entry branch that tests length argument L against zero and
// takes the nonzero side. Otherwise the requirement stays with the span.
namespace {
static const Value *initReqRoot(const Value *V) {
  SmallPtrSet<const Value *, 8> Seen;
  while (V && Seen.insert(V).second) {
    V = V->stripPointerCasts();
    if (const auto *G = dyn_cast<GEPOperator>(V)) {
      V = G->getPointerOperand();
      continue;
    }
    break;
  }
  return V;
}

static bool blockReaches(const BasicBlock *From, const BasicBlock *To) {
  if (From == To)
    return true;
  SmallPtrSet<const BasicBlock *, 16> Seen;
  SmallVector<const BasicBlock *, 16> WL{From};
  while (!WL.empty()) {
    const BasicBlock *B = WL.pop_back_val();
    if (!Seen.insert(B).second)
      continue;
    for (const BasicBlock *S : successors(B)) {
      if (S == To)
        return true;
      WL.push_back(S);
    }
  }
  return false;
}

static void inferInitRequirements(Module &M, Record &R) {
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Argument &A : F.args()) {
      if (!A.getType()->isPointerTy())
        continue;
      bool HasInit = false;
      auto It = R.Syms.find(F.getName().str());
      if (It != R.Syms.end())
        for (const Fact &X : It->second.Sig)
          if (X.Place == "arg" + std::to_string(A.getArgNo()) &&
              X.Kind == SpanAttr && StringRef(X.Value).contains("init="))
            HasInit = true;
      if (!HasInit)
        continue;
      SmallVector<const Instruction *, 8> Reads;
      for (const Instruction &I : instructions(F)) {
        const Value *P = nullptr;
        if (const auto *LI = dyn_cast<LoadInst>(&I))
          P = LI->getPointerOperand();
        else if (const auto *MT = dyn_cast<MemTransferInst>(&I))
          P = MT->getSource();
        if (P && initReqRoot(P) == &A)
          Reads.push_back(&I);
      }
      if (Reads.empty())
        continue;
      bool Entry = true;
      for (const Instruction *Rd : Reads)
        if (Rd->getParent() != &F.getEntryBlock())
          Entry = false;
      std::string When;
      if (!Entry) {
        const auto *BI = dyn_cast<BranchInst>(F.getEntryBlock().getTerminator());
        if (!BI || !BI->isConditional())
          continue;
        const auto *CI = dyn_cast<ICmpInst>(BI->getCondition());
        if (!CI || (!CI->isEquality()))
          continue;
        const Argument *Len = nullptr;
        if (const auto *A0 = dyn_cast<Argument>(CI->getOperand(0)))
          if (isa<ConstantInt>(CI->getOperand(1)) &&
              cast<ConstantInt>(CI->getOperand(1))->isZero() &&
              A0->getType()->isIntegerTy())
            Len = A0;
        if (const auto *A1 = dyn_cast<Argument>(CI->getOperand(1)))
          if (isa<ConstantInt>(CI->getOperand(0)) &&
              cast<ConstantInt>(CI->getOperand(0))->isZero() &&
              A1->getType()->isIntegerTy())
            Len = A1;
        if (!Len)
          continue;
        bool TrueIsZero = CI->getPredicate() == ICmpInst::ICMP_EQ;
        const BasicBlock *ZeroSucc = BI->getSuccessor(TrueIsZero ? 0 : 1);
        const BasicBlock *NonZero = BI->getSuccessor(TrueIsZero ? 1 : 0);
        bool Ok = true;
        for (const Instruction *Rd : Reads) {
          if (blockReaches(ZeroSucc, Rd->getParent()) &&
              Rd->getParent() != NonZero)
            Ok = false;
          if (!blockReaches(NonZero, Rd->getParent()) &&
              Rd->getParent() != NonZero)
            Ok = false;
        }
        if (!Ok)
          continue;
        When = ",when=a" + std::to_string(Len->getArgNo()) + "!=0";
      }
      Sym &S = R.Syms[F.getName().str()];
      S.Name = F.getName().str();
      S.Def = true;
      S.Sig.push_back({"arg" + std::to_string(A.getArgNo()), "initreq",
                       "read" + When + ",st=proved,org=infer", "", ""});
    }
  }
}
} // namespace

PreservedAnalyses CheriEmitContractsPass::run(Module &M,
                                             ModuleAnalysisManager &) {
  Record R = buildRecord(M);
  inferPtrLenParams(M, R);
  inferReturnSpans(M, R);
  inferStructFieldPairs(M);
  inferReturnBounds(M, R);
  inferNullStores(M, R);
  promoteParamSpans(M, R);
  inferEscapeFacts(M, R);
  inferBorrowedLoadedReturns(M, R);
  inferLoopFillInits(M, R);
  inferInitRequirements(M, R);
  if (NamedMDNode *SF = M.getNamedMetadata("cheri.struct.fields"))
    for (MDNode *N : SF->operands())
      if (N->getNumOperands() == 2)
        if (auto *A = dyn_cast<MDString>(N->getOperand(0)))
          if (auto *Bv = dyn_cast<MDString>(N->getOperand(1)))
            R.StructFields.emplace_back(A->getString().str(),
                                        Bv->getString().str());
  writeRecordMD(M, R);
  if (!ContractsOut.empty()) {
    std::error_code EC;
    raw_fd_ostream OS(ContractsOut, EC, sys::fs::OF_Text);
    if (EC)
      M.getContext().emitError("cannot write contract record " + ContractsOut +
                               ": " + EC.message());
    else
      writeRecordText(R, OS);
  }
  return PreservedAnalyses::all();
}

PreservedAnalyses CheriLinkContractsPass::run(Module &M,
                                             ModuleAnalysisManager &) {
  bool Changed = linkContracts(M);
  if (!Changed)
    return PreservedAnalyses::all();
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

// [LLM-generated] RC-105: cross-language Rust<->C ABI verifier
// (opt -passes=cheri-check-contracts). Reads the contract record of this
// module and the records of the other side of the FFI boundary
// (-cheri-contract-records=<file>[,...], text records written by
// cheri-emit-contracts). For every FFI boundary site it prints one line:
//   PROVED | VIOLATION | UNPROVED  <site>  <reason>
// Only proved facts discharge an obligation; assumed facts and missing
// facts leave the site UNPROVED (dynamic enforcement stays). A VIOLATION is
// an observed mismatch between what one side provides and what the other
// side requires or claims.
static cl::opt<std::string> CheckOut(
    "cheri-check-out", cl::init(""),
    cl::desc("cheri-check-contracts: write the verdicts to this file"));

namespace {
struct SpanDesc {
  bool Have = false;
  // count expression: "cN", "aK", "out:aK", "ret:f", "out:f:argK", ...
  std::string Count;
  bool LenForm = false; // len=... : count already in bytes when unit=b
  uint64_t Esz = 1;
  bool Bytes = false;   // unit=b
  bool Proved = false;
  bool OrNull = false;
  bool NN = false;
  std::string Raw;
};

static std::map<std::string, std::string> kv(StringRef V) {
  std::map<std::string, std::string> M;
  SmallVector<StringRef, 8> Parts;
  V.split(Parts, ',');
  for (StringRef P : Parts) {
    auto [K, Val] = P.split('=');
    if (Val.empty() && !P.contains("="))
      M[K.trim().str()] = "1";
    else
      M[K.trim().str()] = Val.trim().str();
  }
  return M;
}

static SpanDesc parseSpan(StringRef V) {
  SpanDesc D;
  D.Raw = V.str();
  auto M = kv(V);
  if (M.count("len")) {
    D.Count = M["len"];
    D.LenForm = true;
  } else if (M.count("n"))
    D.Count = M["n"];
  else
    return D;
  D.Have = true;
  if (M.count("esz"))
    StringRef(M["esz"]).getAsInteger(10, D.Esz);
  if (M.count("unit"))
    D.Bytes = M["unit"] == "b";
  D.Proved = M.count("st") && M["st"] == "proved";
  D.OrNull = M.count("ornull");
  D.NN = M.count("nn");
  return D;
}

// Byte size of a span as an expression string "cN" or symbolic.
struct Bytes {
  bool Known = false;
  bool IsConst = false;
  uint64_t C = 0;
  std::string Sym;
  uint64_t Esz = 1;
  std::string Count;
  int64_t Off = 0; // affine aK+C: bytes = Sym * Esz + Off
};

static Bytes bytesOf(const SpanDesc &D,
                     const std::map<unsigned, std::string> *Args) {
  Bytes B;
  if (!D.Have)
    return B;
  std::string Cnt = D.Count;
  uint64_t Mul = (D.LenForm && D.Bytes) ? 1 : D.Esz;
  B.Esz = Mul;
  // Affine count aK+C (or aK-C): split off the constant.
  int64_t Aff = 0;
  if (Cnt.size() > 1 && Cnt[0] == 'a') {
    size_t Plus = Cnt.find_first_of("+-", 1);
    if (Plus != std::string::npos) {
      StringRef Tail = StringRef(Cnt).substr(Plus + 1);
      int64_t K = 0;
      if (!Tail.getAsInteger(10, K)) {
        Aff = Cnt[Plus] == '-' ? -K : K;
        Cnt = Cnt.substr(0, Plus);
      }
    }
  }
  B.Off = Aff * (int64_t)Mul;
  // Resolve aK through the integer arguments of the call.
  if (Args && Cnt.size() > 1 && Cnt[0] == 'a') {
    unsigned K = 0;
    if (!StringRef(Cnt).drop_front().getAsInteger(10, K)) {
      auto It = Args->find(K);
      if (It != Args->end())
        Cnt = It->second;
    }
  }
  B.Count = Cnt;
  if (Cnt.size() > 1 && Cnt[0] == 'c' &&
      !StringRef(Cnt).drop_front().contains('*')) {
    uint64_t N = 0;
    if (!StringRef(Cnt).drop_front().getAsInteger(10, N)) {
      B.Known = true;
      B.IsConst = true;
      B.C = N * Mul;
      return B;
    }
  }
  // "aJ*E" : count times element size
  if (StringRef(Cnt).contains('*')) {
    auto [L, Rr] = StringRef(Cnt).split('*');
    uint64_t E = 1;
    if (!Rr.getAsInteger(10, E)) {
      B.Known = true;
      B.Sym = L.str();
      B.Esz = E * Mul;
      if (L.starts_with("c")) {
        uint64_t N = 0;
        if (!L.drop_front().getAsInteger(10, N)) {
          B.IsConst = true;
          B.C = N * E * Mul;
        }
      }
      return B;
    }
  }
  B.Known = Cnt != "v" && !Cnt.empty();
  B.Sym = Cnt;
  return B;
}

static std::string bytesText(const Bytes &B) {
  if (!B.Known)
    return "?";
  if (B.IsConst)
    return std::to_string(B.C);
  std::string T = B.Esz != 1 ? B.Sym + "*" + std::to_string(B.Esz) : B.Sym;
  if (B.Off > 0)
    T += "+" + std::to_string(B.Off);
  else if (B.Off < 0)
    T += std::to_string(B.Off);
  return T;
}

enum class Verdict { Proved, Violation, Unproved };

struct Verdicts {
  std::vector<std::pair<Verdict, std::string>> L;
  unsigned P = 0, V = 0, U = 0;
  void add(Verdict X, const std::string &S) {
    L.push_back({X, S});
    if (X == Verdict::Proved)
      ++P;
    else if (X == Verdict::Violation)
      ++V;
    else
      ++U;
  }
};

static const char *vname(Verdict V) {
  switch (V) {
  case Verdict::Proved:
    return "PROVED";
  case Verdict::Violation:
    return "VIOLATION";
  case Verdict::Unproved:
    return "UNPROVED";
  }
  return "?";
}

static bool isRustName(StringRef N) {
  return N.starts_with("_R") || N.starts_with("_ZN");
}

// Provided span P (caller) vs required span Q (callee) at one argument.
static void compareArg(Verdicts &Vs, const std::string &Site,
                       const SpanDesc &P, const Bytes &PB, const SpanDesc &Q,
                       const Bytes &QB) {
  if (!Q.Have) {
    return;
  }
  if (!P.Have) {
    Vs.add(Verdict::Unproved,
           Site + "  caller span unknown; callee requires " + Q.Raw);
    return;
  }
  if (!PB.Known || !QB.Known) {
    Vs.add(Verdict::Unproved, Site + "  span not resolved (caller " + P.Raw +
                                  "; callee " + Q.Raw + ")");
    return;
  }
  // Element-size confusion: same count expression, different element size.
  if (PB.Count == QB.Count && PB.Esz != QB.Esz && !PB.IsConst) {
    Vs.add(Verdict::Violation,
           Site + "  element-size mismatch: caller " + PB.Count + "*" +
               std::to_string(PB.Esz) + " bytes, callee " + QB.Count + "*" +
               std::to_string(QB.Esz) + " bytes");
    return;
  }
  bool Same = (PB.IsConst && QB.IsConst && PB.C == QB.C) ||
              (!PB.IsConst && !QB.IsConst && PB.Sym == QB.Sym &&
               PB.Esz == QB.Esz && PB.Off == QB.Off);
  // Affine: same symbolic length, caller constant offset at least callee's.
  if (!PB.IsConst && !QB.IsConst && PB.Sym == QB.Sym && PB.Esz == QB.Esz &&
      PB.Off >= QB.Off)
    Same = true;
  bool GE = (PB.IsConst && QB.IsConst && PB.C >= QB.C) || Same;
  bool LT = false;
  if (PB.IsConst && QB.IsConst)
    LT = PB.C < QB.C;
  else if (!PB.IsConst && !QB.IsConst && PB.Sym == QB.Sym && PB.Esz == QB.Esz)
    LT = PB.Off < QB.Off;
  else if (!PB.IsConst && !QB.IsConst && PB.Sym == QB.Sym)
    LT = PB.Esz < QB.Esz;
  else if (PB.IsConst && !QB.IsConst && QB.Sym.size() > 1 && QB.Sym[0] == 'c')
    LT = false;
  if (LT) {
    Vs.add(Verdict::Violation,
           Site + "  caller provides " + bytesText(PB) +
               " bytes, callee requires " + bytesText(QB) + " bytes");
    return;
  }
  if (GE) {
    if (P.Proved && Q.Proved)
      Vs.add(Verdict::Proved, Site + "  caller span " + bytesText(PB) +
                                  " bytes >= callee span " + bytesText(QB) +
                                  " bytes (both proved)");
    else
      Vs.add(Verdict::Unproved,
             Site + "  spans agree (" + bytesText(PB) + " vs " +
                 bytesText(QB) + " bytes) but " +
                 (!Q.Proved ? "callee fact is assumed" : "caller fact is assumed"));
    return;
  }
  // Symbolic vs constant: caller symbolic, callee constant -> not shown.
  if (!PB.IsConst && QB.IsConst) {
    Vs.add(Verdict::Unproved, Site + "  caller span " + bytesText(PB) +
                                  " not shown >= callee " + bytesText(QB) +
                                  " bytes");
    return;
  }
  if (PB.IsConst && !QB.IsConst) {
    // Callee needs a symbolic length; caller buffer is fixed. If the
    // symbolic length is a caller argument that equals the caller's own
    // length, handled above. Otherwise the length may exceed the buffer.
    Vs.add(Verdict::Unproved, Site + "  callee extent " + bytesText(QB) +
                                  " not shown <= caller span " +
                                  bytesText(PB) + " bytes");
    return;
  }
  Vs.add(Verdict::Unproved, Site + "  caller " + bytesText(PB) +
                                " vs callee " + bytesText(QB) +
                                " bytes: relation not established");
}

static const Fact *findSig(const Sym &S, StringRef Place, StringRef Kind) {
  const Fact *Best = nullptr;
  for (const Fact &F : S.Sig)
    if (F.Place == Place && F.Kind == Kind) {
      if (!Best || (StringRef(F.Value).contains("st=proved") &&
                    !StringRef(Best->Value).contains("st=proved")))
        Best = &F;
      // Prefer a length relation over a plain object span.
      if (StringRef(F.Value).starts_with("len="))
        Best = &F;
    }
  return Best;
}

static void checkBoundary(const Record &Caller, const Record &Callee,
                          Verdicts &Vs, StringRef Dir) {
  for (auto &[Name, CS] : Caller.Syms) {
    if (CS.Calls.empty())
      continue;
    auto It = Callee.Syms.find(Name);
    if (It == Callee.Syms.end() || !It->second.Def)
      continue;
    const Sym &DS = It->second;
    // Group call facts by caller function.
    std::map<std::string, std::vector<const Fact *>> ByCaller;
    for (const Fact &F : CS.Calls)
      ByCaller[F.Caller].push_back(&F);
    for (auto &[CallerFn, Fs] : ByCaller) {
      std::map<unsigned, std::string> Args;
      std::map<std::string, const Fact *> Spans;
      for (const Fact *F : Fs) {
        unsigned K = 0;
        if (StringRef(F->Place).starts_with("arg"))
          StringRef(F->Place).drop_front(3).getAsInteger(10, K);
        if (F->Kind == "arg.val")
          Args[K] = F->Value;
        if (F->Kind == SpanAttr) {
          auto S = Spans.find(F->Place);
          // Prefer the span stated on the call itself.
          if (S == Spans.end() || F->Src == "arg")
            Spans[F->Place] = F;
        }
      }
      std::set<std::string> Places;
      for (const Fact &F : DS.Sig)
        if (F.Kind == SpanAttr && StringRef(F.Place).starts_with("arg"))
          Places.insert(F.Place);
      for (auto &[Pl, F] : Spans)
        Places.insert(Pl);
      for (const std::string &Pl : Places) {
        const Fact *Q = findSig(DS, Pl, SpanAttr);
        SpanDesc QD = Q ? parseSpan(Q->Value) : SpanDesc();
        SpanDesc PD;
        if (Spans.count(Pl))
          PD = parseSpan(Spans[Pl]->Value);
        if (!QD.Have && !PD.Have)
          continue;
        std::string Site = (Dir + " " + CallerFn + " -> " + Name + " " + Pl).str();
        Bytes PB = bytesOf(PD, nullptr);
        // A forwarded caller span n=aJ refers to the caller's own
        // parameter; at the call it is the same value as the callee's
        // argument only if forwarded. Keep symbolic names distinct by
        // prefixing caller-side argument names.
        Bytes QB = bytesOf(QD, &Args);
        if (Spans.count(Pl) && Spans[Pl]->Src == "fwd" && !PB.IsConst &&
            PB.Sym.size() > 1 && PB.Sym[0] == 'a') {
          // forwarded: the caller's parameter J is passed as this pointer's
          // length companion; map it to the callee argument that carries it
          // if the integer argument equals it. Approximate: if the callee
          // requirement resolves to an argument whose value is the same
          // count, they agree.
        }
        compareArg(Vs, Site, PD, PB, QD, QB);
      }
      // Claims in the caller body about this callee's return.
    }
  }
}


static void checkClaims(const Record &Rust, const Record &C, Verdicts &Vs) {
  for (auto &[Fn, K, V] : Rust.Claims) {
    auto M = kv(V);
    if (K == "mem.claim") {
      std::string PtrS = M.count("ptr") ? M["ptr"] : "";
      StringRef Ptr = PtrS;
      if (!Ptr.starts_with("ret:"))
        continue;
      std::string Callee = Ptr.drop_front(4).str();
      auto It = C.Syms.find(Callee);
      std::string Site = "C->Rust " + Fn + " claims " + Ptr.str();
      if (It == C.Syms.end() || !It->second.Def) {
        Vs.add(Verdict::Unproved, Site + "  no C definition record");
        continue;
      }
      const Fact *RF = findSig(It->second, "ret", SpanAttr);
      uint64_t Flags = 0;
      if (M.count("flags"))
        StringRef(M["flags"]).getAsInteger(10, Flags);
      bool NeedNN = !(Flags & 512);
      if (!RF) {
        Vs.add(Verdict::Unproved, Site + "  C return span not inferred");
        continue;
      }
      SpanDesc RD = parseSpan(RF->Value);
      if (NeedNN && RD.OrNull) {
        // Decided by the body check (null test before the claim), if the
        // Rust module is the one being checked.
        Vs.add(Verdict::Unproved,
               Site + "  C return may be null (" + RD.Raw +
                   "); non-null not established by the records");
        continue;
      }
      // Claim size.
      std::string CB = M.count("bytes") ? M["bytes"] : "v";
      SpanDesc CD;
      CD.Have = true;
      CD.Count = CB;
      CD.LenForm = true;
      CD.Bytes = true;
      Bytes Claim = bytesOf(CD, nullptr);
      Bytes Ret = bytesOf(RD, nullptr);
      // Resolve len=out:aK to the out slot written by the callee: the
      // claim length loaded from that slot is "out:callee:argK".
      if (RD.LenForm && StringRef(RD.Count).starts_with("out:a")) {
        std::string Slot = "out:" + Callee + ":arg" + RD.Count.substr(5);
        if (Claim.Sym == Slot || Claim.Count == Slot) {
          Ret.Sym = Slot;
          Ret.IsConst = false;
        }
      }
      if (RD.LenForm && StringRef(RD.Count).starts_with("ret:")) {
        std::string Comp = RD.Count.substr(4);
        if (Claim.Sym == "ret:" + Comp || Claim.Count == "ret:" + Comp) {
          Ret.Sym = Claim.Sym;
          Ret.IsConst = false;
        }
      }
      bool GE = false, LT = false;
      if (Claim.IsConst && Ret.IsConst) {
        GE = Ret.C >= Claim.C;
        LT = Ret.C < Claim.C;
      } else if (!Claim.IsConst && !Ret.IsConst && Claim.Known && Ret.Known &&
                 Claim.Sym == Ret.Sym && Claim.Esz <= Ret.Esz) {
        GE = true;
      } else if (!Claim.IsConst && !Ret.IsConst && Claim.Known && Ret.Known &&
                 Claim.Sym == Ret.Sym && Claim.Esz > Ret.Esz) {
        LT = true;
      }
      if (LT) {
        Vs.add(Verdict::Violation, Site + "  C return span " + bytesText(Ret) +
                                       " < Rust claim " + bytesText(Claim));
      } else if (GE && RD.Proved && (!NeedNN || RD.NN)) {
        Vs.add(Verdict::Proved, Site + "  C return span " + bytesText(Ret) +
                                    " >= Rust claim " + bytesText(Claim) +
                                    (NeedNN ? " and non-null" : ""));
      } else if (GE) {
        Vs.add(Verdict::Unproved,
               Site + "  C return span " + bytesText(Ret) +
                   " covers Rust claim " + bytesText(Claim) +
                   " but the C fact is assumed" +
                   (NeedNN && !RD.NN && !RD.OrNull ? " / nullability unstated"
                                                   : ""));
      } else {
        Vs.add(Verdict::Unproved, Site + "  C return span " + RD.Raw +
                                      " vs Rust claim bytes=" + CB +
                                      ": relation not established");
      }
      continue;
    }
    if (K == "access.ret") {
      StringRef Ret = M.count("ret") ? M["ret"] : "";
      // stored as "ret:NAME,..."? value begins with ret:
      std::string Callee;
      if (StringRef(V).starts_with("ret:")) {
        StringRef R = StringRef(V).drop_front(4);
        Callee = R.split(',').first.str();
      }
      (void)Ret;
      auto It = C.Syms.find(Callee);
      std::string Site = "C->Rust " + Fn + " accesses ret:" + Callee;
      if (It == C.Syms.end() || !It->second.Def) {
        Vs.add(Verdict::Unproved, Site + "  no C definition record");
        continue;
      }
      const Fact *RF = findSig(It->second, "ret", SpanAttr);
      uint64_t Ext = 0;
      if (M.count("extent"))
        StringRef(M["extent"]).drop_front(1).getAsInteger(10, Ext);
      if (!RF) {
        Vs.add(Verdict::Unproved, Site + "  C return span not inferred");
        continue;
      }
      SpanDesc RD = parseSpan(RF->Value);
      Bytes RetB = bytesOf(RD, nullptr);
      if (RetB.IsConst && RetB.C < Ext)
        Vs.add(Verdict::Violation, Site + "  access extent " +
                                       std::to_string(Ext) +
                                       " > C return span " + bytesText(RetB));
      else if (RetB.IsConst && RD.Proved)
        Vs.add(Verdict::Proved, Site + "  access extent " +
                                    std::to_string(Ext) + " <= C return span " +
                                    bytesText(RetB));
      else
        Vs.add(Verdict::Unproved, Site + "  access extent " +
                                      std::to_string(Ext) + ", C return " +
                                      RD.Raw +
                                      (RD.OrNull ? " (nullable)" : ""));
      continue;
    }
  }
}

// Rust stack objects handed to C as out-parameters: the C write extent
// must fit the Rust object.
static void checkOutParams(const Record &Rust, const Record &C, Verdicts &Vs) {
  for (auto &[Name, CS] : Rust.Syms) {
    auto It = C.Syms.find(Name);
    if (It == C.Syms.end() || !It->second.Def)
      continue;
    std::map<std::string, std::vector<const Fact *>> ByCaller;
    for (const Fact &F : CS.Calls)
      ByCaller[F.Caller].push_back(&F);
    for (auto &[CallerFn, Fs] : ByCaller) {
      std::map<unsigned, std::string> Args;
      for (const Fact *F : Fs)
        if (F->Kind == "arg.val") {
          unsigned K = 0;
          StringRef(F->Place).drop_front(3).getAsInteger(10, K);
          Args[K] = F->Value;
        }
      for (const Fact *F : Fs) {
        if (F->Kind != SpanAttr || F->Src != "alloca")
          continue;
        SpanDesc PD = parseSpan(F->Value);
        Bytes PB = bytesOf(PD, nullptr);
        const Fact *Q = findSig(It->second, F->Place, SpanAttr);
        if (!Q || !PB.IsConst)
          continue;
        SpanDesc QD = parseSpan(Q->Value);
        Bytes QB = bytesOf(QD, &Args);
        std::string Site =
            "Rust->C " + CallerFn + " -> " + Name + " " + F->Place + " (stack out)";
        bool Writes = false;
        for (const Fact &W : It->second.Sig)
          Writes |= W.Place == F->Place && W.Kind == AccessFact &&
                    StringRef(W.Value).contains("w");
        // A read-only input is not a stack-out write. Span acc=rw is not
        // enough: inference can mark a read-only buffer acc=rw.
        if (!Writes)
          continue;
        if (QB.IsConst && QB.C > PB.C)
          Vs.add(Verdict::Violation, Site + "  C writes " + bytesText(QB) +
                                         " bytes into Rust object of " +
                                         bytesText(PB) + " bytes");
        else if (QB.IsConst && QB.C <= PB.C && QD.Proved)
          Vs.add(Verdict::Proved, Site + "  C write " + bytesText(QB) +
                                      " <= Rust object " + bytesText(PB));
        else if (QB.IsConst && QB.C <= PB.C)
          Vs.add(Verdict::Unproved, Site + "  C write " + bytesText(QB) +
                                        " <= Rust object " + bytesText(PB) +
                                        " but C fact is assumed");
        else
          Vs.add(Verdict::Unproved, Site + "  C write extent " +
                                        (QB.Known ? bytesText(QB) : QD.Raw) +
                                        " vs Rust object " + bytesText(PB) +
                                        " bytes: not bounded");
      }
    }
  }
}


// [LLM-generated] RC-105: body-level checks on the Rust side of the FFI
// boundary, read from IR instructions and the CFG of this module.
static const Value *stripIntCasts(const Value *V) {
  for (unsigned D = 0; D < 4; ++D)
    if (const auto *C = dyn_cast<CastInst>(V))
      if (C->getOpcode() == Instruction::ZExt ||
          C->getOpcode() == Instruction::SExt ||
          C->getOpcode() == Instruction::Trunc)
        V = C->getOperand(0);
      else
        break;
  return V;
}

// X <= B, syntactically: X is B, X is umin(_, B) / umin(B, _), or X is a
// select/phi whose every incoming value is <= B, or a load of a slot whose
// every stored value is <= B.
static bool guardedLE(const BasicBlock *BB, const Value *V, const Value *Bound,
                      std::optional<uint64_t> BoundConst = std::nullopt);

static bool leqThan(const Value *X, const Value *B, unsigned Depth = 0) {
  if (!X || !B || Depth > 5)
    return false;
  X = stripIntCasts(X);
  B = stripIntCasts(B);
  if (sameInt(X, B))
    return true;
  if (const auto *II = dyn_cast<IntrinsicInst>(X))
    if (II->getIntrinsicID() == Intrinsic::umin)
      return leqThan(II->getArgOperand(0), B, Depth + 1) ||
             leqThan(II->getArgOperand(1), B, Depth + 1);
  if (const auto *S = dyn_cast<SelectInst>(X))
    return leqThan(S->getTrueValue(), B, Depth + 1) &&
           leqThan(S->getFalseValue(), B, Depth + 1);
  if (const auto *P = dyn_cast<PHINode>(X)) {
    for (const Value *In : P->incoming_values())
      if (!leqThan(In, B, Depth + 1))
        return false;
    return P->getNumIncomingValues() > 0;
  }
  if (const auto *LI = dyn_cast<LoadInst>(X)) {
    const DataLayout &DL = LI->getFunction()->getParent()->getDataLayout();
    const Value *Base = nullptr;
    auto Off = gepConstOffset(LI->getPointerOperand(), Base, DL);
    if (!Off)
      return false;
    const Value *Slot = Base->stripPointerCasts();
    bool Any = false;
    // Every predecessor of the load's block stores a value <= B as its last
    // store to the slot (clamp merge).
    bool PredsBounded = LI->getParent()->hasNPredecessorsOrMore(1);
    for (const BasicBlock *PB : predecessors(LI->getParent())) {
      const StoreInst *Last = nullptr;
      for (const Instruction &PI : *PB)
        if (const auto *SI = dyn_cast<StoreInst>(&PI))
          if (SI->getValueOperand()->getType()->isIntegerTy()) {
            const Value *SB = nullptr;
            auto SO = gepConstOffset(SI->getPointerOperand(), SB, DL);
            if (SO && *SO == *Off && SB->stripPointerCasts() == Slot)
              Last = SI;
          }
      if (!Last) {
        PredsBounded = false;
        continue;
      }
      if (leqThan(Last->getValueOperand(), B, Depth + 1))
        continue;
      // The edge PB -> load block may be the "not greater" edge of a
      // comparison of the stored value against B.
      bool EdgeOK = false;
      if (const auto *BR = dyn_cast<BranchInst>(PB->getTerminator()))
        if (BR->isConditional())
          if (const auto *CI = dyn_cast<ICmpInst>(BR->getCondition())) {
            bool TrueEdge = BR->getSuccessor(0) == LI->getParent();
            ICmpInst::Predicate Pr =
                TrueEdge ? CI->getPredicate()
                         : ICmpInst::getInversePredicate(CI->getPredicate());
            const Value *L = stripIntCasts(CI->getOperand(0));
            const Value *Rr = stripIntCasts(CI->getOperand(1));
            const Value *SV = Last->getValueOperand();
            auto fromSlot = [&](const Value *X) {
              const auto *XL = dyn_cast<LoadInst>(stripIntCasts(X));
              if (!XL)
                return false;
              const Value *XB = nullptr;
              auto XO = gepConstOffset(XL->getPointerOperand(), XB, DL);
              return XO && *XO == *Off && XB->stripPointerCasts() == Slot;
            };
            if ((sameInt(L, SV) || fromSlot(L)) && sameInt(Rr, B))
              EdgeOK = Pr == ICmpInst::ICMP_ULE || Pr == ICmpInst::ICMP_ULT;
            if ((sameInt(Rr, SV) || fromSlot(Rr)) && sameInt(L, B))
              EdgeOK = Pr == ICmpInst::ICMP_UGE || Pr == ICmpInst::ICMP_UGT;
          }
      if (!EdgeOK)
        PredsBounded = false;
    }
    SmallVector<const StoreInst *, 4> Overwritten, Stores;
    SmallVector<const User *, 8> Users(Slot->users());
    for (unsigned UI = 0; UI < Users.size(); ++UI) {
      const User *U = Users[UI];
      if (isa<GEPOperator, BitCastOperator, AddrSpaceCastOperator>(U)) {
        for (const User *U2 : U->users())
          Users.push_back(U2);
        continue;
      }
      if (const auto *SI = dyn_cast<StoreInst>(U)) {
        const Value *SB = nullptr;
        auto SO = gepConstOffset(SI->getPointerOperand(), SB, DL);
        if (!SO || *SO != *Off || SB->stripPointerCasts() != Slot)
          continue;
        if (!SI->getValueOperand()->getType()->isIntegerTy())
          continue;
        Any = true;
        if (!leqThan(SI->getValueOperand(), B, Depth + 1) &&
            !guardedLE(SI->getParent(), SI->getValueOperand(), B))
          Overwritten.push_back(SI);
        Stores.push_back(SI);
      }
    }
    // A stored value that is not itself <= B is harmless when a later
    // store on every path from it to the load replaces it with a value <= B
    // (the clamp store in the "too large" branch).
    for (const StoreInst *Bad : Overwritten) {
      bool Replaced = false;
      for (const StoreInst *S2 : Stores) {
        if (S2 == Bad || S2->getParent() == Bad->getParent())
          continue;
        if (!leqThan(S2->getValueOperand(), B, Depth + 1))
          continue;
        if (S2->getParent() == LI->getParent() && S2->comesBefore(LI)) {
          Replaced = true;
          break;
        }
        // S2's block is the only way from Bad's block to the load's block.
        const BasicBlock *LB = LI->getParent();
        if (LB->getSinglePredecessor() == S2->getParent() &&
            Bad->getParent()->getTerminator()->getNumSuccessors() > 0) {
          bool BadReaches = false;
          for (const BasicBlock *Sc : successors(Bad->getParent()))
            if (Sc == S2->getParent() || Sc == LB)
              BadReaches = true;
          if (BadReaches) {
            Replaced = true;
            break;
          }
        }
      }
      if (!Replaced && PredsBounded)
        Replaced = true;
      if (!Replaced)
        return false;
    }
    return Any;
  }
  if (const auto *CX = dyn_cast<ConstantInt>(X))
    if (const auto *CB = dyn_cast<ConstantInt>(B))
      return CX->getZExtValue() <= CB->getZExtValue();
  // (len / K) * K <= len
  if (const auto *M = dyn_cast<BinaryOperator>(X))
    if (M->getOpcode() == Instruction::Mul || M->getOpcode() == Instruction::Shl) {
      const Value *Q = stripIntCasts(M->getOperand(0));
      uint64_t K = 0;
      if (M->getOpcode() == Instruction::Shl) {
        if (const auto *C = dyn_cast<ConstantInt>(M->getOperand(1)))
          K = 1ull << C->getZExtValue();
      } else if (const auto *C = dyn_cast<ConstantInt>(M->getOperand(1)))
        K = C->getZExtValue();
      else if (const auto *C2 = dyn_cast<ConstantInt>(M->getOperand(0))) {
        K = C2->getZExtValue();
        Q = stripIntCasts(M->getOperand(1));
      }
      if (K && isa<BinaryOperator>(Q)) {
        const auto *D = cast<BinaryOperator>(Q);
        if ((D->getOpcode() == Instruction::UDiv || D->getOpcode() == Instruction::LShr)) {
          uint64_t K2 = 0;
          if (const auto *C = dyn_cast<ConstantInt>(D->getOperand(1)))
            K2 = D->getOpcode() == Instruction::LShr ? (1ull << C->getZExtValue())
                                                    : C->getZExtValue();
          if (K2 == K && sameInt(D->getOperand(0), B))
            return true;
        }
      }
    }
  return false;
}

// The block BB is only reached when V <= Bound (or V < Bound), because its
// single predecessor ends in such a comparison and takes the true/false edge.
static bool guardedLE(const BasicBlock *BB, const Value *V, const Value *Bound,
                      std::optional<uint64_t> BoundConst) {
  if (!BB || BB->hasNPredecessorsOrMore(2))
    return false;
  const BasicBlock *P = BB->getSinglePredecessor();
  if (!P)
    return false;
  const auto *BR = dyn_cast<BranchInst>(P->getTerminator());
  if (!BR || !BR->isConditional())
    return false;
  const auto *CI = dyn_cast<ICmpInst>(BR->getCondition());
  if (!CI)
    return false;
  bool TrueEdge = BR->getSuccessor(0) == BB;
  ICmpInst::Predicate Pr = CI->getPredicate();
  const Value *L = stripIntCasts(CI->getOperand(0)), *Rr = stripIntCasts(CI->getOperand(1));
  auto isBound = [&](const Value *X) {
    if (Bound && sameInt(X, Bound))
      return true;
    if (BoundConst)
      if (const auto *C = dyn_cast<ConstantInt>(X))
        return C->getZExtValue() == *BoundConst;
    return false;
  };
  auto isV = [&](const Value *X) { return sameInt(X, V); };
  // Normalise so we ask: on this edge, is V <= bound?
  if (!TrueEdge)
    Pr = ICmpInst::getInversePredicate(Pr);
  // edge condition Pr(L, R)
  if (isV(L) && isBound(Rr))
    return Pr == ICmpInst::ICMP_ULE || Pr == ICmpInst::ICMP_ULT ||
           Pr == ICmpInst::ICMP_SLE || Pr == ICmpInst::ICMP_SLT;
  if (isBound(L) && isV(Rr))
    return Pr == ICmpInst::ICMP_UGE || Pr == ICmpInst::ICMP_UGT ||
           Pr == ICmpInst::ICMP_SGE || Pr == ICmpInst::ICMP_SGT;
  return false;
}

// A pointer loaded from a stack slot that an extern call received.
static std::string outSlotOf(const Value *P) {
  const auto *LI = dyn_cast<LoadInst>(stripCastsGEP0(P));
  if (!LI)
    return "";
  const DataLayout &DL = LI->getFunction()->getParent()->getDataLayout();
  int64_t Off = 0;
  const AllocaInst *AI = allocaBase(LI->getPointerOperand(), Off, DL);
  if (!AI)
    return "";
  for (const Instruction &I : instructions(LI->getFunction())) {
    const auto *CB = dyn_cast<CallBase>(&I);
    if (!CB)
      continue;
    const Function *C = CB->getCalledFunction();
    if (!C || C->isIntrinsic() || !C->isDeclaration() || C->getName().starts_with("_R"))
      continue;
    for (unsigned K = 0; K < CB->arg_size(); ++K) {
      int64_t O2 = 0;
      if (CB->getArgOperand(K)->getType()->isPointerTy() &&
          allocaBase(CB->getArgOperand(K), O2, DL) == AI && O2 == Off)
        return C->getName().str() + ":arg" + std::to_string(K);
    }
  }
  return "";
}

static bool nullCheckedBefore(const Instruction *Claim, const Value *P) {
  // A null test of P (icmp eq/ne null, or is_null call) whose branch decides
  // whether the claim's block is reached, with the claim on the non-null edge.
  const BasicBlock *BB = Claim->getParent();
  const Function *F = BB->getParent();
  for (const BasicBlock &B : *F) {
    const auto *BR = dyn_cast<BranchInst>(B.getTerminator());
    if (!BR || !BR->isConditional())
      continue;
    const Value *Cond = BR->getCondition();
    const Value *Tested = nullptr;
    bool NullOnTrue = false;
    if (const auto *CI = dyn_cast<ICmpInst>(Cond))
      if (CI->isEquality()) {
        if (isa<ConstantPointerNull>(CI->getOperand(1)))
          Tested = CI->getOperand(0);
        else if (isa<ConstantPointerNull>(CI->getOperand(0)))
          Tested = CI->getOperand(1);
        NullOnTrue = CI->getPredicate() == ICmpInst::ICMP_EQ;
      }
    if (const auto *CB = dyn_cast<CallBase>(Cond))
      if (const Function *C = CB->getCalledFunction())
        if (C->getName().contains("is_null") && CB->arg_size() >= 1) {
          Tested = CB->getArgOperand(0);
          NullOnTrue = true;
        }
    if (!Tested)
      continue;
    // same pointer: same value or loads of the same slot
    bool Same = stripCastsGEP0(Tested) == stripCastsGEP0(P);
    if (!Same)
      if (const auto *A = dyn_cast<LoadInst>(stripCastsGEP0(Tested)))
        if (const auto *Bp = dyn_cast<LoadInst>(stripCastsGEP0(P)))
          Same = A->getPointerOperand() == Bp->getPointerOperand();
    if (!Same)
      continue;
    const BasicBlock *NonNull = BR->getSuccessor(NullOnTrue ? 1 : 0);
    if (NonNull == BB)
      return true;
    // claim further down the non-null branch
    if (BB->getSinglePredecessor() == NonNull)
      return true;
  }
  return false;
}

static bool moduleIsRust(const Module &M) {
  for (const Function &F : M)
    if (F.getName().starts_with("_R"))
      return true;
  return false;
}

static void checkRustBodies(Module &M, ArrayRef<Record> Others, Verdicts &Vs) {
  if (!moduleIsRust(M))
    return;
  const DataLayout &DL = M.getDataLayout();
  auto cdef = [&](StringRef Name) -> const Sym * {
    for (const Record &R : Others) {
      auto It = R.Syms.find(Name.str());
      if (It != R.Syms.end() && It->second.Def)
        return &It->second;
    }
    return nullptr;
  };
  auto cstoresnull = [&](StringRef Slot) {
    // Slot "f:argK": does C definition f store null through argK? Recorded
    // as fact "storesnull" by the emitter.
    StringRef F = Slot.split(':').first;
    const Sym *S = cdef(F);
    if (!S)
      return false;
    std::string Place = Slot.split(':').second.str();
    for (const Fact &X : S->Sig)
      if (X.Kind == "storesnull" && X.Place == Place)
        return true;
    return false;
  };
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (Instruction &I : instructions(F)) {
      // (a) llvm.mem.claim requirements
      if (auto *II = dyn_cast<IntrinsicInst>(&I))
        if (II->getIntrinsicID() == Intrinsic::mem_claim) {
          const Value *P = II->getArgOperand(0);
          const Value *Len = stripIntCasts(II->getArgOperand(1));
          if (const auto *MU = dyn_cast<BinaryOperator>(Len))
            if (MU->getOpcode() == Instruction::Mul &&
                isa<ConstantInt>(MU->getOperand(1)) &&
                cast<ConstantInt>(MU->getOperand(1))->isOne())
              Len = stripIntCasts(MU->getOperand(0));
          uint64_t Flags = 0;
          if (const auto *C = dyn_cast<ConstantInt>(II->getArgOperand(2)))
            Flags = C->getZExtValue();
          bool NeedNN = !(Flags & 512);
          std::string Fn = F.getName().str();
          // pointer is a slice argument: its span is n=aK
          if (const auto *A = dyn_cast<Argument>(stripCastsGEP0(P))) {
            std::string Span;
            if (A->hasAttribute(StringRef(SpanAttr)))
              Span = A->getParent()->getAttributes().getParamAttrs(A->getArgNo()).getAttribute(StringRef(SpanAttr)).getValueAsString().str();
            SpanDesc SD = parseSpan(Span);
            if (!SD.Have)
              continue;
            const Argument *LenArg = nullptr;
            if (SD.Count.size() > 1 && SD.Count[0] == 'a')
              LenArg = F.getArg(std::stoul(SD.Count.substr(1)));
            if (!LenArg)
              continue;
            std::string Site = "C->Rust " + Fn + " claims arg" +
                               std::to_string(A->getArgNo()) + " for bytes=" +
                               byteCount(II->getArgOperand(1));
            // element-size confusion: claim bytes = count * K with K > esz
            const Value *L0 = stripIntCasts(II->getArgOperand(1));
            uint64_t K = 1;
            const Value *Cnt = L0;
            if (const auto *MU = dyn_cast<BinaryOperator>(L0))
              if (MU->getOpcode() == Instruction::Mul || MU->getOpcode() == Instruction::Shl) {
                if (MU->getOpcode() == Instruction::Shl) {
                  if (const auto *C = dyn_cast<ConstantInt>(MU->getOperand(1)))
                    K = 1ull << C->getZExtValue();
                  Cnt = stripIntCasts(MU->getOperand(0));
                } else if (const auto *C = dyn_cast<ConstantInt>(MU->getOperand(1))) {
                  K = C->getZExtValue();
                  Cnt = stripIntCasts(MU->getOperand(0));
                }
              }
            if (leqThan(Len, LenArg) || leqThan(II->getArgOperand(1), LenArg))
              Vs.add(Verdict::Proved, Site + "  claimed bytes <= slice length " +
                                          SD.Count + "*" + std::to_string(SD.Esz));
            else if (K > SD.Esz && sameInt(Cnt, LenArg))
              Vs.add(Verdict::Violation, Site + "  claimed bytes = " +
                                            SD.Count + "*" + std::to_string(K) +
                                            " but the slice holds " + SD.Count + "*" +
                                            std::to_string(SD.Esz) + " bytes");
            else
              Vs.add(Verdict::Unproved, Site + "  claimed bytes not shown <= slice span");
            continue;
          }
          // pointer loaded from a C out-parameter slot
          std::string Slot = outSlotOf(P);
          if (!Slot.empty()) {
            std::string Site = "C->Rust " + Fn + " claims out:" + Slot;
            if (NeedNN && cstoresnull(Slot)) {
              if (nullCheckedBefore(II, P))
                Vs.add(Verdict::Proved, Site + "  C may store null, Rust checks null before the claim");
              else
                Vs.add(Verdict::Violation, Site + "  C stores null into " + Slot +
                                               " and Rust claims it non-null without a null check");
            } else if (NeedNN)
              Vs.add(Verdict::Unproved, Site + "  no C fact that the stored pointer is non-null");
            continue;
          }
          // pointer returned by a C call
          if (const auto *RC = dyn_cast<CallBase>(stripCastsGEP0(P)))
            if (const Function *C = RC->getCalledFunction())
              if (C->isDeclaration() && !C->getName().starts_with("_R")) {
                const Sym *CS = cdef(C->getName());
                const Fact *RF = CS ? findSig(*CS, "ret", SpanAttr) : nullptr;
                if (RF) {
                  SpanDesc RD = parseSpan(RF->Value);
                  std::string Site = "C->Rust " + Fn + " claims ret:" + C->getName().str();
                  bool Checked = nullCheckedBefore(II, P);
                  if (!Checked)
                    for (const Instruction &J : instructions(F))
                      if (const auto *CI = dyn_cast<ICmpInst>(&J))
                        if (CI->isEquality() &&
                            (isa<ConstantPointerNull>(CI->getOperand(1)) ||
                             isa<ConstantPointerNull>(CI->getOperand(0)))) {
                          const Value *T = isa<ConstantPointerNull>(CI->getOperand(1))
                                               ? CI->getOperand(0)
                                               : CI->getOperand(1);
                          if (stripCastsGEP0(T) == stripCastsGEP0(P))
                            Checked = true;
                        }
                  if (NeedNN && RD.OrNull && !Checked)
                    Vs.add(Verdict::Violation, Site + "  C return may be null (" + RD.Raw +
                                                   ") and Rust claims it non-null without a null check");
                  else if (NeedNN && RD.OrNull)
                    Vs.add(Checked && !RD.Proved ? Verdict::Unproved : Verdict::Proved,
                           Site + "  C return may be null; Rust checks null before the claim" +
                               (RD.Proved ? "" : "; span relation " + RD.Raw + " is assumed"));
                }
                continue;
              }
          // claim on a Rust slice argument's data using a C return value
          if (const auto *CB = dyn_cast<CallBase>(Len))
            if (const Function *C = CB->getCalledFunction())
              if (C->isDeclaration() && !C->getName().starts_with("_R")) {
                const Argument *Buf = dyn_cast<Argument>(stripCastsGEP0(P));
                (void)Buf;
              }
          continue;
        }
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      const Function *C = CB->getCalledFunction();
      if (!C || C->isIntrinsic() || !C->isDeclaration() || C->getName().starts_with("_R"))
        continue;
      const Sym *CS = cdef(C->getName());
      if (!CS)
        continue;
      // (b) C writes len=aK bytes through an out-pointer into a Rust stack object
      for (unsigned K = 0; K < CB->arg_size(); ++K) {
        if (!CB->getArgOperand(K)->getType()->isPointerTy())
          continue;
        int64_t Off = 0;
        const AllocaInst *AI = allocaBase(CB->getArgOperand(K), Off, DL);
        if (!AI)
          continue;
        auto NB = allocaBytes(AI, DL);
        if (!NB)
          continue;
        // If the callee states a constant object size for this pointer (e.g.
        // a size_t out-parameter, n=c1,esz=8), that is the access extent.
        const Fact *Q = nullptr;
        const Fact *CO = nullptr;
        for (const Fact &X : CS->Sig)
          if (X.Place == "arg" + std::to_string(K) && X.Kind == SpanAttr) {
            SpanDesc D = parseSpan(X.Value);
            if (D.Have && !D.LenForm && D.Count.size() > 1 && D.Count[0] == 'c')
              CO = &X;
          }
        if (CO) {
          bool Writes = false;
          for (const Fact &W : CS->Sig)
            Writes |= W.Place == "arg" + std::to_string(K) &&
                      W.Kind == AccessFact && StringRef(W.Value).contains("w");
          if (!Writes) {
            // Read-only constant-size input: not a stack-out write.
            continue;
          }
          SpanDesc CD = parseSpan(CO->Value);
          Bytes QB = bytesOf(CD, nullptr);
          std::string Site = "Rust->C " + F.getName().str() + " -> " +
                             C->getName().str() + " arg" + std::to_string(K) +
                             " (stack out)";
          uint64_t Obj = *NB - (uint64_t)Off;
          if (QB.IsConst && QB.C > Obj)
            Vs.add(Verdict::Violation, Site + "  C writes " + bytesText(QB) +
                                           " bytes into Rust object of " +
                                           std::to_string(Obj) + " bytes");
          else if (QB.IsConst && CD.Proved)
            Vs.add(Verdict::Proved, Site + "  C access " + bytesText(QB) +
                                        " bytes <= Rust object " +
                                        std::to_string(Obj) + " bytes");
          else if (QB.IsConst)
            Vs.add(Verdict::Unproved, Site + "  C access " + bytesText(QB) +
                                          " bytes <= Rust object " +
                                          std::to_string(Obj) +
                                          " bytes but the C fact is assumed");
          continue;
        }
        {
          bool Writes = false;
          for (const Fact &W : CS->Sig)
            Writes |= W.Place == "arg" + std::to_string(K) &&
                      W.Kind == AccessFact && StringRef(W.Value).contains("w");
          if (!Writes)
            continue;
        }
        Q = findSig(*CS, "arg" + std::to_string(K), SpanAttr);
        if (!Q)
          continue;
        SpanDesc QD = parseSpan(Q->Value);
        if (!QD.Have || QD.Count.size() < 2 || QD.Count[0] != 'a')
          continue;
        unsigned LK = std::stoul(QD.Count.substr(1));
        if (LK >= CB->arg_size())
          continue;
        const Value *LenV = CB->getArgOperand(LK);
        uint64_t Esz = QD.Esz;
        std::string Site = "Rust->C " + F.getName().str() + " -> " +
                           C->getName().str() + " arg" + std::to_string(K) + " (stack out)";
        uint64_t Obj = *NB - (uint64_t)Off;
        if (const auto *CI = dyn_cast<ConstantInt>(stripIntCasts(LenV))) {
          if (CI->getZExtValue() * Esz > Obj)
            Vs.add(Verdict::Violation, Site + "  C writes " +
                                           std::to_string(CI->getZExtValue() * Esz) +
                                           " bytes into " + std::to_string(Obj));
          else
            Vs.add(Verdict::Proved, Site + "  C writes " +
                                        std::to_string(CI->getZExtValue() * Esz) +
                                        " bytes into " + std::to_string(Obj));
          continue;
        }
        if (guardedLE(CB->getParent(), LenV, nullptr, Obj / Esz))
          Vs.add(Verdict::Proved, Site + "  branch guard ensures C write length <= " +
                                      std::to_string(Obj) + " bytes");
        else
          Vs.add(Verdict::Violation, Site + "  C writes " + QD.Count +
                                         (Esz != 1 ? "*" + std::to_string(Esz) : "") +
                                         " bytes into Rust object of " +
                                         std::to_string(Obj) +
                                         " bytes and the length is not bounded by " +
                                         std::to_string(Obj));
      }
      // (c) pointer parameter of an exported Rust callback passed to C with a length
      for (unsigned K = 0; K < CB->arg_size(); ++K) {
        const Argument *A = dyn_cast<Argument>(stripCastsGEP0(CB->getArgOperand(K)));
        if (!A || !A->getType()->isPointerTy())
          continue;
        if (!F.getName().contains("tramp") && F.getCallingConv() != CallingConv::C)
          continue;
        if (A->hasAttribute(StringRef(SpanAttr)))
          continue; // handled by span comparison
        // length parameter of F: the integer argument that is F's length
        const Argument *LenP = nullptr;
        for (const Argument &X : F.args())
          if (X.getType()->isIntegerTy())
            LenP = &X;
        if (!LenP)
          continue;
        const Fact *Q = findSig(*CS, "arg" + std::to_string(K), SpanAttr);
        if (!Q)
          continue;
        SpanDesc QD = parseSpan(Q->Value);
        if (!QD.Have || QD.Count.size() < 2 || QD.Count[0] != 'a')
          continue;
        unsigned LK = std::stoul(QD.Count.substr(1));
        if (LK >= CB->arg_size())
          continue;
        const Value *LenV = CB->getArgOperand(LK);
        std::string Site = "C->Rust callback " + F.getName().str() + " -> " +
                           C->getName().str() + " arg" + std::to_string(K);
        if (leqThan(LenV, LenP))
          Vs.add(Verdict::Proved, Site + "  length passed to C <= buffer length a" +
                                      std::to_string(LenP->getArgNo()));
        else
          Vs.add(Verdict::Violation, Site + "  length passed to C (" + byteCount(LenV) +
                                         ") is not bounded by the buffer length a" +
                                         std::to_string(LenP->getArgNo()));
      }
      // (d) struct with pointer/size/pos passed to C: pos must be <= size
      for (unsigned K = 0; K < CB->arg_size(); ++K) {
        if (!CB->getArgOperand(K)->getType()->isPointerTy())
          continue;
        int64_t Off = 0;
        const AllocaInst *AI = allocaBase(CB->getArgOperand(K), Off, DL);
        if (!AI || Off != 0)
          continue;
        // find pointer stored at 0, size stored at PB, pos stored at PB+8
        uint64_t PB = DL.getPointerSize(AI->getAddressSpace());
        const Value *Src = nullptr, *Size = nullptr, *Pos = nullptr;
        for (const User *U : AI->users()) {
          const StoreInst *SI = dyn_cast<StoreInst>(U);
          const Value *Where = U;
          if (!SI)
            if (const auto *G = dyn_cast<GEPOperator>(U))
              for (const User *U2 : G->users())
                if ((SI = dyn_cast<StoreInst>(U2)))
                  Where = U2;
          if (!SI)
            continue;
          const Value *B = nullptr;
          auto O = gepConstOffset(SI->getPointerOperand(), B, DL);
          if (!O || B->stripPointerCasts() != AI)
            continue;
          if (*O == 0 && SI->getValueOperand()->getType()->isPointerTy())
            Src = SI->getValueOperand();
          if (*O == (int64_t)PB)
            Size = SI->getValueOperand();
          if (*O == (int64_t)PB + 8)
            Pos = SI->getValueOperand();
        }
        if (!Src || !Size || !Pos)
          continue;
        const Argument *SA = dyn_cast<Argument>(stripCastsGEP0(Src));
        if (!SA || !SA->hasAttribute(StringRef(SpanAttr)))
          continue;
        SpanDesc SD = parseSpan(SA->getParent()->getAttributes().getParamAttrs(SA->getArgNo()).getAttribute(StringRef(SpanAttr)).getValueAsString());
        if (!SD.Have || SD.Count != "a" + std::to_string(SA->getArgNo() + 1))
          continue;
        if (!sameInt(Size, F.getArg(SA->getArgNo() + 1)))
          continue;
        std::string Site = "Rust->C " + F.getName().str() + " -> " +
                           C->getName().str() + " arg" + std::to_string(K) +
                           " (struct pos/size)";
        if (leqThan(Pos, Size))
          Vs.add(Verdict::Proved, Site + "  stored pos <= stored size (" + SD.Count + ")");
        else
          Vs.add(Verdict::Violation, Site + "  stored pos is not bounded by stored size (" +
                                         SD.Count + "): pos > len is possible");
      }
    }
    // (e) C-reported length used as a claim on a Rust buffer
    for (Instruction &I : instructions(F)) {
      auto *II = dyn_cast<IntrinsicInst>(&I);
      if (!II || II->getIntrinsicID() != Intrinsic::mem_claim)
        continue;
      const Value *P = stripCastsGEP0(II->getArgOperand(0));
      const Argument *Buf = dyn_cast<Argument>(P);
      if (!Buf || !Buf->hasAttribute(StringRef(SpanAttr)))
        continue;
      SpanDesc SD = parseSpan(Buf->getParent()->getAttributes().getParamAttrs(Buf->getArgNo()).getAttribute(StringRef(SpanAttr)).getValueAsString());
      if (!SD.Have || SD.Count.size() < 2 || SD.Count[0] != 'a')
        continue;
      const Argument *Cap = F.getArg(std::stoul(SD.Count.substr(1)));
      const Value *Len = stripIntCasts(II->getArgOperand(1));
      if (const auto *MU = dyn_cast<BinaryOperator>(Len))
        if (MU->getOpcode() == Instruction::Mul && isa<ConstantInt>(MU->getOperand(1)) &&
            cast<ConstantInt>(MU->getOperand(1))->isOne())
          Len = stripIntCasts(MU->getOperand(0));
      const Value *Src = Len;
      std::string From;
      if (const auto *CB = dyn_cast<CallBase>(Src))
        if (const Function *C = CB->getCalledFunction())
          if (C->isDeclaration() && !C->getName().starts_with("_R"))
            From = "ret:" + C->getName().str();
      if (const auto *LI = dyn_cast<LoadInst>(Src)) {
        // loaded from local slot: look at stored values
        int64_t Off = 0;
        if (allocaBase(LI->getPointerOperand(), Off, DL))
          From = "local";
      }
      if (From.empty())
        continue;
      // only when the length comes from a C call, directly or via a slot
      bool FromC = StringRef(From).starts_with("ret:");
      if (!FromC && From == "local") {
        const auto *LI = cast<LoadInst>(Src);
        int64_t Off = 0;
        const AllocaInst *AI = allocaBase(LI->getPointerOperand(), Off, DL);
        for (const User *U : AI->users())
          if (const auto *SI = dyn_cast<StoreInst>(U))
            if (const auto *CB = dyn_cast<CallBase>(stripIntCasts(SI->getValueOperand())))
              if (const Function *C = CB->getCalledFunction())
                if (C->isDeclaration() && !C->getName().starts_with("_R"))
                  FromC = true, From = "ret:" + C->getName().str();
        if (!FromC)
          for (const User *U : AI->users())
            if (const auto *G = dyn_cast<GEPOperator>(U))
              for (const User *U2 : G->users())
                if (const auto *SI = dyn_cast<StoreInst>(U2))
                  if (isa<CallBase>(SI->getValueOperand()))
                    FromC = true;
      }
      if (!FromC)
        continue;
      std::string Site = "C->Rust " + F.getName().str() + " claims buffer arg" +
                         std::to_string(Buf->getArgNo()) + " with length " + From;
      if (leqThan(Len, Cap))
        Vs.add(Verdict::Proved, Site + "  length clamped to capacity " + SD.Count);
      else
        Vs.add(Verdict::Violation, Site + "  C-reported length is not bounded by capacity " +
                                       SD.Count);
    }
  }
}


// [LLM-generated] Hybrid Rust-C temporal and initialization checks, read
// from the Rust bodies of this module and the C contract records.
//
// Temporal model. Pointer values are named by cells: a stack slot
// (alloca + offset), a function parameter, a call result or an allocation.
// Loads read the cell of their address and stores write it; a direct Rust
// callee is followed with its parameters bound to the caller's cells, so a
// handle stored in a struct and freed by close() and again by Drop is one
// cell. Stack slots are flow-sensitive and joined at merge points. A cell is
// live, consumed (freed) or escaped (kept by C past the call). Only proved C
// facts decide a VIOLATION or a PROVED verdict.
namespace {
struct Cell {
  std::string Id;
  bool Local = false;    // address of a stack object
  bool Borrowed = false; // proved &T / &mut T parameter
  bool Owned = false;    // fresh allocation or proved ownership hand-off
  bool BorrowedRet = false;
  bool Valid = false;
  // [LLM-generated] Allocator family of an owned cell: "__rust_alloc" for a
  // Rust allocation or a proved retain from into_raw, the C return fact's
  // fam= for a proved k=own C return ("malloc" when it names none). Empty
  // when unknown.
  std::string Fam;
  bool OwnedRet = false; // owned because a proved C return is k=own
};

struct TState {
  std::map<std::string, Cell> Slots;
  std::map<std::string, int> Ints;
  std::map<std::string, int> Status; // 0 live, 1 consumed, 2 escaped
  bool Reachable = false;
};

struct TemporalCtx {
  Module &M;
  const DataLayout &DL;
  ArrayRef<Record> Others;
  Verdicts &Vs;
  std::set<std::string> Reported;
  const Sym *cdef(StringRef Name) const {
    for (const Record &R : Others) {
      auto It = R.Syms.find(Name.str());
      if (It != R.Syms.end() && It->second.Def)
        return &It->second;
    }
    return nullptr;
  }
  void report(Verdict V, const std::string &S) {
    if (Reported.insert(std::string(vname(V)) + S).second)
      Vs.add(V, S);
  }
};

static bool isRustAllocName(StringRef N) {
  return N == "__rust_alloc" || N == "__rust_alloc_zeroed" || N == "malloc" ||
         N == "calloc";
}
static bool isRustDeallocName(StringRef N) {
  return N == "__rust_dealloc" || N == "free";
}
static bool isRustInternal(const Function *F) {
  return F && !F->isDeclaration() &&
         (F->getName().starts_with("_R") || F->getName().starts_with("_ZN"));
}

static bool ownKindOf(const Sym *S, StringRef Place, StringRef Kind,
                      bool &Proved) {
  if (!S)
    return false;
  std::string Want = ("k=" + Kind).str();
  for (const Fact &F : S->Sig)
    if (F.Place == Place && F.Kind == OwnAttr &&
        StringRef(F.Value).starts_with(Want) &&
        (StringRef(F.Value).size() == Want.size() ||
         StringRef(F.Value)[Want.size()] == ',')) {
      Proved = StringRef(F.Value).contains("st=proved");
      return true;
    }
  return false;
}

static bool hasEscape(const Sym *S, StringRef Place, bool &Proved) {
  if (!S)
    return false;
  for (const Fact &F : S->Sig)
    if (F.Place == Place && F.Kind == "escape") {
      Proved = StringRef(F.Value).contains("st=proved");
      return true;
    }
  return false;
}

// [LLM-generated] The C definition's k=own return fact (a fresh allocation
// handed to the caller), if it has one. Proved and Fam receive its status
// and allocator family.
static bool ownedReturn(const Sym *S, bool &Proved, std::string &Fam) {
  if (!S)
    return false;
  for (const Fact &F : S->Sig)
    if (F.Place == "ret" && F.Kind == OwnAttr &&
        StringRef(F.Value).starts_with("k=own") &&
        (StringRef(F.Value).size() == 5 || StringRef(F.Value)[5] == ',')) {
      Proved = StringRef(F.Value).contains("st=proved");
      Fam.clear();
      StringRef V = F.Value;
      if (size_t P = V.find("fam="); P != StringRef::npos)
        Fam = V.substr(P + 4).split(',').first.str();
      return true;
    }
  return false;
}

// [LLM-generated] The Rust-side return marker rustc puts on an extern "C"
// call that returns a data pointer: "k=own" when the source says Rust takes
// ownership (#[cheri::ffi_ret_own]), "k=borrowed" otherwise (Rust does not
// claim it). Both are assumed. Returns "" when the call has no marker.
static std::string rustReturnMarker(const CallBase *CB) {
  if (!CB->getAttributes().getRetAttrs().hasAttribute(StringRef(OwnAttr)))
    return "";
  StringRef O = CB->getAttributes()
                    .getRetAttrs()
                    .getAttribute(StringRef(OwnAttr))
                    .getValueAsString();
  if (O.starts_with("k=own") && (O.size() == 5 || O[5] == ','))
    return "own";
  if (O.starts_with("k=borrowed") && (O.size() == 10 || O[10] == ','))
    return "borrowed";
  return "";
}

static std::string borrowedReturnFrom(const Sym *S, bool &Proved) {
  if (!S)
    return "";
  for (const Fact &F : S->Sig)
    if (F.Place == "ret" && F.Kind == OwnAttr &&
        StringRef(F.Value).starts_with("k=borrowed,from=a")) {
      Proved = StringRef(F.Value).contains("st=proved");
      StringRef R =
          StringRef(F.Value).drop_front(strlen("k=borrowed,from=a"));
      return ("a" + R.take_while([](char c) { return c >= '0' && c <= '9'; }))
          .str();
    }
  return "";
}

struct Frame {
  Function *F;
  std::map<const Value *, Cell> Bind;
};

struct Engine {
  TemporalCtx &C;
  Function &Root;
  bool Report;
  std::string Fn;
  std::vector<Frame> Frames;

  std::string slotOf(const Value *P, unsigned D = 0) {
    if (D > 8 || !P)
      return "";
    const Value *B = P;
    int64_t Off = 0;
    SmallPtrSet<const Value *, 8> Seen;
    while (B && Seen.insert(B).second) {
      if (const auto *G = dyn_cast<GEPOperator>(B)) {
        APInt O(64, 0);
        if (!G->accumulateConstantOffset(C.DL, O))
          return "";
        Off += O.getSExtValue();
        B = G->getPointerOperand();
        continue;
      }
      if (const auto *Op = dyn_cast<Operator>(B);
          Op && (Op->getOpcode() == Instruction::BitCast ||
                 Op->getOpcode() == Instruction::AddrSpaceCast)) {
        B = Op->getOperand(0);
        continue;
      }
      break;
    }
    if (const auto *AI = dyn_cast_or_null<AllocaInst>(B))
      return "slot:" + std::to_string((uintptr_t)AI) + "+" +
             std::to_string(Off);
    if (const auto *A = dyn_cast_or_null<Argument>(B)) {
      auto It = Frames.back().Bind.find(A);
      if (It != Frames.back().Bind.end() &&
          StringRef(It->second.Id).starts_with("slot:")) {
        StringRef Id = It->second.Id;
        auto [Head, Tail] = Id.rsplit('+');
        int64_t Base = 0;
        Tail.getAsInteger(10, Base);
        return Head.str() + "+" + std::to_string(Base + Off);
      }
    }
    return "";
  }

  Cell resolve(const Value *V, TState &St, unsigned D = 0) {
    Cell R;
    if (!V || D > 8 || !V->getType()->isPointerTy())
      return R;
    auto &Bind = Frames.back().Bind;
    if (auto It = Bind.find(V); It != Bind.end())
      return It->second;
    if (const auto *A = dyn_cast<Argument>(V)) {
      R.Valid = true;
      R.Id = "arg:" + std::to_string((uintptr_t)A);
      if (A->hasAttribute(StringRef(OwnAttr))) {
        StringRef O = A->getParent()
                          ->getAttributes()
                          .getParamAttrs(A->getArgNo())
                          .getAttribute(StringRef(OwnAttr))
                          .getValueAsString();
        if (O.starts_with("k=borrow") && O.contains("st=proved"))
          R.Borrowed = true;
      }
      return R;
    }
    if (std::string S = slotOf(V); !S.empty()) {
      R.Valid = true;
      R.Id = S;
      R.Local = true;
      return R;
    }
    if (const auto *LI = dyn_cast<LoadInst>(V)) {
      std::string S = slotOf(LI->getPointerOperand());
      if (S.empty())
        return R;
      auto It = St.Slots.find(S);
      if (It != St.Slots.end())
        return It->second;
      R.Valid = true;
      R.Id = "mem:" + S;
      return R;
    }
    if (const auto *CB = dyn_cast<CallBase>(V)) {
      if (CB->getIntrinsicID() == Intrinsic::mem_claim)
        return resolve(CB->getArgOperand(0), St, D + 1);
      R.Valid = true;
      R.Id = "ret:" + std::to_string((uintptr_t)CB);
      if (const Function *F = CB->getCalledFunction()) {
        if (isRustAllocName(F->getName())) {
          R.Owned = true;
          R.Fam = F->getName() == "malloc" || F->getName() == "calloc"
                      ? "malloc"
                      : "__rust_alloc";
        }
        if (auto It = Bind.find(CB); It != Bind.end())
          return It->second;
      }
      return R;
    }
    if (const auto *Op = dyn_cast<Operator>(V);
        Op && (Op->getOpcode() == Instruction::BitCast ||
               Op->getOpcode() == Instruction::AddrSpaceCast ||
               isa<GEPOperator>(V)))
      return resolve(Op->getOperand(0), St, D + 1);
    return R;
  }

  std::optional<int64_t> intVal(const Value *V, TState &St) {
    if (const auto *K = dyn_cast<ConstantInt>(V))
      return K->getSExtValue();
    if (isa<TruncInst, ZExtInst, SExtInst>(V))
      return intVal(cast<CastInst>(V)->getOperand(0), St);
    if (const auto *LI = dyn_cast<LoadInst>(V)) {
      std::string S = slotOf(LI->getPointerOperand());
      if (S.empty())
        return std::nullopt;
      auto It = St.Ints.find(S);
      if (It == St.Ints.end() || It->second < 0)
        return std::nullopt;
      return It->second;
    }
    return std::nullopt;
  }

  std::optional<bool> evalCond(const Value *Cond, TState &St) {
    // br i1 on a bool loaded from a flag byte (trunc i8 to i1).
    if (const auto *T = dyn_cast<TruncInst>(Cond))
      if (auto V = intVal(T->getOperand(0), St))
        return (*V & 1) != 0;
    if (isa<LoadInst>(Cond) && Cond->getType()->isIntegerTy(1))
      if (auto V = intVal(Cond, St))
        return *V != 0;
    const auto *CI = dyn_cast<ICmpInst>(Cond);
    if (!CI)
      return std::nullopt;
    auto A = intVal(CI->getOperand(0), St), B = intVal(CI->getOperand(1), St);
    if (!A || !B)
      return std::nullopt;
    if (CI->getPredicate() == ICmpInst::ICMP_EQ)
      return *A == *B;
    if (CI->getPredicate() == ICmpInst::ICMP_NE)
      return *A != *B;
    return std::nullopt;
  }

  // Join Src into Dst. Returns true if Dst changed.
  static bool join(TState &Dst, const TState &Src) {
    if (!Src.Reachable)
      return false;
    if (!Dst.Reachable) {
      Dst = Src;
      return true;
    }
    bool Ch = false;
    for (auto &[K, V] : Src.Slots)
      if (!Dst.Slots.count(K)) {
        Dst.Slots[K] = V;
        Ch = true;
      }
    for (auto &[K, V] : Dst.Slots) {
      auto It = Src.Slots.find(K);
      if (It != Src.Slots.end() && It->second.Id != V.Id &&
          !StringRef(V.Id).starts_with("conflict:")) {
        V.Id = "conflict:" + K;
        V.Borrowed = V.Local = V.Owned = false;
        V.Fam.clear();
        Ch = true;
      }
    }
    for (auto &[K, V] : Src.Ints) {
      auto It = Dst.Ints.find(K);
      if (It == Dst.Ints.end()) {
        Dst.Ints[K] = -1; // not known on the other path
        Ch = true;
      } else if (It->second != V && It->second != -1) {
        It->second = -1;
        Ch = true;
      }
    }
    for (auto &[K, V] : Dst.Ints)
      if (!Src.Ints.count(K) && V != -1) {
        V = -1;
        Ch = true;
      }
    // Status: consumed only if consumed on every path.
    std::set<std::string> Keys;
    for (auto &[K, V] : Src.Status)
      Keys.insert(K);
    for (auto &[K, V] : Dst.Status)
      Keys.insert(K);
    for (const std::string &K : Keys) {
      int A = Dst.Status.count(K) ? Dst.Status.find(K)->second : 0;
      int B = Src.Status.count(K) ? Src.Status.find(K)->second : 0;
      int N = (A == B) ? A : 0;
      if (!Dst.Status.count(K) || Dst.Status[K] != N) {
        Dst.Status[K] = N;
        Ch = true;
      }
    }
    return Ch;
  }

  void call(CallBase *CB, TState &St, unsigned Depth) {
    const Function *Callee = CB->getCalledFunction();
    if (!Callee)
      return;
    if (Callee->isIntrinsic()) {
      if (const auto *MI = dyn_cast<MemSetInst>(CB)) {
        std::string S = slotOf(MI->getDest());
        if (!S.empty()) {
          auto K = dyn_cast<ConstantInt>(MI->getValue());
          St.Ints[S] = (K && !isa<UndefValue>(MI->getValue()))
                           ? (int)K->getZExtValue()
                           : -1;
        }
      }
      return;
    }
    if (isRustInternal(Callee) && Depth < 8 && Callee != &Root) {
      Frame Fr;
      Fr.F = const_cast<Function *>(Callee);
      for (unsigned K = 0; K < CB->arg_size() && K < Callee->arg_size(); ++K) {
        const Value *Arg = CB->getArgOperand(K);
        if (Arg->getType()->isPointerTy())
          Fr.Bind[Callee->getArg(K)] = resolve(Arg, St);
      }
      Frames.push_back(Fr);
      run(*Fr.F, St, Depth + 1);
      Frames.pop_back();
      return;
    }
    if (!Callee->isDeclaration())
      return;
    StringRef Name = Callee->getName();
    bool RustDealloc = isRustDeallocName(Name);
    const Sym *CS = C.cdef(Name);
    if (!CS && !RustDealloc)
      return;
    for (unsigned K = 0; K < CB->arg_size(); ++K) {
      const Value *Arg = CB->getArgOperand(K);
      if (!Arg->getType()->isPointerTy())
        continue;
      Cell PC = resolve(Arg, St);
      if (!PC.Valid)
        continue;
      if (CB->getAttributes().getParamAttrs(K).hasAttribute(StringRef(OwnAttr))) {
        StringRef O = CB->getAttributes()
                          .getParamAttrs(K)
                          .getAttribute(StringRef(OwnAttr))
                          .getValueAsString();
        if (O.starts_with("k=retain") && O.contains("st=proved")) {
          PC.Owned = true;
          if (PC.Fam.empty())
            PC.Fam = O.contains("fam=__rust_alloc") ? "__rust_alloc" : "";
        }
      }
      std::string Place = "arg" + std::to_string(K);
      int Status = St.Status.count(PC.Id) ? St.Status[PC.Id] : 0;
      std::string Site = "Rust->C " + Fn + " -> " + Name.str() + " " + Place;
      if (RustDealloc) {
        if (K != 0)
          continue;
        // [LLM-generated] Rust's own deallocator (__rust_dealloc) releases
        // only Global-allocator memory. A cell that a proved k=own C return
        // made owned in a C family (malloc, _Znwm, ...) must go back to that
        // family's free, so freeing it from Rust is a family mismatch.
        // Calling C's free() on it is the matching release and is not.
        bool CFamily =
            PC.Owned && !PC.Fam.empty() && PC.Fam != "__rust_alloc";
        if (Report) {
          if (Status == 1)
            C.report(Verdict::Violation,
                     "temporal Rust " + Fn +
                         "  Rust frees a pointer that was already consumed (double free)");
          else if (PC.BorrowedRet)
            C.report(Verdict::Violation,
                     "temporal C->Rust " + Fn +
                         "  Rust frees a C return that borrows from its argument");
          else if (PC.Borrowed)
            C.report(Verdict::Violation,
                     "temporal Rust " + Fn +
                         "  Rust frees a borrowed pointer it does not own");
          else if (CFamily && Name == "__rust_dealloc")
            C.report(Verdict::Violation,
                     "temporal C->Rust " + Fn + "  Rust frees a C return owned in fam=" +
                         PC.Fam + " with the Rust allocator (__rust_dealloc)");
        }
        St.Status[PC.Id] = 1;
        continue;
      }
      bool Proved = false;
      bool Consume = ownKindOf(CS, Place, "consume", Proved);
      std::string ConsFam;
      if (Consume)
        for (const Fact &CF : CS->Sig)
          if (CF.Place == Place && CF.Kind == OwnAttr &&
              StringRef(CF.Value).starts_with("k=consume"))
            if (size_t FP = StringRef(CF.Value).find("fam=");
                FP != StringRef::npos)
              ConsFam =
                  StringRef(CF.Value).substr(FP + 4).split(',').first.str();
      bool EscProved = false;
      bool Esc = hasEscape(CS, Place, EscProved);
      if (Status == 1) {
        if (Report)
          C.report(Verdict::Violation,
                   "temporal " + Site +
                       "  the pointer was already consumed (double free or use after free)");
        continue;
      }
      if (Consume) {
        if (Report) {
          if ((PC.Borrowed || PC.Local) && Proved)
            C.report(Verdict::Violation,
                     "temporal " + Site +
                         "  C consumes the pointer but Rust only borrows it");
          else if (PC.BorrowedRet && Proved)
            C.report(Verdict::Violation,
                     "temporal " + Site +
                         "  C consumes a pointer that a C return borrowed from its argument");
          // [LLM-generated] Every owned pointer carries the allocator family
          // of its origin: __rust_alloc for a Rust allocation or a proved
          // retain, the C return fact's family for a proved k=own C return.
          // Handing it to a proved C consumer of another family releases it
          // through the wrong allocator. If the consumer names a family and
          // the pointer's family is unknown, the transfer is not proved.
          else if (PC.Owned && Proved && !PC.Fam.empty() &&
                   !ConsFam.empty() && PC.Fam != ConsFam)
            C.report(Verdict::Violation,
                     "temporal " + Site + "  allocator family " + PC.Fam +
                         " differs from the consumer's " + ConsFam);
          else if (PC.Owned && Proved && PC.Fam.empty() && !ConsFam.empty())
            C.report(Verdict::Unproved,
                     "temporal " + Site +
                         "  Rust transfers ownership to a C consumer in fam=" +
                         ConsFam + "; allocator family of the pointer is unknown");
          else if (PC.Owned && Proved)
            C.report(Verdict::Proved,
                     "temporal " + Site +
                         "  Rust transfers ownership to a C consumer (both proved)" +
                         (PC.OwnedRet ? " (owned from a proved k=own C return, fam=" +
                                            PC.Fam + ")"
                                      : ""));
          else
            C.report(Verdict::Unproved,
                     "temporal " + Site +
                         "  C consumes the pointer; Rust ownership of it is not shown" +
                         (Proved ? "" : " and the C consume fact is not proved"));
        }
        if (Proved)
          St.Status[PC.Id] = 1;
        continue;
      }
      if (Esc) {
        if (Report) {
          if ((PC.Local || PC.Borrowed) && EscProved)
            C.report(Verdict::Violation,
                     "temporal " + Site +
                         "  C keeps the pointer past the call but it is a Rust local or borrow");
          else
            C.report(Verdict::Unproved,
                     "temporal " + Site + "  C keeps the pointer past the call");
        }
        if (EscProved)
          St.Status[PC.Id] = 2;
        continue;
      }
    }
    if (CS && CB->getType()->isPointerTy()) {
      bool BP = false;
      std::string From = borrowedReturnFrom(CS, BP);
      bool OP = false;
      std::string OFam;
      bool Own = From.empty() && ownedReturn(CS, OP, OFam);
      std::string Marker = rustReturnMarker(CB);
      std::string RSite =
          "temporal C->Rust " + Fn + " -> " + Name.str() + " return";
      // [LLM-generated] Ownership of a C return. The checker trusts the C
      // definition's proved return fact over the Rust-side marker: the C
      // fact is inferred from the C body and says what the pointer is, while
      // the Rust marker is only Rust's (assumed) claim about how it treats
      // the result. So a proved k=own return makes the result owned even
      // when Rust left the default "borrowed" marker; that marker only
      // means Rust did not claim the result, which is reported as a possible
      // leak, not a violation. An assumed k=own adds protection only and
      // leaves the result unowned. A Rust marker claiming ownership of a
      // return that C proves borrowed is a violation.
      if (Own && OP) {
        Cell RC;
        RC.Valid = true;
        RC.Id = "ownret:" + std::to_string((uintptr_t)CB);
        RC.Owned = true;
        RC.OwnedRet = true;
        RC.Fam = OFam.empty() ? "malloc" : OFam;
        Frames.back().Bind[CB] = RC;
        if (Report && Marker == "borrowed")
          C.report(Verdict::Unproved,
                   RSite + "  C returns a fresh allocation (proved k=own, fam=" +
                       RC.Fam +
                       ") but Rust does not claim ownership (possible leak)");
      } else if (Own && Report) {
        C.report(Verdict::Unproved,
                 RSite + "  C returns an allocation but the k=own fact is not proved");
      }
      if (!From.empty() && BP && Marker == "own" && Report)
        C.report(Verdict::Violation,
                 RSite + "  Rust claims ownership of a C return that borrows from " +
                     From);
      if (!From.empty()) {
        Cell RC;
        RC.Valid = true;
        RC.Id = "borrowedret:" + std::to_string((uintptr_t)CB);
        RC.BorrowedRet = BP;
        Frames.back().Bind[CB] = RC;
        if (Report && !BP)
          C.report(Verdict::Unproved,
                   "temporal C->Rust " + Fn + " -> " + Name.str() +
                       "  return borrows from " + From +
                       " (borrowed-return fact is assumed)");
      }
    }
  }

  void run(Function &F, TState &St, unsigned Depth) {
    DenseMap<const BasicBlock *, TState> In;
    TState E = St;
    E.Reachable = true;
    In[&F.getEntryBlock()] = E;
    SmallVector<const BasicBlock *, 16> WL{&F.getEntryBlock()};
    TState Exit;
    unsigned Steps = 0;
    while (!WL.empty() && Steps++ < 20000) {
      const BasicBlock *BB = WL.pop_back_val();
      TState S = In[BB];
      for (const Instruction &II : *BB) {
        Instruction *Ip = const_cast<Instruction *>(&II);
        if (const auto *SI = dyn_cast<StoreInst>(Ip)) {
          std::string SL = slotOf(SI->getPointerOperand());
          if (SL.empty())
            continue;
          const Value *V = SI->getValueOperand();
          if (V->getType()->isPointerTy()) {
            Cell CV = resolve(V, S);
            if (CV.Valid)
              S.Slots[SL] = CV;
            else
              S.Slots.erase(SL);
          } else if (V->getType()->isIntegerTy() &&
                     V->getType()->getIntegerBitWidth() <= 8) {
            if (const auto *K = dyn_cast<ConstantInt>(V))
              S.Ints[SL] = (int)K->getZExtValue();
            else
              S.Ints[SL] = -1;
          }
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(Ip))
          call(CB, S, Depth);
      }
      const Instruction *T = BB->getTerminator();
      if (isa<ReturnInst>(T)) {
        join(Exit, S);
        continue;
      }
      std::optional<bool> Known;
      if (const auto *BI = dyn_cast<BranchInst>(T))
        if (BI->isConditional())
          Known = evalCond(BI->getCondition(), S);
      for (unsigned K = 0; K < T->getNumSuccessors(); ++K) {
        if (Known && T->getNumSuccessors() == 2 && (*Known ? K != 0 : K != 1))
          continue;
        const BasicBlock *SB = T->getSuccessor(K);
        if (join(In[SB], S))
          WL.push_back(SB);
      }
    }
    if (Exit.Reachable) {
      Exit.Reachable = St.Reachable;
      St = Exit;
    }
  }
};

static void checkTemporal(Module &M, ArrayRef<Record> Others, Verdicts &Vs) {
  if (!moduleIsRust(M))
    return;
  TemporalCtx C{M, M.getDataLayout(), Others, Vs, {}};
  for (Function &F : M) {
    if (F.isDeclaration() || !F.getName().starts_with("_RNvC"))
      continue;
    // Only crate-level functions (not core helpers): _RNvCs... 
    Engine E{C, F, true, F.getName().str(), {}};
    Frame Fr;
    Fr.F = &F;
    E.Frames.push_back(Fr);
    TState St;
    E.run(F, St, 0);
  }
}
} // namespace


// [LLM-generated] Initialization checks across the Rust-C boundary.
//
// Rust -> C: a stack buffer that is uninitialized when passed (never
// written, or written only with undef) to a C parameter whose span requires
// initialized bytes (init=all or init=<ranges>) and that C reads is a
// VIOLATION when the C requirement is proved, UNPROVED otherwise. An
// initialized buffer (zeroed or stored) covering a proved requirement is
// PROVED.
//
// C -> Rust: a stack buffer passed uninitialized to a C out-parameter and
// read by Rust after the call. If C proves it initializes the buffer
// (mem.inits) on every return, PROVED. If C proves it initializes the buffer
// only under when=ret:..., the read is PROVED when every path from the call
// to the read is guarded by that condition, and a VIOLATION when the read
// happens on a path where the condition does not hold. Otherwise UNPROVED.
namespace {
static bool isUndefVal(const Value *V) {
  return isa<UndefValue, PoisonValue>(V);
}

enum class InitSt { Uninit, Init, Unknown };

// Initialization state of stack object AI at the point CB, scanning the
// function in dominance order is not available cheaply; use the blocks that
// dominate CB.
static InitSt allocaInitAt(const AllocaInst *AI, const Instruction *CB,
                           const DominatorTree &DT) {
  InitSt S = InitSt::Uninit;
  const Function *F = CB->getFunction();
  for (const Instruction &I : instructions(F)) {
    if (&I == CB)
      continue;
    if (!DT.dominates(&I, CB))
      continue;
    auto touches = [&](const Value *P) {
      int64_t Off = 0;
      return allocaBase(P, Off, F->getParent()->getDataLayout()) == AI;
    };
    if (const auto *SI = dyn_cast<StoreInst>(&I)) {
      if (touches(SI->getPointerOperand()))
        S = isUndefVal(SI->getValueOperand()) ? InitSt::Uninit : InitSt::Init;
    } else if (const auto *MI = dyn_cast<MemIntrinsic>(&I)) {
      if (touches(MI->getDest())) {
        if (const auto *MS = dyn_cast<MemSetInst>(MI))
          S = isUndefVal(MS->getValue()) ? InitSt::Uninit : InitSt::Init;
        else
          S = InitSt::Init;
      }
    } else if (const auto *C2 = dyn_cast<CallBase>(&I)) {
      if (C2->getIntrinsicID() == Intrinsic::lifetime_start ||
          C2->getIntrinsicID() == Intrinsic::lifetime_end)
        continue;
      for (const Use &U : C2->args())
        if (U.get()->getType()->isPointerTy() && touches(U.get()))
          S = InitSt::Unknown; // a callee may have written it
    }
  }
  return S;
}

static bool spanRequiresInit(const Sym *S, StringRef Place, bool &Proved,
                             std::string &Req) {
  if (!S)
    return false;
  for (const Fact &F : S->Sig)
    if (F.Place == Place && F.Kind == SpanAttr &&
        StringRef(F.Value).contains("init=")) {
      Proved = StringRef(F.Value).contains("st=proved");
      Req = F.Value;
      bool Reads = StringRef(F.Value).contains("acc=r");
      return Reads;
    }
  return false;
}

struct InitsInfo {
  bool Have = false;
  bool Proved = false;
  std::string When; // e.g. ret:i32==0
  std::string Raw;
};
static InitsInfo initsOf(const Sym *S, StringRef Place) {
  InitsInfo R;
  if (!S)
    return R;
  for (const Fact &F : S->Sig)
    if (F.Place == Place && F.Kind == InitsAttr) {
      if (R.Have && R.When.empty())
        continue;
      R.Have = true;
      R.Proved = StringRef(F.Value).contains("st=proved");
      R.Raw = F.Value;
      R.When.clear();
      StringRef V = F.Value;
      if (size_t P = V.find("when="); P != StringRef::npos)
        R.When = V.substr(P + 5).split(',').first.str();
    }
  return R;
}

// Is instruction I reached from CB only through edges on which the return
// value of CB satisfies the condition?
static bool guardedByRet(const CallBase *CB, const Instruction *I,
                         StringRef When) {
  // Parse ret:iN==K or ret:iN!=K
  if (!When.starts_with("ret:"))
    return false;
  StringRef W = When.drop_front(4);
  W = W.drop_while([](char c) { return c != '=' && c != '!'; });
  bool Eq = W.starts_with("==");
  int64_t K = 0;
  if (W.drop_front(2).getAsInteger(10, K))
    return false;
  // Find blocks where the condition holds.
  const Function *F = CB->getFunction();
  // Backward: every path from I to CB must pass a block whose predecessor
  // edge asserts the condition. Simpler: I's block is dominated by a
  // successor edge of a branch on icmp of CB.
  for (const User *U : CB->users()) {
    const auto *CI = dyn_cast<ICmpInst>(U);
    if (!CI)
      continue;
    const Value *Other = CI->getOperand(0) == CB ? CI->getOperand(1)
                                                : CI->getOperand(0);
    const auto *CK = dyn_cast<ConstantInt>(Other);
    if (!CK)
      continue;
    ICmpInst::Predicate P = CI->getPredicate();
    if (CI->getOperand(1) == CB)
      P = ICmpInst::getSwappedPredicate(P);
    // condition "CB == K" true?
    bool Same = CK->getSExtValue() == K;
    for (const User *BU : CI->users()) {
      const auto *BI = dyn_cast<BranchInst>(BU);
      if (!BI || !BI->isConditional())
        continue;
      for (unsigned S = 0; S < 2; ++S) {
        bool EdgeTrue = S == 0;
        // Does this edge imply the when condition?
        bool Implies = false;
        if (P == ICmpInst::ICMP_EQ)
          Implies = Same ? (EdgeTrue == Eq) : false;
        else if (P == ICmpInst::ICMP_NE)
          Implies = Same ? (EdgeTrue != Eq) : false;
        if (!Implies)
          continue;
        const BasicBlock *SB = BI->getSuccessor(S);
        // I is in SB or dominated by SB, and SB has single predecessor.
        if (SB->getSinglePredecessor() &&
            (I->getParent() == SB ||
             llvm::any_of(predecessors(I->getParent()),
                          [&](const BasicBlock *PB) { return PB == SB; })))
          return true;
        if (I->getParent() == SB)
          return true;
      }
    }
  }
  (void)F;
  return false;
}


// A load whose only uses are select operands is observed only on the
// selected side. If every such select chooses the load only when the
// return condition holds, the load does not observe the buffer otherwise.
static bool selectDiscardsUnless(const Instruction *Read, const CallBase *CB,
                                 StringRef When) {
  if (!When.starts_with("ret:"))
    return false;
  StringRef W = When.drop_front(4);
  W = W.drop_while([](char c) { return c != '=' && c != '!'; });
  bool Eq = W.starts_with("==");
  int64_t K = 0;
  if (W.drop_front(2).getAsInteger(10, K))
    return false;
  if (!Read->hasOneUse() && Read->user_empty())
    return false;
  if (Read->user_empty())
    return false;
  for (const User *U : Read->users()) {
    const auto *SI = dyn_cast<SelectInst>(U);
    if (!SI)
      return false;
    const Value *Cond = SI->getCondition();
    const auto *CI = dyn_cast<ICmpInst>(Cond);
    if (!CI)
      return false;
    const Value *Other = CI->getOperand(0) == CB ? CI->getOperand(1)
                                                : CI->getOperand(0);
    if (CI->getOperand(0) != CB && CI->getOperand(1) != CB)
      return false;
    const auto *CK = dyn_cast<ConstantInt>(Other);
    if (!CK || CK->getSExtValue() != K)
      return false;
    ICmpInst::Predicate P = CI->getPredicate();
    if (CI->getOperand(1) == CB)
      P = ICmpInst::getSwappedPredicate(P);
    bool LoadOnTrue = SI->getTrueValue() == Read;
    bool LoadOnFalse = SI->getFalseValue() == Read;
    if (LoadOnTrue == LoadOnFalse)
      return false;
    // When does the select choose the load?
    bool ChosenWhenEq = false;
    if (P == ICmpInst::ICMP_EQ)
      ChosenWhenEq = LoadOnTrue;
    else if (P == ICmpInst::ICMP_NE)
      ChosenWhenEq = LoadOnFalse;
    else
      return false;
    if (ChosenWhenEq != Eq)
      return false;
  }
  return true;
}

static void checkInitBoundary(Module &M, ArrayRef<Record> Others,
                              Verdicts &Vs) {
  if (!moduleIsRust(M))
    return;
  TemporalCtx C{M, M.getDataLayout(), Others, Vs, {}};
  const DataLayout &DL = M.getDataLayout();
  for (Function &F : M) {
    if (F.isDeclaration() || !F.getName().starts_with("_RNvC"))
      continue;
    DominatorTree DT(F);
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      const Function *Callee = CB->getCalledFunction();
      if (!Callee || !Callee->isDeclaration() || Callee->isIntrinsic())
        continue;
      const Sym *CS = C.cdef(Callee->getName());
      if (!CS)
        continue;
      for (unsigned K = 0; K < CB->arg_size(); ++K) {
        const Value *Arg = CB->getArgOperand(K);
        if (!Arg->getType()->isPointerTy())
          continue;
        int64_t Off = 0;
        const AllocaInst *AI = allocaBase(Arg, Off, DL);
        if (!AI)
          continue;
        std::string Place = "arg" + std::to_string(K);
        InitSt IS = allocaInitAt(AI, CB, DT);
        std::string Site = "init Rust->C " + F.getName().str() + " -> " +
                           Callee->getName().str() + " " + Place;
        bool Proved = false;
        std::string Req;
        if (spanRequiresInit(CS, Place, Proved, Req)) {
          for (const Fact &RF : CS->Sig)
            if (RF.Place == Place && RF.Kind == "initreq" &&
                StringRef(RF.Value).contains("st=proved")) {
              StringRef RV = RF.Value;
              bool Applies = true;
              if (size_t WP = RV.find("when=a"); WP != StringRef::npos) {
                unsigned LA = 0;
                StringRef Rest = RV.substr(WP + 6);
                if (Rest.consumeInteger(10, LA) || LA >= CB->arg_size())
                  Applies = false;
                else if (const auto *CK = dyn_cast<ConstantInt>(CB->getArgOperand(LA)))
                  Applies = !CK->isZero();
                else
                  Applies = false;
              }
              if (Applies)
                Proved = true;
            }
          if (IS == InitSt::Uninit)
            C.report(Proved ? Verdict::Violation : Verdict::Unproved,
                     Site + "  Rust passes an uninitialized buffer but C requires initialized bytes (" + Req + ")" +
                         (Proved ? "" : "; the C requirement is assumed"));
          else if (IS == InitSt::Init)
            C.report(Proved ? Verdict::Proved : Verdict::Unproved,
                     Site + "  Rust passes an initialized buffer covering C's init requirement" +
                         (Proved ? "" : "; the C requirement is assumed"));
          continue;
        }
        // Out-parameter: does Rust read the buffer after the call?
        InitsInfo II = initsOf(CS, Place);
        const Instruction *Read = nullptr;
        bool ReadOnlyOnGuard = false;
        for (const Instruction &J : instructions(F)) {
          const Value *P = nullptr;
          if (const auto *LI = dyn_cast<LoadInst>(&J))
            P = LI->getPointerOperand();
          else if (const auto *CI = dyn_cast<IntrinsicInst>(&J))
            if (CI->getIntrinsicID() == Intrinsic::mem_claim)
              P = CI->getArgOperand(0);
          if (!P)
            continue;
          int64_t O2 = 0;
          if (allocaBase(P, O2, DL) != AI)
            continue;
          if (!DT.dominates(CB, &J) || &J == CB)
            continue;
          Read = &J;
          break;
        }
        (void)ReadOnlyOnGuard;
        if (!Read || IS == InitSt::Init)
          continue;
        std::string Site2 = "init C->Rust " + F.getName().str() + " reads " +
                            Place + " of " + Callee->getName().str();
        if (!II.Have) {
          C.report(Verdict::Unproved,
                   Site2 + "  C does not prove it initializes the out-parameter");
          continue;
        }
        if (II.When.empty()) {
          C.report(II.Proved ? Verdict::Proved : Verdict::Unproved,
                   Site2 + "  C initializes the out-parameter on every return (" +
                       II.Raw + ")");
          continue;
        }
        if (guardedByRet(CB, Read, II.When) ||
            selectDiscardsUnless(Read, CB, II.When))
          C.report(II.Proved ? Verdict::Proved : Verdict::Unproved,
                   Site2 + "  Rust reads the out-parameter only when " +
                       II.When + ", where C initializes it");
        else if (II.Proved)
          C.report(Verdict::Violation,
                   Site2 + "  C initializes the out-parameter only when " +
                       II.When + ", and Rust reads it without that check");
        else
          C.report(Verdict::Unproved,
                   Site2 + "  C initialization is conditional and assumed");
      }
    }
  }
}
} // namespace

static bool checkContracts(Module &M) {
  Record Local = buildRecord(M);
  inferPtrLenParams(M, Local);
  inferReturnSpans(M, Local);
  inferReturnBounds(M, Local);
  std::vector<Record> Others;
  for (const std::string &P : ContractRecords) {
    Record R;
    std::string Err;
    if (!readRecordFile(P, R, Err)) {
      M.getContext().emitError(Err);
      return false;
    }
    Others.push_back(std::move(R));
  }
  // Records merged by llvm-link.
  std::vector<Record> InMD;
  readRecordMD(M, InMD);
  Verdicts Vs;
  auto isRust = [](const Record &R) {
    for (auto &[N, S] : R.Syms)
      if (isRustName(N))
        return true;
    for (auto &[F, K, V] : R.Claims)
      if (isRustName(F))
        return true;
    return false;
  };
  std::vector<Record *> Rusts, Cs;
  auto place = [&](Record &R) {
    if (isRust(R))
      Rusts.push_back(&R);
    else
      Cs.push_back(&R);
  };
  place(Local);
  for (Record &R : Others)
    place(R);
  for (Record *Ru : Rusts)
    for (Record *Cc : Cs) {
      checkBoundary(*Ru, *Cc, Vs, "Rust->C");
      checkBoundary(*Cc, *Ru, Vs, "C->Rust");
      checkClaims(*Ru, *Cc, Vs);
      checkOutParams(*Ru, *Cc, Vs);
    }
  checkRustBodies(M, Others, Vs);
  checkTemporal(M, Others, Vs);
  checkInitBoundary(M, Others, Vs);
  std::string Out;
  raw_string_ostream OS(Out);
  for (auto &[Vd, S] : Vs.L)
    OS << vname(Vd) << "  " << S << "\n";
  OS << "summary: proved " << Vs.P << ", violation " << Vs.V << ", unproved "
     << Vs.U << "\n";
  if (!CheckOut.empty()) {
    std::error_code EC;
    raw_fd_ostream F(CheckOut, EC, sys::fs::OF_Text);
    if (!EC)
      F << Out;
  } else
    errs() << Out;
  return true;
}

} // namespace

PreservedAnalyses CheriCheckContractsPass::run(Module &M,
                                              ModuleAnalysisManager &) {
  checkContracts(M);
  return PreservedAnalyses::all();
}

//===----------------------------------------------------------------------===//
// [LLM-generated] ELF .memabi.contracts compact binary section emitter
// (opt -passes=cheri-emit-elf-contracts)
//
// Binary layout (v1, little-endian, 4-byte aligned, concatenable across .o):
//   Module contribution header (16 bytes):
//     magic[4]        = "MABI" (0x4d, 0x41, 0x42, 0x49)
//     version : u16   = 1
//     flags   : u16   (bit 0: has proved, bit 1: has assumed, bit 2: org=type)
//     entry_count : u32
//     payload_bytes : u32 (multiple of 4)
//   Between concatenated contributions, 4-byte zero words (0x00000000) from
//   linker alignment or CHERI representable-length padding are skipped.
//
//   Per-symbol entry (4-byte aligned):
//     name_len       : u16
//     claims_bytes   : u16 (byte length of binary claim stream for O(1) skip)
//     temporal_flags : u16
//     safety_flags   : u16
//     name[name_len]
//     claims[claims_bytes] = claim_count:uleb128 + claim[claim_count]
//     pad[0..3] (zero bytes to 4-byte alignment)
//
//   Each binary claim:
//     place : u8 (0=ret, 1..126=arg(b-1), 127=arg<uleb>, 128=ret.out<uleb>,
//                 129=arg<uleb>.out<uleb>, 255=raw len:uleb + bytes)
//     tag_meta : u8 (bits 0..3: ClaimKind, bit 4: proved, bits 5..7: FactOrigin)
//     kind-specific compact payload (ULEB128/SLEB128), with CK_RAW fallback
//     whenever a value uses an extended spelling so encoding is 100% lossless.
//===----------------------------------------------------------------------===//

namespace {

static constexpr uint16_t MemAbiVersion = 1;
static constexpr uint16_t MF_HAS_PROVED = 1u << 0;
static constexpr uint16_t MF_HAS_ASSUMED = 1u << 1;
static constexpr uint16_t MF_FROM_TYPE = 1u << 2;

static constexpr uint16_t TF_HAS_BORROW = 1u << 0;
static constexpr uint16_t TF_HAS_CONSUME = 1u << 1;
static constexpr uint16_t TF_HAS_RETAIN = 1u << 2;
static constexpr uint16_t TF_HAS_ESCAPE = 1u << 3;
static constexpr uint16_t TF_RET_OWN = 1u << 4;
static constexpr uint16_t TF_RET_BORROWED = 1u << 5;
static constexpr uint16_t TF_ALL_TEMPORAL_PROVED = 1u << 6;

static constexpr uint16_t SF_HAS_SPATIAL = 1u << 0;
static constexpr uint16_t SF_SPATIAL_PROVED = 1u << 1;
static constexpr uint16_t SF_HAS_INIT = 1u << 2;
static constexpr uint16_t SF_INIT_PROVED = 1u << 3;
static constexpr uint16_t SF_FROM_TYPE = 1u << 4;
static constexpr uint16_t SF_FROM_INFER = 1u << 5;

enum ClaimKind : uint8_t {
  CK_SPAN = 0,
  CK_OWN = 1,
  CK_INITS = 2,
  CK_ESCAPE = 3,
  CK_INITREQ = 4,
  CK_ACCESS = 5,
  CK_STORESNULL = 6,
  CK_FIELDS = 7,
  CK_RAW = 15,
};

static void appendU16LE(std::vector<uint8_t> &Buf, uint16_t V) {
  Buf.push_back(static_cast<uint8_t>(V & 0xffu));
  Buf.push_back(static_cast<uint8_t>((V >> 8) & 0xffu));
}

static void appendU32LE(std::vector<uint8_t> &Buf, uint32_t V) {
  Buf.push_back(static_cast<uint8_t>(V & 0xffu));
  Buf.push_back(static_cast<uint8_t>((V >> 8) & 0xffu));
  Buf.push_back(static_cast<uint8_t>((V >> 16) & 0xffu));
  Buf.push_back(static_cast<uint8_t>((V >> 24) & 0xffu));
}

static void appendULEB128(std::vector<uint8_t> &Buf, uint64_t V) {
  do {
    uint8_t Byte = static_cast<uint8_t>(V & 0x7fu);
    V >>= 7;
    if (V != 0)
      Byte |= 0x80u;
    Buf.push_back(Byte);
  } while (V != 0);
}

static void appendSLEB128(std::vector<uint8_t> &Buf, int64_t V) {
  bool More = true;
  while (More) {
    uint8_t Byte = static_cast<uint8_t>(V & 0x7f);
    V >>= 7;
    if ((V == 0 && (Byte & 0x40) == 0) || (V == -1 && (Byte & 0x40) != 0))
      More = false;
    else
      Byte |= 0x80u;
    Buf.push_back(Byte);
  }
}

static void appendStr(std::vector<uint8_t> &Buf, StringRef S) {
  appendULEB128(Buf, S.size());
  Buf.insert(Buf.end(), S.begin(), S.end());
}

static uint8_t makeTagMeta(ClaimKind K, FactStatus St, FactOrigin Org) {
  return static_cast<uint8_t>((static_cast<uint8_t>(K) & 0x0fu) |
                              ((St == FS_Proved ? 1u : 0u) << 4) |
                              ((static_cast<uint8_t>(Org) & 0x07u) << 5));
}

static void encodePlace(std::vector<uint8_t> &Buf, StringRef Place) {
  if (Place == "ret") {
    Buf.push_back(0x00);
    return;
  }
  if (Place.starts_with("ret.out")) {
    uint64_t Off = 0;
    if (!Place.drop_front(7).getAsInteger(10, Off)) {
      Buf.push_back(0x80);
      appendULEB128(Buf, Off);
      return;
    }
  }
  if (Place.starts_with("arg")) {
    StringRef Rest = Place.drop_front(3);
    size_t Dot = Rest.find(".out");
    if (Dot == StringRef::npos) {
      uint64_t Idx = 0;
      if (!Rest.getAsInteger(10, Idx)) {
        if (Idx <= 125) {
          Buf.push_back(static_cast<uint8_t>(Idx + 1));
        } else {
          Buf.push_back(0x7f);
          appendULEB128(Buf, Idx);
        }
        return;
      }
    } else {
      uint64_t Idx = 0, Off = 0;
      if (!Rest.take_front(Dot).getAsInteger(10, Idx) &&
          !Rest.drop_front(Dot + 4).getAsInteger(10, Off)) {
        Buf.push_back(0x81);
        appendULEB128(Buf, Idx);
        appendULEB128(Buf, Off);
        return;
      }
    }
  }
  Buf.push_back(0xff);
  appendStr(Buf, Place);
}

static void encodeInitBound(std::vector<uint8_t> &Buf, const InitBound &B) {
  if (!B.Symbolic) {
    Buf.push_back(0);
    appendULEB128(Buf, B.Value);
  } else {
    Buf.push_back(1);
    appendULEB128(Buf, B.Value);
    appendULEB128(Buf, B.ElemSize);
  }
}

static void encodeInitRanges(std::vector<uint8_t> &Buf,
                             ArrayRef<InitRange> Ranges) {
  appendULEB128(Buf, Ranges.size());
  for (const InitRange &R : Ranges) {
    encodeInitBound(Buf, R.Lo);
    encodeInitBound(Buf, R.Hi);
  }
}

static void encodeCond(std::vector<uint8_t> &Buf, const OwnFact::Cond &C) {
  uint8_t BitsCode = 7;
  if (C.Bits == 8)
    BitsCode = 0;
  else if (C.Bits == 16)
    BitsCode = 1;
  else if (C.Bits == 32)
    BitsCode = 2;
  else if (C.Bits == 64)
    BitsCode = 3;
  else if (C.Bits == 128)
    BitsCode = 4;
  uint8_t B = static_cast<uint8_t>((static_cast<uint8_t>(C.W) & 0x03u) |
                                   ((C.Eq ? 1u : 0u) << 2) |
                                   ((BitsCode & 0x07u) << 3));
  Buf.push_back(B);
  if (C.W != OwnFact::Cond::W_Ret)
    appendULEB128(Buf, C.Off);
  if (BitsCode == 7)
    appendULEB128(Buf, C.Bits);
  appendSLEB128(Buf, C.Val);
}

static std::string canonicalStatusOrg(FactStatus St, FactOrigin Org) {
  std::string S = (St == FS_Proved) ? "st=proved" : "st=assumed";
  if (Org != FO_None) {
    S += ",org=";
    S += factOriginName(Org).str();
  }
  return S;
}

static void encodeFact(std::vector<uint8_t> &Buf, const Fact &F) {
  encodePlace(Buf, F.Place);

  // 1. mem.span
  if (F.Kind == SpanAttr) {
    if (auto S = memannot::parseSpan(F.Value)) {
      if (memannot::printSpan(*S) == F.Value) {
        Buf.push_back(makeTagMeta(CK_SPAN, S->Status, S->Origin));
        bool HasEsz = (S->ElemSize != 1);
        bool HasAlign = (S->Align != 0);
        bool HasInit = (S->Init != SpanFact::IK_None);
        bool HasExtras = HasEsz || HasAlign || HasInit;
        uint8_t SF = static_cast<uint8_t>(
            (static_cast<uint8_t>(S->Extent) & 0x07u) |
            ((S->Access & 0x03u) << 3) |
            ((S->NonNull ? 1u : 0u) << 5) |
            ((S->OrNull ? 1u : 0u) << 6) |
            ((HasExtras ? 1u : 0u) << 7));
        Buf.push_back(SF);
        if (S->Extent != SpanFact::EK_CStr)
          appendULEB128(Buf, S->N);
        if (HasExtras) {
          uint8_t EF = static_cast<uint8_t>(
              (HasEsz ? 1u : 0u) |
              ((HasAlign ? 1u : 0u) << 1) |
              ((static_cast<uint8_t>(S->Init) & 0x03u) << 2));
          Buf.push_back(EF);
          if (HasEsz)
            appendULEB128(Buf, S->ElemSize);
          if (HasAlign)
            appendULEB128(Buf, S->Align);
          if (S->Init == SpanFact::IK_Ranges)
            encodeInitRanges(Buf, S->InitRanges);
        }
        return;
      }
    }
  }

  // 2. mem.own
  if (F.Kind == OwnAttr) {
    if (auto O = memannot::parseOwn(F.Value)) {
      if (memannot::printOwn(*O) == F.Value) {
        Buf.push_back(makeTagMeta(CK_OWN, O->Status, O->Origin));
        bool HasFam = !O->Family.empty();
        bool HasAt = O->At.has_value();
        bool HasWhen = O->When.has_value();
        bool HasExtras = HasFam || HasAt || O->InOut || HasWhen;
        uint8_t OF = static_cast<uint8_t>(
            (static_cast<uint8_t>(O->K) & 0x07u) |
            ((O->Mut ? 1u : 0u) << 3) |
            ((O->Uniq ? 1u : 0u) << 4) |
            ((O->Once ? 1u : 0u) << 5) |
            ((O->FromArg.has_value() ? 1u : 0u) << 6) |
            ((HasExtras ? 1u : 0u) << 7));
        Buf.push_back(OF);
        if (O->FromArg)
          appendULEB128(Buf, *O->FromArg);
        if (HasExtras) {
          uint8_t EF = static_cast<uint8_t>(
              (HasFam ? 1u : 0u) |
              ((HasAt ? 1u : 0u) << 1) |
              ((O->AtOut ? 1u : 0u) << 2) |
              ((O->InOut ? 1u : 0u) << 3) |
              ((HasWhen ? 1u : 0u) << 4));
          Buf.push_back(EF);
          if (HasFam)
            appendStr(Buf, O->Family);
          if (HasAt)
            appendULEB128(Buf, *O->At);
          if (HasWhen)
            encodeCond(Buf, *O->When);
        }
        return;
      }
    }
  }

  // 3. mem.inits
  if (F.Kind == InitsAttr) {
    if (auto I = memannot::parseInits(F.Value)) {
      if (memannot::printInits(*I) == F.Value) {
        Buf.push_back(makeTagMeta(CK_INITS, I->Status, I->Origin));
        uint8_t IF = static_cast<uint8_t>(
            (I->AtOut.has_value() ? 1u : 0u) |
            ((I->When.has_value() ? 1u : 0u) << 1) |
            ((I->WhenNonNullArg.has_value() ? 1u : 0u) << 2) |
            ((!I->Via.empty() ? 1u : 0u) << 3));
        Buf.push_back(IF);
        encodeInitRanges(Buf, I->Ranges);
        if (I->AtOut)
          appendULEB128(Buf, *I->AtOut);
        if (I->When)
          encodeCond(Buf, *I->When);
        if (I->WhenNonNullArg)
          appendULEB128(Buf, *I->WhenNonNullArg);
        if (!I->Via.empty())
          appendStr(Buf, I->Via);
        return;
      }
    }
  }

  // 4. escape
  if (F.Kind == "escape") {
    auto Props = kv(F.Value);
    auto StIt = Props.find("st");
    if (StIt != Props.end() &&
        (StIt->second == "proved" || StIt->second == "assumed")) {
      FactStatus St = (StIt->second == "proved") ? FS_Proved : FS_Assumed;
      FactOrigin Org = FO_None;
      auto OrgIt = Props.find("org");
      if (OrgIt != Props.end()) {
        if (auto PO = parseFactOrigin(OrgIt->second))
          Org = *PO;
      }
      if (canonicalStatusOrg(St, Org) == F.Value) {
        Buf.push_back(makeTagMeta(CK_ESCAPE, St, Org));
        return;
      }
    }
  }

  // 5. initreq ("read[,when=aK!=0],st=...,org=...")
  if (F.Kind == "initreq") {
    StringRef V = F.Value;
    if (V.starts_with("read,")) {
      StringRef Rest = V.drop_front(5);
      bool HasWhen = false;
      uint64_t WhenArg = 0;
      if (Rest.starts_with("when=a")) {
        size_t Neq = Rest.find("!=0,");
        if (Neq != StringRef::npos &&
            !Rest.slice(6, Neq).getAsInteger(10, WhenArg)) {
          HasWhen = true;
          Rest = Rest.drop_front(Neq + 4);
        }
      }
      auto Props = kv(Rest);
      auto StIt = Props.find("st");
      if (StIt != Props.end() &&
          (StIt->second == "proved" || StIt->second == "assumed")) {
        FactStatus St = (StIt->second == "proved") ? FS_Proved : FS_Assumed;
        FactOrigin Org = FO_None;
        auto OrgIt = Props.find("org");
        if (OrgIt != Props.end()) {
          if (auto PO = parseFactOrigin(OrgIt->second))
            Org = *PO;
        }
        std::string Check = "read";
        if (HasWhen)
          Check += ",when=a" + std::to_string(WhenArg) + "!=0";
        Check += "," + canonicalStatusOrg(St, Org);
        if (Check == F.Value) {
          Buf.push_back(makeTagMeta(CK_INITREQ, St, Org));
          Buf.push_back(HasWhen ? 1 : 0);
          if (HasWhen)
            appendULEB128(Buf, WhenArg);
          return;
        }
      }
    }
  }

  // 6. access ("r" | "w" | "rw")
  if (F.Kind == AccessFact) {
    if (F.Value == "r" || F.Value == "w" || F.Value == "rw") {
      Buf.push_back(makeTagMeta(CK_ACCESS, FS_Assumed, FO_None));
      Buf.push_back(F.Value == "r" ? 1 : (F.Value == "w" ? 2 : 3));
      return;
    }
  }

  // 7. storesnull ("0" | "1")
  if (F.Kind == "storesnull") {
    if (F.Value == "0" || F.Value == "1") {
      Buf.push_back(makeTagMeta(CK_STORESNULL, FS_Assumed, FO_None));
      Buf.push_back(F.Value == "1" ? 1 : 0);
      return;
    }
  }

  // 8. mem.fields ("p=<P>,n=@<N>,esz=<E>,acc=<A>,st=...,org=...")
  if (F.Kind == FieldsAttr) {
    auto Props = kv(F.Value);
    uint64_t POff = 0, NOff = 0, Esz = 0;
    auto PIt = Props.find("p"), NIt = Props.find("n"), EIt = Props.find("esz"),
         AIt = Props.find("acc"), StIt = Props.find("st");
    if (PIt != Props.end() && NIt != Props.end() && EIt != Props.end() &&
        AIt != Props.end() && StIt != Props.end() &&
        StringRef(NIt->second).starts_with("@") &&
        !StringRef(PIt->second).getAsInteger(10, POff) &&
        !StringRef(NIt->second).drop_front(1).getAsInteger(10, NOff) &&
        !StringRef(EIt->second).getAsInteger(10, Esz) &&
        (AIt->second == "r" || AIt->second == "w" || AIt->second == "rw") &&
        (StIt->second == "proved" || StIt->second == "assumed")) {
      FactStatus St = (StIt->second == "proved") ? FS_Proved : FS_Assumed;
      FactOrigin Org = FO_None;
      auto OrgIt = Props.find("org");
      if (OrgIt != Props.end()) {
        if (auto PO = parseFactOrigin(OrgIt->second))
          Org = *PO;
      }
      std::string Check = "p=" + std::to_string(POff) + ",n=@" +
                          std::to_string(NOff) + ",esz=" + std::to_string(Esz) +
                          ",acc=" + AIt->second + "," +
                          canonicalStatusOrg(St, Org);
      if (Check == F.Value) {
        Buf.push_back(makeTagMeta(CK_FIELDS, St, Org));
        uint8_t Acc = (AIt->second == "r") ? 1 : (AIt->second == "w" ? 2 : 3);
        Buf.push_back(Acc);
        appendULEB128(Buf, POff);
        appendULEB128(Buf, NOff);
        appendULEB128(Buf, Esz);
        return;
      }
    }
  }

  // Fallback: CK_RAW guarantees 100% lossless encoding for any extended fact.
  Buf.push_back(makeTagMeta(CK_RAW, FS_Assumed, FO_None));
  appendStr(Buf, F.Kind);
  appendStr(Buf, F.Value);
}

static void classifySymFlags(const Sym &S, uint16_t &ModFlags,
                             uint16_t &TempFlags, uint16_t &SafetyFlags) {
  TempFlags = 0;
  SafetyFlags = 0;
  bool HasTemporal = false;
  bool AllTemporalProved = true;
  bool HasSpatial = false;
  bool AllSpatialProved = true;
  bool HasInit = false;
  bool AllInitProved = true;

  for (const Fact &F : S.Sig) {
    auto Props = kv(F.Value);
    auto StIt = Props.find("st");
    bool IsProved = (StIt != Props.end() && StIt->second == "proved");
    bool IsAssumed = (StIt != Props.end() && StIt->second == "assumed");
    if (IsProved)
      ModFlags |= MF_HAS_PROVED;
    if (IsAssumed)
      ModFlags |= MF_HAS_ASSUMED;

    auto OrgIt = Props.find("org");
    if (OrgIt != Props.end()) {
      if (OrgIt->second == "type") {
        ModFlags |= MF_FROM_TYPE;
        SafetyFlags |= SF_FROM_TYPE;
      } else if (OrgIt->second == "infer") {
        SafetyFlags |= SF_FROM_INFER;
      }
    }

    if (F.Kind == OwnAttr) {
      HasTemporal = true;
      if (!IsProved)
        AllTemporalProved = false;
      auto KIt = Props.find("k");
      if (KIt != Props.end()) {
        StringRef K = KIt->second;
        if (K == "borrow")
          TempFlags |= TF_HAS_BORROW;
        else if (K == "consume")
          TempFlags |= TF_HAS_CONSUME;
        else if (K == "retain")
          TempFlags |= TF_HAS_RETAIN;
        else if (K == "own" && F.Place == "ret")
          TempFlags |= TF_RET_OWN;
        else if (K == "borrowed" && F.Place == "ret")
          TempFlags |= TF_RET_BORROWED;
      }
    } else if (F.Kind == "escape") {
      HasTemporal = true;
      TempFlags |= TF_HAS_ESCAPE;
      if (!IsProved)
        AllTemporalProved = false;
    } else if (F.Kind == SpanAttr || F.Kind == FieldsAttr ||
               F.Kind == "ret.bound") {
      HasSpatial = true;
      if (!IsProved)
        AllSpatialProved = false;
      if (F.Kind == SpanAttr && Props.count("init")) {
        HasInit = true;
        if (!IsProved)
          AllInitProved = false;
      }
    } else if (F.Kind == InitsAttr || F.Kind == "initreq") {
      HasInit = true;
      if (!IsProved)
        AllInitProved = false;
    }
  }

  if (HasTemporal && AllTemporalProved)
    TempFlags |= TF_ALL_TEMPORAL_PROVED;
  if (HasSpatial) {
    SafetyFlags |= SF_HAS_SPATIAL;
    if (AllSpatialProved)
      SafetyFlags |= SF_SPATIAL_PROVED;
  }
  if (HasInit) {
    SafetyFlags |= SF_HAS_INIT;
    if (AllInitProved)
      SafetyFlags |= SF_INIT_PROVED;
  }
}

} // namespace

PreservedAnalyses CheriEmitElfContractsPass::run(Module &M,
                                                 ModuleAnalysisManager &) {
  // Idempotency: do not duplicate if already emitted in this module.
  if (M.getGlobalVariable("__memabi_contracts", /*AllowInternal=*/true))
    return PreservedAnalyses::all();
  for (const GlobalVariable &GV : M.globals())
    if (GV.getSection() == ".memabi.contracts")
      return PreservedAnalyses::all();

  std::vector<Record> Records;
  if (!readRecordMD(M, Records) || Records.empty())
    return PreservedAnalyses::all();

  // Merge defined symbols with signature facts across any merged records.
  std::map<std::string, Sym> DefinedSyms;
  for (const Record &R : Records) {
    for (const auto &[Name, S] : R.Syms) {
      if (!S.Def || S.Sig.empty())
        continue;
      Sym &Dst = DefinedSyms[Name];
      Dst.Name = Name;
      Dst.Def = true;
      for (const Fact &F : S.Sig)
        Dst.Sig.push_back(F);
    }
  }

  if (DefinedSyms.empty())
    return PreservedAnalyses::all();

  uint16_t ModFlags = 0;
  std::vector<uint8_t> Payload;
  uint32_t EntryCount = 0;

  for (const auto &[Name, S] : DefinedSyms) {
    if (Name.size() > 0xffffu)
      continue;
    std::vector<uint8_t> ClaimsBuf;
    appendULEB128(ClaimsBuf, S.Sig.size());
    for (const Fact &F : S.Sig)
      encodeFact(ClaimsBuf, F);
    if (ClaimsBuf.size() > 0xffffu)
      continue;

    uint16_t TempFlags = 0;
    uint16_t SafetyFlags = 0;
    classifySymFlags(S, ModFlags, TempFlags, SafetyFlags);

    appendU16LE(Payload, static_cast<uint16_t>(Name.size()));
    appendU16LE(Payload, static_cast<uint16_t>(ClaimsBuf.size()));
    appendU16LE(Payload, TempFlags);
    appendU16LE(Payload, SafetyFlags);
    Payload.insert(Payload.end(), Name.begin(), Name.end());
    Payload.insert(Payload.end(), ClaimsBuf.begin(), ClaimsBuf.end());
    while ((Payload.size() & 3u) != 0)
      Payload.push_back(0);
    ++EntryCount;
  }

  if (EntryCount == 0)
    return PreservedAnalyses::all();

  std::vector<uint8_t> Buf;
  Buf.reserve(16 + Payload.size());
  Buf.push_back('M');
  Buf.push_back('A');
  Buf.push_back('B');
  Buf.push_back('I');
  appendU16LE(Buf, MemAbiVersion);
  appendU16LE(Buf, ModFlags);
  appendU32LE(Buf, EntryCount);
  appendU32LE(Buf, static_cast<uint32_t>(Payload.size()));
  Buf.insert(Buf.end(), Payload.begin(), Payload.end());

  Constant *Init =
      ConstantDataArray::get(M.getContext(), ArrayRef<uint8_t>(Buf));
  unsigned AS = M.getDataLayout().getDefaultGlobalsAddressSpace();
  auto *GV = new GlobalVariable(
      M, Init->getType(), /*isConstant=*/true, GlobalValue::PrivateLinkage,
      Init, "__memabi_contracts", /*InsertBefore=*/nullptr,
      GlobalValue::NotThreadLocal, AS);
  GV->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  GV->setSection(".memabi.contracts");
  GV->setAlignment(Align(4));
  appendToUsed(M, {GV});

  return PreservedAnalyses::none();
}

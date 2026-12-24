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
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/Attributes.h"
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
         K == AccessFact || K == InitStateFact;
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
    if (K == SpanAttr && !parseSpan(V) && !parseSpanRels(V))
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
      if (SI->getPointerOperand()->stripPointerCasts() == AI)
        return false;
      continue;
    }
    if (const auto *MI = dyn_cast<MemIntrinsic>(&I)) {
      if (MI->getDest()->stripPointerCasts() == AI)
        return false;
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
      for (const Argument &A : F.args())
        if (A.getType()->isPointerTy() && writesThrough(&A))
          S.Sig.push_back({"arg" + std::to_string(A.getArgNo()), "access",
                           "w", "", ""});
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
        for (Fact &X : Fs) {
          X.Caller = F.getName().str();
          X.Src = "arg";
          S.Calls.push_back(std::move(X));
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
        if (CB->getArgOperand(I2)->getType()->isPointerTy() &&
            uninitAllocaArg(CB->getArgOperand(I2), CB))
          S.Calls.push_back({Place, InitStateFact.str(), "uninit",
                             F.getName().str(), "arg"});
      }
    }
  }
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
    if (F.Kind != AccessFact)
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
      if (AS.hasAttribute(SpanAttr))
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
      if (AL.getParamAttrs(Idx).hasAttribute(SpanAttr))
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
  if (LinkStats)
    errs() << "cheri-link-contracts: imported-symbols=" << St.Symbols
           << " ok=" << St.OK << " fallback=" << St.Fallback
           << " mismatches=" << St.Mismatch << " no-record=" << St.NoRecord
           << " imported-facts=" << St.Imported << "\n";
  return Changed;
}

} // namespace

PreservedAnalyses CheriEmitContractsPass::run(Module &M,
                                             ModuleAnalysisManager &) {
  Record R = buildRecord(M);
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

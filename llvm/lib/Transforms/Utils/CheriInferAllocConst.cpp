//===- CheriInferAllocConst.cpp - LTO/XTU allocator & const bounds --------===//
//
// [LLM-generated] Prototype pass for:
//  1. Bottom-up custom allocator return-size contract inference from standard
//     libc/POSIX/C++ allocators (no hardcoded project wrapper names, no clang
//     attributes such as allocsize/dereferenceable/inbounds).
//  2. Fixed-point ABI "mem.span" propagation across returns and parameters
//     (strictly local-linkage non-address-taken functions by default, with an
//     optional closed-world LTO flag for hidden non-address-taken functions).
//  3. Standalone constant-size / constant-offset spatial safety proving on
//     loads and stores (without requiring an explicit icmp bounds check),
//     emitting !mem.alloc_inbounds metadata and detailed -stats counters.
//
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Utils/CheriInferAllocConst.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include <limits>
#include <optional>

using namespace llvm;
using namespace llvm::PatternMatch;

#define DEBUG_TYPE "cheri-infer-alloc-const"

STATISTIC(NumInferredAllocFuncs,
          "Custom allocator functions with inferred return-size contracts");
STATISTIC(NumInferredRetContracts,
          "Total functions with inferred return mem.span contracts");
STATISTIC(NumInferredParamContracts,
          "Parameters with inferred caller-derived mem.span contracts");
STATISTIC(NumTotalLoadsStores, "Total loads and stores inspected");
STATISTIC(NumProvedLoadsStores,
          "Loads and stores proved spatially safe (const-size/const-offset)");
STATISTIC(NumProvedAlloca, "Proved loads/stores from static alloca");
STATISTIC(NumProvedGlobal, "Proved loads/stores from non-interposable global");
STATISTIC(NumProvedLibcHeap,
          "Proved loads/stores from direct libc/POSIX allocator");
STATISTIC(NumProvedInferredAlloc,
          "Proved loads/stores from inferred custom allocator");
STATISTIC(NumProvedAbiParam,
          "Proved loads/stores from ABI-bounded parameter");
STATISTIC(NumProvedAbiRet,
          "Proved loads/stores from ABI-bounded constant return");
STATISTIC(NumProvedMixed,
          "Proved loads/stores from PHI/select merging multiple proved sources");
STATISTIC(NumProvedFieldLoad,
          "Proved loads/stores from struct-field constant-bound contract");
STATISTIC(NumInferredPoolAllocs,
          "Pool/bump-pointer allocators with inferred return-size contracts");
STATISTIC(NumInferredFieldConst,
          "Struct-field constant-bound contracts inferred");
STATISTIC(NumInferredFieldPair,
          "Struct-field (ptr, len)/(ptr, end) pair contracts inferred");
STATISTIC(NumAssumedRootAllocs,
          "Manual st=assumed root allocator contracts loaded");
STATISTIC(NumAssumedTransitiveAllocs,
          "Transitive wrapper/constructor allocators inferred as st=assumed");
STATISTIC(NumTightenPoolRet,
          "Pool allocator return sites tightened with llvm.mem.claim");
STATISTIC(NumTightenAssumedRet,
          "Assumed allocator return sites tightened with llvm.mem.claim");
STATISTIC(NumTightenDeclCall,
          "Declared assumed allocator call sites tightened with llvm.mem.claim");

static cl::opt<bool> PrintAllocConstStats(
    "cheri-infer-alloc-const-stats", cl::init(false), cl::Hidden,
    cl::desc("Print compact per-module summary line for cheri-infer-alloc-const"));

static cl::opt<bool> DumpInferredAllocs(
    "cheri-infer-alloc-const-dump-allocs", cl::init(false), cl::Hidden,
    cl::desc("Print each function receiving an inferred return mem.span"));

static cl::opt<bool> DumpInferredFields(
    "cheri-infer-alloc-const-dump-fields", cl::init(false), cl::Hidden,
    cl::desc("Print inferred struct-field contracts (globals/returns/params)"));

static cl::opt<bool> ClosedWorldLTO(
    "cheri-infer-alloc-const-closed-world", cl::init(false), cl::Hidden,
    cl::desc("In closed-world LTO mode, also infer caller-derived parameter "
             "contracts on non-address-taken hidden/internal functions"));

static cl::opt<bool> TightenAllocReturns(
    "cheri-infer-alloc-const-tighten", cl::init(true), cl::Hidden,
    cl::desc("Emit llvm.mem.claim tightening on inferred pool and st=assumed "
             "allocator returns/calls"));

namespace {

// Safe unsigned arithmetic helpers.
static std::optional<uint64_t> safeMul(uint64_t A, uint64_t B) {
  if (A == 0 || B == 0)
    return 0;
  if (A > std::numeric_limits<uint64_t>::max() / B)
    return std::nullopt;
  return A * B;
}

static std::optional<uint64_t> safeAdd(uint64_t A, uint64_t B) {
  if (A > std::numeric_limits<uint64_t>::max() - B)
    return std::nullopt;
  return A + B;
}

// Symbolic byte-size expression for a function's return contract.
struct RetSizeExpr {
  enum Kind : uint8_t {
    K_Null,        // sentinel for ConstantPointerNull
    K_Const,       // C bytes
    K_Arg,         // arg[Idx] bytes
    K_ArgMulConst, // arg[Idx] * Mul bytes
    K_ArgAddConst, // arg[Idx] + Delta bytes (Delta > 0)
    K_ArgMulArg,   // arg[Idx] * arg[Idx2] bytes
  };
  Kind K = K_Const;
  unsigned Idx = 0;
  unsigned Idx2 = 0;
  uint64_t C = 0;
  bool IsAllocator = false; // true if derived from heap allocator

  bool operator==(const RetSizeExpr &O) const {
    return K == O.K && Idx == O.Idx && Idx2 == O.Idx2 && C == O.C;
  }

  static RetSizeExpr makeNull() {
    RetSizeExpr R;
    R.K = K_Null;
    return R;
  }
  static RetSizeExpr makeConst(uint64_t Val, bool Alloc = false) {
    RetSizeExpr R;
    R.K = K_Const;
    R.C = Val;
    R.IsAllocator = Alloc;
    return R;
  }
  static RetSizeExpr makeArg(unsigned I, bool Alloc = false) {
    RetSizeExpr R;
    R.K = K_Arg;
    R.Idx = I;
    R.IsAllocator = Alloc;
    return R;
  }
  static RetSizeExpr makeArgMulConst(unsigned I, uint64_t Mul,
                                     bool Alloc = false) {
    if (Mul == 1)
      return makeArg(I, Alloc);
    if (Mul == 0)
      return makeConst(0, Alloc);
    RetSizeExpr R;
    R.K = K_ArgMulConst;
    R.Idx = I;
    R.C = Mul;
    R.IsAllocator = Alloc;
    return R;
  }
  static RetSizeExpr makeArgAddConst(unsigned I, uint64_t Delta,
                                     bool Alloc = false) {
    if (Delta == 0)
      return makeArg(I, Alloc);
    RetSizeExpr R;
    R.K = K_ArgAddConst;
    R.Idx = I;
    R.C = Delta;
    R.IsAllocator = Alloc;
    return R;
  }
  static RetSizeExpr makeArgMulArg(unsigned I1, unsigned I2,
                                   bool Alloc = false) {
    if (I1 > I2)
      std::swap(I1, I2);
    RetSizeExpr R;
    R.K = K_ArgMulArg;
    R.Idx = I1;
    R.Idx2 = I2;
    R.IsAllocator = Alloc;
    return R;
  }
};

// Merge two RetSizeExprs from different control-flow paths (sound lower bound).
static std::optional<RetSizeExpr> mergeRetSize(const RetSizeExpr &A,
                                               const RetSizeExpr &B) {
  if (A.K == RetSizeExpr::K_Null)
    return B;
  if (B.K == RetSizeExpr::K_Null)
    return A;
  bool Alloc = A.IsAllocator && B.IsAllocator;
  if (A == B) {
    RetSizeExpr R = A;
    R.IsAllocator = Alloc;
    return R;
  }
  if (A.K == RetSizeExpr::K_Const && B.K == RetSizeExpr::K_Const)
    return RetSizeExpr::makeConst(std::min(A.C, B.C), Alloc);
  // arg[k] + D >= arg[k]
  if (A.K == RetSizeExpr::K_ArgAddConst && B.K == RetSizeExpr::K_Arg &&
      A.Idx == B.Idx)
    return RetSizeExpr::makeArg(A.Idx, Alloc);
  if (B.K == RetSizeExpr::K_ArgAddConst && A.K == RetSizeExpr::K_Arg &&
      A.Idx == B.Idx)
    return RetSizeExpr::makeArg(A.Idx, Alloc);
  if (A.K == RetSizeExpr::K_ArgAddConst && B.K == RetSizeExpr::K_ArgAddConst &&
      A.Idx == B.Idx)
    return RetSizeExpr::makeArgAddConst(A.Idx, std::min(A.C, B.C), Alloc);
  return std::nullopt;
}

// Standard libc / POSIX / C++ allocators recognized purely by standard symbol
// name (never by clang attributes like allocsize/allockind).
enum class LibcAllocKind {
  None,
  Arg0,      // malloc(sz), valloc(sz), operator new(sz)
  Arg1,      // realloc(p, sz), aligned_alloc(al, sz), memalign(al, sz)
  Calloc01,  // calloc(n, esz)
};

static LibcAllocKind classifyLibcAlloc(const Function *F) {
  if (!F)
    return LibcAllocKind::None;
  StringRef N = F->getName();
  return StringSwitch<LibcAllocKind>(N)
      .Cases({"malloc", "valloc", "_Znwm", "_Znam", "_ZnwmRKSt9nothrow_t",
              "_ZnamRKSt9nothrow_t", "_ZnwmSt11align_val_t",
              "_ZnamSt11align_val_t", "_ZnwmSt11align_val_tRKSt9nothrow_t",
              "_ZnamSt11align_val_tRKSt9nothrow_t"},
             LibcAllocKind::Arg0)
      .Cases({"realloc", "reallocf", "aligned_alloc", "memalign"},
             LibcAllocKind::Arg1)
      .Case("calloc", LibcAllocKind::Calloc01)
      .Default(LibcAllocKind::None);
}

// Parse a proved mem.span attribute into a RetSizeExpr (in terms of callee's
// argument indices). Only accepts st=proved facts!
static std::optional<RetSizeExpr> parseProvedSpanToExpr(AttributeSet AS,
                                                        bool IsAllocOrigin) {
  Attribute A = AS.getAttribute(memannot::SpanAttr);
  if (!A.isValid() || !A.isStringAttribute())
    return std::nullopt;
  StringRef V = A.getValueAsString();
  if (auto SF = memannot::parseSpan(V)) {
    if (SF->Status != memannot::FS_Proved)
      return std::nullopt;
    bool Alloc = IsAllocOrigin || SF->Origin == memannot::FO_Alloc;
    switch (SF->Extent) {
    case memannot::SpanFact::EK_Const: {
      auto Bytes = safeMul(SF->N, SF->ElemSize);
      if (!Bytes)
        return std::nullopt;
      return RetSizeExpr::makeConst(*Bytes, Alloc);
    }
    case memannot::SpanFact::EK_Bytes:
      return RetSizeExpr::makeArg(SF->N, Alloc);
    case memannot::SpanFact::EK_Arg:
      return RetSizeExpr::makeArgMulConst(SF->N, SF->ElemSize, Alloc);
    default:
      return std::nullopt;
    }
  }
  if (auto Rs = memannot::parseSpanRels(V)) {
    for (const memannot::SpanRel &R : *Rs) {
      if (R.Status != memannot::FS_Proved || R.F != memannot::SpanRel::RF_Len ||
          !R.Bytes)
        continue;
      bool Alloc = IsAllocOrigin || R.Origin == memannot::FO_Alloc;
      const memannot::SpanExpr &E = R.Len;
      if (E.O == memannot::SpanExpr::E_Const)
        return RetSizeExpr::makeConst(E.K, Alloc);
      if (E.O == memannot::SpanExpr::E_Arg)
        return RetSizeExpr::makeArg(E.K, Alloc);
      if (E.O == memannot::SpanExpr::E_Add && E.Kids.size() == 2) {
        if (E.Kids[0].O == memannot::SpanExpr::E_Arg &&
            E.Kids[1].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgAddConst(E.Kids[0].K, E.Kids[1].K, Alloc);
        if (E.Kids[1].O == memannot::SpanExpr::E_Arg &&
            E.Kids[0].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgAddConst(E.Kids[1].K, E.Kids[0].K, Alloc);
      }
      if (E.O == memannot::SpanExpr::E_Mul && E.Kids.size() == 2) {
        if (E.Kids[0].O == memannot::SpanExpr::E_Arg &&
            E.Kids[1].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgMulConst(E.Kids[0].K, E.Kids[1].K, Alloc);
        if (E.Kids[1].O == memannot::SpanExpr::E_Arg &&
            E.Kids[0].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgMulConst(E.Kids[1].K, E.Kids[0].K, Alloc);
        if (E.Kids[0].O == memannot::SpanExpr::E_Arg &&
            E.Kids[1].O == memannot::SpanExpr::E_Arg)
          return RetSizeExpr::makeArgMulArg(E.Kids[0].K, E.Kids[1].K, Alloc);
      }
    }
  }
  return std::nullopt;
}

// Parse a strictly st=assumed mem.span attribute into a RetSizeExpr.
// Never accepts st=proved facts; used only for AssumedRet propagation and
// tightening (never for !mem.alloc_inbounds or check elision).
static std::optional<RetSizeExpr> parseAssumedSpanToExpr(AttributeSet AS,
                                                         bool &OrNull) {
  Attribute A = AS.getAttribute(memannot::SpanAttr);
  if (!A.isValid() || !A.isStringAttribute())
    return std::nullopt;
  StringRef V = A.getValueAsString();
  if (auto SF = memannot::parseSpan(V)) {
    if (SF->Status != memannot::FS_Assumed)
      return std::nullopt;
    OrNull = SF->OrNull;
    switch (SF->Extent) {
    case memannot::SpanFact::EK_Const: {
      auto Bytes = safeMul(SF->N, SF->ElemSize);
      if (!Bytes)
        return std::nullopt;
      return RetSizeExpr::makeConst(*Bytes, /*Alloc=*/true);
    }
    case memannot::SpanFact::EK_Bytes:
      return RetSizeExpr::makeArg(SF->N, /*Alloc=*/true);
    case memannot::SpanFact::EK_Arg:
      return RetSizeExpr::makeArgMulConst(SF->N, SF->ElemSize, /*Alloc=*/true);
    default:
      return std::nullopt;
    }
  }
  if (auto Rs = memannot::parseSpanRels(V)) {
    for (const memannot::SpanRel &R : *Rs) {
      if (R.Status != memannot::FS_Assumed ||
          R.F != memannot::SpanRel::RF_Len || !R.Bytes)
        continue;
      OrNull = R.OrNull;
      const memannot::SpanExpr &E = R.Len;
      if (E.O == memannot::SpanExpr::E_Const)
        return RetSizeExpr::makeConst(E.K, /*Alloc=*/true);
      if (E.O == memannot::SpanExpr::E_Arg)
        return RetSizeExpr::makeArg(E.K, /*Alloc=*/true);
      if (E.O == memannot::SpanExpr::E_Add && E.Kids.size() == 2) {
        if (E.Kids[0].O == memannot::SpanExpr::E_Arg &&
            E.Kids[1].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgAddConst(E.Kids[0].K, E.Kids[1].K, true);
        if (E.Kids[1].O == memannot::SpanExpr::E_Arg &&
            E.Kids[0].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgAddConst(E.Kids[1].K, E.Kids[0].K, true);
      }
      if (E.O == memannot::SpanExpr::E_Mul && E.Kids.size() == 2) {
        if (E.Kids[0].O == memannot::SpanExpr::E_Arg &&
            E.Kids[1].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgMulConst(E.Kids[0].K, E.Kids[1].K, true);
        if (E.Kids[1].O == memannot::SpanExpr::E_Arg &&
            E.Kids[0].O == memannot::SpanExpr::E_Const)
          return RetSizeExpr::makeArgMulConst(E.Kids[1].K, E.Kids[0].K, true);
        if (E.Kids[0].O == memannot::SpanExpr::E_Arg &&
            E.Kids[1].O == memannot::SpanExpr::E_Arg)
          return RetSizeExpr::makeArgMulArg(E.Kids[0].K, E.Kids[1].K, true);
      }
    }
  }
  return std::nullopt;
}

// Format a RetSizeExpr as a canonical "mem.span" string.
static std::string
formatRetSizeSpan(const RetSizeExpr &E, bool OrNull, memannot::FactOrigin Org,
                  memannot::FactStatus St = memannot::FS_Proved) {
  switch (E.K) {
  case RetSizeExpr::K_Const: {
    memannot::SpanFact SF;
    SF.Extent = memannot::SpanFact::EK_Const;
    SF.N = E.C;
    SF.ElemSize = 1;
    SF.Access = 3;
    SF.OrNull = OrNull;
    SF.Status = St;
    SF.Origin = Org;
    return memannot::printSpan(SF);
  }
  case RetSizeExpr::K_Arg: {
    memannot::SpanFact SF;
    SF.Extent = memannot::SpanFact::EK_Bytes;
    SF.N = E.Idx;
    SF.ElemSize = 1;
    SF.Access = 3;
    SF.OrNull = OrNull;
    SF.Status = St;
    SF.Origin = Org;
    return memannot::printSpan(SF);
  }
  case RetSizeExpr::K_ArgMulConst: {
    memannot::SpanFact SF;
    SF.Extent = memannot::SpanFact::EK_Arg;
    SF.N = E.Idx;
    SF.ElemSize = E.C;
    SF.Access = 3;
    SF.OrNull = OrNull;
    SF.Status = St;
    SF.Origin = Org;
    return memannot::printSpan(SF);
  }
  case RetSizeExpr::K_ArgAddConst: {
    memannot::SpanRel R;
    R.F = memannot::SpanRel::RF_Len;
    R.Bytes = true;
    R.ElemSize = 1;
    R.Access = 3;
    R.OrNull = OrNull;
    R.Status = St;
    R.Origin = Org;
    R.Len.O = memannot::SpanExpr::E_Add;
    memannot::SpanExpr A, C;
    A.O = memannot::SpanExpr::E_Arg;
    A.K = E.Idx;
    C.O = memannot::SpanExpr::E_Const;
    C.K = E.C;
    R.Len.Kids = {A, C};
    return memannot::printSpanRels({R});
  }
  case RetSizeExpr::K_ArgMulArg: {
    memannot::SpanRel R;
    R.F = memannot::SpanRel::RF_Len;
    R.Bytes = true;
    R.ElemSize = 1;
    R.Access = 3;
    R.OrNull = OrNull;
    R.Status = St;
    R.Origin = Org;
    R.Len.O = memannot::SpanExpr::E_Mul;
    memannot::SpanExpr A1, A2;
    A1.O = memannot::SpanExpr::E_Arg;
    A1.K = E.Idx;
    A2.O = memannot::SpanExpr::E_Arg;
    A2.K = E.Idx2;
    R.Len.Kids = {A1, A2};
    return memannot::printSpanRels({R});
  }
  case RetSizeExpr::K_Null:
    return "";
  }
  return "";
}

// Evaluate an integer Value inside function F as a sound lower-bound
// RetSizeExpr in terms of F's arguments and constants.
static std::optional<RetSizeExpr> evalIntExpr(const Value *V, const Function &F,
                                              unsigned Depth = 0) {
  if (!V || Depth > 12 || !V->getType()->isIntegerTy())
    return std::nullopt;
  if (auto *CI = dyn_cast<ConstantInt>(V)) {
    if (CI->getBitWidth() > 64)
      return std::nullopt;
    return RetSizeExpr::makeConst(CI->getZExtValue());
  }
  if (auto *A = dyn_cast<Argument>(V)) {
    if (A->getParent() == &F && A->getType()->getIntegerBitWidth() <= 64)
      return RetSizeExpr::makeArg(A->getArgNo());
    return std::nullopt;
  }
  if (auto *ZE = dyn_cast<ZExtInst>(V))
    return evalIntExpr(ZE->getOperand(0), F, Depth + 1);
  // umax(X, Y) >= X and >= Y; prefer symbolic arg if one side is arg and other
  // is const (e.g. umax(size, 1) >= size).
  if (auto *II = dyn_cast<IntrinsicInst>(V)) {
    if (II->getIntrinsicID() == Intrinsic::umax) {
      auto L = evalIntExpr(II->getArgOperand(0), F, Depth + 1);
      auto R = evalIntExpr(II->getArgOperand(1), F, Depth + 1);
      if (L && R) {
        if (L->K == RetSizeExpr::K_Const && R->K == RetSizeExpr::K_Const)
          return RetSizeExpr::makeConst(std::max(L->C, R->C));
        if (L->K != RetSizeExpr::K_Const && R->K == RetSizeExpr::K_Const)
          return L;
        if (R->K != RetSizeExpr::K_Const && L->K == RetSizeExpr::K_Const)
          return R;
        if (*L == *R)
          return L;
      }
      return L ? L : R;
    }
    return std::nullopt;
  }
  if (auto *BO = dyn_cast<BinaryOperator>(V)) {
    unsigned Op = BO->getOpcode();
    if (Op == Instruction::Add && BO->hasNoUnsignedWrap()) {
      auto L = evalIntExpr(BO->getOperand(0), F, Depth + 1);
      auto R = evalIntExpr(BO->getOperand(1), F, Depth + 1);
      if (!L || !R)
        return std::nullopt;
      if (L->K == RetSizeExpr::K_Const && R->K == RetSizeExpr::K_Const) {
        if (auto S = safeAdd(L->C, R->C))
          return RetSizeExpr::makeConst(*S);
      }
      if (L->K == RetSizeExpr::K_Arg && R->K == RetSizeExpr::K_Const)
        return RetSizeExpr::makeArgAddConst(L->Idx, R->C);
      if (R->K == RetSizeExpr::K_Arg && L->K == RetSizeExpr::K_Const)
        return RetSizeExpr::makeArgAddConst(R->Idx, L->C);
      if (L->K == RetSizeExpr::K_ArgAddConst && R->K == RetSizeExpr::K_Const) {
        if (auto S = safeAdd(L->C, R->C))
          return RetSizeExpr::makeArgAddConst(L->Idx, *S);
      }
      if (R->K == RetSizeExpr::K_ArgAddConst && L->K == RetSizeExpr::K_Const) {
        if (auto S = safeAdd(R->C, L->C))
          return RetSizeExpr::makeArgAddConst(R->Idx, *S);
      }
      return std::nullopt;
    }
    if (Op == Instruction::Mul && BO->hasNoUnsignedWrap()) {
      auto L = evalIntExpr(BO->getOperand(0), F, Depth + 1);
      auto R = evalIntExpr(BO->getOperand(1), F, Depth + 1);
      if (!L || !R)
        return std::nullopt;
      if (L->K == RetSizeExpr::K_Const && R->K == RetSizeExpr::K_Const) {
        if (auto P = safeMul(L->C, R->C))
          return RetSizeExpr::makeConst(*P);
      }
      if (L->K == RetSizeExpr::K_Arg && R->K == RetSizeExpr::K_Const)
        return RetSizeExpr::makeArgMulConst(L->Idx, R->C);
      if (R->K == RetSizeExpr::K_Arg && L->K == RetSizeExpr::K_Const)
        return RetSizeExpr::makeArgMulConst(R->Idx, L->C);
      if (L->K == RetSizeExpr::K_Arg && R->K == RetSizeExpr::K_Arg)
        return RetSizeExpr::makeArgMulArg(L->Idx, R->Idx);
      return std::nullopt;
    }
    if (Op == Instruction::Shl && BO->hasNoUnsignedWrap()) {
      auto L = evalIntExpr(BO->getOperand(0), F, Depth + 1);
      auto *RC = dyn_cast<ConstantInt>(BO->getOperand(1));
      if (!L || !RC || RC->getBitWidth() > 64 || RC->getZExtValue() >= 63)
        return std::nullopt;
      uint64_t Mul = uint64_t(1) << RC->getZExtValue();
      if (L->K == RetSizeExpr::K_Const) {
        if (auto P = safeMul(L->C, Mul))
          return RetSizeExpr::makeConst(*P);
      }
      if (L->K == RetSizeExpr::K_Arg)
        return RetSizeExpr::makeArgMulConst(L->Idx, Mul);
      return std::nullopt;
    }
  }
  if (auto *Sel = dyn_cast<SelectInst>(V)) {
    auto T = evalIntExpr(Sel->getTrueValue(), F, Depth + 1);
    auto E = evalIntExpr(Sel->getFalseValue(), F, Depth + 1);
    if (T && E)
      return mergeRetSize(*T, *E);
    return std::nullopt;
  }
  return std::nullopt;
}

// Evaluate a callee's RetSizeExpr at call site CB inside caller F.
static std::optional<RetSizeExpr> evalCalleeRetAtCall(const CallBase *CB,
                                                      const RetSizeExpr &Callee,
                                                      const Function &Caller) {
  switch (Callee.K) {
  case RetSizeExpr::K_Const:
    return Callee;
  case RetSizeExpr::K_Arg: {
    if (Callee.Idx >= CB->arg_size())
      return std::nullopt;
    auto R = evalIntExpr(CB->getArgOperand(Callee.Idx), Caller);
    if (R)
      R->IsAllocator = Callee.IsAllocator;
    return R;
  }
  case RetSizeExpr::K_ArgMulConst: {
    if (Callee.Idx >= CB->arg_size())
      return std::nullopt;
    auto A = evalIntExpr(CB->getArgOperand(Callee.Idx), Caller);
    if (!A)
      return std::nullopt;
    if (A->K == RetSizeExpr::K_Const) {
      if (auto P = safeMul(A->C, Callee.C))
        return RetSizeExpr::makeConst(*P, Callee.IsAllocator);
      return std::nullopt;
    }
    if (A->K == RetSizeExpr::K_Arg)
      return RetSizeExpr::makeArgMulConst(A->Idx, Callee.C, Callee.IsAllocator);
    if (A->K == RetSizeExpr::K_ArgMulConst) {
      if (auto P = safeMul(A->C, Callee.C))
        return RetSizeExpr::makeArgMulConst(A->Idx, *P, Callee.IsAllocator);
    }
    return std::nullopt;
  }
  case RetSizeExpr::K_ArgAddConst: {
    if (Callee.Idx >= CB->arg_size())
      return std::nullopt;
    auto A = evalIntExpr(CB->getArgOperand(Callee.Idx), Caller);
    if (!A)
      return std::nullopt;
    if (A->K == RetSizeExpr::K_Const) {
      if (auto S = safeAdd(A->C, Callee.C))
        return RetSizeExpr::makeConst(*S, Callee.IsAllocator);
      return std::nullopt;
    }
    if (A->K == RetSizeExpr::K_Arg)
      return RetSizeExpr::makeArgAddConst(A->Idx, Callee.C, Callee.IsAllocator);
    if (A->K == RetSizeExpr::K_ArgAddConst) {
      if (auto S = safeAdd(A->C, Callee.C))
        return RetSizeExpr::makeArgAddConst(A->Idx, *S, Callee.IsAllocator);
    }
    return std::nullopt;
  }
  case RetSizeExpr::K_ArgMulArg: {
    if (Callee.Idx >= CB->arg_size() || Callee.Idx2 >= CB->arg_size())
      return std::nullopt;
    auto A1 = evalIntExpr(CB->getArgOperand(Callee.Idx), Caller);
    auto A2 = evalIntExpr(CB->getArgOperand(Callee.Idx2), Caller);
    if (!A1 || !A2)
      return std::nullopt;
    if (A1->K == RetSizeExpr::K_Const && A2->K == RetSizeExpr::K_Const) {
      if (auto P = safeMul(A1->C, A2->C))
        return RetSizeExpr::makeConst(*P, Callee.IsAllocator);
      return std::nullopt;
    }
    if (A1->K == RetSizeExpr::K_Arg && A2->K == RetSizeExpr::K_Const)
      return RetSizeExpr::makeArgMulConst(A1->Idx, A2->C, Callee.IsAllocator);
    if (A2->K == RetSizeExpr::K_Arg && A1->K == RetSizeExpr::K_Const)
      return RetSizeExpr::makeArgMulConst(A2->Idx, A1->C, Callee.IsAllocator);
    if (A1->K == RetSizeExpr::K_Arg && A2->K == RetSizeExpr::K_Arg)
      return RetSizeExpr::makeArgMulArg(A1->Idx, A2->Idx, Callee.IsAllocator);
    return std::nullopt;
  }
  case RetSizeExpr::K_Null:
    return std::nullopt;
  }
  return std::nullopt;
}

// Check if LoadInst LI loads the out-parameter of a dominating posix_memalign
// call guarded by (ret == 0). Returns the size Value* if so.
static const Value *matchPosixMemalignLoad(const LoadInst *LI,
                                           const DominatorTree &DT) {
  const auto *AI = dyn_cast<AllocaInst>(LI->getPointerOperand());
  if (!AI || !AI->getAllocatedType()->isPointerTy())
    return nullptr;
  const CallBase *PM = nullptr;
  for (const User *U : AI->users()) {
    if (isa<LoadInst>(U))
      continue;
    if (auto *II = dyn_cast<IntrinsicInst>(U)) {
      if (II->isLifetimeStartOrEnd() || II->isDebugOrPseudoInst())
        continue;
      return nullptr;
    }
    if (auto *SI = dyn_cast<StoreInst>(U)) {
      // Allow storing null into the slot on error paths (only if it does not
      // dominate LI or is dead before PM).
      if (SI->getPointerOperand() != AI)
        return nullptr;
      if (DT.dominates(SI, LI))
        return nullptr;
      continue;
    }
    if (auto *CB = dyn_cast<CallBase>(U)) {
      const Function *Callee = CB->getCalledFunction();
      if (!Callee || Callee->getName() != "posix_memalign" ||
          CB->arg_size() < 3 || CB->getArgOperand(0) != AI || PM)
        return nullptr;
      PM = CB;
      continue;
    }
    return nullptr;
  }
  if (!PM || !DT.dominates(PM, LI))
    return nullptr;
  // Verify LI is guarded by PM == 0 on a dominating branch.
  const BasicBlock *PMBB = PM->getParent();
  const auto *BI = dyn_cast<BranchInst>(PMBB->getTerminator());
  if (!BI || !BI->isConditional())
    return nullptr;
  auto *IC = dyn_cast<ICmpInst>(BI->getCondition());
  if (!IC)
    return nullptr;
  const Value *Op0 = IC->getOperand(0);
  const Value *Op1 = IC->getOperand(1);
  bool IsZeroCmp = false;
  unsigned ZeroEdge = 0;
  if ((Op0 == PM && match(Op1, m_Zero())) ||
      (Op1 == PM && match(Op0, m_Zero()))) {
    if (IC->getPredicate() == ICmpInst::ICMP_EQ) {
      IsZeroCmp = true;
      ZeroEdge = 0; // true successor
    } else if (IC->getPredicate() == ICmpInst::ICMP_NE) {
      IsZeroCmp = true;
      ZeroEdge = 1; // false successor
    }
  }
  if (!IsZeroCmp)
    return nullptr;
  BasicBlockEdge GoodEdge(PMBB, BI->getSuccessor(ZeroEdge));
  if (!DT.dominates(GoodEdge, LI->getParent()))
    return nullptr;
  return PM->getArgOperand(2);
}

// Get callee's return size expression from libc or proved mem.span attribute.
static std::optional<RetSizeExpr>
getCallRetSizeExpr(const CallBase *CB,
                   const DenseMap<const Function *, RetSizeExpr> &InferredRet,
                   const DenseMap<const Function *, RetSizeExpr> *AssumedRet =
                       nullptr,
                   bool *UsedAssumed = nullptr) {
  const Function *Callee = CB->getCalledFunction();
  if (!Callee)
    return std::nullopt;
  switch (classifyLibcAlloc(Callee)) {
  case LibcAllocKind::Arg0:
    return RetSizeExpr::makeArg(0, /*Alloc=*/true);
  case LibcAllocKind::Arg1:
    return RetSizeExpr::makeArg(1, /*Alloc=*/true);
  case LibcAllocKind::Calloc01:
    return RetSizeExpr::makeArgMulArg(0, 1, /*Alloc=*/true);
  case LibcAllocKind::None:
    break;
  }
  auto It = InferredRet.find(Callee);
  if (It != InferredRet.end())
    return It->second;
  if (auto R = parseProvedSpanToExpr(Callee->getAttributes().getRetAttrs(),
                                     /*IsAllocOrigin=*/false))
    return R;
  if (auto R = parseProvedSpanToExpr(CB->getAttributes().getRetAttrs(),
                                     /*IsAllocOrigin=*/false))
    return R;
  if (AssumedRet) {
    auto AIt = AssumedRet->find(Callee);
    if (AIt != AssumedRet->end()) {
      if (UsedAssumed)
        *UsedAssumed = true;
      return AIt->second;
    }
  }
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// Part 1: Generic Pool / Bump-Pointer Allocator Inference
//===----------------------------------------------------------------------===//

struct PoolInvariant {
  uint64_t EndOff = 0;  // offset of pool->end (= pool + alloc_size)
  uint64_t MaxOff = 0;  // offset of pool->max (<= alloc_size - HdrInit)
  uint64_t HdrInit = 0; // minimum header slack guaranteed by pool creator
  const Function *Creator = nullptr;
};

// Strip constant non-negative GEPs and bitcasts/addrspacecasts from V,
// accumulating total byte offset in Off.
static const Value *stripConstGepAndCasts(const Value *V, const DataLayout &DL,
                                          int64_t &Off) {
  Off = 0;
  for (unsigned D = 0; D < 16 && V; ++D) {
    if (auto *Op = dyn_cast<Operator>(V)) {
      if (Op->getOpcode() == Instruction::BitCast ||
          Op->getOpcode() == Instruction::AddrSpaceCast) {
        V = Op->getOperand(0);
        continue;
      }
    }
    if (auto *GEP = dyn_cast<GEPOperator>(V)) {
      APInt Delta(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
      if (GEP->accumulateConstantOffset(DL, Delta)) {
        Off += Delta.getSExtValue();
        V = GEP->getPointerOperand();
        continue;
      }
    }
    break;
  }
  return V;
}

// Match an alignment-up adjustment on a pointer:
//   CHERI: cheri.cap.address.set(p_or_p_plus_mask, (cheri.cap.address.get(p) + (A-1)) & -A)
//   Std:   inttoptr((ptrtoint(p) + (A-1)) & -A)
// Returns underlying pointer p and sets MaxPad = A - 1 (power-of-2 A > 1).
static const Value *stripPtrAlign(const Value *V, const DataLayout &DL,
                                  uint64_t &MaxPad) {
  MaxPad = 0;
  const Value *AddrExpr = nullptr;
  const Value *CapBase = nullptr;
  if (auto *II = dyn_cast<IntrinsicInst>(V)) {
    if (II->getIntrinsicID() == Intrinsic::cheri_cap_address_set) {
      CapBase = II->getArgOperand(0);
      AddrExpr = II->getArgOperand(1);
    }
  } else if (auto *I2P = dyn_cast<IntToPtrInst>(V)) {
    AddrExpr = I2P->getOperand(0);
  }
  if (!AddrExpr)
    return V;

  const Value *AddV = nullptr;
  const APInt *MaskC = nullptr;
  if (!match(AddrExpr, m_c_And(m_Value(AddV), m_APInt(MaskC))))
    return V;
  if (MaskC->getBitWidth() > 64)
    return V;
  uint64_t Mask = MaskC->getZExtValue();
  uint64_t InvMask = ~Mask;
  if (InvMask == 0 || InvMask > 4096 || !isPowerOf2_64(InvMask + 1))
    return V;

  const Value *BaseAddr = nullptr;
  const APInt *PadC = nullptr;
  if (!match(AddV, m_c_Add(m_Value(BaseAddr), m_APInt(PadC))))
    return V;
  if (PadC->getZExtValue() != InvMask)
    return V;

  const Value *InnerPtr = nullptr;
  if (auto *GetI = dyn_cast<IntrinsicInst>(BaseAddr)) {
    if (GetI->getIntrinsicID() == Intrinsic::cheri_cap_address_get)
      InnerPtr = GetI->getArgOperand(0);
  } else if (auto *P2I = dyn_cast<PtrToIntInst>(BaseAddr)) {
    InnerPtr = P2I->getOperand(0);
  }
  if (!InnerPtr)
    return V;

  if (CapBase) {
    // Verify CapBase derives from the same underlying pointer as InnerPtr.
    int64_t OffA = 0, OffB = 0;
    const Value *RootA = stripConstGepAndCasts(CapBase, DL, OffA);
    const Value *RootB = stripConstGepAndCasts(InnerPtr, DL, OffB);
    if (RootA != RootB)
      return V;
  }

  MaxPad = InvMask;
  return InnerPtr;
}

// Peel constant non-negative GEPs and alignment-up adjustments, returning the
// base pointer and accumulating the maximum possible byte offset from Base.
static const Value *stripPtrAlignAndConstGep(const Value *V,
                                             const DataLayout &DL,
                                             uint64_t &MaxOff) {
  MaxOff = 0;
  for (unsigned D = 0; D < 8 && V; ++D) {
    uint64_t Pad = 0;
    const Value *Unaligned = stripPtrAlign(V, DL, Pad);
    if (Unaligned != V) {
      MaxOff += Pad;
      V = Unaligned;
      continue;
    }
    if (auto *Op = dyn_cast<Operator>(V)) {
      if (Op->getOpcode() == Instruction::BitCast ||
          Op->getOpcode() == Instruction::AddrSpaceCast) {
        V = Op->getOperand(0);
        continue;
      }
    }
    if (auto *GEP = dyn_cast<GEPOperator>(V)) {
      APInt Delta(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
      if (GEP->accumulateConstantOffset(DL, Delta) && !Delta.isNegative()) {
        MaxOff += Delta.getZExtValue();
        V = GEP->getPointerOperand();
        continue;
      }
    }
    break;
  }
  return V;
}

// Match pointer difference EndPtr - StartPtr in bytes.
static bool matchPtrDiff(const Value *V, const Value *&EndPtr,
                         const Value *&StartPtr) {
  if (auto *II = dyn_cast<IntrinsicInst>(V)) {
    if (II->getIntrinsicID() == Intrinsic::cheri_cap_diff) {
      EndPtr = II->getArgOperand(0);
      StartPtr = II->getArgOperand(1);
      return true;
    }
  }
  const Value *L = nullptr, *R = nullptr;
  if (match(V, m_Sub(m_Value(L), m_Value(R)))) {
    auto *P2IL = dyn_cast<PtrToIntInst>(L);
    auto *P2IR = dyn_cast<PtrToIntInst>(R);
    if (P2IL && P2IR) {
      EndPtr = P2IL->getOperand(0);
      StartPtr = P2IR->getOperand(0);
      return true;
    }
  }
  return false;
}

// Match a GEP advancing Base by ByteDelta (i8 GEP or scaled).
static bool matchPtrAdvance(const Value *V, const Value *Base,
                            const Value *ByteDelta, const DataLayout &DL) {
  auto *GEP = dyn_cast<GEPOperator>(V);
  if (!GEP || GEP->getPointerOperand() != Base || GEP->getNumIndices() != 1)
    return false;
  TypeSize ElemTS = DL.getTypeAllocSize(GEP->getSourceElementType());
  if (ElemTS.isScalable() || ElemTS.getFixedValue() != 1)
    return false;
  return GEP->getOperand(1) == ByteDelta;
}

// Check whether an integer value V is guaranteed <= SizeV - SubConst (unsigned),
// assuming SizeV >= SubConst. Supports direct add/sub, umin intrinsic,
// icmp ult + select, and CHERI pointer-typed (gep null, SizeV - C) umin +
// cap.address.get.
static std::optional<uint64_t> matchSubBoundedBy(const Value *V,
                                                 const Value *SizeV,
                                                 unsigned Depth = 0) {
  if (!V || Depth > 6)
    return std::nullopt;

  // Strip cheri.cap.address.get / ptrtoint.
  if (auto *II = dyn_cast<IntrinsicInst>(V)) {
    if (II->getIntrinsicID() == Intrinsic::cheri_cap_address_get)
      return matchSubBoundedBy(II->getArgOperand(0), SizeV, Depth + 1);
    if (II->getIntrinsicID() == Intrinsic::umin) {
      if (auto A = matchSubBoundedBy(II->getArgOperand(0), SizeV, Depth + 1))
        return A;
      return matchSubBoundedBy(II->getArgOperand(1), SizeV, Depth + 1);
    }
  }
  if (auto *P2I = dyn_cast<PtrToIntInst>(V))
    return matchSubBoundedBy(P2I->getOperand(0), SizeV, Depth + 1);

  // Strip gep i8, ptr null, %idx (CHERI pointer-typed integer arithmetic).
  if (auto *GEP = dyn_cast<GEPOperator>(V)) {
    if (isa<ConstantPointerNull>(GEP->getPointerOperand()) &&
        GEP->getNumIndices() == 1)
      return matchSubBoundedBy(GEP->getOperand(1), SizeV, Depth + 1);
  }

  // Match umin(A, B) encoded as select (icmp ult/ule A, B), A, B.
  if (auto *Sel = dyn_cast<SelectInst>(V)) {
    if (auto *IC = dyn_cast<ICmpInst>(Sel->getCondition())) {
      const Value *Op0 = IC->getOperand(0);
      const Value *Op1 = IC->getOperand(1);
      const Value *TV = Sel->getTrueValue();
      const Value *FV = Sel->getFalseValue();
      ICmpInst::Predicate P = IC->getPredicate();
      bool IsUMin =
          ((P == ICmpInst::ICMP_ULT || P == ICmpInst::ICMP_ULE) &&
           ((Op0 == TV && Op1 == FV) || false)) ||
          ((P == ICmpInst::ICMP_UGT || P == ICmpInst::ICMP_UGE) &&
           (Op0 == FV && Op1 == TV));
      if (IsUMin) {
        if (auto A = matchSubBoundedBy(TV, SizeV, Depth + 1))
          return A;
        return matchSubBoundedBy(FV, SizeV, Depth + 1);
      }
    }
  }

  // Match SizeV - C or SizeV + (-C).
  const APInt *C = nullptr;
  if (match(V, m_Sub(m_Specific(SizeV), m_APInt(C)))) {
    if (C->getBitWidth() <= 64 && !C->isNegative() && !C->isZero())
      return C->getZExtValue();
  }
  if (match(V, m_c_Add(m_Specific(SizeV), m_APInt(C)))) {
    if (C->getBitWidth() <= 64 && C->isNegative()) {
      APInt Neg = -(*C);
      if (!Neg.isNegative() && !Neg.isZero())
        return Neg.getZExtValue();
    }
  }
  return std::nullopt;
}

// Check if conditional branch edge (PredBB -> SuccBB) proves Unsigned LHS <= RHS
// (or LHS >= RHS depending on WantLE).
static bool edgeProvesUnsignedCmp(const BasicBlock *PredBB,
                                  const BasicBlock *SuccBB,
                                  const Value *&OutSmall,
                                  const Value *&OutBig) {
  auto *BI = dyn_cast<CondBrInst>(PredBB->getTerminator());
  if (!BI)
    return false;
  auto *IC = dyn_cast<ICmpInst>(BI->getCondition());
  if (!IC)
    return false;
  bool TrueEdge = (BI->getSuccessor(0) == SuccBB);
  bool FalseEdge = (BI->getSuccessor(1) == SuccBB);
  if (TrueEdge == FalseEdge)
    return false;
  ICmpInst::Predicate P =
      TrueEdge ? IC->getPredicate() : IC->getInversePredicate();
  if (P == ICmpInst::ICMP_ULE || P == ICmpInst::ICMP_ULT) {
    OutSmall = IC->getOperand(0);
    OutBig = IC->getOperand(1);
    return true;
  }
  if (P == ICmpInst::ICMP_UGE || P == ICmpInst::ICMP_UGT) {
    OutSmall = IC->getOperand(1);
    OutBig = IC->getOperand(0);
    return true;
  }
  return false;
}

// Walk dominating single-edge conditional branches above CtxBB and invoke Fn on
// every (Small, Big) pair proved to satisfy Small <=u Big on all paths to CtxBB.
static void forEachDominatingULE(
    const BasicBlock *CtxBB, const DominatorTree &DT,
    function_ref<bool(const Value *Small, const Value *Big)> Fn) {
  const DomTreeNode *Node = DT.getNode(CtxBB);
  if (!Node)
    return;
  for (const DomTreeNode *Cur = Node; Cur && Cur->getIDom();
       Cur = Cur->getIDom()) {
    const BasicBlock *DomBB = Cur->getIDom()->getBlock();
    auto *BI = dyn_cast<CondBrInst>(DomBB->getTerminator());
    if (!BI)
      continue;
    for (unsigned S = 0; S < 2; ++S) {
      const BasicBlock *Succ = BI->getSuccessor(S);
      if (!DT.dominates(BasicBlockEdge(DomBB, Succ), CtxBB))
        continue;
      const Value *Small = nullptr, *Big = nullptr;
      if (edgeProvesUnsignedCmp(DomBB, Succ, Small, Big)) {
        if (Fn(Small, Big))
          return;
      }
    }
  }
}

// Extract the byte-size Value passed to a libc or inferred allocator call.
static const Value *getAllocCallSizeValue(
    const CallBase *CB,
    const DenseMap<const Function *, RetSizeExpr> &InferredRet) {
  auto E = getCallRetSizeExpr(CB, InferredRet);
  if (!E)
    return nullptr;
  if (E->K == RetSizeExpr::K_Arg && E->Idx < CB->arg_size())
    return CB->getArgOperand(E->Idx);
  return nullptr;
}

// Discover pool-creator invariants across the module:
// A function F that allocates P = alloc(S), initializes P+EndOff = P+S,
// initializes P+MaxOff = MaxV <= S - HdrInit, proves S >= HdrInit (either via
// a dominating guard or via a direct access covering bytes up to >= HdrInit
// before returning P), and whose MaxOff is not overwritten elsewhere.
static void collectPoolInvariants(
    const Module &M, const DataLayout &DL,
    function_ref<const DominatorTree &(const Function &)> getDT,
    const DenseMap<const Function *, RetSizeExpr> &InferredRet,
    SmallVectorImpl<PoolInvariant> &Out) {
  Out.clear();
  for (const Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic() ||
        !F.getReturnType()->isPointerTy())
      continue;
    const DominatorTree &DT = getDT(F);

    // Find allocator calls in F whose result is returned.
    for (const Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      const Value *SzV = getAllocCallSizeValue(CB, InferredRet);
      if (!SzV)
        continue;

      std::optional<uint64_t> EndOff;
      std::optional<uint64_t> MaxOff;
      uint64_t HdrInit = 0;
      uint64_t MaxWrittenEnd = 0;
      bool EndWrittenBad = false;
      bool MaxWrittenBad = false;
      const BasicBlock *MaxStoreBB = nullptr;

      for (const Instruction &J : instructions(F)) {
        auto *SI = dyn_cast<StoreInst>(&J);
        if (!SI)
          continue;
        int64_t Off = 0;
        const Value *Root =
            stripConstGepAndCasts(SI->getPointerOperand(), DL, Off);
        if (Root != CB || Off < 0)
          continue;
        TypeSize TS = DL.getTypeStoreSize(SI->getValueOperand()->getType());
        if (!TS.isScalable())
          MaxWrittenEnd = std::max(MaxWrittenEnd,
                                   uint64_t(Off) + TS.getFixedValue());

        const Value *Val = SI->getValueOperand();
        if (matchPtrAdvance(Val, CB, SzV, DL)) {
          if (!EndOff)
            EndOff = uint64_t(Off);
          else if (*EndOff != uint64_t(Off))
            EndWrittenBad = true;
        } else if (auto H = matchSubBoundedBy(Val, SzV)) {
          if (!MaxOff) {
            MaxOff = uint64_t(Off);
            HdrInit = *H;
            MaxStoreBB = SI->getParent();
          } else if (*MaxOff == uint64_t(Off)) {
            HdrInit = std::min(HdrInit, *H);
          } else {
            MaxWrittenBad = true;
          }
        }
      }

      if (!EndOff || !MaxOff || *EndOff == *MaxOff || EndWrittenBad ||
          MaxWrittenBad || HdrInit == 0 || !MaxStoreBB)
        continue;

      // Verify S >= HdrInit (no unsigned wrap of S - HdrInit): either
      // MaxWrittenEnd >= HdrInit (creator itself writes bytes [0, HdrInit))
      // or a dominating guard checks S >= HdrInit.
      bool NonWrap = (MaxWrittenEnd >= HdrInit);
      if (!NonWrap) {
        forEachDominatingULE(MaxStoreBB, DT,
                             [&](const Value *Small, const Value *Big) {
                               if (Big == SzV) {
                                 if (auto *CI = dyn_cast<ConstantInt>(Small))
                                   if (CI->getBitWidth() <= 64 &&
                                       CI->getZExtValue() >= HdrInit) {
                                     NonWrap = true;
                                     return true;
                                   }
                               }
                               return false;
                             });
      }
      if (!NonWrap)
        continue;

      // Verify no caller directly receiving F's return value overwrites MaxOff.
      bool MaxClobbered = false;
      for (const User *U : F.users()) {
        auto *Call = dyn_cast<CallBase>(U);
        if (!Call || Call->getCalledFunction() != &F)
          continue;
        for (const User *CU : Call->users()) {
          if (auto *SI = dyn_cast<StoreInst>(CU)) {
            if (SI->getPointerOperand() == Call && *MaxOff == 0)
              MaxClobbered = true;
          } else if (auto *GEP = dyn_cast<GEPOperator>(CU)) {
            APInt Delta(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
            if (GEP->accumulateConstantOffset(DL, Delta) &&
                !Delta.isNegative() && Delta.getZExtValue() == *MaxOff) {
              for (const User *GU : GEP->users())
                if (auto *SI = dyn_cast<StoreInst>(GU))
                  if (SI->getPointerOperand() == GEP)
                    MaxClobbered = true;
            }
          }
        }
      }
      if (MaxClobbered)
        continue;

      Out.push_back(PoolInvariant{*EndOff, *MaxOff, HdrInit, &F});
    }
  }
}

// Match bump-pointer fast path on return arm (Val, CtxBB):
//   RawCur = load(CurBase + CurOff)
//   Val    = align(RawCur, A)  (or RawCur)
//   Guard dominating CtxBB: diff(load(CurBase + EndOff), Val) >= SzVal
//                        or gep(Val, SzVal) <= load(CurBase + EndOff)
//   Cursor bump: store gep(Val, SzVal), CurBase + CurOff
static std::optional<RetSizeExpr>
matchBumpFastPath(const Value *Val, const BasicBlock *CtxBB, const Function &F,
                  const DataLayout &DL, const DominatorTree &DT) {
  if (!CtxBB)
    return std::nullopt;
  uint64_t Pad = 0;
  const Value *RawCur = stripPtrAlign(Val, DL, Pad);
  auto *CurLoad = dyn_cast<LoadInst>(RawCur);
  if (!CurLoad)
    return std::nullopt;
  int64_t CurOff = 0;
  const Value *CurBase =
      stripConstGepAndCasts(CurLoad->getPointerOperand(), DL, CurOff);
  if (CurOff < 0)
    return std::nullopt;

  const Value *MatchedSz = nullptr;
  forEachDominatingULE(CtxBB, DT, [&](const Value *Small, const Value *Big) {
    // Form 1: SzVal <= ptr_diff(EndLoad, Val)
    const Value *EndPtr = nullptr, *StartPtr = nullptr;
    if (matchPtrDiff(Big, EndPtr, StartPtr) && StartPtr == Val) {
      if (auto *EndLoad = dyn_cast<LoadInst>(EndPtr)) {
        int64_t EndOff = 0;
        const Value *EndBase =
            stripConstGepAndCasts(EndLoad->getPointerOperand(), DL, EndOff);
        if (EndBase == CurBase && EndOff >= 0 && EndOff != CurOff) {
          MatchedSz = Small;
          return true;
        }
      }
    }
    // Form 2: gep(Val, SzVal) <= EndLoad
    if (auto *GEP = dyn_cast<GEPOperator>(Small)) {
      if (GEP->getPointerOperand() == Val && GEP->getNumIndices() == 1) {
        TypeSize ETS = DL.getTypeAllocSize(GEP->getSourceElementType());
        if (!ETS.isScalable() && ETS.getFixedValue() == 1) {
          if (auto *EndLoad = dyn_cast<LoadInst>(Big)) {
            int64_t EndOff = 0;
            const Value *EndBase =
                stripConstGepAndCasts(EndLoad->getPointerOperand(), DL, EndOff);
            if (EndBase == CurBase && EndOff >= 0 && EndOff != CurOff) {
              MatchedSz = GEP->getOperand(1);
              return true;
            }
          }
        }
      }
    }
    return false;
  });

  if (!MatchedSz)
    return std::nullopt;

  // Verify cursor bump store: store gep(Val, MatchedSz), CurBase + CurOff
  // dominates CtxBB (or is inside CtxBB).
  bool HasBump = false;
  for (const Instruction &I : instructions(F)) {
    auto *SI = dyn_cast<StoreInst>(&I);
    if (!SI)
      continue;
    if (!DT.dominates(SI->getParent(), CtxBB))
      continue;
    int64_t StOff = 0;
    const Value *StBase =
        stripConstGepAndCasts(SI->getPointerOperand(), DL, StOff);
    if (StBase == CurBase && StOff == CurOff &&
        matchPtrAdvance(SI->getValueOperand(), Val, MatchedSz, DL)) {
      HasBump = true;
      break;
    }
  }
  if (!HasBump)
    return std::nullopt;

  auto SzExpr = evalIntExpr(MatchedSz, F);
  if (!SzExpr)
    return std::nullopt;
  SzExpr->IsAllocator = true;
  return SzExpr;
}

// Check if Helper(PoolArg, SzArg, ...) is a non-inlined pool block allocator
// returning align(gep(alloc(diff(load(PoolArg+EndOff), PoolArg)), Hdr), Align).
struct PoolBlockHelperInfo {
  unsigned PoolArgIdx = 0;
  unsigned SzArgIdx = 0;
  uint64_t EndOff = 0;
  uint64_t MaxHdrOff = 0;
};

static std::optional<PoolBlockHelperInfo>
matchPoolBlockHelper(const Function &Helper, const DataLayout &DL,
                     const DenseMap<const Function *, RetSizeExpr> &InferredRet) {
  if (Helper.isDeclaration() || Helper.isIntrinsic() ||
      !Helper.getReturnType()->isPointerTy())
    return std::nullopt;
  std::optional<PoolBlockHelperInfo> Info;
  for (const BasicBlock &BB : Helper) {
    auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
    if (!RI)
      continue;
    SmallVector<const Value *, 4> Arms;
    if (auto *PN = dyn_cast<PHINode>(RI->getReturnValue())) {
      for (const Value *Inc : PN->incoming_values())
        Arms.push_back(Inc);
    } else {
      Arms.push_back(RI->getReturnValue());
    }
    for (const Value *Arm : Arms) {
      if (isa<ConstantPointerNull>(Arm))
        continue;
      uint64_t MaxHdr = 0;
      const Value *BlockBase = stripPtrAlignAndConstGep(Arm, DL, MaxHdr);
      auto *CB = dyn_cast<CallBase>(BlockBase);
      if (!CB)
        return std::nullopt;
      const Value *AllocSzV = getAllocCallSizeValue(CB, InferredRet);
      if (!AllocSzV)
        return std::nullopt;
      const Value *EndPtr = nullptr, *StartPtr = nullptr;
      if (!matchPtrDiff(AllocSzV, EndPtr, StartPtr))
        return std::nullopt;
      auto *PoolArg = dyn_cast<Argument>(StartPtr);
      auto *EndLoad = dyn_cast<LoadInst>(EndPtr);
      if (!PoolArg || PoolArg->getParent() != &Helper || !EndLoad)
        return std::nullopt;
      int64_t EndOff = 0;
      const Value *EndBase =
          stripConstGepAndCasts(EndLoad->getPointerOperand(), DL, EndOff);
      if (EndBase != PoolArg || EndOff < 0)
        return std::nullopt;

      // Find cursor bump store: store gep(Arm, SzArg), BlockBase + CurOff
      const Argument *SzArg = nullptr;
      for (const Instruction &I : instructions(Helper)) {
        auto *SI = dyn_cast<StoreInst>(&I);
        if (!SI)
          continue;
        int64_t StOff = 0;
        const Value *StBase =
            stripConstGepAndCasts(SI->getPointerOperand(), DL, StOff);
        if (StBase != CB || StOff < 0)
          continue;
        if (auto *GEP = dyn_cast<GEPOperator>(SI->getValueOperand())) {
          if (GEP->getPointerOperand() == Arm && GEP->getNumIndices() == 1) {
            if (auto *A = dyn_cast<Argument>(GEP->getOperand(1))) {
              if (A->getParent() == &Helper) {
                SzArg = A;
                break;
              }
            }
          }
        }
      }
      if (!SzArg)
        return std::nullopt;

      PoolBlockHelperInfo Cur{PoolArg->getArgNo(), SzArg->getArgNo(),
                              uint64_t(EndOff), MaxHdr};
      if (!Info)
        Info = Cur;
      else if (Info->PoolArgIdx != Cur.PoolArgIdx ||
               Info->SzArgIdx != Cur.SzArgIdx || Info->EndOff != Cur.EndOff)
        return std::nullopt;
      else
        Info->MaxHdrOff = std::max(Info->MaxHdrOff, Cur.MaxHdrOff);
    }
  }
  return Info;
}

// Match pool slow-path block allocation on return arm (Val, CtxBB):
//   Val = align(gep(BlockCall, HdrOff), Align)   (or call to PoolBlockHelper)
//   BlockCall = alloc(diff(load(PoolPtr + EndOff), PoolPtr))
//   Dominating guard: SzVal <= load(PoolPtr + MaxOff)
//   Verified PoolInvariant(EndOff, MaxOff, HdrInit) with HdrInit >= MaxHdrOff.
static std::optional<RetSizeExpr> matchPoolBlockSlowPath(
    const Value *Val, const BasicBlock *CtxBB, const Function &F,
    const DataLayout &DL, const DominatorTree &DT,
    const DenseMap<const Function *, RetSizeExpr> &InferredRet,
    ArrayRef<PoolInvariant> PoolInvs) {
  if (!CtxBB || PoolInvs.empty())
    return std::nullopt;

  const Value *PoolPtr = nullptr;
  const Value *SzVal = nullptr;
  uint64_t EndOff = 0;
  uint64_t MaxHdrOff = 0;

  // Case 1: Non-inlined block-alloc helper call.
  if (auto *HelperCB = dyn_cast<CallBase>(Val)) {
    if (const Function *Callee = HelperCB->getCalledFunction()) {
      if (auto HInfo = matchPoolBlockHelper(*Callee, DL, InferredRet)) {
        if (HInfo->PoolArgIdx < HelperCB->arg_size() &&
            HInfo->SzArgIdx < HelperCB->arg_size()) {
          PoolPtr = HelperCB->getArgOperand(HInfo->PoolArgIdx);
          SzVal = HelperCB->getArgOperand(HInfo->SzArgIdx);
          EndOff = HInfo->EndOff;
          MaxHdrOff = HInfo->MaxHdrOff;
        }
      }
    }
  }

  // Case 2: Inlined block allocation inside F.
  if (!PoolPtr) {
    const Value *BlockBase = stripPtrAlignAndConstGep(Val, DL, MaxHdrOff);
    auto *CB = dyn_cast<CallBase>(BlockBase);
    if (!CB)
      return std::nullopt;
    const Value *AllocSzV = getAllocCallSizeValue(CB, InferredRet);
    if (!AllocSzV)
      return std::nullopt;
    const Value *EndPtr = nullptr, *StartPtr = nullptr;
    if (!matchPtrDiff(AllocSzV, EndPtr, StartPtr))
      return std::nullopt;
    auto *EndLoad = dyn_cast<LoadInst>(EndPtr);
    if (!EndLoad)
      return std::nullopt;
    int64_t EOff = 0;
    const Value *EndBase =
        stripConstGepAndCasts(EndLoad->getPointerOperand(), DL, EOff);
    if (EndBase != StartPtr || EOff < 0)
      return std::nullopt;
    PoolPtr = StartPtr;
    EndOff = uint64_t(EOff);

    // Find SzVal from cursor initialization store: store gep(Val, SzVal), CB + CurOff
    for (const Instruction &I : instructions(F)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI)
        continue;
      int64_t StOff = 0;
      const Value *StBase =
          stripConstGepAndCasts(SI->getPointerOperand(), DL, StOff);
      if (StBase != CB || StOff < 0)
        continue;
      if (auto *GEP = dyn_cast<GEPOperator>(SI->getValueOperand())) {
        if (GEP->getPointerOperand() == Val && GEP->getNumIndices() == 1) {
          TypeSize ETS = DL.getTypeAllocSize(GEP->getSourceElementType());
          if (!ETS.isScalable() && ETS.getFixedValue() == 1) {
            SzVal = GEP->getOperand(1);
            break;
          }
        }
      }
    }
    if (!SzVal)
      return std::nullopt;
  }

  // Verify dominating dispatcher guard: SzVal <=u load(PoolPtr + MaxOff)
  // matching a proved PoolInvariant with HdrInit >= MaxHdrOff.
  bool GuardOK = false;
  forEachDominatingULE(CtxBB, DT, [&](const Value *Small, const Value *Big) {
    if (Small != SzVal)
      return false;
    auto *MaxLoad = dyn_cast<LoadInst>(Big);
    if (!MaxLoad)
      return false;
    int64_t MOff = 0;
    const Value *MBase =
        stripConstGepAndCasts(MaxLoad->getPointerOperand(), DL, MOff);
    if (MBase != PoolPtr || MOff < 0)
      return false;
    for (const PoolInvariant &PI : PoolInvs) {
      if (PI.EndOff == EndOff && PI.MaxOff == uint64_t(MOff) &&
          PI.HdrInit >= MaxHdrOff) {
        // Also ensure F itself never modifies PoolPtr + MaxOff or PoolPtr + EndOff.
        bool ModifiedInF = false;
        for (const Instruction &I : instructions(F)) {
          auto *SI = dyn_cast<StoreInst>(&I);
          if (!SI)
            continue;
          int64_t StOff = 0;
          const Value *StBase =
              stripConstGepAndCasts(SI->getPointerOperand(), DL, StOff);
          if (StBase == PoolPtr &&
              (StOff == int64_t(PI.MaxOff) || StOff == int64_t(PI.EndOff))) {
            ModifiedInF = true;
            break;
          }
        }
        if (!ModifiedInF) {
          GuardOK = true;
          return true;
        }
      }
    }
    return false;
  });

  if (!GuardOK)
    return std::nullopt;

  auto SzExpr = evalIntExpr(SzVal, F);
  if (!SzExpr)
    return std::nullopt;
  SzExpr->IsAllocator = true;
  return SzExpr;
}

// Evaluate a pointer Value returned by function F as a RetSizeExpr.
static std::optional<RetSizeExpr>
evalPtrRetSize(const Value *V, const Function &F, const DataLayout &DL,
               const DominatorTree &DT,
               const DenseMap<const Function *, RetSizeExpr> &InferredRet,
               ArrayRef<PoolInvariant> PoolInvs, const BasicBlock *CtxBB,
               bool &OrNull, bool &UsedPoolAlloc,
               SmallPtrSetImpl<const Value *> &Visited, unsigned Depth = 0,
               const DenseMap<const Function *, RetSizeExpr> *AssumedRet =
                   nullptr,
               bool *UsedAssumed = nullptr) {
  if (!V || Depth > 16)
    return std::nullopt;
  if (isa<ConstantPointerNull>(V)) {
    OrNull = true;
    return RetSizeExpr::makeNull();
  }
  if (!Visited.insert(V).second)
    return std::nullopt;

  struct Guard {
    SmallPtrSetImpl<const Value *> &Set;
    const Value *Val;
    ~Guard() { Set.erase(Val); }
  } Pop{Visited, V};

  if (auto *Op = dyn_cast<Operator>(V)) {
    if (Op->getOpcode() == Instruction::BitCast ||
        Op->getOpcode() == Instruction::AddrSpaceCast)
      return evalPtrRetSize(Op->getOperand(0), F, DL, DT, InferredRet, PoolInvs,
                            CtxBB, OrNull, UsedPoolAlloc, Visited, Depth + 1, AssumedRet, UsedAssumed);
  }
  if (auto *GEP = dyn_cast<GEPOperator>(V)) {
    APInt Off(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
    if (!GEP->accumulateConstantOffset(DL, Off) || Off.isNegative())
      return std::nullopt;
    auto Base = evalPtrRetSize(GEP->getPointerOperand(), F, DL, DT, InferredRet,
                               PoolInvs, CtxBB, OrNull, UsedPoolAlloc, Visited,
                               Depth + 1);
    if (!Base || Base->K == RetSizeExpr::K_Null) {
      if (CtxBB) {
        if (auto Slow = matchPoolBlockSlowPath(V, CtxBB, F, DL, DT, InferredRet,
                                               PoolInvs)) {
          UsedPoolAlloc = true;
          return Slow;
        }
      }
      return std::nullopt;
    }
    uint64_t O = Off.getZExtValue();
    if (O == 0)
      return Base;
    if (Base->K == RetSizeExpr::K_Const && Base->C >= O)
      return RetSizeExpr::makeConst(Base->C - O, Base->IsAllocator);
    if (Base->K == RetSizeExpr::K_ArgAddConst && Base->C >= O)
      return RetSizeExpr::makeArgAddConst(Base->Idx, Base->C - O,
                                          Base->IsAllocator);
    if (CtxBB) {
      if (auto Slow = matchPoolBlockSlowPath(V, CtxBB, F, DL, DT, InferredRet,
                                             PoolInvs)) {
        UsedPoolAlloc = true;
        return Slow;
      }
    }
    return std::nullopt;
  }
  if (auto *GV = dyn_cast<GlobalVariable>(V)) {
    if (GV->isDeclaration() || GV->isInterposable() ||
        !GV->getValueType()->isSized())
      return std::nullopt;
    TypeSize TS = DL.getTypeAllocSize(GV->getValueType());
    if (TS.isScalable())
      return std::nullopt;
    return RetSizeExpr::makeConst(TS.getFixedValue(), /*Alloc=*/false);
  }
  if (auto *A = dyn_cast<Argument>(V)) {
    if (A->getParent() != &F)
      return std::nullopt;
    return parseProvedSpanToExpr(
        F.getAttributes().getParamAttrs(A->getArgNo()),
        /*IsAllocOrigin=*/false);
  }
  if (auto *CB = dyn_cast<CallBase>(V)) {
    if (auto *II = dyn_cast<IntrinsicInst>(CB)) {
      if (II->getIntrinsicID() == Intrinsic::mem_claim) {
        return evalPtrRetSize(II->getArgOperand(0), F, DL, DT, InferredRet,
                              PoolInvs, CtxBB, OrNull, UsedPoolAlloc, Visited,
                              Depth + 1, AssumedRet, UsedAssumed);
      }
      if (II->getIntrinsicID() == Intrinsic::cheri_cap_bounds_set) {
        auto P = evalPtrRetSize(II->getArgOperand(0), F, DL, DT, InferredRet,
                                PoolInvs, CtxBB, OrNull, UsedPoolAlloc, Visited,
                                Depth + 1, AssumedRet, UsedAssumed);
        auto L = evalIntExpr(II->getArgOperand(1), F);
        if (P && L)
          return mergeRetSize(*P, *L);
        return std::nullopt;
      }
      if (CtxBB) {
        if (auto Bump = matchBumpFastPath(V, CtxBB, F, DL, DT)) {
          UsedPoolAlloc = true;
          return Bump;
        }
        if (auto Slow = matchPoolBlockSlowPath(V, CtxBB, F, DL, DT, InferredRet,
                                               PoolInvs)) {
          UsedPoolAlloc = true;
          return Slow;
        }
      }
      return std::nullopt;
    }
    auto CalleeExpr = getCallRetSizeExpr(CB, InferredRet, AssumedRet, UsedAssumed);
    if (!CalleeExpr) {
      if (CtxBB) {
        if (auto Slow = matchPoolBlockSlowPath(V, CtxBB, F, DL, DT, InferredRet,
                                               PoolInvs)) {
          UsedPoolAlloc = true;
          OrNull = true;
          return Slow;
        }
      }
      return std::nullopt;
    }
    // Calls to allocators may return null.
    if (CalleeExpr->IsAllocator)
      OrNull = true;
    return evalCalleeRetAtCall(CB, *CalleeExpr, F);
  }
  if (auto *LI = dyn_cast<LoadInst>(V)) {
    if (const Value *SzV = matchPosixMemalignLoad(LI, DT)) {
      auto R = evalIntExpr(SzV, F);
      if (R) {
        R->IsAllocator = true;
        OrNull = true;
        return R;
      }
    }
    if (CtxBB) {
      if (auto Bump = matchBumpFastPath(V, CtxBB, F, DL, DT)) {
        UsedPoolAlloc = true;
        return Bump;
      }
    }
    return std::nullopt;
  }
  if (auto *Sel = dyn_cast<SelectInst>(V)) {
    auto T = evalPtrRetSize(Sel->getTrueValue(), F, DL, DT, InferredRet, PoolInvs,
                            CtxBB, OrNull, UsedPoolAlloc, Visited, Depth + 1, AssumedRet, UsedAssumed);
    auto E = evalPtrRetSize(Sel->getFalseValue(), F, DL, DT, InferredRet,
                            PoolInvs, CtxBB, OrNull, UsedPoolAlloc, Visited,
                            Depth + 1);
    if (!T || !E)
      return std::nullopt;
    return mergeRetSize(*T, *E);
  }
  if (auto *PN = dyn_cast<PHINode>(V)) {
    if (PN->getNumIncomingValues() == 0 || PN->getNumIncomingValues() > 16)
      return std::nullopt;
    std::optional<RetSizeExpr> Acc;
    for (unsigned I = 0, E = PN->getNumIncomingValues(); I != E; ++I) {
      const BasicBlock *PredBB = PN->getIncomingBlock(I);
      auto Arm = evalPtrRetSize(PN->getIncomingValue(I), F, DL, DT, InferredRet,
                                PoolInvs, PredBB, OrNull, UsedPoolAlloc,
                                Visited, Depth + 1, AssumedRet, UsedAssumed);
      if (!Arm)
        return std::nullopt;
      if (!Acc)
        Acc = *Arm;
      else {
        Acc = mergeRetSize(*Acc, *Arm);
        if (!Acc)
          return std::nullopt;
      }
    }
    return Acc;
  }
  // Generic bump-pointer fast path and pool-block slow path.
  if (CtxBB) {
    if (auto Bump = matchBumpFastPath(V, CtxBB, F, DL, DT)) {
      UsedPoolAlloc = true;
      return Bump;
    }
    if (auto Slow = matchPoolBlockSlowPath(V, CtxBB, F, DL, DT, InferredRet,
                                           PoolInvs)) {
      UsedPoolAlloc = true;
      return Slow;
    }
  }
  return std::nullopt;
}

// Source category of a statically proved constant-size/offset access.
enum class BoundSource : uint8_t {
  None,
  Alloca,
  Global,
  LibcHeap,
  InferredAlloc,
  AbiParam,
  AbiReturn,
  FieldLoad,
  Mixed,
};

struct ConstBound {
  uint64_t RemBytes = 0; // bytes remaining from this pointer to end of object
  BoundSource Src = BoundSource::None;
};

static BoundSource mergeSource(BoundSource A, BoundSource B) {
  if (A == BoundSource::None)
    return B;
  if (B == BoundSource::None)
    return A;
  if (A == B)
    return A;
  return BoundSource::Mixed;
}

// Evaluate a callee's RetSizeExpr at call site CB to a constant byte bound.
static std::optional<uint64_t> evalCalleeRetConst(const CallBase *CB,
                                                  const RetSizeExpr &E) {
  auto getConstArg = [&](unsigned Idx) -> std::optional<uint64_t> {
    if (Idx >= CB->arg_size())
      return std::nullopt;
    const Value *V = CB->getArgOperand(Idx);
    if (auto *CI = dyn_cast<ConstantInt>(V)) {
      if (CI->getBitWidth() <= 64)
        return CI->getZExtValue();
    }
    return std::nullopt;
  };
  switch (E.K) {
  case RetSizeExpr::K_Const:
    return E.C;
  case RetSizeExpr::K_Arg:
    return getConstArg(E.Idx);
  case RetSizeExpr::K_ArgMulConst: {
    auto A = getConstArg(E.Idx);
    return A ? safeMul(*A, E.C) : std::nullopt;
  }
  case RetSizeExpr::K_ArgAddConst: {
    auto A = getConstArg(E.Idx);
    return A ? safeAdd(*A, E.C) : std::nullopt;
  }
  case RetSizeExpr::K_ArgMulArg: {
    auto A1 = getConstArg(E.Idx);
    auto A2 = getConstArg(E.Idx2);
    return (A1 && A2) ? safeMul(*A1, *A2) : std::nullopt;
  }
  case RetSizeExpr::K_Null:
    return std::nullopt;
  }
  return std::nullopt;
}

// Compute a sound constant lower bound on the number of valid bytes remaining
// at pointer V (within a single allocation), purely from IR + ABI contracts.
// Does NOT rely on clang attributes (no inbounds, dereferenceable, etc.).
// Map from an object root (GlobalVariable / AllocaInst / CallBase) to its
// proved struct-field contracts.
using ObjFieldMap = DenseMap<const Value *, SmallVector<memannot::FieldItem, 4>>;

// Lookup proved constant-size field contract (PtrOff -> min bytes) on pointer
// Base (either from ObjFields or from a proved "mem.fields" attribute on an
// Argument or CallBase return).
static std::optional<uint64_t>
lookupConstFieldBound(const Value *Base, uint64_t PtrOff, const Function &F,
                      const ObjFieldMap *ObjFields) {
  if (ObjFields) {
    auto It = ObjFields->find(Base);
    if (It != ObjFields->end()) {
      for (const auto &Item : It->second) {
        if (Item.Status == memannot::FS_Proved &&
            Item.K == memannot::FieldItem::FK_Const &&
            Item.PtrOff == PtrOff) {
          if (auto B = safeMul(Item.Val, Item.ElemSize))
            return B;
        }
      }
    }
  }
  Attribute A;
  if (auto *Arg = dyn_cast<Argument>(Base)) {
    if (Arg->getParent() == &F)
      A = F.getAttributes().getParamAttrs(Arg->getArgNo())
              .getAttribute(memannot::FieldsAttr);
  } else if (auto *CB = dyn_cast<CallBase>(Base)) {
    if (const Function *Callee = CB->getCalledFunction())
      A = Callee->getAttributes().getRetAttrs().getAttribute(
          memannot::FieldsAttr);
    if (!A.isValid())
      A = CB->getAttributes().getRetAttrs().getAttribute(memannot::FieldsAttr);
  }
  if (A.isValid() && A.isStringAttribute()) {
    SmallVector<memannot::FieldItem, 4> Items;
    if (memannot::parseFieldItems(A.getValueAsString(), Items)) {
      for (const auto &Item : Items) {
        if (Item.Status == memannot::FS_Proved &&
            Item.K == memannot::FieldItem::FK_Const &&
            Item.PtrOff == PtrOff) {
          if (auto B = safeMul(Item.Val, Item.ElemSize))
            return B;
        }
      }
    }
  }
  return std::nullopt;
}

static std::optional<ConstBound>
computeConstBound(const Value *V, const Function &F, const DataLayout &DL,
                  const DominatorTree &DT,
                  const DenseMap<const Function *, RetSizeExpr> &InferredRet,
                  SmallPtrSetImpl<const Value *> &Visited,
                  const ObjFieldMap *ObjFields = nullptr,
                  unsigned Depth = 0) {
  if (!V || Depth > 16)
    return std::nullopt;
  if (isa<ConstantPointerNull>(V))
    return std::nullopt; // caller handles null arms in PHI/select
  if (!Visited.insert(V).second)
    return std::nullopt;

  struct Guard {
    SmallPtrSetImpl<const Value *> &Set;
    const Value *Val;
    ~Guard() { Set.erase(Val); }
  } Pop{Visited, V};

  if (auto *Op = dyn_cast<Operator>(V)) {
    if (Op->getOpcode() == Instruction::BitCast ||
        Op->getOpcode() == Instruction::AddrSpaceCast)
      return computeConstBound(Op->getOperand(0), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1);
  }
  if (auto *GEP = dyn_cast<GEPOperator>(V)) {
    APInt Off(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
    if (!GEP->accumulateConstantOffset(DL, Off) || Off.isNegative())
      return std::nullopt;
    auto Base = computeConstBound(GEP->getPointerOperand(), F, DL, DT,
                                  InferredRet, Visited, ObjFields, Depth + 1);
    if (!Base)
      return std::nullopt;
    uint64_t O = Off.getZExtValue();
    if (O > Base->RemBytes)
      return std::nullopt;
    return ConstBound{Base->RemBytes - O, Base->Src};
  }
  if (auto *AI = dyn_cast<AllocaInst>(V)) {
    if (!AI->isStaticAlloca())
      return std::nullopt;
    auto SizeOpt = AI->getAllocationSize(DL);
    if (!SizeOpt || SizeOpt->isScalable())
      return std::nullopt;
    return ConstBound{SizeOpt->getFixedValue(), BoundSource::Alloca};
  }
  if (auto *GV = dyn_cast<GlobalVariable>(V)) {
    if (GV->isDeclaration() || GV->isInterposable() ||
        !GV->getValueType()->isSized())
      return std::nullopt;
    TypeSize TS = DL.getTypeAllocSize(GV->getValueType());
    if (TS.isScalable())
      return std::nullopt;
    return ConstBound{TS.getFixedValue(), BoundSource::Global};
  }
  if (auto *A = dyn_cast<Argument>(V)) {
    if (A->getParent() != &F)
      return std::nullopt;
    auto Expr = parseProvedSpanToExpr(
        F.getAttributes().getParamAttrs(A->getArgNo()),
        /*IsAllocOrigin=*/false);
    if (Expr && Expr->K == RetSizeExpr::K_Const)
      return ConstBound{Expr->C, BoundSource::AbiParam};
    return std::nullopt;
  }
  if (auto *CB = dyn_cast<CallBase>(V)) {
    const Function *Callee = CB->getCalledFunction();
    if (!Callee)
      return std::nullopt;
    LibcAllocKind LK = classifyLibcAlloc(Callee);
    if (LK != LibcAllocKind::None) {
      RetSizeExpr E;
      if (LK == LibcAllocKind::Arg0)
        E = RetSizeExpr::makeArg(0, true);
      else if (LK == LibcAllocKind::Arg1)
        E = RetSizeExpr::makeArg(1, true);
      else
        E = RetSizeExpr::makeArgMulArg(0, 1, true);
      if (auto C = evalCalleeRetConst(CB, E))
        return ConstBound{*C, BoundSource::LibcHeap};
      return std::nullopt;
    }
    if (auto Expr = getCallRetSizeExpr(CB, InferredRet)) {
      if (auto C = evalCalleeRetConst(CB, *Expr)) {
        BoundSource Src = Expr->IsAllocator ? BoundSource::InferredAlloc
                                            : BoundSource::AbiReturn;
        return ConstBound{*C, Src};
      }
    }
    return std::nullopt;
  }
  if (auto *LI = dyn_cast<LoadInst>(V)) {
    if (const Value *SzV = matchPosixMemalignLoad(LI, DT)) {
      if (auto *CI = dyn_cast<ConstantInt>(SzV)) {
        if (CI->getBitWidth() <= 64)
          return ConstBound{CI->getZExtValue(), BoundSource::LibcHeap};
      }
    }
    int64_t FieldOff = 0;
    const Value *Base =
        stripConstGepAndCasts(LI->getPointerOperand(), DL, FieldOff);
    if (FieldOff >= 0) {
      if (auto Bytes =
              lookupConstFieldBound(Base, uint64_t(FieldOff), F, ObjFields))
        return ConstBound{*Bytes, BoundSource::FieldLoad};
    }
    return std::nullopt;
  }
  if (auto *Sel = dyn_cast<SelectInst>(V)) {
    bool TNull = isa<ConstantPointerNull>(Sel->getTrueValue());
    bool ENull = isa<ConstantPointerNull>(Sel->getFalseValue());
    if (TNull && ENull)
      return std::nullopt;
    if (TNull)
      return computeConstBound(Sel->getFalseValue(), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1);
    if (ENull)
      return computeConstBound(Sel->getTrueValue(), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1);
    auto T = computeConstBound(Sel->getTrueValue(), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1);
    auto E = computeConstBound(Sel->getFalseValue(), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1);
    if (!T || !E)
      return std::nullopt;
    return ConstBound{std::min(T->RemBytes, E->RemBytes),
                      mergeSource(T->Src, E->Src)};
  }
  if (auto *PN = dyn_cast<PHINode>(V)) {
    if (PN->getNumIncomingValues() == 0 || PN->getNumIncomingValues() > 16)
      return std::nullopt;
    std::optional<ConstBound> Acc;
    for (unsigned I = 0, E = PN->getNumIncomingValues(); I != E; ++I) {
      const Value *Inc = PN->getIncomingValue(I);
      if (isa<ConstantPointerNull>(Inc))
        continue;
      auto Arm =
          computeConstBound(Inc, F, DL, DT, InferredRet, Visited, ObjFields, Depth + 1);
      if (!Arm)
        return std::nullopt;
      if (!Acc)
        Acc = *Arm;
      else {
        Acc->RemBytes = std::min(Acc->RemBytes, Arm->RemBytes);
        Acc->Src = mergeSource(Acc->Src, Arm->Src);
      }
    }
    return Acc;
  }
  return std::nullopt;
}

static bool allCallersVisible(const Function &F) {
  if (F.isDeclaration() || F.isIntrinsic())
    return false;
  if (F.hasAddressTaken())
    return false;
  if (F.hasLocalLinkage())
    return true;
  if (ClosedWorldLTO && (F.hasHiddenVisibility() || F.isDSOLocal()) &&
      F.getName() != "main")
    return true;
  return false;
}

static bool hasNonInferredProvedSpan(AttributeSet AS) {
  Attribute A = AS.getAttribute(memannot::SpanAttr);
  if (!A.isValid() || !A.isStringAttribute())
    return false;
  StringRef V = A.getValueAsString();
  if (auto SF = memannot::parseSpan(V))
    return SF->Status == memannot::FS_Proved &&
           SF->Origin != memannot::FO_Infer &&
           SF->Origin != memannot::FO_Caller;
  if (auto Rs = memannot::parseSpanRels(V)) {
    for (const auto &R : *Rs)
      if (R.Status == memannot::FS_Proved && R.Origin != memannot::FO_Infer &&
          R.Origin != memannot::FO_Caller)
        return true;
  }
  return false;
}


//===----------------------------------------------------------------------===//
// Part 2: Opaque-Pointer-Safe Struct-Field Contract Inference
//===----------------------------------------------------------------------===//

static bool hasNonInferredProvedFields(AttributeSet AS) {
  Attribute A = AS.getAttribute(memannot::FieldsAttr);
  if (!A.isValid() || !A.isStringAttribute())
    return false;
  SmallVector<memannot::FieldItem, 4> Items;
  if (!memannot::parseFieldItems(A.getValueAsString(), Items))
    return false;
  for (const auto &It : Items)
    if (It.Status == memannot::FS_Proved && It.Origin != memannot::FO_Infer &&
        It.Origin != memannot::FO_Caller)
      return true;
  return false;
}

// Flatten a Constant initializer into (byte_offset, Constant*) leaf entries
// for pointer and integer fields.
static void collectConstInitFields(
    const Constant *C, uint64_t BaseOff, const DataLayout &DL,
    DenseMap<uint64_t, const Constant *> &Out, unsigned Depth = 0) {
  if (!C || Depth > 8 || isa<ConstantAggregateZero>(C) || isa<UndefValue>(C))
    return;
  Type *Ty = C->getType();
  if (Ty->isPointerTy() || Ty->isIntegerTy()) {
    Out[BaseOff] = C;
    return;
  }
  if (auto *ST = dyn_cast<StructType>(Ty)) {
    const StructLayout *SL = DL.getStructLayout(ST);
    for (unsigned I = 0, E = ST->getNumElements(); I != E; ++I) {
      if (const Constant *Elem = C->getAggregateElement(I))
        collectConstInitFields(Elem, BaseOff + SL->getElementOffset(I), DL, Out,
                               Depth + 1);
    }
    return;
  }
  if (auto *AT = dyn_cast<ArrayType>(Ty)) {
    uint64_t N = AT->getNumElements();
    if (N > 64)
      return; // skip large tables
    TypeSize ETS = DL.getTypeAllocSize(AT->getElementType());
    if (ETS.isScalable())
      return;
    uint64_t Stride = ETS.getFixedValue();
    for (uint64_t I = 0; I < N; ++I) {
      if (const Constant *Elem = C->getAggregateElement(I))
        collectConstInitFields(Elem, BaseOff + I * Stride, DL, Out, Depth + 1);
    }
  }
}

// Constant byte bound of a Constant pointer expression (global / GEP of global).
static std::optional<uint64_t> evalConstPtrBound(const Constant *C,
                                                 const DataLayout &DL) {
  if (!C || !C->getType()->isPointerTy() || isa<ConstantPointerNull>(C))
    return std::nullopt;
  int64_t Off = 0;
  const Value *Root = stripConstGepAndCasts(C, DL, Off);
  if (Off < 0)
    return std::nullopt;
  auto *GV = dyn_cast<GlobalVariable>(Root);
  if (!GV || GV->isDeclaration() || GV->isInterposable() ||
      !GV->getValueType()->isSized())
    return std::nullopt;
  TypeSize TS = DL.getTypeAllocSize(GV->getValueType());
  if (TS.isScalable())
    return std::nullopt;
  uint64_t Sz = TS.getFixedValue();
  if (uint64_t(Off) >= Sz)
    return std::nullopt;
  return Sz - uint64_t(Off);
}

struct FieldStoreRec {
  const StoreInst *SI;
  uint64_t Off;
  uint64_t Size;
};

struct ObjectWriteSummary {
  bool Escaped = false;
  bool ClobberedAll = false;
  bool ZeroInited = false; // e.g., calloc or memset 0
  SmallVector<FieldStoreRec, 8> Stores;
  SmallVector<std::pair<uint64_t, uint64_t>, 4> ClobberedRanges; // [Lo, Hi)

  bool isOffsetClobbered(uint64_t Off, uint64_t Size) const {
    if (Escaped || ClobberedAll)
      return true;
    uint64_t Hi = Off + Size;
    for (auto [CLo, CHi] : ClobberedRanges)
      if (Off < CHi && CLo < Hi)
        return true;
    // Also reject if any store partially overlaps [Off, Hi) without exact match.
    for (const auto &Rec : Stores) {
      uint64_t RHi = Rec.Off + Rec.Size;
      if (Off < RHi && Rec.Off < Hi && (Rec.Off != Off || Rec.Size != Size))
        return true;
    }
    return false;
  }
};

// Trace all uses of object root R (GlobalVariable, AllocaInst, or CallBase)
// transitively through constant GEPs, casts, PHIs/selects, direct calls to
// defined functions, and returns from functions whose callers are all visible.
// Returns false if R escapes to unknown code/memory.
static void collectObjectWrites(const Value *Root, bool IsConstGlobal,
                                const DataLayout &DL, ObjectWriteSummary &Sum) {
  if (IsConstGlobal)
    return; // Constant globals can never be mutated.

  struct WorkItem {
    const Value *V;
    int64_t Off;
  };
  SmallVector<WorkItem, 32> Work;
  DenseMap<const Value *, int64_t> Seen;
  Work.push_back({Root, 0});
  Seen[Root] = 0;

  constexpr unsigned MaxVisited = 1024;
  while (!Work.empty()) {
    if (Seen.size() > MaxVisited) {
      Sum.Escaped = true;
      return;
    }
    auto [V, Off] = Work.pop_back_val();

    for (const Use &U : V->uses()) {
      const User *Usr = U.getUser();
      if (isa<LoadInst>(Usr) || isa<ICmpInst>(Usr))
        continue;

      if (auto *Op = dyn_cast<Operator>(Usr)) {
        if (Op->getOpcode() == Instruction::BitCast ||
            Op->getOpcode() == Instruction::AddrSpaceCast) {
          auto [It, Ins] = Seen.try_emplace(Usr, Off);
          if (Ins)
            Work.push_back({Usr, Off});
          else if (It->second != Off)
            Sum.ClobberedAll = true;
          continue;
        }
      }

      if (auto *GEP = dyn_cast<GEPOperator>(Usr)) {
        if (U.getOperandNo() != 0)
          continue;
        APInt Delta(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
        if (GEP->accumulateConstantOffset(DL, Delta)) {
          int64_t NewOff = Off + Delta.getSExtValue();
          auto [It, Ins] = Seen.try_emplace(Usr, NewOff);
          if (Ins)
            Work.push_back({Usr, NewOff});
          else if (It->second != NewOff)
            Sum.ClobberedAll = true;
        } else {
          // Dynamic-offset GEP: safe only if every derived use is read-only.
          SmallVector<const Value *, 8> DynW{GEP};
          SmallPtrSet<const Value *, 16> DynSeen{GEP};
          while (!DynW.empty()) {
            const Value *DV = DynW.pop_back_val();
            for (const Use &DU : DV->uses()) {
              const User *DUsr = DU.getUser();
              if (isa<LoadInst>(DUsr) || isa<ICmpInst>(DUsr))
                continue;
              if (auto *DGEP = dyn_cast<GEPOperator>(DUsr)) {
                if (DynSeen.insert(DGEP).second)
                  DynW.push_back(DGEP);
                continue;
              }
              Sum.ClobberedAll = true;
              break;
            }
            if (Sum.ClobberedAll)
              break;
          }
        }
        continue;
      }

      if (isa<PHINode>(Usr) || isa<SelectInst>(Usr)) {
        auto [It, Ins] = Seen.try_emplace(Usr, Off);
        if (Ins)
          Work.push_back({Usr, Off});
        else if (It->second != Off)
          Sum.ClobberedAll = true;
        continue;
      }

      if (auto *SI = dyn_cast<StoreInst>(Usr)) {
        if (U.getOperandNo() == 0) {
          // Address of Root stored into memory -> escaped.
          Sum.Escaped = true;
          return;
        }
        if (Off < 0) {
          Sum.ClobberedAll = true;
          continue;
        }
        TypeSize TS = DL.getTypeStoreSize(SI->getValueOperand()->getType());
        if (TS.isScalable()) {
          Sum.ClobberedAll = true;
          continue;
        }
        Sum.Stores.push_back({SI, uint64_t(Off), TS.getFixedValue()});
        continue;
      }

      if (auto *MSI = dyn_cast<MemSetInst>(Usr)) {
        if (U.getOperandNo() != 0)
          continue;
        bool IsZero = false;
        if (auto *CI = dyn_cast<ConstantInt>(MSI->getValue()))
          IsZero = CI->isZero();
        if (IsZero) {
          Sum.ZeroInited = true;
          continue; // Zeroing sets pointer fields to null and len fields to 0.
        }
        if (Off >= 0) {
          if (auto *LC = dyn_cast<ConstantInt>(MSI->getLength())) {
            Sum.ClobberedRanges.push_back(
                {uint64_t(Off), uint64_t(Off) + LC->getZExtValue()});
            continue;
          }
        }
        Sum.ClobberedAll = true;
        continue;
      }

      if (auto *MTI = dyn_cast<MemTransferInst>(Usr)) {
        if (U.getOperandNo() == 1)
          continue; // Source of memcpy/memmove is read-only.
        if (Off >= 0) {
          if (auto *LC = dyn_cast<ConstantInt>(MTI->getLength())) {
            Sum.ClobberedRanges.push_back(
                {uint64_t(Off), uint64_t(Off) + LC->getZExtValue()});
            continue;
          }
        }
        Sum.ClobberedAll = true;
        continue;
      }

      if (auto *II = dyn_cast<IntrinsicInst>(Usr)) {
        switch (II->getIntrinsicID()) {
        case Intrinsic::lifetime_start:
        case Intrinsic::lifetime_end:
        case Intrinsic::cheri_cap_address_get:
        case Intrinsic::cheri_cap_diff:
        case Intrinsic::cheri_cap_length_get:
        case Intrinsic::cheri_cap_base_get:
          continue;
        case Intrinsic::cheri_cap_bounds_set:
          if (U.getOperandNo() == 0) {
            auto [It, Ins] = Seen.try_emplace(Usr, Off);
            if (Ins)
              Work.push_back({Usr, Off});
            else if (It->second != Off)
              Sum.ClobberedAll = true;
            continue;
          }
          break;
        default:
          break;
        }
        Sum.Escaped = true;
        return;
      }

      if (auto *CB = dyn_cast<CallBase>(Usr)) {
        const Function *Callee = CB->getCalledFunction();
        unsigned ArgIdx = U.getOperandNo();
        if (!Callee || Callee->isDeclaration() || Callee->isVarArg() ||
            ArgIdx >= Callee->arg_size()) {
          Sum.Escaped = true;
          return;
        }
        const Argument *Param = Callee->getArg(ArgIdx);
        auto [It, Ins] = Seen.try_emplace(Param, Off);
        if (Ins)
          Work.push_back({Param, Off});
        else if (It->second != Off)
          Sum.ClobberedAll = true;
        continue;
      }

      if (auto *RI = dyn_cast<ReturnInst>(Usr)) {
        const Function *RetFn = RI->getFunction();
        if (!allCallersVisible(*RetFn)) {
          Sum.Escaped = true;
          return;
        }
        for (const User *FU : RetFn->users()) {
          auto *Call = dyn_cast<CallBase>(FU);
          if (!Call || Call->getCalledFunction() != RetFn) {
            Sum.Escaped = true;
            return;
          }
          auto [It, Ins] = Seen.try_emplace(Call, Off);
          if (Ins)
            Work.push_back({Call, Off});
          else if (It->second != Off)
            Sum.ClobberedAll = true;
        }
        continue;
      }

      // Any other user (ptrtoint, atomic, constant expr, etc.): conservative.
      Sum.Escaped = true;
      return;
    }
  }
}

// Extract (ByteSizeExpr or (LenVal, ElemSize)) of a pointer value stored into
// a struct field, for proving (ptr, len) and (ptr, end) field pairs.
struct StoredAllocSize {
  const Value *ByteSz = nullptr; // non-null if exact byte size Value known
  const Value *Count = nullptr;  // non-null if Count * ElemSize known
  uint64_t ElemSize = 1;
  std::optional<uint64_t> ConstBytes;
};

static std::optional<StoredAllocSize>
getStoredPtrAllocSize(const Value *PtrVal, const Function &F,
                      const DataLayout &DL, const DominatorTree &DT,
                      const DenseMap<const Function *, RetSizeExpr> &InferredRet,
                      const ObjFieldMap *ObjFields) {
  PtrVal = PtrVal->stripPointerCasts();
  if (auto *CB = dyn_cast<CallBase>(PtrVal)) {
    auto E = getCallRetSizeExpr(CB, InferredRet);
    if (!E)
      return std::nullopt;
    StoredAllocSize S;
    if (E->K == RetSizeExpr::K_Const) {
      S.ConstBytes = E->C;
      return S;
    }
    if (E->K == RetSizeExpr::K_Arg && E->Idx < CB->arg_size()) {
      const Value *ArgV = CB->getArgOperand(E->Idx);
      S.ByteSz = ArgV;
      S.Count = ArgV;
      S.ElemSize = 1;
      if (auto *CI = dyn_cast<ConstantInt>(ArgV)) {
        if (CI->getBitWidth() <= 64)
          S.ConstBytes = CI->getZExtValue();
      } else {
        // Check if ArgV = nuw mul Count, C (or shl nuw Count, K).
        const Value *X = nullptr;
        const APInt *C = nullptr;
        if (match(ArgV, m_NUWMul(m_Value(X), m_APInt(C))) &&
            C->getActiveBits() <= 32 && !C->isZero()) {
          S.Count = X;
          S.ElemSize = C->getZExtValue();
        } else if (match(ArgV, m_NUWShl(m_Value(X), m_APInt(C))) &&
                   C->ult(32)) {
          S.Count = X;
          S.ElemSize = uint64_t(1) << C->getZExtValue();
        }
      }
      return S;
    }
    if (E->K == RetSizeExpr::K_ArgMulArg && E->Idx < CB->arg_size() &&
        E->Idx2 < CB->arg_size()) {
      const Value *A0 = CB->getArgOperand(E->Idx);
      const Value *A1 = CB->getArgOperand(E->Idx2);
      if (auto *C1 = dyn_cast<ConstantInt>(A1);
          C1 && C1->getValue().getActiveBits() <= 32 && !C1->isZero()) {
        S.Count = A0;
        S.ElemSize = C1->getZExtValue();
        if (auto *C0 = dyn_cast<ConstantInt>(A0);
            C0 && C0->getBitWidth() <= 64)
          S.ConstBytes = safeMul(C0->getZExtValue(), S.ElemSize);
        return S;
      }
      if (auto *C0 = dyn_cast<ConstantInt>(A0);
          C0 && C0->getValue().getActiveBits() <= 32 && !C0->isZero()) {
        S.Count = A1;
        S.ElemSize = C0->getZExtValue();
        return S;
      }
    }
    return std::nullopt;
  }
  SmallPtrSet<const Value *, 16> Visited;
  if (auto B = computeConstBound(PtrVal, F, DL, DT, InferredRet, Visited,
                                 ObjFields)) {
    StoredAllocSize S;
    S.ConstBytes = B->RemBytes;
    return S;
  }
  return std::nullopt;
}

static const Value *stripSimpleIntCasts(const Value *V) {
  while (V) {
    if (auto *CI = dyn_cast<CastInst>(V)) {
      if (CI->getOpcode() == Instruction::ZExt ||
          CI->getOpcode() == Instruction::SExt ||
          CI->getOpcode() == Instruction::Trunc) {
        V = CI->getOperand(0);
        continue;
      }
    }
    if (auto *II = dyn_cast<IntrinsicInst>(V)) {
      if (II->getIntrinsicID() == Intrinsic::cheri_cap_address_get) {
        V = II->getArgOperand(0);
        continue;
      }
    }
    break;
  }
  return V;
}

// Analyze one object root R and infer all proved FieldItems (FK_Const,
// FK_LenField, FK_EndField).
static void inferFieldsForObject(
    const Value *Root, const DataLayout &DL,
    function_ref<const DominatorTree &(const Function &)> getDT,
    const DenseMap<const Function *, RetSizeExpr> &InferredRet,
    const ObjFieldMap &CurObjFields,
    SmallVectorImpl<memannot::FieldItem> &Out) {
  Out.clear();
  auto *GV = dyn_cast<GlobalVariable>(Root);
  bool IsConstGlobal = GV && GV->isConstant();

  DenseMap<uint64_t, const Constant *> InitFields;
  if (GV && GV->hasInitializer())
    collectConstInitFields(GV->getInitializer(), 0, DL, InitFields);

  ObjectWriteSummary Sum;
  collectObjectWrites(Root, IsConstGlobal, DL, Sum);
  if (Sum.Escaped || Sum.ClobberedAll)
    return;

  // Group stores by offset.
  DenseMap<uint64_t, SmallVector<FieldStoreRec, 4>> ByOff;
  SmallVector<uint64_t, 8> AllOffs;
  for (const auto &Rec : Sum.Stores) {
    auto &Vec = ByOff[Rec.Off];
    if (Vec.empty())
      AllOffs.push_back(Rec.Off);
    Vec.push_back(Rec);
  }
  for (auto &[Off, C] : InitFields) {
    if (!ByOff.count(Off))
      AllOffs.push_back(Off);
  }
  llvm::sort(AllOffs);

  uint64_t PtrSize = DL.getPointerSize(Root->getType()->getPointerAddressSpace());

  // 1. Constant-size pointer fields (FK_Const).
  for (uint64_t Off : AllOffs) {
    if (Sum.isOffsetClobbered(Off, PtrSize))
      continue;
    bool AllPtr = true;
    bool AnyNonNull = false;
    bool OrNull = Sum.ZeroInited;
    uint64_t MinBytes = std::numeric_limits<uint64_t>::max();

    auto InitIt = InitFields.find(Off);
    if (InitIt != InitFields.end()) {
      const Constant *IC = InitIt->second;
      if (!IC->getType()->isPointerTy()) {
        AllPtr = false;
      } else if (isa<ConstantPointerNull>(IC)) {
        OrNull = true;
      } else if (auto B = evalConstPtrBound(IC, DL)) {
        AnyNonNull = true;
        MinBytes = std::min(MinBytes, *B);
      } else {
        AllPtr = false;
      }
    } else if (GV) {
      // Zero-initialized global field starts as null.
      OrNull = true;
    }

    auto StIt = ByOff.find(Off);
    if (AllPtr && StIt != ByOff.end()) {
      for (const auto &Rec : StIt->second) {
        const Value *Val = Rec.SI->getValueOperand();
        if (!Val->getType()->isPointerTy()) {
          AllPtr = false;
          break;
        }
        if (isa<ConstantPointerNull>(Val)) {
          OrNull = true;
          continue;
        }
        const Function *SF = Rec.SI->getFunction();
        SmallPtrSet<const Value *, 16> Visited;
        auto B = computeConstBound(Val, *SF, DL, getDT(*SF), InferredRet,
                                   Visited, &CurObjFields);
        if (!B || B->RemBytes == 0) {
          AllPtr = false;
          break;
        }
        AnyNonNull = true;
        MinBytes = std::min(MinBytes, B->RemBytes);
      }
    }

    if (AllPtr && AnyNonNull &&
        MinBytes < std::numeric_limits<uint64_t>::max()) {
      memannot::FieldItem It;
      It.K = memannot::FieldItem::FK_Const;
      It.PtrOff = Off;
      It.Val = MinBytes;
      It.ElemSize = 1;
      It.OrNull = OrNull;
      It.Status = memannot::FS_Proved;
      It.Origin = memannot::FO_Infer;
      Out.push_back(It);
    }
  }

  // 2. Pointer + length (FK_LenField) and pointer + end (FK_EndField) pairs.
  // Collect candidate pointer offsets and non-clobbered sibling offsets.
  SmallVector<uint64_t, 8> PtrOffs;
  for (uint64_t Off : AllOffs) {
    if (Sum.isOffsetClobbered(Off, PtrSize))
      continue;
    bool IsPtr = false;
    if (auto It = ByOff.find(Off); It != ByOff.end()) {
      IsPtr = llvm::all_of(It->second, [](const FieldStoreRec &R) {
        return R.SI->getValueOperand()->getType()->isPointerTy();
      });
    } else if (auto It = InitFields.find(Off); It != InitFields.end()) {
      IsPtr = It->second->getType()->isPointerTy();
    }
    if (IsPtr)
      PtrOffs.push_back(Off);
  }

  for (uint64_t POff : PtrOffs) {
    auto PStIt = ByOff.find(POff);
    // Check constant-global (ptr, len) pairs too!
    for (uint64_t LOff : AllOffs) {
      if (LOff == POff)
        continue;
      auto LStIt = ByOff.find(LOff);
      // Determine type/size of LOff.
      uint64_t LSize = 0;
      bool LIsInt = false, LIsPtr = false;
      if (LStIt != ByOff.end() && !LStIt->second.empty()) {
        LSize = LStIt->second.front().Size;
        Type *LTy = LStIt->second.front().SI->getValueOperand()->getType();
        LIsInt = LTy->isIntegerTy();
        LIsPtr = LTy->isPointerTy();
        if (!llvm::all_of(LStIt->second, [&](const FieldStoreRec &R) {
              return R.Size == LSize &&
                     R.SI->getValueOperand()->getType() == LTy;
            }))
          continue;
      } else if (auto It = InitFields.find(LOff); It != InitFields.end()) {
        Type *LTy = It->second->getType();
        LIsInt = LTy->isIntegerTy();
        LIsPtr = LTy->isPointerTy();
        TypeSize TS = DL.getTypeStoreSize(LTy);
        if (TS.isScalable())
          continue;
        LSize = TS.getFixedValue();
      } else {
        continue;
      }
      if (Sum.isOffsetClobbered(LOff, LSize))
        continue;

      // Case 2a: (ptr, len) integer pair
      if (LIsInt) {
        bool Ok = true;
        bool AnyPair = false;
        bool OrNull = Sum.ZeroInited;
        std::optional<uint64_t> AgreedEsz;

        // Check global initializer pair if present.
        auto PInit = InitFields.find(POff);
        auto LInit = InitFields.find(LOff);
        if (LInit != InitFields.end()) {
          if (auto *LCI = dyn_cast<ConstantInt>(LInit->second)) {
            if (!LCI->isZero()) {
              if (PInit == InitFields.end()) {
                Ok = false;
              } else if (auto PB = evalConstPtrBound(PInit->second, DL)) {
                uint64_t Dist = POff > LOff ? POff - LOff : LOff - POff;
                uint64_t LV = LCI->getBitWidth() <= 64 ? LCI->getZExtValue() : 0;
                if (LCI->getBitWidth() <= 64 && Dist <= 24 &&
                    (LV == *PB || LV + 1 == *PB)) {
                  AnyPair = true;
                  AgreedEsz = 1;
                } else {
                  Ok = false;
                }
              } else {
                Ok = false;
              }
            }
          } else {
            Ok = false;
          }
        }

        // Check every store to POff and LOff.
        SmallPtrSet<const StoreInst *, 8> PairedLenStores;
        if (Ok && PStIt != ByOff.end()) {
          for (const auto &PRec : PStIt->second) {
            const Value *PVal = PRec.SI->getValueOperand();
            const BasicBlock *BB = PRec.SI->getParent();
            const Function *SF = PRec.SI->getFunction();
            if (isa<ConstantPointerNull>(PVal)) {
              OrNull = true;
              continue;
            }
            auto ASz = getStoredPtrAllocSize(PVal, *SF, DL, getDT(*SF),
                                             InferredRet, &CurObjFields);
            if (!ASz) {
              Ok = false;
              break;
            }
            // Find a matching LOff store in the same function (dominating or
            // dominated in the same basic block / init sequence).
            bool MatchedThis = false;
            if (LStIt != ByOff.end()) {
              for (const auto &LRec : LStIt->second) {
                if (LRec.SI->getFunction() != SF)
                  continue;
                if (LRec.SI->getParent() != BB &&
                    !getDT(*SF).dominates(LRec.SI->getParent(), BB) &&
                    !getDT(*SF).dominates(BB, LRec.SI->getParent()))
                  continue;
                const Value *LVal = LRec.SI->getValueOperand();
                const Value *LS = stripSimpleIntCasts(LVal);
                if (ASz->Count && stripSimpleIntCasts(ASz->Count) == LS) {
                  if (!AgreedEsz)
                    AgreedEsz = ASz->ElemSize;
                  else if (*AgreedEsz != ASz->ElemSize)
                    continue;
                  PairedLenStores.insert(LRec.SI);
                  MatchedThis = true;
                  AnyPair = true;
                  break;
                }
                if (ASz->ByteSz && stripSimpleIntCasts(ASz->ByteSz) == LS) {
                  if (!AgreedEsz)
                    AgreedEsz = 1;
                  else if (*AgreedEsz != 1)
                    continue;
                  PairedLenStores.insert(LRec.SI);
                  MatchedThis = true;
                  AnyPair = true;
                  break;
                }
                if (ASz->ConstBytes) {
                  uint64_t Dist = POff > LOff ? POff - LOff : LOff - POff;
                  if (auto *LCI = dyn_cast<ConstantInt>(LVal);
                      LCI && LCI->getBitWidth() <= 64 && Dist <= 24) {
                    uint64_t E = AgreedEsz.value_or(1);
                    if (auto Need = safeMul(LCI->getZExtValue(), E);
                        Need && (*Need == *ASz->ConstBytes ||
                                 *Need + 1 == *ASz->ConstBytes)) {
                      AgreedEsz = E;
                      PairedLenStores.insert(LRec.SI);
                      MatchedThis = true;
                      AnyPair = true;
                      break;
                    }
                  }
                }
              }
            }
            if (!MatchedThis) {
              Ok = false;
              break;
            }
          }
        }

        // Every unpaired store to LOff must store constant 0.
        if (Ok && LStIt != ByOff.end()) {
          for (const auto &LRec : LStIt->second) {
            if (PairedLenStores.count(LRec.SI))
              continue;
            if (auto *LCI = dyn_cast<ConstantInt>(LRec.SI->getValueOperand());
                LCI && LCI->isZero())
              continue;
            Ok = false;
            break;
          }
        }

        if (Ok && AnyPair && AgreedEsz) {
          memannot::FieldItem It;
          It.K = memannot::FieldItem::FK_LenField;
          It.PtrOff = POff;
          It.Val = LOff;
          It.ElemSize = *AgreedEsz;
          It.OrNull = OrNull;
          It.Status = memannot::FS_Proved;
          It.Origin = memannot::FO_Infer;
          Out.push_back(It);
        }
      }

      // Case 2b: (ptr, end) pointer pair (e.g. buf->start = p; buf->end = p + sz)
      if (LIsPtr && PStIt != ByOff.end() && LStIt != ByOff.end()) {
        bool Ok = true;
        bool AnyPair = false;
        bool OrNull = Sum.ZeroInited;
        SmallPtrSet<const StoreInst *, 8> PairedEndStores;

        for (const auto &PRec : PStIt->second) {
          const Value *PVal = PRec.SI->getValueOperand();
          const Function *SF = PRec.SI->getFunction();
          const BasicBlock *BB = PRec.SI->getParent();
          if (isa<ConstantPointerNull>(PVal)) {
            OrNull = true;
            continue;
          }
          auto ASz = getStoredPtrAllocSize(PVal, *SF, DL, getDT(*SF),
                                           InferredRet, &CurObjFields);
          if (!ASz || (!ASz->ByteSz && !ASz->ConstBytes)) {
            Ok = false;
            break;
          }
          bool MatchedThis = false;
          for (const auto &ERec : LStIt->second) {
            if (ERec.SI->getFunction() != SF)
              continue;
            if (ERec.SI->getParent() != BB &&
                !getDT(*SF).dominates(ERec.SI->getParent(), BB) &&
                !getDT(*SF).dominates(BB, ERec.SI->getParent()))
              continue;
            const Value *EVal = ERec.SI->getValueOperand();
            if (ASz->ByteSz && matchPtrAdvance(EVal, PVal, ASz->ByteSz, DL)) {
              PairedEndStores.insert(ERec.SI);
              MatchedThis = true;
              AnyPair = true;
              break;
            }
            if (ASz->ConstBytes) {
              int64_t EOff = 0;
              const Value *ERoot = stripConstGepAndCasts(EVal, DL, EOff);
              if (ERoot == PVal && EOff >= 0 &&
                  uint64_t(EOff) <= *ASz->ConstBytes) {
                PairedEndStores.insert(ERec.SI);
                MatchedThis = true;
                AnyPair = true;
                break;
              }
            }
          }
          if (!MatchedThis) {
            Ok = false;
            break;
          }
        }
        if (Ok) {
          for (const auto &ERec : LStIt->second) {
            if (PairedEndStores.count(ERec.SI))
              continue;
            if (isa<ConstantPointerNull>(ERec.SI->getValueOperand()))
              continue;
            Ok = false;
            break;
          }
        }
        if (Ok && AnyPair) {
          memannot::FieldItem It;
          It.K = memannot::FieldItem::FK_EndField;
          It.PtrOff = POff;
          It.Val = LOff;
          It.ElemSize = 1;
          It.OrNull = OrNull;
          It.Status = memannot::FS_Proved;
          It.Origin = memannot::FO_Infer;
          Out.push_back(It);
        }
      }
    }
  }

  // Cap to 32 items for compact attributes.
  if (Out.size() > 32)
    Out.resize(32);
}

// Get proved FieldItems carried by a pointer Value V inside function F
// (from ObjFields or from proved "mem.fields" attributes on Argument / CallBase).
static bool getProvedFieldItems(const Value *V, const Function &F,
                                const DataLayout &DL,
                                const ObjFieldMap &ObjFields,
                                SmallVectorImpl<memannot::FieldItem> &Out) {
  Out.clear();
  int64_t Off = 0;
  const Value *Base = stripConstGepAndCasts(V, DL, Off);
  if (Off != 0)
    return false;
  auto It = ObjFields.find(Base);
  if (It != ObjFields.end() && !It->second.empty()) {
    Out.append(It->second.begin(), It->second.end());
    return true;
  }
  Attribute A;
  if (auto *Arg = dyn_cast<Argument>(Base)) {
    if (Arg->getParent() == &F)
      A = F.getAttributes().getParamAttrs(Arg->getArgNo())
              .getAttribute(memannot::FieldsAttr);
  } else if (auto *CB = dyn_cast<CallBase>(Base)) {
    if (const Function *Callee = CB->getCalledFunction())
      A = Callee->getAttributes().getRetAttrs().getAttribute(
          memannot::FieldsAttr);
    if (!A.isValid())
      A = CB->getAttributes().getRetAttrs().getAttribute(memannot::FieldsAttr);
  }
  if (A.isValid() && A.isStringAttribute()) {
    SmallVector<memannot::FieldItem, 4> Parsed;
    if (memannot::parseFieldItems(A.getValueAsString(), Parsed)) {
      for (const auto &Item : Parsed)
        if (Item.Status == memannot::FS_Proved)
          Out.push_back(Item);
      return !Out.empty();
    }
  }
  return false;
}

// Intersect two sorted/unsorted FieldItem lists (for caller->param or multi-arm
// constructor returns).
static void intersectFieldItems(ArrayRef<memannot::FieldItem> A,
                                ArrayRef<memannot::FieldItem> B,
                                SmallVectorImpl<memannot::FieldItem> &Out,
                                memannot::FactOrigin NewOrigin,
                                bool ForceOrNull) {
  Out.clear();
  for (const auto &IA : A) {
    for (const auto &IB : B) {
      if (IA.K != IB.K || IA.PtrOff != IB.PtrOff)
        continue;
      if (IA.K == memannot::FieldItem::FK_Const) {
        auto BA = safeMul(IA.Val, IA.ElemSize);
        auto BB = safeMul(IB.Val, IB.ElemSize);
        if (!BA || !BB)
          continue;
        memannot::FieldItem M = IA;
        M.Val = std::min(*BA, *BB);
        M.ElemSize = 1;
        M.OrNull = ForceOrNull || IA.OrNull || IB.OrNull;
        M.Status = memannot::FS_Proved;
        M.Origin = NewOrigin;
        Out.push_back(M);
        break;
      } else if (IA.Val == IB.Val && IA.ElemSize == IB.ElemSize) {
        memannot::FieldItem M = IA;
        M.OrNull = ForceOrNull || IA.OrNull || IB.OrNull;
        M.Status = memannot::FS_Proved;
        M.Origin = NewOrigin;
        Out.push_back(M);
        break;
      }
    }
  }
}


// Materialize an i64 byte-size Value for a RetSizeExpr using GetArg(idx).
static Value *materializeSizeValue(IRBuilder<> &B, const RetSizeExpr &E,
                                   function_ref<Value *(unsigned)> GetArg) {
  Type *I64 = B.getInt64Ty();
  auto toI64 = [&](Value *V) -> Value * {
    if (!V || !V->getType()->isIntegerTy())
      return nullptr;
    if (V->getType() == I64)
      return V;
    return B.CreateZExtOrTrunc(V, I64);
  };
  switch (E.K) {
  case RetSizeExpr::K_Const:
    return ConstantInt::get(I64, E.C);
  case RetSizeExpr::K_Arg:
    return toI64(GetArg(E.Idx));
  case RetSizeExpr::K_ArgMulConst: {
    Value *A = toI64(GetArg(E.Idx));
    if (!A)
      return nullptr;
    return B.CreateMul(A, ConstantInt::get(I64, E.C));
  }
  case RetSizeExpr::K_ArgAddConst: {
    Value *A = toI64(GetArg(E.Idx));
    if (!A)
      return nullptr;
    return B.CreateAdd(A, ConstantInt::get(I64, E.C));
  }
  case RetSizeExpr::K_ArgMulArg: {
    Value *A1 = toI64(GetArg(E.Idx));
    Value *A2 = toI64(GetArg(E.Idx2));
    if (!A1 || !A2)
      return nullptr;
    return B.CreateMul(A1, A2);
  }
  case RetSizeExpr::K_Null:
    return nullptr;
  }
  return nullptr;
}

// Emit llvm.mem.claim tightening before each non-null return of defined
// allocator F. Idempotent if the returned value is already a mem.claim.
static unsigned emitRetTightening(Function &F, const RetSizeExpr &E,
                                  bool OrNull) {
  unsigned Count = 0;
  uint64_t Flags = memannot::CK_Ret | memannot::CF_Untrusted |
                   (OrNull ? memannot::CF_Nullable : 0);
  auto GetArg = [&](unsigned Idx) -> Value * {
    return Idx < F.arg_size() ? F.getArg(Idx) : nullptr;
  };
  for (BasicBlock &BB : F) {
    auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
    if (!RI)
      continue;
    Value *RV = RI->getReturnValue();
    if (!RV || !RV->getType()->isPointerTy() ||
        isa<ConstantPointerNull>(RV) || isa<UndefValue>(RV) ||
        memannot::isMemClaim(RV))
      continue;
    IRBuilder<> B(RI);
    Value *Bytes = materializeSizeValue(B, E, GetArg);
    if (!Bytes)
      continue;
    Type *I64 = B.getInt64Ty();
    Value *Claim = B.CreateIntrinsic(
        Intrinsic::mem_claim, {RV->getType()},
        {RV, Bytes, ConstantInt::get(I64, Flags)});
    RI->setOperand(0, Claim);
    ++Count;
  }
  return Count;
}

// Emit llvm.mem.claim tightening at direct call sites of a declared (external)
// assumed allocator. Idempotent if the call already feeds a mem.claim.
static unsigned emitDeclCallTightening(const Function &Callee,
                                       const RetSizeExpr &E, bool OrNull) {
  unsigned Count = 0;
  uint64_t Flags = memannot::CK_Ret | memannot::CF_Untrusted |
                   (OrNull ? memannot::CF_Nullable : 0);
  SmallVector<CallBase *, 16> Calls;
  for (const User *U : Callee.users())
    if (auto *CB = dyn_cast<CallBase>(U))
      if (CB->getCalledFunction() == &Callee &&
          CB->getType()->isPointerTy() && !CB->use_empty())
        Calls.push_back(const_cast<CallBase *>(CB));

  for (CallBase *CB : Calls) {
    bool AlreadyClaimed = false;
    for (const User *U : CB->users())
      if (memannot::isMemClaim(U)) {
        AlreadyClaimed = true;
        break;
      }
    if (AlreadyClaimed)
      continue;

    IRBuilder<> B(CB->getContext());
    if (auto *CI = dyn_cast<CallInst>(CB)) {
      if (!CI->getNextNode())
        continue;
      B.SetInsertPoint(CI->getNextNode());
    } else if (auto *II = dyn_cast<InvokeInst>(CB)) {
      BasicBlock *ND = II->getNormalDest();
      auto IP = ND->getFirstInsertionPt();
      if (IP == ND->end())
        continue;
      B.SetInsertPoint(&*IP);
    } else {
      continue;
    }
    auto GetArg = [&](unsigned Idx) -> Value * {
      return Idx < CB->arg_size() ? CB->getArgOperand(Idx) : nullptr;
    };
    Value *Bytes = materializeSizeValue(B, E, GetArg);
    if (!Bytes)
      continue;
    Type *I64 = B.getInt64Ty();
    Value *Claim = B.CreateIntrinsic(
        Intrinsic::mem_claim, {CB->getType()},
        {CB, Bytes, ConstantInt::get(I64, Flags)});
    CB->replaceUsesWithIf(Claim, [&](Use &U) {
      auto *Inst = dyn_cast<Instruction>(U.getUser());
      return U.getUser() != Claim && (!Inst || !memannot::isMemFact(Inst));
    });
    ++Count;
  }
  return Count;
}

} // namespace

PreservedAnalyses CheriInferAllocConstPass::run(Module &M,
                                                ModuleAnalysisManager &AM) {
  const DataLayout &DL = M.getDataLayout();
  bool Changed = false;

  // Build DominatorTrees lazily per defined function.
  DenseMap<const Function *, std::unique_ptr<DominatorTree>> DTs;
  auto getDT = [&](const Function &F) -> const DominatorTree & {
    auto &Slot = DTs[&F];
    if (!Slot)
      Slot = std::make_unique<DominatorTree>(const_cast<Function &>(F));
    return *Slot;
  };

  DenseMap<const Function *, RetSizeExpr> InferredRet;
  DenseMap<const Function *, bool> InferredRetOrNull;
  SmallPtrSet<const Function *, 32> AllocatorFuncs;
  DenseMap<const Argument *, uint64_t> InferredParamBytes;
  DenseMap<const Argument *, bool> InferredParamOrNull;
  SmallPtrSet<const Function *, 16> PoolAllocFuncs;
  SmallVector<PoolInvariant, 8> PoolInvs;
  ObjFieldMap ObjFields;
  DenseMap<const Function *, SmallVector<memannot::FieldItem, 4>>
      InferredRetFields;
  DenseMap<const Argument *, SmallVector<memannot::FieldItem, 4>>
      InferredParamFields;

  // Fixed-point loop: alternate bottom-up return-size inference and top-down
  // caller->parameter contract inference.
  constexpr unsigned MaxIters = 8;
  for (unsigned Iter = 0; Iter < MaxIters; ++Iter) {
    bool Progress = false;

    // 0. Refresh pool-creator invariants from currently known allocators.
    collectPoolInvariants(M, DL, getDT, InferredRet, PoolInvs);

    // 1. Bottom-up return-size inference (including generic pool allocators).
    for (Function &F : M) {
      if (F.isDeclaration() || F.isIntrinsic() ||
          !F.getReturnType()->isPointerTy())
        continue;
      if (hasNonInferredProvedSpan(F.getAttributes().getRetAttrs()))
        continue;

      const DominatorTree &DT = getDT(F);
      bool OrNull = false;
      bool UsedPoolAlloc = false;
      bool AnyRet = false;
      std::optional<RetSizeExpr> Combined;
      for (const BasicBlock &BB : F) {
        auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
        if (!RI)
          continue;
        AnyRet = true;
        SmallPtrSet<const Value *, 16> Visited;
        auto Arm = evalPtrRetSize(RI->getReturnValue(), F, DL, DT, InferredRet,
                                  PoolInvs, &BB, OrNull, UsedPoolAlloc, Visited);
        if (!Arm) {
          Combined = std::nullopt;
          break;
        }
        if (!Combined)
          Combined = *Arm;
        else {
          Combined = mergeRetSize(*Combined, *Arm);
          if (!Combined)
            break;
        }
      }
      if (!AnyRet || !Combined || Combined->K == RetSizeExpr::K_Null)
        continue;

      auto It = InferredRet.find(&F);
      if (It == InferredRet.end() || !(It->second == *Combined) ||
          InferredRetOrNull[&F] != OrNull) {
        InferredRet[&F] = *Combined;
        InferredRetOrNull[&F] = OrNull;
        if (Combined->IsAllocator)
          AllocatorFuncs.insert(&F);
        if (UsedPoolAlloc)
          PoolAllocFuncs.insert(&F);
        std::string SpanStr = formatRetSizeSpan(
            *Combined, OrNull,
            Combined->IsAllocator ? memannot::FO_Alloc : memannot::FO_Infer);
        if (!SpanStr.empty()) {
          F.removeRetAttr(memannot::SpanAttr);
          F.addRetAttr(
              Attribute::get(M.getContext(), memannot::SpanAttr, SpanStr));
          Changed = true;
          Progress = true;
        }
      }
    }

    // 2. Top-down caller->parameter contract inference for functions whose
    //    callers are all visible.
    for (Function &F : M) {
      if (!allCallersVisible(F))
        continue;
      SmallVector<const CallBase *, 16> Calls;
      bool BadUser = false;
      for (const User *U : F.users()) {
        auto *CB = dyn_cast<CallBase>(U);
        if (!CB || CB->getCalledFunction() != &F) {
          BadUser = true;
          break;
        }
        Calls.push_back(CB);
      }
      if (BadUser || Calls.empty())
        continue;

      for (Argument &A : F.args()) {
        if (!A.getType()->isPointerTy())
          continue;
        unsigned Idx = A.getArgNo();
        if (hasNonInferredProvedSpan(F.getAttributes().getParamAttrs(Idx)))
          continue;

        bool AllOk = true;
        bool AnyNonNull = false;
        bool OrNull = false;
        uint64_t MinBytes = std::numeric_limits<uint64_t>::max();
        for (const CallBase *CB : Calls) {
          if (Idx >= CB->arg_size()) {
            AllOk = false;
            break;
          }
          const Value *Actual = CB->getArgOperand(Idx);
          if (isa<ConstantPointerNull>(Actual)) {
            OrNull = true;
            continue;
          }
          const Function *Caller = CB->getFunction();
          SmallPtrSet<const Value *, 16> Visited;
          auto B = computeConstBound(Actual, *Caller, DL, getDT(*Caller),
                                     InferredRet, Visited, &ObjFields);
          if (!B || B->RemBytes == 0) {
            AllOk = false;
            break;
          }
          AnyNonNull = true;
          MinBytes = std::min(MinBytes, B->RemBytes);
        }
        if (!AllOk || !AnyNonNull)
          continue;

        auto It = InferredParamBytes.find(&A);
        if (It == InferredParamBytes.end() || It->second != MinBytes ||
            InferredParamOrNull[&A] != OrNull) {
          InferredParamBytes[&A] = MinBytes;
          InferredParamOrNull[&A] = OrNull;
          RetSizeExpr E = RetSizeExpr::makeConst(MinBytes, /*Alloc=*/false);
          std::string SpanStr =
              formatRetSizeSpan(E, OrNull, memannot::FO_Caller);
          F.removeParamAttr(Idx, memannot::SpanAttr);
          F.addParamAttr(
              Idx, Attribute::get(M.getContext(), memannot::SpanAttr, SpanStr));
          Changed = true;
          Progress = true;
        }
      }
    }

    // 2b. Struct-field contract inference on globals, allocas, and heap
    //     allocation sites, plus constructor-return and caller->parameter
    //     "mem.fields" propagation.
    for (const GlobalVariable &GV : M.globals()) {
      if (GV.isDeclaration() || GV.isInterposable())
        continue;
      if (!GV.isConstant() && !GV.hasLocalLinkage() && !ClosedWorldLTO)
        continue;
      SmallVector<memannot::FieldItem, 4> Items;
      inferFieldsForObject(&GV, DL, getDT, InferredRet, ObjFields, Items);
      if (!Items.empty() && ObjFields[&GV] != Items) {
        ObjFields[&GV] = std::move(Items);
        Progress = true;
      }
    }
    for (Function &F : M) {
      if (F.isDeclaration() || F.isIntrinsic())
        continue;
      for (Instruction &I : instructions(F)) {
        bool Candidate = isa<AllocaInst>(&I);
        if (!Candidate) {
          if (auto *CB = dyn_cast<CallBase>(&I)) {
            if (auto E = getCallRetSizeExpr(CB, InferredRet))
              Candidate = E->IsAllocator;
          }
        }
        if (!Candidate)
          continue;
        SmallVector<memannot::FieldItem, 4> Items;
        inferFieldsForObject(&I, DL, getDT, InferredRet, ObjFields, Items);
        if (!Items.empty() && ObjFields[&I] != Items) {
          ObjFields[&I] = std::move(Items);
          Progress = true;
        }
      }
    }

    // Constructor return "mem.fields" propagation.
    for (Function &F : M) {
      if (F.isDeclaration() || F.isIntrinsic() ||
          !F.getReturnType()->isPointerTy())
        continue;
      if (hasNonInferredProvedFields(F.getAttributes().getRetAttrs()))
        continue;
      bool AnyNonNull = false;
      bool OrNull = false;
      bool AllOk = true;
      SmallVector<memannot::FieldItem, 4> Combined;
      for (const BasicBlock &BB : F) {
        auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
        if (!RI)
          continue;
        SmallVector<const Value *, 4> Arms;
        if (auto *PN = dyn_cast<PHINode>(RI->getReturnValue())) {
          for (const Value *Inc : PN->incoming_values())
            Arms.push_back(Inc);
        } else if (auto *Sel = dyn_cast<SelectInst>(RI->getReturnValue())) {
          Arms.push_back(Sel->getTrueValue());
          Arms.push_back(Sel->getFalseValue());
        } else {
          Arms.push_back(RI->getReturnValue());
        }
        for (const Value *Arm : Arms) {
          if (isa<ConstantPointerNull>(Arm)) {
            OrNull = true;
            continue;
          }
          SmallVector<memannot::FieldItem, 4> ArmItems;
          if (!getProvedFieldItems(Arm, F, DL, ObjFields, ArmItems)) {
            AllOk = false;
            break;
          }
          if (!AnyNonNull) {
            Combined = std::move(ArmItems);
            AnyNonNull = true;
          } else {
            SmallVector<memannot::FieldItem, 4> Next;
            intersectFieldItems(Combined, ArmItems, Next, memannot::FO_Infer,
                                OrNull);
            Combined = std::move(Next);
          }
          if (Combined.empty()) {
            AllOk = false;
            break;
          }
        }
        if (!AllOk)
          break;
      }
      if (!AllOk || !AnyNonNull || Combined.empty())
        continue;
      for (auto &It : Combined) {
        It.Status = memannot::FS_Proved;
        It.Origin = memannot::FO_Infer;
        if (OrNull)
          It.OrNull = true;
      }
      auto &Slot = InferredRetFields[&F];
      if (Slot != Combined) {
        Slot = Combined;
        std::string FStr = memannot::printFieldItems(Combined);
        F.removeRetAttr(memannot::FieldsAttr);
        F.addRetAttr(
            Attribute::get(M.getContext(), memannot::FieldsAttr, FStr));
        Changed = true;
        Progress = true;
      }
    }

    // Caller->parameter "mem.fields" propagation.
    for (Function &F : M) {
      if (!allCallersVisible(F))
        continue;
      SmallVector<const CallBase *, 16> Calls;
      bool BadUser = false;
      for (const User *U : F.users()) {
        auto *CB = dyn_cast<CallBase>(U);
        if (!CB || CB->getCalledFunction() != &F) {
          BadUser = true;
          break;
        }
        Calls.push_back(CB);
      }
      if (BadUser || Calls.empty())
        continue;
      for (Argument &A : F.args()) {
        if (!A.getType()->isPointerTy())
          continue;
        unsigned Idx = A.getArgNo();
        if (hasNonInferredProvedFields(F.getAttributes().getParamAttrs(Idx)))
          continue;
        bool AllOk = true;
        bool AnyNonNull = false;
        bool OrNull = false;
        SmallVector<memannot::FieldItem, 4> Combined;
        for (const CallBase *CB : Calls) {
          if (Idx >= CB->arg_size()) {
            AllOk = false;
            break;
          }
          const Value *Actual = CB->getArgOperand(Idx);
          if (isa<ConstantPointerNull>(Actual)) {
            OrNull = true;
            continue;
          }
          SmallVector<memannot::FieldItem, 4> CallItems;
          if (!getProvedFieldItems(Actual, *CB->getFunction(), DL, ObjFields,
                                   CallItems)) {
            AllOk = false;
            break;
          }
          if (!AnyNonNull) {
            Combined = std::move(CallItems);
            AnyNonNull = true;
          } else {
            SmallVector<memannot::FieldItem, 4> Next;
            intersectFieldItems(Combined, CallItems, Next, memannot::FO_Caller,
                                OrNull);
            Combined = std::move(Next);
          }
          if (Combined.empty()) {
            AllOk = false;
            break;
          }
        }
        if (!AllOk || !AnyNonNull || Combined.empty())
          continue;
        for (auto &It : Combined) {
          It.Status = memannot::FS_Proved;
          It.Origin = memannot::FO_Caller;
          if (OrNull)
            It.OrNull = true;
        }
        auto &Slot = InferredParamFields[&A];
        if (Slot != Combined) {
          Slot = Combined;
          std::string FStr = memannot::printFieldItems(Combined);
          F.removeParamAttr(Idx, memannot::FieldsAttr);
          F.addParamAttr(
              Idx, Attribute::get(M.getContext(), memannot::FieldsAttr, FStr));
          Changed = true;
          Progress = true;
        }
      }
    }

    if (!Progress)
      break;
  }

  // Strictly isolated st=assumed allocator contract propagation.
  // Assumed facts ONLY add protection (tightening); they are never inserted
  // into InferredRet, never tag !mem.alloc_inbounds, and never upgrade to
  // st=proved.
  DenseMap<const Function *, RetSizeExpr> AssumedRet;
  DenseMap<const Function *, bool> AssumedRetOrNull;
  SmallPtrSet<const Function *, 32> RootAssumedAllocs;
  SmallPtrSet<const Function *, 32> TransitiveAssumedAllocs;

  for (Function &F : M) {
    if (F.isIntrinsic() || !F.getReturnType()->isPointerTy())
      continue;
    if (InferredRet.count(&F) ||
        parseProvedSpanToExpr(F.getAttributes().getRetAttrs(), false))
      continue;
    bool OrNull = false;
    if (auto E = parseAssumedSpanToExpr(F.getAttributes().getRetAttrs(), OrNull)) {
      AssumedRet[&F] = *E;
      AssumedRetOrNull[&F] = OrNull;
      RootAssumedAllocs.insert(&F);
    }
  }

  if (!AssumedRet.empty()) {
    for (unsigned Iter = 0; Iter < MaxIters; ++Iter) {
      bool Progress = false;
      for (Function &F : M) {
        if (F.isDeclaration() || F.isIntrinsic() ||
            !F.getReturnType()->isPointerTy())
          continue;
        if (InferredRet.count(&F) || RootAssumedAllocs.count(&F) ||
            parseProvedSpanToExpr(F.getAttributes().getRetAttrs(), false))
          continue;

        const DominatorTree &DT = getDT(F);
        bool OrNull = false;
        bool UsedPoolAlloc = false;
        bool UsedAssumed = false;
        bool AnyRet = false;
        std::optional<RetSizeExpr> Combined;
        for (const BasicBlock &BB : F) {
          auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
          if (!RI)
            continue;
          AnyRet = true;
          SmallPtrSet<const Value *, 16> Visited;
          auto Arm = evalPtrRetSize(RI->getReturnValue(), F, DL, DT,
                                    InferredRet, PoolInvs, &BB, OrNull,
                                    UsedPoolAlloc, Visited, 0, &AssumedRet,
                                    &UsedAssumed);
          if (!Arm) {
            Combined = std::nullopt;
            break;
          }
          if (!Combined)
            Combined = *Arm;
          else {
            Combined = mergeRetSize(*Combined, *Arm);
            if (!Combined)
              break;
          }
        }
        if (!AnyRet || !Combined || Combined->K == RetSizeExpr::K_Null ||
            !UsedAssumed)
          continue;

        auto It = AssumedRet.find(&F);
        if (It == AssumedRet.end() || !(It->second == *Combined) ||
            AssumedRetOrNull[&F] != OrNull) {
          AssumedRet[&F] = *Combined;
          AssumedRetOrNull[&F] = OrNull;
          TransitiveAssumedAllocs.insert(&F);
          std::string SpanStr = formatRetSizeSpan(
              *Combined, OrNull, memannot::FO_Infer, memannot::FS_Assumed);
          if (!SpanStr.empty()) {
            F.removeRetAttr(memannot::SpanAttr);
            F.addRetAttr(
                Attribute::get(M.getContext(), memannot::SpanAttr, SpanStr));
            Changed = true;
            Progress = true;
          }
        }
      }
      if (!Progress)
        break;
    }
  }

  // Emit IR-level bounds tightening (llvm.mem.claim) for:
  //  (a) inferred pool/bump-pointer allocators (shared pool chunks), and
  //  (b) manual st=assumed root allocators (return-site for definitions,
  //      call-site for external declarations).
  uint64_t ModTightenPoolRet = 0;
  uint64_t ModTightenAssumedRet = 0;
  uint64_t ModTightenDeclCall = 0;
  if (TightenAllocReturns) {
    for (Function &F : M) {
      if (F.isIntrinsic() || !F.getReturnType()->isPointerTy())
        continue;
      if (!F.isDeclaration() && PoolAllocFuncs.count(&F)) {
        auto It = InferredRet.find(&F);
        if (It != InferredRet.end()) {
          unsigned N = emitRetTightening(F, It->second, InferredRetOrNull[&F]);
          if (N) {
            ModTightenPoolRet += N;
            Changed = true;
          }
        }
      }
      if (RootAssumedAllocs.count(&F)) {
        auto It = AssumedRet.find(&F);
        if (It != AssumedRet.end()) {
          if (!F.isDeclaration()) {
            unsigned N =
                emitRetTightening(F, It->second, AssumedRetOrNull[&F]);
            if (N) {
              ModTightenAssumedRet += N;
              Changed = true;
            }
          } else {
            unsigned N =
                emitDeclCallTightening(F, It->second, AssumedRetOrNull[&F]);
            if (N) {
              ModTightenDeclCall += N;
              Changed = true;
            }
          }
        }
      }
    }
  }

  // Dump newly inferred return contracts if requested.
  if (DumpInferredAllocs) {
    for (const Function &F : M) {
      auto It = AssumedRet.find(&F);
      if (It == AssumedRet.end())
        continue;
      Attribute A = F.getAttributes().getRetAttrs().getAttribute(
          memannot::SpanAttr);
      errs() << "assumed_ret: @" << F.getName()
             << (RootAssumedAllocs.count(&F) ? " [root] " : " [transitive] ")
             << (A.isValid() ? A.getValueAsString() : "") << "\n";
    }
    for (const Function &F : M) {
      auto It = InferredRet.find(&F);
      if (It == InferredRet.end())
        continue;
      Attribute A = F.getAttributes().getRetAttrs().getAttribute(
          memannot::SpanAttr);
      errs() << "inferred_ret: @" << F.getName()
             << (PoolAllocFuncs.count(&F)
                     ? " [pool] "
                     : (It->second.IsAllocator ? " [alloc] " : " [ret] "))
             << (A.isValid() ? A.getValueAsString() : "") << "\n";
    }
  }
  if (DumpInferredFields) {
    for (const GlobalVariable &GV : M.globals()) {
      auto It = ObjFields.find(&GV);
      if (It != ObjFields.end() && !It->second.empty())
        errs() << "inferred_field_global: @" << GV.getName() << " "
               << memannot::printFieldItems(It->second) << "\n";
    }
    for (const Function &F : M) {
      if (auto It = InferredRetFields.find(&F); It != InferredRetFields.end())
        errs() << "inferred_field_ret: @" << F.getName() << " "
               << memannot::printFieldItems(It->second) << "\n";
      for (const Argument &A : F.args())
        if (auto It = InferredParamFields.find(&A);
            It != InferredParamFields.end())
          errs() << "inferred_field_param: @" << F.getName() << " arg"
                 << A.getArgNo() << " "
                 << memannot::printFieldItems(It->second) << "\n";
    }
  }

  // 3. Standalone constant-size / constant-offset spatial safety proving on
  //    every load and store.
  uint64_t ModTotalLS = 0, ModProvedLS = 0;
  uint64_t ModAlloca = 0, ModGlobal = 0, ModLibc = 0, ModInfAlloc = 0;
  uint64_t ModAbiParam = 0, ModAbiRet = 0, ModFieldLoad = 0, ModMixed = 0;
  MDNode *InboundsMD = MDNode::get(M.getContext(), {});

  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    const DominatorTree &DT = getDT(F);
    for (Instruction &I : instructions(F)) {
      Value *Ptr = nullptr;
      Type *ValTy = nullptr;
      if (auto *LI = dyn_cast<LoadInst>(&I)) {
        Ptr = LI->getPointerOperand();
        ValTy = LI->getType();
      } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
        Ptr = SI->getPointerOperand();
        ValTy = SI->getValueOperand()->getType();
      } else {
        continue;
      }
      ++ModTotalLS;
      ++NumTotalLoadsStores;

      if (!ValTy->isSized())
        continue;
      TypeSize AccessTS = DL.getTypeStoreSize(ValTy);
      if (AccessTS.isScalable())
        continue;
      uint64_t AccessSize = AccessTS.getFixedValue();
      if (AccessSize == 0)
        continue;

      SmallPtrSet<const Value *, 16> Visited;
      auto B = computeConstBound(Ptr, F, DL, DT, InferredRet, Visited,
                                 &ObjFields);
      if (!B || AccessSize > B->RemBytes)
        continue;

      I.setMetadata("mem.alloc_inbounds", InboundsMD);
      Changed = true;
      ++ModProvedLS;
      ++NumProvedLoadsStores;
      switch (B->Src) {
      case BoundSource::Alloca:
        ++ModAlloca;
        ++NumProvedAlloca;
        break;
      case BoundSource::Global:
        ++ModGlobal;
        ++NumProvedGlobal;
        break;
      case BoundSource::LibcHeap:
        ++ModLibc;
        ++NumProvedLibcHeap;
        break;
      case BoundSource::InferredAlloc:
        ++ModInfAlloc;
        ++NumProvedInferredAlloc;
        break;
      case BoundSource::AbiParam:
        ++ModAbiParam;
        ++NumProvedAbiParam;
        break;
      case BoundSource::AbiReturn:
        ++ModAbiRet;
        ++NumProvedAbiRet;
        break;
      case BoundSource::FieldLoad:
        ++ModFieldLoad;
        ++NumProvedFieldLoad;
        break;
      case BoundSource::Mixed:
        ++ModMixed;
        ++NumProvedMixed;
        break;
      case BoundSource::None:
        break;
      }
    }
  }

  uint64_t ModFieldConst = 0, ModFieldPair = 0;
  auto countFieldItems = [&](ArrayRef<memannot::FieldItem> Items) {
    for (const auto &It : Items) {
      if (It.K == memannot::FieldItem::FK_Const)
        ++ModFieldConst;
      else
        ++ModFieldPair;
    }
  };
  for (const auto &KV : ObjFields)
    countFieldItems(KV.second);
  for (const auto &KV : InferredRetFields)
    countFieldItems(KV.second);
  for (const auto &KV : InferredParamFields)
    countFieldItems(KV.second);

  NumInferredAllocFuncs += AllocatorFuncs.size();
  NumInferredPoolAllocs += PoolAllocFuncs.size();
  NumInferredRetContracts += InferredRet.size();
  NumInferredParamContracts += InferredParamBytes.size();
  NumInferredFieldConst += ModFieldConst;
  NumInferredFieldPair += ModFieldPair;
  NumAssumedRootAllocs += RootAssumedAllocs.size();
  NumAssumedTransitiveAllocs += TransitiveAssumedAllocs.size();
  NumTightenPoolRet += ModTightenPoolRet;
  NumTightenAssumedRet += ModTightenAssumedRet;
  NumTightenDeclCall += ModTightenDeclCall;

  // Count direct call sites covered by pool or assumed allocators.
  uint64_t ModAssumedCalls = 0;
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    for (const Instruction &I : instructions(F)) {
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        const Function *Callee = CB->getCalledFunction();
        if (Callee && AssumedRet.count(Callee))
          ++ModAssumedCalls;
      }
    }
  }

  if (PrintAllocConstStats) {
    errs() << "cheri-infer-alloc-const: " << M.getName()
           << " alloc_funcs=" << AllocatorFuncs.size()
           << " pool_allocs=" << PoolAllocFuncs.size()
           << " ret_contracts=" << InferredRet.size()
           << " param_contracts=" << InferredParamBytes.size()
           << " field_const=" << ModFieldConst
           << " field_pair=" << ModFieldPair
           << " total_ls=" << ModTotalLS << " proved_ls=" << ModProvedLS
           << " alloca=" << ModAlloca << " global=" << ModGlobal
           << " libc_heap=" << ModLibc << " inferred_alloc=" << ModInfAlloc
           << " abi_param=" << ModAbiParam << " abi_ret=" << ModAbiRet
           << " field_load=" << ModFieldLoad
           << " mixed=" << ModMixed
           << " assumed_roots=" << RootAssumedAllocs.size()
           << " assumed_trans=" << TransitiveAssumedAllocs.size()
           << " tighten_pool_ret=" << ModTightenPoolRet
           << " tighten_assumed_ret=" << ModTightenAssumedRet
           << " tighten_decl_call=" << ModTightenDeclCall
           << " assumed_calls=" << ModAssumedCalls << "\n";
  }

  return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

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
STATISTIC(NumVarSizeStructsProved,
          "Variable-size structs (tail+len/end) inferred as st=proved");
STATISTIC(NumVarSizeStructsAssumed,
          "Variable-size structs (tail+len/end) inferred as st=assumed");
STATISTIC(NumEscapingPairsProved,
          "Escaping struct array-pointer field pairs inferred as st=proved");
STATISTIC(NumEscapingPairsAssumed,
          "Escaping struct array-pointer field pairs inferred as st=assumed");
STATISTIC(NumStructMDAnnotatedVals,
          "IR values/args annotated with !mem.struct_fields metadata");

static cl::opt<bool> PrintAllocConstStats(
    "cheri-infer-alloc-const-stats", cl::init(false), cl::Hidden,
    cl::desc("Print compact per-module summary line for cheri-infer-alloc-const"));

static cl::opt<bool> DumpInferredAllocs(
    "cheri-infer-alloc-const-dump-allocs", cl::init(false), cl::Hidden,
    cl::desc("Print each function receiving an inferred return mem.span"));

static cl::opt<bool> DebugStructPairs(
    "cheri-infer-alloc-const-debug-structs", cl::init(false), cl::Hidden,
    cl::desc("Print rejection reasons for struct var-size/pair candidates"));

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
  CallerParam,
  AbiParam,
  AbiStructParam,
  StructPtrField,
  FixedStructField,
  RangeProved,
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

using ArgByteMap = DenseMap<const Argument *, uint64_t>;

struct ModuleStructSize {
  uint64_t FixedPrefix = 0;
  uint64_t AllocSize = 0;
  bool HasFAM = false;
};

using StructSizeMap = StringMap<ModuleStructSize>;
using StructPtrFieldMap = StringMap<DenseMap<uint64_t, uint64_t>>;

static std::optional<ConstBound>
computeConstBound(const Value *V, const Function &F, const DataLayout &DL,
                  const DominatorTree &DT,
                  const DenseMap<const Function *, RetSizeExpr> &InferredRet,
                  SmallPtrSetImpl<const Value *> &Visited,
                  const ObjFieldMap *ObjFields = nullptr,
                  unsigned Depth = 0,
                  const ArgByteMap *AbiStructParamBytes = nullptr,
                  const ArgByteMap *CallerInferredParams = nullptr,
                  const StructPtrFieldMap *StructPtrFields = nullptr,
                  const StructSizeMap *StructSizes = nullptr) {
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
                               Visited, ObjFields, Depth + 1,
                               AbiStructParamBytes, CallerInferredParams,
                               StructPtrFields, StructSizes);
  }
  if (auto *GEP = dyn_cast<GEPOperator>(V)) {
    APInt Off(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
    if (!GEP->accumulateConstantOffset(DL, Off) || Off.isNegative())
      return std::nullopt;
    auto Base = computeConstBound(GEP->getPointerOperand(), F, DL, DT,
                                  InferredRet, Visited, ObjFields, Depth + 1,
                                  AbiStructParamBytes, CallerInferredParams,
                                  StructPtrFields, StructSizes);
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
    if (Expr && Expr->K == RetSizeExpr::K_Const) {
      BoundSource Src = (CallerInferredParams && CallerInferredParams->count(A))
                            ? BoundSource::CallerParam
                            : BoundSource::AbiParam;
      return ConstBound{Expr->C, Src};
    }
    if (AbiStructParamBytes) {
      if (auto It = AbiStructParamBytes->find(A);
          It != AbiStructParamBytes->end() && It->second > 0)
        return ConstBound{It->second, BoundSource::AbiStructParam};
    }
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
    if (StructPtrFields) {
      if (MDNode *MD = LI->getMetadata(memannot::StructFieldMD);
          MD && MD->getNumOperands() >= 2) {
        auto *S = dyn_cast<MDString>(MD->getOperand(0));
        auto *C = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(1));
        if (S && C && !C->isNegative()) {
          auto SIt = StructPtrFields->find(S->getString());
          if (SIt != StructPtrFields->end()) {
            auto FIt = SIt->second.find(C->getZExtValue());
            if (FIt != SIt->second.end() && FIt->second > 0)
              return ConstBound{FIt->second, BoundSource::StructPtrField};
          }
        }
      }
    }
    if (StructSizes) {
      if (MDNode *MD = LI->getMetadata(memannot::StructTypeMD);
          MD && MD->getNumOperands() >= 1) {
        if (auto *S = dyn_cast<MDString>(MD->getOperand(0))) {
          auto SIt = StructSizes->find(S->getString());
          if (SIt != StructSizes->end() && SIt->second.FixedPrefix > 0)
            return ConstBound{SIt->second.FixedPrefix,
                              BoundSource::StructPtrField};
        }
      }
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
                               Visited, ObjFields, Depth + 1,
                               AbiStructParamBytes, CallerInferredParams,
                               StructPtrFields, StructSizes);
    if (ENull)
      return computeConstBound(Sel->getTrueValue(), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1,
                               AbiStructParamBytes, CallerInferredParams,
                               StructPtrFields, StructSizes);
    auto T = computeConstBound(Sel->getTrueValue(), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1,
                               AbiStructParamBytes, CallerInferredParams,
                               StructPtrFields, StructSizes);
    auto E = computeConstBound(Sel->getFalseValue(), F, DL, DT, InferredRet,
                               Visited, ObjFields, Depth + 1,
                               AbiStructParamBytes, CallerInferredParams,
                               StructPtrFields, StructSizes);
    if (!T || !E) {
      if (StructSizes) {
        if (MDNode *MD = Sel->getMetadata(memannot::StructTypeMD);
            MD && MD->getNumOperands() >= 1) {
          if (auto *S = dyn_cast<MDString>(MD->getOperand(0))) {
            auto SIt = StructSizes->find(S->getString());
            if (SIt != StructSizes->end() && SIt->second.FixedPrefix > 0)
              return ConstBound{SIt->second.FixedPrefix,
                                BoundSource::StructPtrField};
          }
        }
      }
      return std::nullopt;
    }
    return ConstBound{std::min(T->RemBytes, E->RemBytes),
                      mergeSource(T->Src, E->Src)};
  }
  if (auto *PN = dyn_cast<PHINode>(V)) {
    if (PN->getNumIncomingValues() > 0 && PN->getNumIncomingValues() <= 16) {
      std::optional<ConstBound> Acc;
      bool AllOk = true;
      for (unsigned I = 0, E = PN->getNumIncomingValues(); I != E; ++I) {
        const Value *Inc = PN->getIncomingValue(I);
        if (Inc == PN || isa<ConstantPointerNull>(Inc))
          continue;
        auto Arm = computeConstBound(Inc, F, DL, DT, InferredRet, Visited,
                                     ObjFields, Depth + 1, AbiStructParamBytes,
                                     CallerInferredParams, StructPtrFields,
                                     StructSizes);
        if (!Arm) {
          AllOk = false;
          break;
        }
        if (!Acc)
          Acc = *Arm;
        else {
          Acc->RemBytes = std::min(Acc->RemBytes, Arm->RemBytes);
          Acc->Src = mergeSource(Acc->Src, Arm->Src);
        }
      }
      if (AllOk && Acc)
        return Acc;
    }
    if (StructSizes) {
      if (MDNode *MD = PN->getMetadata(memannot::StructTypeMD);
          MD && MD->getNumOperands() >= 1) {
        if (auto *S = dyn_cast<MDString>(MD->getOperand(0))) {
          auto SIt = StructSizes->find(S->getString());
          if (SIt != StructSizes->end() && SIt->second.FixedPrefix > 0)
            return ConstBound{SIt->second.FixedPrefix,
                              BoundSource::StructPtrField};
        }
      }
    }
    return std::nullopt;
  }
  return std::nullopt;
}

// [LLM-generated] Struct size table loaded from !cheri.struct.sizes (emitted
// pre-InstCombine by cheri-infer-struct-types) with fallback to surviving
// identified StructTypes in the module. Zero clang attributes.
static StructSizeMap loadModuleStructSizes(const Module &M,
                                                         const DataLayout &DL) {
  StringMap<ModuleStructSize> Sizes;
  auto record = [&](StringRef Name, uint64_t FixedPrefix, uint64_t AllocSize,
                    bool HasFAM) {
    auto It = Sizes.find(Name);
    if (It == Sizes.end()) {
      Sizes[Name] = {FixedPrefix, AllocSize, HasFAM};
    } else {
      It->second.FixedPrefix = std::min(It->second.FixedPrefix, FixedPrefix);
      It->second.AllocSize = std::min(It->second.AllocSize, AllocSize);
      It->second.HasFAM = It->second.HasFAM || HasFAM;
    }
  };
  if (NamedMDNode *NMD = M.getNamedMetadata(memannot::StructSizesNamedMD)) {
    for (MDNode *Op : NMD->operands()) {
      if (Op->getNumOperands() < 4)
        continue;
      auto *S = dyn_cast<MDString>(Op->getOperand(0));
      auto *FP = mdconst::dyn_extract_or_null<ConstantInt>(Op->getOperand(1));
      auto *AS = mdconst::dyn_extract_or_null<ConstantInt>(Op->getOperand(2));
      auto *HF = mdconst::dyn_extract_or_null<ConstantInt>(Op->getOperand(3));
      if (!S || !FP || !AS || !HF)
        continue;
      record(S->getString(), FP->getZExtValue(), AS->getZExtValue(),
             !HF->isZero());
    }
  }
  // Fallback for named structs still present in M (e.g. direct unit tests).
  for (StructType *ST : M.getIdentifiedStructTypes()) {
    if (!ST || !ST->hasName() || ST->isLiteral() || ST->isOpaque() ||
        !ST->isSized())
      continue;
    StringRef Name = ST->getName();
    if (!Name.starts_with("struct."))
      continue;
    while (true) {
      size_t Dot = Name.rfind('.');
      if (Dot == StringRef::npos || Dot + 1 >= Name.size())
        break;
      StringRef Tail = Name.substr(Dot + 1);
      if (Tail.empty() || !llvm::all_of(Tail, [](char C) {
            return C >= '0' && C <= '9';
          }))
        break;
      Name = Name.substr(0, Dot);
    }
    if (Name == "struct." || Name == "struct.anon" || Sizes.count(Name))
      continue;
    TypeSize TS = DL.getTypeAllocSize(ST);
    if (TS.isScalable())
      continue;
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
    record(Name, FixedPrefix, AllocSz, HasFAM);
  }
  return Sizes;
}

// [LLM-generated] Pure-IR unsigned range evaluator [Min, Max] (uint64_t).
// STRICTLY ignores !range metadata, noundef, inbounds, and all clang attrs.
struct UIntRange {
  uint64_t Min = 0;
  uint64_t Max = 0;
};

static uint64_t bitWidthMaxU64(unsigned BW) {
  if (BW == 0)
    return 0;
  if (BW >= 64)
    return std::numeric_limits<uint64_t>::max();
  return (uint64_t(1) << BW) - 1;
}

static std::optional<UIntRange>
evalPureUnsignedRange(const Value *V, const DominatorTree &DT,
                      const Instruction *At,
                      SmallPtrSetImpl<const Value *> &Visited,
                      unsigned Depth = 0);

static void tightenRangeFromDomICmps(const Value *V, UIntRange &R,
                                     bool &HasUpper, const DominatorTree &DT,
                                     const Instruction *At) {
  if (!At)
    return;
  const BasicBlock *Cur = At->getParent();
  const DomTreeNode *Node = DT.getNode(Cur);
  for (unsigned Steps = 0; Node && Steps < 8; ++Steps) {
    const DomTreeNode *IDom = Node->getIDom();
    if (!IDom)
      break;
    const BasicBlock *PredBB = IDom->getBlock();
    if (auto *BI = dyn_cast<CondBrInst>(PredBB->getTerminator())) {
      if (auto *IC = dyn_cast<ICmpInst>(BI->getCondition())) {
        bool TrueDom =
            DT.dominates(BasicBlockEdge(PredBB, BI->getSuccessor(0)), Cur);
        bool FalseDom =
            DT.dominates(BasicBlockEdge(PredBB, BI->getSuccessor(1)), Cur);
        if (TrueDom != FalseDom) {
          ICmpInst::Predicate P =
              TrueDom ? IC->getPredicate() : IC->getInversePredicate();
          const Value *LHS = IC->getOperand(0);
          const Value *RHS = IC->getOperand(1);
          const ConstantInt *CI = nullptr;
          if (LHS == V && isa<ConstantInt>(RHS)) {
            CI = cast<ConstantInt>(RHS);
          } else if (RHS == V && isa<ConstantInt>(LHS)) {
            CI = cast<ConstantInt>(LHS);
            P = ICmpInst::getSwappedPredicate(P);
          }
          if (CI && CI->getBitWidth() <= 64) {
            if (P == ICmpInst::ICMP_ULT) {
              uint64_t C = CI->getZExtValue();
              if (C > 0) {
                R.Max = HasUpper ? std::min(R.Max, C - 1) : (C - 1);
                HasUpper = true;
              }
            } else if (P == ICmpInst::ICMP_ULE) {
              uint64_t C = CI->getZExtValue();
              R.Max = HasUpper ? std::min(R.Max, C) : C;
              HasUpper = true;
            } else if (P == ICmpInst::ICMP_EQ) {
              uint64_t C = CI->getZExtValue();
              R.Min = std::max(R.Min, C);
              R.Max = HasUpper ? std::min(R.Max, C) : C;
              HasUpper = true;
            } else if (P == ICmpInst::ICMP_UGE) {
              R.Min = std::max(R.Min, CI->getZExtValue());
            } else if (P == ICmpInst::ICMP_UGT) {
              uint64_t C = CI->getZExtValue();
              if (C < std::numeric_limits<uint64_t>::max())
                R.Min = std::max(R.Min, C + 1);
            } else if (P == ICmpInst::ICMP_SLT && !CI->isNegative()) {
              uint64_t C = CI->getZExtValue();
              // Only sound for unsigned index if V is already known >= 0.
              if (C > 0 && HasUpper && R.Max < (uint64_t(1) << (CI->getBitWidth() - 1))) {
                R.Max = std::min(R.Max, C - 1);
              }
            } else if (P == ICmpInst::ICMP_SLE && !CI->isNegative()) {
              uint64_t C = CI->getZExtValue();
              if (HasUpper && R.Max < (uint64_t(1) << (CI->getBitWidth() - 1))) {
                R.Max = std::min(R.Max, C);
              }
            }
          }
        }
      }
    }
    Node = IDom;
  }
}

static std::optional<UIntRange>
evalPureUnsignedRange(const Value *V, const DominatorTree &DT,
                      const Instruction *At,
                      SmallPtrSetImpl<const Value *> &Visited,
                      unsigned Depth) {
  if (!V || Depth > 8 || !V->getType()->isIntegerTy())
    return std::nullopt;
  unsigned BW = V->getType()->getIntegerBitWidth();
  if (BW == 0 || BW > 64)
    return std::nullopt;

  if (auto *CI = dyn_cast<ConstantInt>(V)) {
    uint64_t Val = CI->getZExtValue();
    return UIntRange{Val, Val};
  }

  if (!Visited.insert(V).second)
    return std::nullopt;
  struct Guard {
    SmallPtrSetImpl<const Value *> &S;
    const Value *Val;
    ~Guard() { S.erase(Val); }
  } Pop{Visited, V};

  UIntRange R{0, bitWidthMaxU64(BW)};
  bool HasUpper = (BW <= 16); // i1..i16 naturally bounded in u64

  if (auto *ZE = dyn_cast<ZExtInst>(V)) {
    unsigned SrcBW = ZE->getSrcTy()->getIntegerBitWidth();
    uint64_t SrcMax = bitWidthMaxU64(SrcBW);
    if (auto Sub = evalPureUnsignedRange(ZE->getOperand(0), DT, At, Visited,
                                         Depth + 1)) {
      R = {Sub->Min, std::min(Sub->Max, SrcMax)};
      HasUpper = true;
    } else if (SrcBW <= 16) {
      R = {0, SrcMax};
      HasUpper = true;
    }
  } else if (auto *SE = dyn_cast<SExtInst>(V)) {
    unsigned SrcBW = SE->getSrcTy()->getIntegerBitWidth();
    if (auto Sub = evalPureUnsignedRange(SE->getOperand(0), DT, At, Visited,
                                         Depth + 1)) {
      // Only non-negative values sign-extend without becoming negative!
      uint64_t SignBit = uint64_t(1) << (SrcBW - 1);
      if (Sub->Max < SignBit) {
        R = *Sub;
        HasUpper = true;
      }
    }
  } else if (auto *TR = dyn_cast<TruncInst>(V)) {
    uint64_t DstMax = bitWidthMaxU64(BW);
    if (auto Sub = evalPureUnsignedRange(TR->getOperand(0), DT, At, Visited,
                                         Depth + 1)) {
      if (Sub->Max <= DstMax) {
        R = *Sub;
        HasUpper = true;
      } else {
        R = {0, DstMax};
        HasUpper = true;
      }
    }
  } else if (auto *BO = dyn_cast<BinaryOperator>(V)) {
    unsigned Opc = BO->getOpcode();
    const Value *Op0 = BO->getOperand(0);
    const Value *Op1 = BO->getOperand(1);
    if (Opc == Instruction::And) {
      if (auto *C1 = dyn_cast<ConstantInt>(Op1)) {
        R = {0, C1->getZExtValue()};
        HasUpper = true;
        if (auto S0 = evalPureUnsignedRange(Op0, DT, At, Visited, Depth + 1))
          R.Max = std::min(R.Max, S0->Max);
      } else if (auto *C0 = dyn_cast<ConstantInt>(Op0)) {
        R = {0, C0->getZExtValue()};
        HasUpper = true;
        if (auto S1 = evalPureUnsignedRange(Op1, DT, At, Visited, Depth + 1))
          R.Max = std::min(R.Max, S1->Max);
      }
    } else if (Opc == Instruction::LShr) {
      if (auto *C1 = dyn_cast<ConstantInt>(Op1)) {
        uint64_t Sh = C1->getZExtValue();
        if (Sh < BW) {
          uint64_t MaxShift = bitWidthMaxU64(BW) >> Sh;
          if (auto S0 = evalPureUnsignedRange(Op0, DT, At, Visited, Depth + 1))
            R = {S0->Min >> Sh, std::min(S0->Max >> Sh, MaxShift)};
          else
            R = {0, MaxShift};
          HasUpper = true;
        }
      }
    } else if (Opc == Instruction::URem) {
      if (auto *C1 = dyn_cast<ConstantInt>(Op1)) {
        uint64_t M = C1->getZExtValue();
        if (M > 0) {
          R = {0, M - 1};
          HasUpper = true;
        }
      }
    } else if (Opc == Instruction::UDiv) {
      if (auto *C1 = dyn_cast<ConstantInt>(Op1)) {
        uint64_t D = C1->getZExtValue();
        if (D > 0) {
          if (auto S0 = evalPureUnsignedRange(Op0, DT, At, Visited, Depth + 1))
            R = {S0->Min / D, S0->Max / D};
          else
            R = {0, bitWidthMaxU64(BW) / D};
          HasUpper = true;
        }
      }
    } else if (Opc == Instruction::Shl) {
      if (auto *C1 = dyn_cast<ConstantInt>(Op1)) {
        uint64_t Sh = C1->getZExtValue();
        if (Sh < BW) {
          if (auto S0 = evalPureUnsignedRange(Op0, DT, At, Visited, Depth + 1)) {
            if (S0->Max <= (bitWidthMaxU64(BW) >> Sh)) {
              R = {S0->Min << Sh, S0->Max << Sh};
              HasUpper = true;
            }
          }
        }
      }
    } else if (Opc == Instruction::Add) {
      auto S0 = evalPureUnsignedRange(Op0, DT, At, Visited, Depth + 1);
      auto S1 = evalPureUnsignedRange(Op1, DT, At, Visited, Depth + 1);
      if (S0 && S1) {
        if (auto MaxSum = safeAdd(S0->Max, S1->Max);
            MaxSum && *MaxSum <= bitWidthMaxU64(BW)) {
          R = {S0->Min + S1->Min, *MaxSum};
          HasUpper = true;
        }
      }
    } else if (Opc == Instruction::Mul) {
      auto S0 = evalPureUnsignedRange(Op0, DT, At, Visited, Depth + 1);
      auto S1 = evalPureUnsignedRange(Op1, DT, At, Visited, Depth + 1);
      if (S0 && S1) {
        if (auto MaxProd = safeMul(S0->Max, S1->Max);
            MaxProd && *MaxProd <= bitWidthMaxU64(BW)) {
          R = {S0->Min * S1->Min, *MaxProd};
          HasUpper = true;
        }
      }
    } else if (Opc == Instruction::Or) {
      auto S0 = evalPureUnsignedRange(Op0, DT, At, Visited, Depth + 1);
      auto S1 = evalPureUnsignedRange(Op1, DT, At, Visited, Depth + 1);
      if (S0 && S1) {
        if (auto MaxSum = safeAdd(S0->Max, S1->Max);
            MaxSum && *MaxSum <= bitWidthMaxU64(BW)) {
          R = {std::max(S0->Min, S1->Min), *MaxSum};
          HasUpper = true;
        }
      }
    }
  } else if (auto *Sel = dyn_cast<SelectInst>(V)) {
    auto ST = evalPureUnsignedRange(Sel->getTrueValue(), DT, At, Visited, Depth + 1);
    auto SF = evalPureUnsignedRange(Sel->getFalseValue(), DT, At, Visited, Depth + 1);
    if (ST && SF) {
      R = {std::min(ST->Min, SF->Min), std::max(ST->Max, SF->Max)};
      HasUpper = true;
    }
  } else if (auto *PN = dyn_cast<PHINode>(V)) {
    // 1. Simple bounded loop induction variable:
    //    %iv = phi [ C0, %pre ], [ %next, %latch ] where %next = add %iv, Step
    if (PN->getNumIncomingValues() == 2) {
      const ConstantInt *InitC = nullptr;
      const BinaryOperator *StepBO = nullptr;
      const BasicBlock *LatchBB = nullptr;
      for (unsigned I = 0; I < 2; ++I) {
        if (auto *C = dyn_cast<ConstantInt>(PN->getIncomingValue(I)))
          InitC = C;
        else if (auto *BO = dyn_cast<BinaryOperator>(PN->getIncomingValue(I));
                 BO && BO->getOpcode() == Instruction::Add) {
          StepBO = BO;
          LatchBB = PN->getIncomingBlock(I);
        }
      }
      if (InitC && !InitC->isNegative() && StepBO && LatchBB) {
        const ConstantInt *StepC = nullptr;
        if (StepBO->getOperand(0) == PN)
          StepC = dyn_cast<ConstantInt>(StepBO->getOperand(1));
        else if (StepBO->getOperand(1) == PN)
          StepC = dyn_cast<ConstantInt>(StepBO->getOperand(0));
        if (StepC && !StepC->isNegative() && !StepC->isZero()) {
          uint64_t C0 = InitC->getZExtValue();
          uint64_t St = StepC->getZExtValue();
          // Check latch exit condition: icmp eq/ne/ult/ule/slt/sle %next, Bound
          if (auto *BI = dyn_cast<CondBrInst>(LatchBB->getTerminator())) {
            if (auto *IC = dyn_cast<ICmpInst>(BI->getCondition())) {
              bool BackOnTrue = (BI->getSuccessor(0) == PN->getParent());
              bool BackOnFalse = (BI->getSuccessor(1) == PN->getParent());
              if (BackOnTrue != BackOnFalse) {
                ICmpInst::Predicate P =
                    BackOnTrue ? IC->getPredicate() : IC->getInversePredicate();
                const Value *Op0 = IC->getOperand(0);
                const Value *Op1 = IC->getOperand(1);
                const ConstantInt *BoundC = nullptr;
                if (Op0 == StepBO && isa<ConstantInt>(Op1))
                  BoundC = cast<ConstantInt>(Op1);
                else if (Op1 == StepBO && isa<ConstantInt>(Op0)) {
                  BoundC = cast<ConstantInt>(Op0);
                  P = ICmpInst::getSwappedPredicate(P);
                }
                if (BoundC && !BoundC->isNegative()) {
                  uint64_t B = BoundC->getZExtValue();
                  if (P == ICmpInst::ICMP_ULT || P == ICmpInst::ICMP_SLT ||
                      (P == ICmpInst::ICMP_NE && St == 1 && C0 <= B)) {
                    if (B >= St && C0 <= B - St) {
                      R = {C0, B - St};
                      HasUpper = true;
                    }
                  } else if (P == ICmpInst::ICMP_ULE || P == ICmpInst::ICMP_SLE) {
                    if (C0 <= B) {
                      R = {C0, B};
                      HasUpper = true;
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
    // 2. Non-recursive PHI union
    if (!HasUpper && PN->getNumIncomingValues() > 0 &&
        PN->getNumIncomingValues() <= 8) {
      bool AllOk = true;
      uint64_t MinV = std::numeric_limits<uint64_t>::max(), MaxV = 0;
      for (unsigned I = 0, E = PN->getNumIncomingValues(); I < E; ++I) {
        auto Sub = evalPureUnsignedRange(PN->getIncomingValue(I), DT, At,
                                         Visited, Depth + 1);
        if (!Sub) {
          AllOk = false;
          break;
        }
        MinV = std::min(MinV, Sub->Min);
        MaxV = std::max(MaxV, Sub->Max);
      }
      if (AllOk) {
        R = {MinV, MaxV};
        HasUpper = true;
      }
    }
  }

  // Always tighten using dominating icmp guards (zero !range/inbounds).
  tightenRangeFromDomICmps(V, R, HasUpper, DT, At);
  if (!HasUpper || R.Min > R.Max)
    return std::nullopt;
  return R;
}

static bool tryProveDynamicGepBounds(
    const Value *Ptr, uint64_t AccessSize, const Function &F,
    const DataLayout &DL, const DominatorTree &DT,
    const DenseMap<const Function *, RetSizeExpr> &InferredRet,
    const ObjFieldMap *ObjFields, const ArgByteMap *AbiStructParamBytes,
    const ArgByteMap *CallerInferredParams, const Instruction *At,
    const StructPtrFieldMap *StructPtrFields = nullptr,
    const StructSizeMap *StructSizes = nullptr) {
  uint64_t MaxByteOff = 0;
  bool SawDyn = false;
  const Value *Cur = Ptr;
  SmallPtrSet<const Value *, 8> Seen;

  while (Cur && Seen.insert(Cur).second) {
    if (auto *Op = dyn_cast<Operator>(Cur)) {
      if (Op->getOpcode() == Instruction::BitCast ||
          Op->getOpcode() == Instruction::AddrSpaceCast) {
        Cur = Op->getOperand(0);
        continue;
      }
    }
    auto *GEP = dyn_cast<GEPOperator>(Cur);
    if (!GEP)
      break;
    APInt ConstOff(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
    if (GEP->accumulateConstantOffset(DL, ConstOff)) {
      if (ConstOff.isNegative())
        return false;
      auto Next = safeAdd(MaxByteOff, ConstOff.getZExtValue());
      if (!Next)
        return false;
      MaxByteOff = *Next;
      Cur = GEP->getPointerOperand();
      continue;
    }
    // Dynamic GEP: bound every index cleanly via pure-IR unsigned range.
    SawDyn = true;
    Type *CurTy = GEP->getSourceElementType();
    for (unsigned OpIdx = 1, E = GEP->getNumOperands(); OpIdx < E; ++OpIdx) {
      const Value *IdxV = GEP->getOperand(OpIdx);
      if (OpIdx == 1) {
        if (!CurTy->isSized())
          return false;
        TypeSize TS = DL.getTypeAllocSize(CurTy);
        if (TS.isScalable())
          return false;
        uint64_t EltSz = TS.getFixedValue();
        SmallPtrSet<const Value *, 16> RV;
        auto R = evalPureUnsignedRange(IdxV, DT, At, RV, 0);
        if (!R)
          return false;
        auto Step = safeMul(R->Max, EltSz);
        if (!Step)
          return false;
        auto Next = safeAdd(MaxByteOff, *Step);
        if (!Next)
          return false;
        MaxByteOff = *Next;
        continue;
      }
      if (auto *ST = dyn_cast<StructType>(CurTy)) {
        auto *CI = dyn_cast<ConstantInt>(IdxV);
        if (!CI || CI->isNegative())
          return false;
        unsigned FIdx = static_cast<unsigned>(CI->getZExtValue());
        if (FIdx >= ST->getNumElements())
          return false;
        auto Next = safeAdd(MaxByteOff, DL.getStructLayout(ST)->getElementOffset(FIdx));
        if (!Next)
          return false;
        MaxByteOff = *Next;
        CurTy = ST->getElementType(FIdx);
      } else if (auto *AT = dyn_cast<ArrayType>(CurTy)) {
        Type *ElemTy = AT->getElementType();
        if (!ElemTy->isSized())
          return false;
        TypeSize TS = DL.getTypeAllocSize(ElemTy);
        if (TS.isScalable())
          return false;
        uint64_t EltSz = TS.getFixedValue();
        SmallPtrSet<const Value *, 16> RV;
        auto R = evalPureUnsignedRange(IdxV, DT, At, RV, 0);
        if (!R)
          return false;
        auto Step = safeMul(R->Max, EltSz);
        if (!Step)
          return false;
        auto Next = safeAdd(MaxByteOff, *Step);
        if (!Next)
          return false;
        MaxByteOff = *Next;
        CurTy = ElemTy;
      } else {
        return false;
      }
    }
    Cur = GEP->getPointerOperand();
  }

  if (!SawDyn || !Cur)
    return false;
  SmallPtrSet<const Value *, 16> Visited;
  auto BaseB = computeConstBound(Cur, F, DL, DT, InferredRet, Visited,
                                 ObjFields, 0, AbiStructParamBytes,
                                 CallerInferredParams, StructPtrFields,
                                 StructSizes);
  if (!BaseB)
    return false;
  return MaxByteOff <= BaseB->RemBytes &&
         AccessSize <= BaseB->RemBytes - MaxByteOff;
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
// Extract non-negative constant integer from ConstantInt, ConstantPointerNull,
// or CHERI purecap gep(null, K) (used for constant uintptr_t / ngx_uint_t).
static std::optional<uint64_t> extractConstIntVal(const Value *V,
                                                  const DataLayout &DL) {
  if (!V)
    return std::nullopt;
  if (auto *CI = dyn_cast<ConstantInt>(V)) {
    if (!CI->isNegative() && CI->getBitWidth() <= 64)
      return CI->getZExtValue();
    return std::nullopt;
  }
  if (isa<ConstantPointerNull>(V))
    return uint64_t(0);
  if (V->getType()->isPointerTy()) {
    APInt Off(DL.getIndexTypeSizeInBits(V->getType()), 0);
    const Value *Base =
        V->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/true);
    if (isa<ConstantPointerNull>(Base) && !Off.isNegative())
      return Off.getZExtValue();
  }
  return std::nullopt;
}

struct StoredAllocSize {
  const Value *ByteSz = nullptr; // non-null if exact byte size Value known
  const Value *Count = nullptr;  // non-null if Count * ElemSize known
  uint64_t ElemSize = 1;
  const Value *DynElemSize = nullptr; // runtime element size (alloc(n * sz))
  bool DynMulNoWrap = false;
  std::optional<uint64_t> ConstBytes;
};

static const Value *stripSimpleIntCasts(const Value *V);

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
        const Value *ArgCore = stripSimpleIntCasts(ArgV);
        if (match(ArgCore, m_NUWMul(m_Value(X), m_APInt(C))) &&
            C->getActiveBits() <= 32 && !C->isZero()) {
          S.Count = stripSimpleIntCasts(X);
          S.ElemSize = C->getZExtValue();
        } else if (match(ArgCore, m_NUWShl(m_Value(X), m_APInt(C))) &&
                   C->ult(32)) {
          S.Count = stripSimpleIntCasts(X);
          S.ElemSize = uint64_t(1) << C->getZExtValue();
        } else if (auto *BO = dyn_cast<BinaryOperator>(ArgCore);
                   BO && BO->getOpcode() == Instruction::Mul) {
          // Runtime element-size multiplication: alloc(n * sz)
          S.Count = stripSimpleIntCasts(BO->getOperand(0));
          S.DynElemSize = stripSimpleIntCasts(BO->getOperand(1));
          S.DynMulNoWrap = BO->hasNoUnsignedWrap();
        } else {
          S.Count = ArgCore;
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
          CI->getOpcode() == Instruction::Trunc ||
          CI->getOpcode() == Instruction::PtrToInt) {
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

//===----------------------------------------------------------------------===//
// [LLM-generated] Whole-module struct-level variable-size (FK_TailLen /
// FK_TailEnd) and escaping array-pointer (FK_LenField / FK_EndField) contract
// inference via opaque-pointer-safe allocation-class provenance (zero !tbaa,
// zero clang attributes, zero hardcoded project names).
//===----------------------------------------------------------------------===//

struct VarSizeAllocDecomp {
  uint64_t TailOff = 0;       // Byte offset where trailing array starts (> 0)
  const Value *Count = nullptr; // Element count SSA value
  uint64_t ElemSize = 1;      // Element size in bytes (>= 1)
  const Value *TotalBytes = nullptr; // Original total byte-size Value
};

static bool isNonNegIntVal(const Value *V, const DominatorTree &DT,
                           const Instruction *Ctx) {
  V = V->stripPointerCasts();
  if (auto *CI = dyn_cast<ConstantInt>(V))
    return !CI->isNegative();
  if (isa<ZExtInst>(V))
    return true;
  if (auto *II = dyn_cast<IntrinsicInst>(V);
      II && II->getIntrinsicID() == Intrinsic::cheri_cap_address_get)
    return true;
  if (auto *BO = dyn_cast<BinaryOperator>(V)) {
    if (BO->getOpcode() == Instruction::And) {
      if (auto *CI = dyn_cast<ConstantInt>(BO->getOperand(1)))
        if (!CI->isNegative())
          return true;
    }
    if (BO->getOpcode() == Instruction::LShr)
      return true;
  }
  (void)DT;
  (void)Ctx;
  return false;
}

static bool hasSmallActiveBits(const Value *V, unsigned MaxBits) {
  if (auto *CI = dyn_cast<ConstantInt>(V))
    return CI->getValue().getActiveBits() <= MaxBits;
  if (auto *ZE = dyn_cast<ZExtInst>(V))
    return ZE->getSrcTy()->getIntegerBitWidth() <= MaxBits;
  if (auto *BO = dyn_cast<BinaryOperator>(V);
      BO && BO->getOpcode() == Instruction::And) {
    if (auto *CI = dyn_cast<ConstantInt>(BO->getOperand(1)))
      return CI->getValue().getActiveBits() <= MaxBits;
  }
  return false;
}

static bool isProvedULEConst(const Value *V, uint64_t Limit,
                             const DominatorTree &DT,
                             const Instruction *Ctx) {
  if (auto *CI = dyn_cast<ConstantInt>(V))
    return CI->getBitWidth() <= 64 && CI->getZExtValue() <= Limit;
  if (hasSmallActiveBits(V, 32) && Limit >= (uint64_t(1) << 32) - 1)
    return true;
  bool Ok = false;
  forEachDominatingULE(Ctx->getParent(), DT,
                       [&](const Value *LHS, const Value *RHS) -> bool {
    if (LHS == V) {
      if (auto *CI = dyn_cast<ConstantInt>(RHS);
          CI && CI->getBitWidth() <= 64 && CI->getZExtValue() <= Limit) {
        Ok = true;
        return true;
      }
    }
    return false;
  });
  return Ok;
}

// Decompose an allocation byte-size expression into TailOff + Count * ElemSize
// with TailOff > 0 and no unsigned wrap.
static std::optional<VarSizeAllocDecomp>
decomposeVarSizeAlloc(const Value *SizeV, const DominatorTree &DT,
                      const Instruction *Ctx) {
  if (!SizeV || !SizeV->getType()->isIntegerTy() ||
      SizeV->getType()->getIntegerBitWidth() > 64)
    return std::nullopt;

  const Value *Cur = SizeV;
  uint64_t ExtraConst = 0;

  // Strip outer constant adds: (X + Hdr) + Pad.
  const Value *VarPart = nullptr;
  for (unsigned Step = 0; Step < 3; ++Step) {
    auto *BO = dyn_cast<BinaryOperator>(Cur);
    if (!BO || BO->getOpcode() != Instruction::Add)
      break;
    const Value *Op0 = BO->getOperand(0);
    const Value *Op1 = BO->getOperand(1);
    const ConstantInt *C = dyn_cast<ConstantInt>(Op1);
    const Value *Other = Op0;
    if (!C) {
      C = dyn_cast<ConstantInt>(Op0);
      Other = Op1;
    }
    if (!C || C->getBitWidth() > 64 || C->isNegative() || C->isZero())
      break;
    uint64_t CV = C->getZExtValue();
    uint64_t MaxOther = std::numeric_limits<uint64_t>::max() - CV;
    bool NoWrap =
        BO->hasNoUnsignedWrap() ||
        (BO->hasNoSignedWrap() && isNonNegIntVal(Other, DT, Ctx)) ||
        isProvedULEConst(Other, MaxOther, DT, Ctx);
    if (!NoWrap)
      break;
    auto Sum = safeAdd(ExtraConst, CV);
    if (!Sum)
      break;
    ExtraConst = *Sum;
    VarPart = Other;
    Cur = Other;
  }

  if (!VarPart || ExtraConst == 0)
    return std::nullopt;

  VarSizeAllocDecomp D;
  D.TailOff = ExtraConst;
  D.TotalBytes = SizeV;
  D.Count = VarPart;
  D.ElemSize = 1;

  // Try to factor VarPart = Count * ElemSize (mul or shl).
  const Value *X = nullptr;
  const APInt *C = nullptr;
  if (auto *BO = dyn_cast<BinaryOperator>(VarPart)) {
    if (BO->getOpcode() == Instruction::Mul) {
      if (match(VarPart, m_Mul(m_Value(X), m_APInt(C))) &&
          C->getActiveBits() <= 32 && !C->isZero()) {
        uint64_t Esz = C->getZExtValue();
        uint64_t MaxX =
            (std::numeric_limits<uint64_t>::max() - ExtraConst) / Esz;
        bool NoWrap =
            BO->hasNoUnsignedWrap() ||
            (BO->hasNoSignedWrap() && isNonNegIntVal(X, DT, Ctx)) ||
            isProvedULEConst(X, MaxX, DT, Ctx);
        if (NoWrap) {
          D.Count = X;
          D.ElemSize = Esz;
        }
      }
    } else if (BO->getOpcode() == Instruction::Shl) {
      if (match(VarPart, m_Shl(m_Value(X), m_APInt(C))) && C->ult(32)) {
        uint64_t Esz = uint64_t(1) << C->getZExtValue();
        uint64_t MaxX =
            (std::numeric_limits<uint64_t>::max() - ExtraConst) / Esz;
        bool NoWrap =
            BO->hasNoUnsignedWrap() ||
            (BO->hasNoSignedWrap() && isNonNegIntVal(X, DT, Ctx)) ||
            isProvedULEConst(X, MaxX, DT, Ctx);
        if (NoWrap) {
          D.Count = X;
          D.ElemSize = Esz;
        }
      }
    }
  }

  // Handle C89 T tail[1] idiom: Hdr + (Count - 1) * ElemSize -> TailOff = Hdr - ElemSize.
  if (auto *SubBO = dyn_cast<BinaryOperator>(D.Count)) {
    const Value *OrigN = nullptr;
    if ((SubBO->getOpcode() == Instruction::Sub && SubBO->hasNoUnsignedWrap() &&
         match(SubBO, m_Sub(m_Value(OrigN), m_SpecificInt(1)))) ||
        (SubBO->getOpcode() == Instruction::Add && SubBO->hasNoSignedWrap() &&
         match(SubBO, m_Add(m_Value(OrigN), m_SpecificInt(-1))) &&
         isNonNegIntVal(SubBO, DT, Ctx))) {
      if (D.TailOff >= D.ElemSize && D.TailOff > D.ElemSize) {
        D.TailOff -= D.ElemSize;
        D.Count = OrigN;
      }
    }
  }

  return D;
}

// Extended StoredAllocSize carrying proved vs assumed status.
struct StoredAllocInfo {
  StoredAllocSize Sz;
  memannot::FactStatus Status = memannot::FS_Proved;
};

static std::optional<StoredAllocInfo> getStoredPtrAllocInfo(
    const Value *PtrVal, const Function &F, const DataLayout &DL,
    const DominatorTree &DT,
    const DenseMap<const Function *, RetSizeExpr> &InferredRet,
    const DenseMap<const Function *, RetSizeExpr> &AssumedRet,
    const ObjFieldMap *ObjFields) {
  PtrVal = PtrVal->stripPointerCasts();

  auto decodeCallExpr = [&](const CallBase *CB, const RetSizeExpr &E,
                            memannot::FactStatus St)
      -> std::optional<StoredAllocInfo> {
    StoredAllocInfo Info;
    Info.Status = St;
    if (E.K == RetSizeExpr::K_Const) {
      Info.Sz.ConstBytes = E.C;
      return Info;
    }
    if (E.K == RetSizeExpr::K_Arg && E.Idx < CB->arg_size()) {
      const Value *ArgV = CB->getArgOperand(E.Idx);
      Info.Sz.ByteSz = ArgV;
      Info.Sz.Count = ArgV;
      Info.Sz.ElemSize = 1;
      if (auto *CI = dyn_cast<ConstantInt>(ArgV)) {
        if (CI->getBitWidth() <= 64)
          Info.Sz.ConstBytes = CI->getZExtValue();
      } else if (auto *BO = dyn_cast<BinaryOperator>(ArgV)) {
        const Value *X = nullptr;
        const APInt *C = nullptr;
        if (BO->getOpcode() == Instruction::Mul &&
            match(ArgV, m_Mul(m_Value(X), m_APInt(C))) &&
            C->getActiveBits() <= 32 && !C->isZero()) {
          uint64_t Esz = C->getZExtValue();
          uint64_t MaxX = std::numeric_limits<uint64_t>::max() / Esz;
          if (BO->hasNoUnsignedWrap() ||
              (BO->hasNoSignedWrap() && isNonNegIntVal(X, DT, CB)) ||
              isProvedULEConst(X, MaxX, DT, CB)) {
            Info.Sz.Count = X;
            Info.Sz.ElemSize = Esz;
          }
        } else if (BO->getOpcode() == Instruction::Shl &&
                   match(ArgV, m_Shl(m_Value(X), m_APInt(C))) && C->ult(32)) {
          uint64_t Esz = uint64_t(1) << C->getZExtValue();
          uint64_t MaxX = std::numeric_limits<uint64_t>::max() / Esz;
          if (BO->hasNoUnsignedWrap() ||
              (BO->hasNoSignedWrap() && isNonNegIntVal(X, DT, CB)) ||
              isProvedULEConst(X, MaxX, DT, CB)) {
            Info.Sz.Count = X;
            Info.Sz.ElemSize = Esz;
          }
        } else if (BO->getOpcode() == Instruction::Mul) {
          Info.Sz.Count = stripSimpleIntCasts(BO->getOperand(0));
          Info.Sz.DynElemSize = stripSimpleIntCasts(BO->getOperand(1));
          Info.Sz.DynMulNoWrap = BO->hasNoUnsignedWrap();
        }
      }
      return Info;
    }
    if (E.K == RetSizeExpr::K_ArgMulArg && E.Idx < CB->arg_size() &&
        E.Idx2 < CB->arg_size()) {
      const Value *A0 = CB->getArgOperand(E.Idx);
      const Value *A1 = CB->getArgOperand(E.Idx2);
      if (auto *C1 = dyn_cast<ConstantInt>(A1);
          C1 && C1->getValue().getActiveBits() <= 32 && !C1->isZero()) {
        Info.Sz.Count = A0;
        Info.Sz.ElemSize = C1->getZExtValue();
        if (auto *C0 = dyn_cast<ConstantInt>(A0);
            C0 && C0->getBitWidth() <= 64)
          Info.Sz.ConstBytes = safeMul(C0->getZExtValue(), Info.Sz.ElemSize);
        return Info;
      }
      if (auto *C0 = dyn_cast<ConstantInt>(A0);
          C0 && C0->getValue().getActiveBits() <= 32 && !C0->isZero()) {
        Info.Sz.Count = A1;
        Info.Sz.ElemSize = C0->getZExtValue();
        return Info;
      }
      Info.Sz.Count = stripSimpleIntCasts(A0);
      Info.Sz.DynElemSize = stripSimpleIntCasts(A1);
      Info.Sz.DynMulNoWrap = true; // calloc checks n * sz overflow
      return Info;
    }
    return std::nullopt;
  };

  if (auto *CB = dyn_cast<CallBase>(PtrVal)) {
    if (auto E = getCallRetSizeExpr(CB, InferredRet))
      return decodeCallExpr(CB, *E, memannot::FS_Proved);
    if (const Function *Callee = CB->getCalledFunction()) {
      auto It = AssumedRet.find(Callee);
      if (It != AssumedRet.end())
        return decodeCallExpr(CB, It->second, memannot::FS_Assumed);
      bool DummyOrNull = false;
      if (auto E = parseAssumedSpanToExpr(
              Callee->getAttributes().getRetAttrs(), DummyOrNull))
        return decodeCallExpr(CB, *E, memannot::FS_Assumed);
    }
    return std::nullopt;
  }

  // Check Argument "mem.span" (proved or assumed) for parameter-passed slices.
  if (auto *A = dyn_cast<Argument>(PtrVal); A && A->getParent() == &F) {
    Attribute At = F.getAttributes().getParamAttrs(A->getArgNo())
                       .getAttribute(memannot::SpanAttr);
    if (At.isValid() && At.isStringAttribute()) {
      if (auto SF = memannot::parseSpan(At.getValueAsString())) {
        StoredAllocInfo Info;
        Info.Status = SF->Status;
        if (SF->Extent == memannot::SpanFact::EK_Const) {
          if (auto B = safeMul(SF->N, SF->ElemSize)) {
            Info.Sz.ConstBytes = *B;
            return Info;
          }
        } else if (SF->Extent == memannot::SpanFact::EK_Arg &&
                   SF->N < F.arg_size()) {
          const Value *ArgN = F.getArg(SF->N);
          Info.Sz.Count = ArgN;
          Info.Sz.ElemSize = SF->ElemSize;
          if (SF->ElemSize == 1)
            Info.Sz.ByteSz = ArgN;
          return Info;
        } else if (SF->Extent == memannot::SpanFact::EK_Bytes &&
                   SF->N < F.arg_size()) {
          const Value *ArgB = F.getArg(SF->N);
          Info.Sz.ByteSz = ArgB;
          Info.Sz.Count = ArgB;
          Info.Sz.ElemSize = 1;
          return Info;
        }
      }
    }
  }

  SmallPtrSet<const Value *, 16> Visited;
  if (auto B = computeConstBound(PtrVal, F, DL, DT, InferredRet, Visited,
                                 ObjFields)) {
    StoredAllocInfo Info;
    Info.Status = memannot::FS_Proved;
    Info.Sz.ConstBytes = B->RemBytes;
    return Info;
  }
  return std::nullopt;
}

// Check if an allocator function zero-initializes its returned memory (pure IR,
// no hardcoded names): calloc, or a defined wrapper calling calloc / memset(0).
static bool isZeroInitAllocator(const Function *F,
                                const DenseSet<const Function *> &ZeroFns) {
  if (!F)
    return false;
  if (classifyLibcAlloc(F) == LibcAllocKind::Calloc01)
    return true;
  return ZeroFns.count(F) != 0;
}

static bool isExternalReadOnlyOrSafe(const Function *F, const CallBase *CB,
                                     unsigned ArgIdx) {
  if (!F)
    return false;
  if (F->isIntrinsic()) {
    if (F->getName().starts_with("llvm.cheri."))
      return true;
    switch (F->getIntrinsicID()) {
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::dbg_declare:
    case Intrinsic::dbg_value:
    case Intrinsic::dbg_assign:
    case Intrinsic::cheri_cap_address_get:
    case Intrinsic::cheri_cap_address_set:
    case Intrinsic::cheri_cap_bounds_set:
    case Intrinsic::cheri_cap_bounds_set_exact:
    case Intrinsic::cheri_cap_length_get:
    case Intrinsic::cheri_cap_base_get:
    case Intrinsic::cheri_cap_offset_get:
    case Intrinsic::cheri_cap_tag_get:
    case Intrinsic::cheri_cap_perms_get:
    case Intrinsic::expect:
    case Intrinsic::assume:
    case Intrinsic::mem_claim:
    case Intrinsic::mem_fact:
      return true;
    case Intrinsic::memset:
    case Intrinsic::memset_inline:
      // memset(p, 0, n) preserves (ptr=NULL, len=0) and (start=NULL, end=NULL).
      if (CB->arg_size() >= 2)
        if (auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(1));
            CI && CI->isZero())
          return true;
      return false;
    case Intrinsic::memcpy:
    case Intrinsic::memcpy_inline:
    case Intrinsic::memmove:
      return ArgIdx == 1; // src is read-only; dst (arg 0) is mutated.
    default:
      return false;
    }
  }
  StringRef N = F->getName();
  if (N == "memset" && CB->arg_size() >= 2) {
    if (auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(1));
        CI && CI->isZero())
      return true;
    return false;
  }
  if (N == "memcpy" || N == "memmove")
    return ArgIdx == 1;
  return StringSwitch<bool>(N)
      .Cases({"free", "memcmp", "bcmp", "strlen", "strnlen"}, true)
      .Cases({"strcmp", "strncmp", "strcasecmp", "strncasecmp"}, true)
      .Cases({"memchr", "strchr", "strrchr", "puts", "fputs"}, true)
      .Cases({"fwrite", "printf", "fprintf", "vprintf", "vfprintf"}, true)
      .Default(false);
}

struct PtsEntry {
  uint32_t ObjId = 0;
  uint64_t BaseOff = 0;
  bool operator==(const PtsEntry &O) const {
    return ObjId == O.ObjId && BaseOff == O.BaseOff;
  }
};

struct PtsSet {
  static constexpr unsigned MaxIds = 32;
  SmallVector<PtsEntry, 8> Ids;
  bool Unknown = false;

  bool add(uint32_t Id, uint64_t Off = 0) {
    if (Unknown)
      return false;
    if (Id == 0) {
      Ids.clear();
      Unknown = true;
      return true;
    }
    PtsEntry E{Id, Off};
    if (llvm::is_contained(Ids, E))
      return false;
    if (Ids.size() >= MaxIds) {
      Ids.clear();
      Unknown = true;
      return true;
    }
    Ids.push_back(E);
    return true;
  }

  bool merge(const PtsSet &O, uint64_t AddOff = 0) {
    if (Unknown)
      return false;
    if (O.Unknown)
      return add(0);
    bool Ch = false;
    for (const PtsEntry &E : O.Ids) {
      auto Sum = safeAdd(E.BaseOff, AddOff);
      if (!Sum)
        return add(0);
      Ch |= add(E.ObjId, *Sum);
    }
    return Ch;
  }
};

struct StructObjInfo {
  enum ObjKind : uint8_t { OK_Alloc, OK_Alloca, OK_Global, OK_Func, OK_StructType };
  ObjKind Kind = OK_Alloc;
  const Value *Root = nullptr;
  const Function *ParentFn = nullptr;
  memannot::FactStatus AllocStatus = memannot::FS_Proved;
  bool IsZeroInit = false;
  bool Tainted = false;
  std::string TaintReason;
  uint64_t MinDynStoreOff = std::numeric_limits<uint64_t>::max();
  SmallVector<std::pair<uint64_t, uint64_t>, 4> ClobberRanges; // [Lo, Hi) byte ranges written by memcpy/memset
  bool isOffClobbered(uint64_t Off) const {
    for (auto [Lo, Hi] : ClobberRanges)
      if (Off >= Lo && Off < Hi)
        return true;
    return false;
  }
  bool isPrefixClobbered(uint64_t Limit) const {
    for (auto [Lo, Hi] : ClobberRanges)
      if (Lo < Limit)
        return true;
    return false;
  }
  std::optional<VarSizeAllocDecomp> VarSize;
  std::string Key;
};

struct StructStoreRec {
  const StoreInst *SI = nullptr;
  const Function *F = nullptr;
  const Value *Base = nullptr;
  uint64_t Off = 0;
};

struct StructFieldInferenceStats {
  uint64_t VarStructsProved = 0;
  uint64_t VarStructsAssumed = 0;
  uint64_t EscPairsProved = 0;
  uint64_t EscPairsAssumed = 0;
  uint64_t AnnotatedVals = 0;
  uint64_t AnnotStructTypes = 0;
  uint64_t SizeInvPairs = 0;
  uint64_t TightenStructField = 0;
};

// Helper: check if StoredVal is a "same value" as Target, allowing simple int
// casts or (when AllowSamePtrReload) a load from the exact same pointer operand
// with no intervening non-allocator write.
static bool matchesCountVal(const Value *StoredVal, const Value *Target,
                            bool AllowSamePtrReload,
                            const DataLayout *DL = nullptr) {
  if (!StoredVal || !Target)
    return false;
  const Value *S = stripSimpleIntCasts(StoredVal);
  const Value *T = stripSimpleIntCasts(Target);
  if (S == T)
    return true;
  if (AllowSamePtrReload) {
    auto *LS = dyn_cast<LoadInst>(S);
    auto *LT = dyn_cast<LoadInst>(T);
    if (LS && LT) {
      if (LS->getPointerOperand() == LT->getPointerOperand())
        return true;
      if (DL) {
        APInt OS(DL->getIndexTypeSizeInBits(LS->getPointerOperandType()), 0);
        APInt OT(DL->getIndexTypeSizeInBits(LT->getPointerOperandType()), 0);
        const Value *BS =
            LS->getPointerOperand()->stripAndAccumulateConstantOffsets(
                *DL, OS, /*AllowNonInbounds=*/true);
        const Value *BT =
            LT->getPointerOperand()->stripAndAccumulateConstantOffsets(
                *DL, OT, /*AllowNonInbounds=*/true);
        if (OS == OT) {
          if (BS == BT)
            return true;
          if (auto *LBS = dyn_cast<LoadInst>(BS->stripPointerCasts()))
            if (auto *LBT = dyn_cast<LoadInst>(BT->stripPointerCasts()))
              if (matchesCountVal(LBS, LBT, true, DL))
                return true;
        }
      }
    }
  }
  return false;
}

// Helper: check if V is a constant zero (int 0 or null ptr for uintcap_t).
static bool isZeroLenVal(const Value *V) {
  if (!V)
    return false;
  V = stripSimpleIntCasts(V);
  if (auto *CI = dyn_cast<ConstantInt>(V))
    return CI->isZero();
  if (isa<ConstantPointerNull>(V))
    return true;
  return false;
}

// Helper: check if V is proved <= load(Base + Off) (decrement / clamp / copy).
static bool isShrinkingLenStore(const Value *StoredVal, const Value *Base,
                                uint64_t LenOff, const DataLayout &DL,
                                const DominatorTree &DT,
                                const Instruction *Ctx) {
  if (isZeroLenVal(StoredVal))
    return true;
  auto isLoadOfField = [&](const Value *V) -> bool {
    V = stripSimpleIntCasts(V);
    auto *LI = dyn_cast<LoadInst>(V);
    if (!LI)
      return false;
    APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperandType()), 0);
    const Value *B = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
        DL, Off, /*AllowNonInbounds=*/true);
    return B == Base && !Off.isNegative() && Off.getZExtValue() == LenOff;
  };
  if (isLoadOfField(StoredVal))
    return true;
  const Value *S = stripSimpleIntCasts(StoredVal);
  // sub nuw old, k  or  add old, -k (when old >= k)
  if (auto *BO = dyn_cast<BinaryOperator>(S)) {
    if (BO->getOpcode() == Instruction::Sub && BO->hasNoUnsignedWrap() &&
        isLoadOfField(BO->getOperand(0)))
      return true;
    if (BO->getOpcode() == Instruction::Add && isLoadOfField(BO->getOperand(0))) {
      if (auto *CI = dyn_cast<ConstantInt>(BO->getOperand(1));
          CI && CI->isNegative()) {
        // Safe decrement if dominating old > 0 / old >= |k| or nsw with old >= 0.
        if (BO->hasNoSignedWrap())
          return true;
      }
    }
  }
  // select(x < old, x, old) or select(x <= old, x, old)
  if (auto *Sel = dyn_cast<SelectInst>(S)) {
    if (isLoadOfField(Sel->getFalseValue()) ||
        isLoadOfField(Sel->getTrueValue())) {
      bool Ok = false;
      forEachDominatingULE(Ctx->getParent(), DT,
                           [&](const Value *LHS, const Value *RHS) -> bool {
        if (LHS == S && isLoadOfField(RHS)) {
          Ok = true;
          return true;
        }
        return false;
      });
      if (Ok)
        return true;
    }
  }
  // Dominating guard: StoredVal <= load(Base + LenOff).
  bool Guarded = false;
  forEachDominatingULE(Ctx->getParent(), DT,
                       [&](const Value *LHS, const Value *RHS) -> bool {
    if (stripSimpleIntCasts(LHS) == S && isLoadOfField(RHS)) {
      Guarded = true;
      return true;
    }
    return false;
  });
  return Guarded;
}

// Helper: check if V is gep(BasePtr, ByteSz) (for end = start + size).
static bool isPtrPlusBytes(const Value *EndVal, const Value *BasePtr,
                           const Value *ByteSz, const DataLayout &DL) {
  if (!EndVal || !BasePtr || !ByteSz)
    return false;
  EndVal = EndVal->stripPointerCasts();
  BasePtr = BasePtr->stripPointerCasts();
  auto *GEP = dyn_cast<GEPOperator>(EndVal);
  if (!GEP || GEP->getNumIndices() != 1)
    return false;
  if (GEP->getPointerOperand()->stripPointerCasts() != BasePtr)
    return false;
  uint64_t Step =
      DL.getTypeAllocSize(GEP->getSourceElementType()).getFixedValue();
  const Value *Idx = stripSimpleIntCasts(GEP->getOperand(1));
  const Value *Sz = stripSimpleIntCasts(ByteSz);
  if (Step == 1 && Idx == Sz)
    return true;
  if (Step > 1) {
    const Value *X = nullptr;
    const APInt *C = nullptr;
    if (match(ByteSz, m_Mul(m_Value(X), m_APInt(C))) &&
        C->getActiveBits() <= 32 && C->getZExtValue() == Step &&
        stripSimpleIntCasts(X) == Idx)
      return true;
    if (match(ByteSz, m_Shl(m_Value(X), m_APInt(C))) && C->ult(32) &&
        (uint64_t(1) << C->getZExtValue()) == Step &&
        stripSimpleIntCasts(X) == Idx)
      return true;
  }
  return false;
}

// Helper: check if V is a constant-offset GEP of BasePtr with 0 <= Off <= MaxBytes.
static bool isPtrPlusConstLE(const Value *EndVal, const Value *BasePtr,
                             uint64_t MaxBytes, const DataLayout &DL) {
  if (!EndVal || !BasePtr)
    return false;
  APInt Off(DL.getIndexTypeSizeInBits(EndVal->getType()), 0);
  const Value *B = EndVal->stripAndAccumulateConstantOffsets(
      DL, Off, /*AllowNonInbounds=*/true);
  return B == BasePtr->stripPointerCasts() && !Off.isNegative() &&
         Off.getZExtValue() <= MaxBytes;
}

static bool isLoadOfStructField(const Value *V, const Value *Base,
                                uint64_t FieldOff, const DataLayout &DL) {
  if (!V)
    return false;
  auto *LI = dyn_cast<LoadInst>(V->stripPointerCasts());
  if (!LI)
    return false;
  APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperandType()), 0);
  const Value *B = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
      DL, Off, /*AllowNonInbounds=*/true);
  return B == Base && !Off.isNegative() && Off.getZExtValue() == FieldOff;
}

static bool isShrinkingEndStore(const Value *StoredVal, const Value *Base,
                                uint64_t PtrOff, uint64_t EndOff,
                                const DataLayout &DL) {
  if (isa<ConstantPointerNull>(StoredVal->stripPointerCasts()))
    return true;
  if (isLoadOfStructField(StoredVal, Base, EndOff, DL))
    return true;
  if (isLoadOfStructField(StoredVal, Base, PtrOff, DL))
    return true;
  // gep(old_end, -k)
  APInt Off(DL.getIndexTypeSizeInBits(StoredVal->getType()), 0);
  const Value *B = StoredVal->stripAndAccumulateConstantOffsets(
      DL, Off, /*AllowNonInbounds=*/true);
  if (Off.isNegative() && isLoadOfStructField(B, Base, EndOff, DL))
    return true;
  return false;
}

// Check if storing StoredVal into Base[PtrOff] is a safe cursor update toward
// Base[EndOff] (e.g., b->pos = b->end, b->pos = b->start, or b->pos += k
// guarded by b->pos + k <= b->end or b->pos < b->end).
static bool isSafeCursorPtrStore(const Value *StoredVal, const Value *Base,
                                 uint64_t PtrOff, uint64_t EndOff,
                                 const DataLayout &DL, const DominatorTree &DT,
                                 const Instruction *Ctx) {
  const Value *S = StoredVal->stripPointerCasts();
  if (isLoadOfStructField(S, Base, EndOff, DL))
    return true;
  if (isLoadOfStructField(S, Base, PtrOff, DL))
    return true;
  // Check dominating guard: S <= load(Base + EndOff).
  bool Guarded = false;
  forEachDominatingULE(Ctx->getParent(), DT,
                       [&](const Value *LHS, const Value *RHS) -> bool {
    if (LHS->stripPointerCasts() == S &&
        isLoadOfStructField(RHS, Base, EndOff, DL)) {
      Guarded = true;
      return true;
    }
    return false;
  });
  if (Guarded)
    return true;
  // Check S = gep(old_ptr, +1) where dominating old_ptr < load(Base + EndOff).
  APInt Off(DL.getIndexTypeSizeInBits(S->getType()), 0);
  const Value *B =
      S->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/true);
  if (Off == 1 && isLoadOfStructField(B, Base, PtrOff, DL)) {
    // Check strict < on dominating branch edge.
    const BasicBlock *CurBB = Ctx->getParent();
    const DomTreeNode *Node = DT.getNode(CurBB);
    while (Node && Node->getIDom()) {
      const BasicBlock *BB = Node->getBlock();
      const BasicBlock *Pred = Node->getIDom()->getBlock();
      if (auto *BI = dyn_cast<BranchInst>(Pred->getTerminator());
          BI && BI->isConditional()) {
        if (auto *IC = dyn_cast<ICmpInst>(BI->getCondition())) {
          bool TakeTrue = (BI->getSuccessor(0) == BB &&
                           BI->getSuccessor(1) != BB);
          bool TakeFalse = (BI->getSuccessor(1) == BB &&
                            BI->getSuccessor(0) != BB);
          if (TakeTrue || TakeFalse) {
            auto PredCode = TakeTrue ? IC->getPredicate()
                                     : IC->getInversePredicate();
            const Value *L = IC->getOperand(0)->stripPointerCasts();
            const Value *R = IC->getOperand(1)->stripPointerCasts();
            if ((PredCode == ICmpInst::ICMP_ULT && L == B &&
                 isLoadOfStructField(R, Base, EndOff, DL)) ||
                (PredCode == ICmpInst::ICMP_UGT && R == B &&
                 isLoadOfStructField(L, Base, EndOff, DL)) ||
                (PredCode == ICmpInst::ICMP_NE &&
                 ((L == B && isLoadOfStructField(R, Base, EndOff, DL)) ||
                  (R == B && isLoadOfStructField(L, Base, EndOff, DL)))))
              return true;
          }
        }
      }
      Node = Node->getIDom();
    }
  }
  return false;
}

// Check if a store SI to Base is only on an error-return path returning null.
static bool isOnNullReturnPath(const StoreInst *SI) {
  const BasicBlock *BB = SI->getParent();
  if (auto *RI = dyn_cast<ReturnInst>(BB->getTerminator()))
    if (RI->getReturnValue() &&
        isa<ConstantPointerNull>(RI->getReturnValue()->stripPointerCasts()))
      return true;
  if (auto *BI = dyn_cast<BranchInst>(BB->getTerminator());
      BI && BI->isUnconditional()) {
    const BasicBlock *Succ = BI->getSuccessor(0);
    if (auto *RI = dyn_cast<ReturnInst>(Succ->getTerminator())) {
      if (auto *PN = dyn_cast_or_null<PHINode>(RI->getReturnValue())) {
        int Idx = PN->getBasicBlockIndex(BB);
        if (Idx >= 0 && isa<ConstantPointerNull>(
                            PN->getIncomingValue(Idx)->stripPointerCasts()))
          return true;
      } else if (RI->getReturnValue() &&
                 isa<ConstantPointerNull>(
                     RI->getReturnValue()->stripPointerCasts())) {
        return true;
      }
    }
  }
  return false;
}

static void intersectStructFieldItems(
    ArrayRef<memannot::FieldItem> A, ArrayRef<memannot::FieldItem> B,
    SmallVectorImpl<memannot::FieldItem> &Out) {
  Out.clear();
  for (const auto &IA : A) {
    for (const auto &IB : B) {
      if (IA.K == IB.K && IA.PtrOff == IB.PtrOff && IA.Val == IB.Val &&
          IA.ElemSize == IB.ElemSize) {
        memannot::FieldItem M = IA;
        M.OrNull = IA.OrNull || IB.OrNull;
        M.Status = (IA.Status == memannot::FS_Proved &&
                    IB.Status == memannot::FS_Proved)
                       ? memannot::FS_Proved
                       : memannot::FS_Assumed;
        M.Origin = memannot::FO_Infer;
        Out.push_back(M);
        break;
      }
    }
  }
}

static StructFieldInferenceStats runStructFieldPairInference(
    Module &M, const DataLayout &DL,
    function_ref<const DominatorTree &(const Function &)> getDT,
    const DenseMap<const Function *, RetSizeExpr> &InferredRet,
    const DenseMap<const Function *, RetSizeExpr> &AssumedRet,
    const SmallPtrSetImpl<const Function *> &AllocatorFuncs,
    const SmallPtrSetImpl<const Function *> &PoolAllocFuncs,
    const ObjFieldMap &CurObjFields, bool &Changed) {
  StructFieldInferenceStats Stats;

  // 1. Identify dynamic allocators (call-site-sensitive) vs constructors
  //    (return-flowing) and zero-init allocators purely from IR.
  DenseSet<const Function *> DynAllocFns;
  for (const Function &F : M) {
    if (classifyLibcAlloc(&F) != LibcAllocKind::None) {
      DynAllocFns.insert(&F);
      continue;
    }
    if (AllocatorFuncs.count(&F) || PoolAllocFuncs.count(&F)) {
      auto It = InferredRet.find(&F);
      if (It != InferredRet.end()) {
        if (It->second.K != RetSizeExpr::K_Const) {
          DynAllocFns.insert(&F);
        } else {
          // Pure fixed-size allocator wrapper (does not write struct fields
          // into its returned allocation) also gets call-site keying so
          // distinct callers do not merge.
          bool WritesRet = false;
          for (const Instruction &I : instructions(F)) {
            if (auto *SI = dyn_cast<StoreInst>(&I)) {
              APInt _Off(DL.getIndexTypeSizeInBits(SI->getPointerOperandType()), 0);
              const Value *Base = SI->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, _Off, true);
              if (auto *CB = dyn_cast<CallBase>(Base))
                if (const Function *CF = CB->getCalledFunction())
                  if (classifyLibcAlloc(CF) != LibcAllocKind::None ||
                      AllocatorFuncs.count(CF) || PoolAllocFuncs.count(CF))
                    WritesRet = true;
            }
          }
          if (!WritesRet)
            DynAllocFns.insert(&F);
        }
      }
    }
    if (auto It = AssumedRet.find(&F);
        It != AssumedRet.end() && It->second.K != RetSizeExpr::K_Const) {
      DynAllocFns.insert(&F);
    }
  }

  // Detect zero-initializing allocators (calloc or wrapper calling calloc /
  // memset(0) on returned pointer).
  DenseSet<const Function *> ZeroInitFns;
  for (unsigned Iter = 0; Iter < 4; ++Iter) {
    bool Prog = false;
    for (const Function &F : M) {
      if (F.isDeclaration() || !DynAllocFns.count(&F) || ZeroInitFns.count(&F))
        continue;
      bool HasCallocOrMemset0 = false;
      for (const Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        if (auto *MI = dyn_cast<MemSetInst>(CB)) {
          if (auto *CI = dyn_cast<ConstantInt>(MI->getValue());
              CI && CI->isZero())
            HasCallocOrMemset0 = true;
        } else if (const Function *Callee = CB->getCalledFunction()) {
          if (isZeroInitAllocator(Callee, ZeroInitFns))
            HasCallocOrMemset0 = true;
          else if (Callee->getName() == "memset" && CB->arg_size() >= 2) {
            if (auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(1));
                CI && CI->isZero())
              HasCallocOrMemset0 = true;
          }
        }
      }
      if (HasCallocOrMemset0) {
        ZeroInitFns.insert(&F);
        Prog = true;
      }
    }
    if (!Prog)
      break;
  }

  // 2. Allocate ObjIds (1-indexed; 0 = UNKNOWN_OBJ).
  std::vector<StructObjInfo> Objs;
  Objs.emplace_back(); // slot 0 = UNKNOWN_OBJ
  DenseMap<const Value *, uint32_t> RootToObj;
  DenseMap<const Value *, PtsSet> Pts;
  DenseMap<std::pair<uint32_t, uint64_t>, PtsSet> FieldPts;

  auto addObj = [&](StructObjInfo Info) -> uint32_t {
    uint32_t Id = static_cast<uint32_t>(Objs.size());
    RootToObj[Info.Root] = Id;
    Objs.push_back(std::move(Info));
    return Id;
  };

  // Globals & Functions.
  for (const GlobalVariable &GV : M.globals()) {
    StructObjInfo Info;
    Info.Kind = StructObjInfo::OK_Global;
    Info.Root = &GV;
    Info.Key = ("global:@" + GV.getName()).str();
    uint32_t Id = addObj(std::move(Info));
    Pts[&GV].add(Id);
  }
  for (const Function &F : M) {
    StructObjInfo Info;
    Info.Kind = StructObjInfo::OK_Func;
    Info.Root = &F;
    Info.Key = ("fn:@" + F.getName()).str();
    uint32_t Id = addObj(std::move(Info));
    Pts[&F].add(Id);
  }

  // Scan constant global initializers to seed vtables / dispatch tables!
  std::function<void(uint32_t, const Constant *, uint64_t)> seedConstInit =
      [&](uint32_t GObj, const Constant *C, uint64_t BaseOff) {
        if (!C || isa<ConstantAggregateZero>(C) || isa<UndefValue>(C))
          return;
        if (const auto *CS = dyn_cast<ConstantStruct>(C)) {
          const StructLayout *SL = DL.getStructLayout(CS->getType());
          for (unsigned I = 0, E = CS->getNumOperands(); I != E; ++I)
            seedConstInit(GObj, CS->getOperand(I),
                          BaseOff + SL->getElementOffset(I));
        } else if (const auto *CA = dyn_cast<ConstantArray>(C)) {
          uint64_t EltSz =
              DL.getTypeAllocSize(CA->getType()->getElementType())
                  .getFixedValue();
          // Cap large static arrays to avoid blowing up FieldPts.
          unsigned Limit = std::min<unsigned>(CA->getNumOperands(), 64);
          for (unsigned I = 0; I < Limit; ++I)
            seedConstInit(GObj, CA->getOperand(I), BaseOff + I * EltSz);
        } else if (C->getType()->isPointerTy()) {
          const Value *S = C->stripPointerCasts();
          if (auto It = RootToObj.find(S); It != RootToObj.end())
            FieldPts[{GObj, BaseOff}].add(It->second);
        }
      };
  for (const GlobalVariable &GV : M.globals()) {
    if (GV.hasInitializer())
      seedConstInit(RootToObj[&GV], GV.getInitializer(), 0);
  }

  // Per-function allocation sites & allocas.
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    const DominatorTree &DT = getDT(F);
    unsigned AllocIdx = 0, AllocaIdx = 0;
    for (const Instruction &I : instructions(F)) {
      if (auto *AI = dyn_cast<AllocaInst>(&I)) {
        StructObjInfo Info;
        Info.Kind = StructObjInfo::OK_Alloca;
        Info.Root = AI;
        Info.ParentFn = &F;
        Info.Key = ("alloca:@" + F.getName() + "#" + utostr(AllocaIdx++)).str();
        uint32_t Id = addObj(std::move(Info));
        Pts[AI].add(Id);
      } else if (auto *CB = dyn_cast<CallBase>(&I)) {
        const Function *Callee = CB->getCalledFunction();
        if (!Callee || !DynAllocFns.count(Callee))
          continue;
        StructObjInfo Info;
        Info.Kind = StructObjInfo::OK_Alloc;
        Info.Root = CB;
        Info.ParentFn = &F;
        Info.IsZeroInit = isZeroInitAllocator(Callee, ZeroInitFns);
        Info.Key = ("alloc:@" + F.getName() + "#" + utostr(AllocIdx++)).str();

        // Check proved vs assumed status and variable-size decomposition.
        const Value *ByteSizeV = nullptr;
        if (auto E = getCallRetSizeExpr(CB, InferredRet)) {
          Info.AllocStatus = memannot::FS_Proved;
          if (E->K == RetSizeExpr::K_Arg && E->Idx < CB->arg_size())
            ByteSizeV = CB->getArgOperand(E->Idx);
        } else if (auto It = AssumedRet.find(Callee); It != AssumedRet.end()) {
          Info.AllocStatus = memannot::FS_Assumed;
          if (It->second.K == RetSizeExpr::K_Arg &&
              It->second.Idx < CB->arg_size())
            ByteSizeV = CB->getArgOperand(It->second.Idx);
        }
        if (ByteSizeV)
          Info.VarSize = decomposeVarSizeAlloc(ByteSizeV, DT, CB);

        // Also detect caller-side dominating memset(CB, 0, ...) as zero-init.
        if (!Info.IsZeroInit) {
          for (const User *U : CB->users()) {
            if (auto *MI = dyn_cast<MemSetInst>(U)) {
              if (MI->getRawDest()->stripPointerCasts() == CB)
                if (auto *CI = dyn_cast<ConstantInt>(MI->getValue());
                    CI && CI->isZero())
                  Info.IsZeroInit = true;
            }
          }
        }

        uint32_t Id = addObj(std::move(Info));
        Pts[CB].add(Id);
      }
    }
  }

  // [LLM-generated] Pre-InstCombine struct-type provenance (!mem.struct_type,
  // !mem.struct_field, !mem.arg_struct_type): create one OK_StructType ObjId
  // per canonical struct name so escaping/linked structs keep type identity
  // across -O2 without !tbaa.
  StringMap<uint32_t> StructTypeToObj;
  auto getOrCreateStructTypeObj = [&](StringRef Name) -> uint32_t {
    auto It = StructTypeToObj.find(Name);
    if (It != StructTypeToObj.end())
      return It->second;
    StructObjInfo Info;
    Info.Kind = StructObjInfo::OK_StructType;
    Info.Key = ("type:" + Name).str();
    Info.IsZeroInit = true; // cleared if any non-zero-init alloc has this type
    uint32_t Id = static_cast<uint32_t>(Objs.size());
    Objs.push_back(std::move(Info));
    StructTypeToObj[Name] = Id;
    return Id;
  };
  auto readStructTypeMD = [](const MDNode *MD) -> std::optional<StringRef> {
    if (!MD || MD->getNumOperands() < 1)
      return std::nullopt;
    if (auto *MS = dyn_cast<MDString>(MD->getOperand(0)))
      return MS->getString();
    return std::nullopt;
  };
  auto readStructFieldMD =
      [](const Instruction *I) -> std::optional<std::pair<StringRef, uint64_t>> {
    MDNode *MD = I->getMetadata(memannot::StructFieldMD);
    if (!MD || MD->getNumOperands() < 2)
      return std::nullopt;
    auto *MS = dyn_cast<MDString>(MD->getOperand(0));
    auto *CM = dyn_cast<ConstantAsMetadata>(MD->getOperand(1));
    auto *CI = CM ? dyn_cast<ConstantInt>(CM->getValue()) : nullptr;
    if (!MS || !CI || CI->isNegative())
      return std::nullopt;
    return std::make_pair(MS->getString(), CI->getZExtValue());
  };

  for (const GlobalVariable &GV : M.globals()) {
    if (auto TName = readStructTypeMD(GV.getMetadata(memannot::StructTypeMD))) {
      uint32_t TId = getOrCreateStructTypeObj(*TName);
      Pts[&GV].add(TId);
    }
  }
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    if (MDNode *AM = F.getMetadata(memannot::ArgStructTypeMD)) {
      for (unsigned I = 0; I + 1 < AM->getNumOperands(); I += 2) {
        auto *CM = dyn_cast<ConstantAsMetadata>(AM->getOperand(I));
        auto *CI = CM ? dyn_cast<ConstantInt>(CM->getValue()) : nullptr;
        auto *MS = dyn_cast<MDString>(AM->getOperand(I + 1));
        if (CI && MS && CI->getZExtValue() < F.arg_size()) {
          uint32_t TId = getOrCreateStructTypeObj(MS->getString());
          Pts[F.getArg(CI->getZExtValue())].add(TId);
        }
      }
    }
    for (const Instruction &I : instructions(F)) {
      if (auto TName = readStructTypeMD(I.getMetadata(memannot::StructTypeMD))) {
        uint32_t TId = getOrCreateStructTypeObj(*TName);
        Pts[&I].add(TId);
        if (auto *CB = dyn_cast<CallBase>(&I)) {
          const Function *Callee = CB->getCalledFunction();
          if (!Callee || !isZeroInitAllocator(Callee, ZeroInitFns)) {
            bool HasZeroMemset = false;
            for (const User *U : CB->users())
              if (auto *MI = dyn_cast<MemSetInst>(U))
                if (MI->getRawDest()->stripPointerCasts() == CB)
                  if (auto *CI = dyn_cast<ConstantInt>(MI->getValue());
                      CI && CI->isZero())
                    HasZeroMemset = true;
            if (!HasZeroMemset)
              Objs[TId].IsZeroInit = false;
          }
        } else if (isa<AllocaInst>(&I)) {
          Objs[TId].IsZeroInit = false;
        }
      }
      if (auto SF = readStructFieldMD(&I))
        getOrCreateStructTypeObj(SF->first);
    }
  }

  // Seed externally-callable function arguments with UNKNOWN_OBJ.
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    bool ExtCallable = false;
    if (F.getName() == "main") {
      ExtCallable = true;
    } else if (!ClosedWorldLTO) {
      if (!F.hasLocalLinkage() || F.hasAddressTaken())
        ExtCallable = true;
    } else {
      // In closed-world LTO, only non-dso_local non-hidden external functions
      // could have outside callers.
      if (!F.hasLocalLinkage() && !F.hasHiddenVisibility() && !F.isDSOLocal())
        ExtCallable = true;
    }
    if (ExtCallable) {
      for (const Argument &A : F.args())
        if (A.getType()->isPointerTy())
          Pts[&A].add(0);
    }
  }

  auto mergePtsVal = [&](const Value *Dst, const Value *Src,
                         uint64_t AddOff = 0) -> bool {
    auto It = Pts.find(Src);
    if (It == Pts.end())
      return false;
    PtsSet Copy = It->second;
    if (!Copy.Unknown && Copy.Ids.empty())
      return false;
    return Pts[Dst].merge(Copy, AddOff);
  };

  // 3. Fast bounded whole-module points-to fixed point.
  constexpr unsigned MaxPtsIters = 20;
  for (unsigned Iter = 0; Iter < MaxPtsIters; ++Iter) {
    bool Progress = false;
    for (const Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (const Instruction &I : instructions(F)) {
        if (auto *BC = dyn_cast<BitCastInst>(&I)) {
          if (BC->getType()->isPointerTy())
            Progress |= mergePtsVal(BC, BC->getOperand(0));
        } else if (auto *ASC = dyn_cast<AddrSpaceCastInst>(&I)) {
          if (ASC->getType()->isPointerTy())
            Progress |= mergePtsVal(ASC, ASC->getOperand(0));
        } else if (auto *GEP = dyn_cast<GetElementPtrInst>(&I)) {
          APInt Off(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
          const Value *B = GEP->stripAndAccumulateConstantOffsets(
              DL, Off, /*AllowNonInbounds=*/true);
          if (!Off.isNegative())
            Progress |= mergePtsVal(GEP, B, Off.getZExtValue());
        } else if (auto *PN = dyn_cast<PHINode>(&I)) {
          if (!PN->getType()->isPointerTy())
            continue;
          for (const Value *Inc : PN->incoming_values()) {
            if (isa<ConstantPointerNull>(Inc) || isa<UndefValue>(Inc))
              continue;
            Progress |= mergePtsVal(PN, Inc);
          }
        } else if (auto *Sel = dyn_cast<SelectInst>(&I)) {
          if (!Sel->getType()->isPointerTy())
            continue;
          for (const Value *Op : {Sel->getTrueValue(), Sel->getFalseValue()}) {
            if (isa<ConstantPointerNull>(Op) || isa<UndefValue>(Op))
              continue;
            Progress |= mergePtsVal(Sel, Op);
          }
        } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
          const Value *Val = SI->getValueOperand();
          if (!Val->getType()->isPointerTy() ||
              isa<ConstantPointerNull>(Val) || isa<UndefValue>(Val))
            continue;
          APInt Off(DL.getIndexTypeSizeInBits(SI->getPointerOperandType()), 0);
          const Value *Base =
              SI->getPointerOperand()->stripAndAccumulateConstantOffsets(
                  DL, Off, /*AllowNonInbounds=*/true);
          auto BIt = Pts.find(Base);
          auto VIt = Pts.find(Val);
          if (BIt != Pts.end() && VIt != Pts.end() && !BIt->second.Unknown &&
              !BIt->second.Ids.empty() && !Off.isNegative()) {
            const PtsSet &BP = BIt->second;
            const PtsSet &VP = VIt->second;
            if (VP.Unknown || !VP.Ids.empty()) {
              uint64_t UOff = Off.getZExtValue();
              for (const PtsEntry &E : BP.Ids)
                if (auto Tot = safeAdd(E.BaseOff, UOff))
                  Progress |= FieldPts[{E.ObjId, *Tot}].merge(VP);
            }
          }
        } else if (auto *LI = dyn_cast<LoadInst>(&I)) {
          if (!LI->getType()->isPointerTy())
            continue;
          APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperandType()), 0);
          const Value *Base =
              LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
                  DL, Off, /*AllowNonInbounds=*/true);
          auto BIt = Pts.find(Base);
          if (BIt != Pts.end()) {
            PtsSet BP = BIt->second;
            if (!BP.Unknown && !BP.Ids.empty() && !Off.isNegative()) {
              uint64_t UOff = Off.getZExtValue();
              for (const PtsEntry &E : BP.Ids) {
                if (auto Tot = safeAdd(E.BaseOff, UOff)) {
                  auto It = FieldPts.find({E.ObjId, *Tot});
                  if (It != FieldPts.end())
                    Progress |= Pts[LI].merge(It->second);
                }
              }
            } else if (BP.Unknown) {
              Progress |= Pts[LI].add(0);
            }
          }
        } else if (auto *CB = dyn_cast<CallBase>(&I)) {
          const Function *Callee = CB->getCalledFunction();
          if (Callee) {
            if (DynAllocFns.count(Callee))
              continue; // Call-site-sensitive; already seeded!
            if (!Callee->isDeclaration()) {
              unsigned NArgs = std::min<unsigned>(CB->arg_size(),
                                                  Callee->arg_size());
              for (unsigned A = 0; A < NArgs; ++A) {
                const Value *Act = CB->getArgOperand(A);
                if (!Act->getType()->isPointerTy() ||
                    !Callee->getArg(A)->getType()->isPointerTy() ||
                    isa<ConstantPointerNull>(Act) || isa<UndefValue>(Act))
                  continue;
                Progress |= mergePtsVal(Callee->getArg(A), Act);
              }
              if (CB->getType()->isPointerTy()) {
                for (const BasicBlock &BB : *Callee) {
                  if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
                    const Value *RV = RI->getReturnValue();
                    if (RV && !isa<ConstantPointerNull>(RV) &&
                        !isa<UndefValue>(RV))
                      Progress |= mergePtsVal(CB, RV);
                  }
                }
              }
            } else if (Callee->isIntrinsic() &&
                       Callee->getIntrinsicID() == Intrinsic::mem_claim &&
                       CB->arg_size() >= 1) {
              Progress |= mergePtsVal(CB, CB->getArgOperand(0));
            } else {
              // External declaration: taint escaped objects & callback funcs.
              if (CB->getType()->isPointerTy())
                Progress |= Pts[CB].add(0);
              for (unsigned A = 0; A < CB->arg_size(); ++A) {
                const Value *Act = CB->getArgOperand(A);
                if (!Act->getType()->isPointerTy() ||
                    isa<ConstantPointerNull>(Act) || isa<UndefValue>(Act))
                  continue;
                if (isExternalReadOnlyOrSafe(Callee, CB, A))
                  continue;
                // Precise byte-range clobber for memcpy/memmove/non-zero memset dst (arg 0):
                bool IsMemCopyDst =
                    (A == 0) &&
                    (isa<MemTransferInst>(CB) || isa<MemSetInst>(CB) ||
                     Callee->getName() == "memcpy" ||
                     Callee->getName() == "memmove" ||
                     Callee->getName() == "memset");
                APInt Off(DL.getIndexTypeSizeInBits(Act->getType()), 0);
                const Value *Base = Act->stripAndAccumulateConstantOffsets(
                    DL, Off, /*AllowNonInbounds=*/true);
                if (IsMemCopyDst && !isa<GEPOperator>(Base) && !Off.isNegative()) {
                  auto AIt = Pts.find(Base);
                  if (AIt != Pts.end() && !AIt->second.Unknown) {
                    uint64_t UOff = Off.getZExtValue();
                    uint64_t Len = std::numeric_limits<uint64_t>::max();
                    if (CB->arg_size() >= 3)
                      if (auto *CI = dyn_cast<ConstantInt>(CB->getArgOperand(2));
                          CI && CI->getBitWidth() <= 64)
                        Len = CI->getZExtValue();
                    for (const PtsEntry &E : AIt->second.Ids) {
                      uint64_t Lo = safeAdd(E.BaseOff, UOff).value_or(0);
                      uint64_t Hi = (Len == std::numeric_limits<uint64_t>::max())
                                        ? Len
                                        : safeAdd(Lo, Len).value_or(
                                              std::numeric_limits<uint64_t>::max());
                      auto &CR = Objs[E.ObjId].ClobberRanges;
                      if (!llvm::is_contained(CR, std::make_pair(Lo, Hi)) &&
                          CR.size() < 32)
                        CR.push_back({Lo, Hi});
                    }
                    continue;
                  }
                }
                auto AIt = Pts.find(Base);
                if (AIt == Pts.end()) continue;
                PtsSet AP = AIt->second;
                for (const PtsEntry &E : AP.Ids) {
                  if (!Objs[E.ObjId].Tainted) { Objs[E.ObjId].Tainted = true; Objs[E.ObjId].TaintReason = ("ext:@" + Callee->getName() + " in @" + F.getName()).str(); }
                  if (Objs[E.ObjId].Kind == StructObjInfo::OK_Func) {
                    const auto *EscF = cast<Function>(Objs[E.ObjId].Root);
                    for (const Argument &FA : EscF->args())
                      if (FA.getType()->isPointerTy())
                        Progress |= Pts[&FA].add(0);
                  }
                }
              }
            }
          } else {
            // Indirect call (vtable / callback): resolve via Pts[FnPtr]!
            const Value *FnPtr = CB->getCalledOperand();
            PtsSet FP = Pts.lookup(FnPtr);
            if (!FP.Unknown && !FP.Ids.empty()) {
              bool ResolvedAny = false;
              for (const PtsEntry &E : FP.Ids) {
                if (E.BaseOff != 0 || Objs[E.ObjId].Kind != StructObjInfo::OK_Func)
                  continue;
                const auto *TargetF = cast<Function>(Objs[E.ObjId].Root);
                if (TargetF->isDeclaration())
                  continue;
                if (!TargetF->isVarArg() &&
                    TargetF->arg_size() != CB->arg_size())
                  continue;
                ResolvedAny = true;
                unsigned NArgs = std::min<unsigned>(CB->arg_size(),
                                                    TargetF->arg_size());
                for (unsigned A = 0; A < NArgs; ++A) {
                  const Value *Act = CB->getArgOperand(A);
                  if (!Act->getType()->isPointerTy() ||
                      !TargetF->getArg(A)->getType()->isPointerTy() ||
                      isa<ConstantPointerNull>(Act) || isa<UndefValue>(Act))
                    continue;
                  Progress |= mergePtsVal(TargetF->getArg(A), Act);
                }
                if (CB->getType()->isPointerTy() &&
                    TargetF->getReturnType()->isPointerTy()) {
                  for (const BasicBlock &BB : *TargetF) {
                    if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
                      const Value *RV = RI->getReturnValue();
                      if (RV && !isa<ConstantPointerNull>(RV) &&
                          !isa<UndefValue>(RV))
                        Progress |= mergePtsVal(CB, RV);
                    }
                  }
                }
              }
              if (!ResolvedAny && CB->getType()->isPointerTy())
                Progress |= Pts[CB].add(0);
            } else {
              if (CB->getType()->isPointerTy())
                Progress |= Pts[CB].add(0);
              for (unsigned A = 0; A < CB->arg_size(); ++A) {
                const Value *Act = CB->getArgOperand(A);
                if (!Act->getType()->isPointerTy())
                  continue;
                APInt Off(DL.getIndexTypeSizeInBits(Act->getType()), 0);
                const Value *Base = Act->stripAndAccumulateConstantOffsets(
                    DL, Off, /*AllowNonInbounds=*/true);
                for (const PtsEntry &E : Pts.lookup(Base).Ids)
                  if (!Objs[E.ObjId].Tainted) { Objs[E.ObjId].Tainted = true; Objs[E.ObjId].TaintReason = ("indcall in @" + F.getName()).str(); }
              }
            }
          }
        }
      }
    }
    if (!Progress)
      break;
  }

  // 4. Collect all stores in the entire module indexed by target ObjId.
  std::vector<SmallVector<StructStoreRec, 8>> ObjStores(Objs.size());
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    const DominatorTree &DT = getDT(F);
    for (const Instruction &I : instructions(F)) {
      auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI)
        continue;
      const Value *Ptr = SI->getPointerOperand();
      APInt Off(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
      const Value *Base =
          Ptr->stripAndAccumulateConstantOffsets(DL, Off,
                                                 /*AllowNonInbounds=*/true);
      uint32_t TaggedTypeObj = 0;
      if (auto SF = readStructFieldMD(SI)) {
        auto TIt = StructTypeToObj.find(SF->first);
        if (TIt != StructTypeToObj.end()) {
          TaggedTypeObj = TIt->second;
          const Value *TagBase =
              (!isa<GEPOperator>(Base) && !Off.isNegative() &&
               Off.getZExtValue() == SF->second)
                  ? Base
                  : (SF->second == 0 ? Ptr->stripPointerCasts() : Base);
          ObjStores[TaggedTypeObj].push_back({SI, &F, TagBase, SF->second});
        }
      }
      if (!isa<GEPOperator>(Base)) {
        const PtsSet &BP = Pts[Base];
        if (!BP.Unknown && !BP.Ids.empty() && !Off.isNegative()) {
          uint64_t UOff = Off.getZExtValue();
          for (const PtsEntry &E : BP.Ids) {
            if (E.ObjId == TaggedTypeObj)
              continue; // already recorded from !mem.struct_field
            if (auto Tot = safeAdd(E.BaseOff, UOff))
              ObjStores[E.ObjId].push_back({SI, &F, Base, *Tot});
          }
        }
        continue;
      }
      // Dynamic-offset GEP: compute minimum constant offset if index >= 0.
      const Value *Cur = Base;
      uint64_t ConstFloor = Off.isNegative() ? 0 : Off.getZExtValue();
      bool NonNegDyn = true;
      while (auto *G = dyn_cast<GEPOperator>(Cur)) {
        for (unsigned Idx = 1; Idx < G->getNumOperands(); ++Idx) {
          const Value *Op = G->getOperand(Idx);
          if (auto *CI = dyn_cast<ConstantInt>(Op)) {
            if (CI->isNegative())
              NonNegDyn = false;
          } else if (!G->hasNoUnsignedWrap() && !isNonNegIntVal(Op, DT, SI)) {
            NonNegDyn = false;
          }
        }
        APInt SubOff(DL.getIndexTypeSizeInBits(G->getPointerOperandType()), 0);
        Cur = G->getPointerOperand()->stripAndAccumulateConstantOffsets(
            DL, SubOff, /*AllowNonInbounds=*/true);
        if (!SubOff.isNegative())
          ConstFloor = safeAdd(ConstFloor, SubOff.getZExtValue()).value_or(0);
        else
          NonNegDyn = false;
      }
      uint64_t DynFloor = NonNegDyn ? ConstFloor : 0;
      const PtsSet &BP = Pts[Cur];
      for (const PtsEntry &E : BP.Ids) {
        uint64_t Adj = NonNegDyn ? safeAdd(E.BaseOff, DynFloor).value_or(0) : 0;
        Objs[E.ObjId].MinDynStoreOff =
            std::min(Objs[E.ObjId].MinDynStoreOff, Adj);
      }
    }
  }

  // 5. Infer Case 1 (Variable-size structs) and Case 2 (Escaping array-pointer
  //    field pairs) for every non-tainted ObjId.
  DenseMap<uint32_t, SmallVector<memannot::FieldItem, 4>> StructFields;

  for (uint32_t ObjId = 1; ObjId < Objs.size(); ++ObjId) {
    const StructObjInfo &Obj = Objs[ObjId];
    if (Obj.Kind == StructObjInfo::OK_Func)
      continue;
    if (Obj.Tainted) {
      if (DebugStructPairs && (Obj.VarSize || Obj.Key.find("ngx_create_temp_buf") != std::string::npos || Obj.Key.find("x264_8_encoder_open") != std::string::npos))
        errs() << "dbg_tainted: " << Obj.Key << " reason=" << Obj.TaintReason << "\n";
      continue;
    }
    const auto &Stores = ObjStores[ObjId];
    if (Stores.empty())
      continue;

    SmallVector<memannot::FieldItem, 4> Items;

    // --- Case 1: Variable-size struct (FK_TailLen / FK_TailEnd) ---
    if (DebugStructPairs && Obj.Kind == StructObjInfo::OK_Alloc && Obj.VarSize) {
      errs() << "dbg_var_cand: " << Obj.Key << " tail=" << Obj.VarSize->TailOff
             << " esz=" << Obj.VarSize->ElemSize
             << " minDyn=" << Obj.MinDynStoreOff
             << " stores=" << Stores.size() << "\n";
    }
    if (Obj.Kind == StructObjInfo::OK_Alloc && Obj.VarSize &&
        Obj.MinDynStoreOff >= Obj.VarSize->TailOff) {
      const auto &VS = *Obj.VarSize;
      const auto *AllocCB = cast<CallBase>(Obj.Root);
      const Function *AllocFn = Obj.ParentFn;
      const DominatorTree &AllocDT = getDT(*AllocFn);

      // Find candidate header fields initialized in AllocFn on AllocCB (or a
      // reload/PHI of AllocCB in AllocFn). Also handle n+1 stored when TailOff > Esz.
      auto isInitOnObj = [&](const StructStoreRec &Rec) -> bool {
        if (Rec.F != AllocFn)
          return false;
        if (Rec.Base == AllocCB && AllocDT.dominates(AllocCB, Rec.SI))
          return true;
        const PtsSet &BP = Pts[Rec.Base];
        if (!BP.Unknown && llvm::is_contained(BP.Ids, PtsEntry{ObjId, 0})) {
          for (const PtsEntry &Other : BP.Ids) {
            if (Other.ObjId == ObjId && Other.BaseOff == 0)
              continue;
            if (Other.BaseOff != 0 || !Objs[Other.ObjId].VarSize ||
                Objs[Other.ObjId].VarSize->TailOff != VS.TailOff ||
                Objs[Other.ObjId].VarSize->ElemSize != VS.ElemSize ||
                Objs[Other.ObjId].VarSize->Count != VS.Count)
              return false;
          }
          return true;
        }
        return false;
      };
      struct TailLenCand { uint64_t TailOff; uint64_t LenOff; bool PlusOne; };
      SmallVector<TailLenCand, 4> CandLens;
      SmallVector<uint64_t, 4> CandEndOffs;
      bool AllowReload = (Obj.AllocStatus == memannot::FS_Assumed);
      for (const auto &Rec : Stores) {
        if (!isInitOnObj(Rec) || Rec.Off >= VS.TailOff)
          continue;
        const Value *SV = Rec.SI->getValueOperand();
        if (matchesCountVal(SV, VS.Count, AllowReload, &DL)) {
          TailLenCand C{VS.TailOff, Rec.Off, false};
          if (!llvm::any_of(CandLens, [&](const TailLenCand &X) {
                return X.TailOff == C.TailOff && X.LenOff == C.LenOff;
              }))
            CandLens.push_back(C);
        } else if (VS.TailOff > VS.ElemSize) {
          // Check SV = Count + 1 (e.g. SQLite UnpackedRecord: Hdr + n*Esz = (Hdr-Esz) + (n+1)*Esz).
          const Value *S = stripSimpleIntCasts(SV);
          const Value *Inner = nullptr;
          if ((match(S, m_Add(m_Value(Inner), m_SpecificInt(1))) ||
               match(S, m_Add(m_SpecificInt(1), m_Value(Inner)))) &&
              matchesCountVal(Inner, VS.Count, AllowReload, &DL) &&
              Rec.Off < VS.TailOff - VS.ElemSize) {
            TailLenCand C{VS.TailOff - VS.ElemSize, Rec.Off, true};
            if (!llvm::any_of(CandLens, [&](const TailLenCand &X) {
                  return X.TailOff == C.TailOff && X.LenOff == C.LenOff;
                }))
              CandLens.push_back(C);
          }
        }
        if (SV->getType()->isPointerTy() &&
            (isPtrPlusBytes(SV, AllocCB, VS.TotalBytes, DL) ||
             isPtrPlusBytes(SV, Rec.Base, VS.TotalBytes, DL))) {
          if (!llvm::is_contained(CandEndOffs, Rec.Off))
            CandEndOffs.push_back(Rec.Off);
        }
      }

      if (DebugStructPairs) errs() << "dbg_c1_cands: " << Obj.Key << " lens=" << CandLens.size() << " ends=" << CandEndOffs.size() << "\n";
      // Verify each CandLen across ALL stores to (ObjId, LenOff) in module.
      for (const TailLenCand &Cand : CandLens) {
        uint64_t LenOff = Cand.LenOff;
        if (Obj.isOffClobbered(LenOff))
          continue;
        bool AllOk = true;
        for (const auto &Rec : Stores) {
          if (Rec.Off != LenOff)
            continue;
          const Value *SV = Rec.SI->getValueOperand();
          if (isInitOnObj(Rec)) {
            if (!Cand.PlusOne && matchesCountVal(SV, VS.Count, AllowReload, &DL))
              continue;
            if (Cand.PlusOne) {
              const Value *S = stripSimpleIntCasts(SV);
              const Value *Inner = nullptr;
              if ((match(S, m_Add(m_Value(Inner), m_SpecificInt(1))) ||
                   match(S, m_Add(m_SpecificInt(1), m_Value(Inner)))) &&
                  matchesCountVal(Inner, VS.Count, AllowReload, &DL))
                continue;
            }
          }
          if (isShrinkingLenStore(SV, Rec.Base, LenOff, DL, getDT(*Rec.F),
                                  Rec.SI))
            continue;
          if (DebugStructPairs) errs() << "dbg_c1_rej: " << Obj.Key << " lenOff=" << LenOff << " in @" << Rec.F->getName() << "\n";
          AllOk = false;
          break;
        }
        if (AllOk) {
          memannot::FieldItem It;
          It.K = memannot::FieldItem::FK_TailLen;
          It.PtrOff = Cand.TailOff;
          It.Val = LenOff;
          It.ElemSize = VS.ElemSize;
          It.OrNull = false;
          It.Status = Obj.AllocStatus;
          It.Origin = memannot::FO_Infer;
          Items.push_back(It);
          if (It.Status == memannot::FS_Proved)
            ++Stats.VarStructsProved;
          else
            ++Stats.VarStructsAssumed;
        }
      }

      // Verify each CandEndOff across ALL stores to (ObjId, EndOff) in module.
      for (uint64_t EndOff : CandEndOffs) {
        if (Obj.isOffClobbered(EndOff))
          continue;
        bool AllOk = true;
        for (const auto &Rec : Stores) {
          if (Rec.Off != EndOff)
            continue;
          const Value *SV = Rec.SI->getValueOperand();
          if (isInitOnObj(Rec) &&
              (isPtrPlusBytes(SV, AllocCB, VS.TotalBytes, DL) ||
               isPtrPlusBytes(SV, Rec.Base, VS.TotalBytes, DL)))
            continue;
          if (isShrinkingEndStore(SV, Rec.Base, VS.TailOff, EndOff, DL))
            continue;
          AllOk = false;
          break;
        }
        if (AllOk) {
          memannot::FieldItem It;
          It.K = memannot::FieldItem::FK_TailEnd;
          It.PtrOff = VS.TailOff;
          It.Val = EndOff;
          It.ElemSize = 1;
          It.OrNull = false;
          It.Status = Obj.AllocStatus;
          It.Origin = memannot::FO_Infer;
          Items.push_back(It);
          if (It.Status == memannot::FS_Proved)
            ++Stats.VarStructsProved;
          else
            ++Stats.VarStructsAssumed;
        }
      }
    }

    if (!Items.empty())
      StructFields[ObjId] = std::move(Items);
  }

  // --- Case 2: Whole-module coinductive fixed-point for escaping array/buffer
  //     pointer field pairs (supports fresh allocs, globals/allocas, sub-slice
  //     copies across structs, cursor updates, and runtime esz=@<ElemSzOff>). ---
  {
    using BaseKey = std::pair<const Function *, const Value *>;
    struct ObjBaseStores {
      SmallVector<BaseKey, 8> BaseKeys;
      DenseMap<BaseKey, SmallVector<const StructStoreRec *, 8>> ByBase;
    };
    std::vector<ObjBaseStores> AllBaseStores(Objs.size());
    for (uint32_t ObjId = 1; ObjId < Objs.size(); ++ObjId) {
      if (Objs[ObjId].Kind == StructObjInfo::OK_Func || Objs[ObjId].Tainted ||
          Objs[ObjId].MinDynStoreOff != std::numeric_limits<uint64_t>::max())
        continue;
      auto &BS = AllBaseStores[ObjId];
      for (const auto &Rec : ObjStores[ObjId]) {
        BaseKey K{Rec.F, Rec.Base};
        auto &Vec = BS.ByBase[K];
        if (Vec.empty())
          BS.BaseKeys.push_back(K);
        Vec.push_back(&Rec);
      }
    }

    struct GlobalPairCand {
      uint32_t ObjId = 0;
      memannot::FieldItem::Kind K = memannot::FieldItem::FK_LenField;
      uint64_t PtrOff = 0;
      uint64_t LimOff = 0;
      uint64_t ElemSize = 1;
      std::optional<uint64_t> ElemSizeOff;
      memannot::FactStatus Status = memannot::FS_Proved;
      bool Alive = true;
      bool sameKey(const GlobalPairCand &O) const {
        return ObjId == O.ObjId && K == O.K && PtrOff == O.PtrOff &&
               LimOff == O.LimOff && ElemSize == O.ElemSize &&
               ElemSizeOff == O.ElemSizeOff;
      }
    };
    std::vector<GlobalPairCand> GlobalCands;
    DenseMap<uint32_t, SmallVector<unsigned, 8>> ObjCandIdxs;

    auto addCand = [&](GlobalPairCand C) {
      if (Objs[C.ObjId].isOffClobbered(C.PtrOff) ||
          Objs[C.ObjId].isOffClobbered(C.LimOff) ||
          (C.ElemSizeOff && Objs[C.ObjId].isOffClobbered(*C.ElemSizeOff)))
        return;
      for (unsigned Idx : ObjCandIdxs[C.ObjId])
        if (GlobalCands[Idx].sameKey(C))
          return;
      unsigned Idx = static_cast<unsigned>(GlobalCands.size());
      GlobalCands.push_back(C);
      ObjCandIdxs[C.ObjId].push_back(Idx);
    };

    // 2a. Discover candidates from base producers (alloc / global / alloca / ABI).
    for (uint32_t ObjId = 1; ObjId < Objs.size(); ++ObjId) {
      const StructObjInfo &Obj = Objs[ObjId];
      const auto &BS = AllBaseStores[ObjId];
      if (BS.BaseKeys.empty())
        continue;
      for (const BaseKey &BK : BS.BaseKeys) {
        const auto &BRecs = BS.ByBase.lookup(BK);
        const DominatorTree &DT = getDT(*BK.first);
        for (const StructStoreRec *PR : BRecs) {
          const Value *PV = PR->SI->getValueOperand();
          if (!PV->getType()->isPointerTy() ||
              isa<ConstantPointerNull>(PV->stripPointerCasts()))
            continue;
          auto AInfo = getStoredPtrAllocInfo(PV, *BK.first, DL, DT, InferredRet,
                                             AssumedRet, &CurObjFields);
          if (!AInfo && Obj.Kind == StructObjInfo::OK_Alloc && Obj.VarSize) {
            APInt POff(DL.getIndexTypeSizeInBits(PV->getType()), 0);
            const Value *PB = PV->stripAndAccumulateConstantOffsets(
                DL, POff, /*AllowNonInbounds=*/true);
            if (PB == BK.second && !POff.isNegative() &&
                POff.getZExtValue() == Obj.VarSize->TailOff) {
              StoredAllocInfo Tmp;
              Tmp.Status = Obj.AllocStatus;
              Tmp.Sz.Count = Obj.VarSize->Count;
              Tmp.Sz.ElemSize = Obj.VarSize->ElemSize;
              AInfo = Tmp;
            }
          }
          if (!AInfo)
            continue;
          for (const StructStoreRec *LR : BRecs) {
            if (LR->Off == PR->Off)
              continue;
            const Value *LV = LR->SI->getValueOperand();
            // Constant-esz FK_LenField candidate:
            if (!AInfo->Sz.DynElemSize && AInfo->Sz.Count &&
                matchesCountVal(LV, AInfo->Sz.Count,
                                AInfo->Status == memannot::FS_Assumed)) {
              GlobalPairCand C;
              C.ObjId = ObjId;
              C.K = memannot::FieldItem::FK_LenField;
              C.PtrOff = PR->Off;
              C.LimOff = LR->Off;
              C.ElemSize = AInfo->Sz.ElemSize;
              C.Status = AInfo->Status;
              addCand(C);
            }
            // Runtime-esz FK_LenField candidate: alloc(n * sz) where n->LR, sz->ER
            if (AInfo->Sz.DynElemSize && AInfo->Sz.Count) {
              for (int Swap = 0; Swap < 2; ++Swap) {
                const Value *CntV = Swap ? AInfo->Sz.DynElemSize : AInfo->Sz.Count;
                const Value *EszV = Swap ? AInfo->Sz.Count : AInfo->Sz.DynElemSize;
                if (!matchesCountVal(LV, CntV,
                                     AInfo->Status == memannot::FS_Assumed))
                  continue;
                for (const StructStoreRec *ER : BRecs) {
                  if (ER->Off == PR->Off || ER->Off == LR->Off)
                    continue;
                  if (matchesCountVal(ER->SI->getValueOperand(), EszV,
                                      AInfo->Status == memannot::FS_Assumed)) {
                    GlobalPairCand C;
                    C.ObjId = ObjId;
                    C.K = memannot::FieldItem::FK_LenField;
                    C.PtrOff = PR->Off;
                    C.LimOff = LR->Off;
                    C.ElemSize = 1;
                    C.ElemSizeOff = ER->Off;
                    C.Status = (AInfo->Status == memannot::FS_Proved &&
                                AInfo->Sz.DynMulNoWrap)
                                   ? memannot::FS_Proved
                                   : memannot::FS_Assumed;
                    addCand(C);
                  }
                }
              }
            }
            // Constant-size global/alloca/alloc FK_LenField candidate:
            if (AInfo->Sz.ConstBytes && *AInfo->Sz.ConstBytes > 0) {
              if (auto Kn = extractConstIntVal(LV, DL);
                  Kn && *Kn > 0 && *Kn <= *AInfo->Sz.ConstBytes) {
                GlobalPairCand C;
                C.ObjId = ObjId;
                C.K = memannot::FieldItem::FK_LenField;
                C.PtrOff = PR->Off;
                C.LimOff = LR->Off;
                C.ElemSize = 1;
                C.Status = AInfo->Status;
                addCand(C);
              }
            }
            // FK_EndField candidate:
            if (LV->getType()->isPointerTy()) {
              bool EndMatch =
                  (AInfo->Sz.ByteSz &&
                   isPtrPlusBytes(LV, PV, AInfo->Sz.ByteSz, DL)) ||
                  (AInfo->Sz.ConstBytes && *AInfo->Sz.ConstBytes > 0 &&
                   LV->stripPointerCasts() != PV->stripPointerCasts() &&
                   isPtrPlusConstLE(LV, PV, *AInfo->Sz.ConstBytes, DL));
              if (EndMatch) {
                GlobalPairCand C;
                C.ObjId = ObjId;
                C.K = memannot::FieldItem::FK_EndField;
                C.PtrOff = PR->Off;
                C.LimOff = LR->Off;
                C.ElemSize = 1;
                C.Status = AInfo->Status;
                addCand(C);
              }
            }
          }
        }
      }
    }

    // Helper: resolve the ObjIds and field offset of a LoadInst (via !mem.struct_field
    // or Pts[Base]).
    auto resolveLoadedField = [&](const LoadInst *LI, const Value *&SrcBase,
                                  uint64_t &SrcOff,
                                  SmallVectorImpl<uint32_t> &SrcObjs) -> bool {
      SrcObjs.clear();
      APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperandType()), 0);
      const Value *B = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, /*AllowNonInbounds=*/true);
      if (auto SF = readStructFieldMD(LI)) {
        auto TIt = StructTypeToObj.find(SF->first);
        if (TIt != StructTypeToObj.end()) {
          SrcOff = SF->second;
          SrcBase = (!isa<GEPOperator>(B) && !Off.isNegative() &&
                     Off.getZExtValue() == SF->second)
                        ? B
                        : (SF->second == 0 ? LI->getPointerOperand()->stripPointerCasts() : B);
          SrcObjs.push_back(TIt->second);
          return true;
        }
      }
      if (!isa<GEPOperator>(B) && !Off.isNegative()) {
        const PtsSet &BP = Pts[B];
        if (!BP.Unknown && !BP.Ids.empty()) {
          SrcBase = B;
          SrcOff = Off.getZExtValue();
          for (const PtsEntry &E : BP.Ids)
            if (E.BaseOff == 0)
              SrcObjs.push_back(E.ObjId);
          return !SrcObjs.empty();
        }
      }
      return false;
    };

    // Helper: check if (SrcObj, SrcPtrOff, SrcLimOff) is currently alive in GlobalCands
    // with matching kind/esz, returning its Status.
    auto findAlivePair = [&](uint32_t SrcObj, memannot::FieldItem::Kind K,
                             uint64_t SrcPtrOff, uint64_t SrcLimOff,
                             uint64_t ElemSize,
                             std::optional<uint64_t> ElemSizeOff)
        -> std::optional<memannot::FactStatus> {
      for (unsigned Idx : ObjCandIdxs[SrcObj]) {
        const auto &C = GlobalCands[Idx];
        if (C.Alive && C.K == K && C.PtrOff == SrcPtrOff &&
            C.LimOff == SrcLimOff && C.ElemSize == ElemSize &&
            C.ElemSizeOff == ElemSizeOff)
          return C.Status;
      }
      return std::nullopt;
    };

    // 2b. Greatest fixed-point verification across all alive candidates.
    for (unsigned Iter = 0; Iter < 16; ++Iter) {
      bool Changed = false;
      for (GlobalPairCand &Cand : GlobalCands) {
        if (!Cand.Alive)
          continue;
        const StructObjInfo &Obj = Objs[Cand.ObjId];
        const auto &BS = AllBaseStores[Cand.ObjId];
        bool AllOk = true;
        memannot::FactStatus MinSt = Cand.Status;

        for (const BaseKey &BK : BS.BaseKeys) {
          const auto &BRecs = BS.ByBase.lookup(BK);
          const DominatorTree &DT = getDT(*BK.first);
          SmallVector<const StructStoreRec *, 4> PtrW, LimW, EszW;
          for (const StructStoreRec *R : BRecs) {
            if (R->Off == Cand.PtrOff)
              PtrW.push_back(R);
            else if (R->Off == Cand.LimOff)
              LimW.push_back(R);
            else if (Cand.ElemSizeOff && R->Off == *Cand.ElemSizeOff)
              EszW.push_back(R);
          }
          if (PtrW.empty() && LimW.empty() && EszW.empty())
            continue;

          SmallPtrSet<const StoreInst *, 4> VerifiedLim, VerifiedEsz;

          // Verify every PtrOff write in this (Fn, Base).
          for (const StructStoreRec *PR : PtrW) {
            const Value *PV = PR->SI->getValueOperand();
            if (!PV->getType()->isPointerTy()) {
              AllOk = false;
              break;
            }
            if (isa<ConstantPointerNull>(PV->stripPointerCasts())) {
              bool LimZero = false;
              for (const StructStoreRec *LR : LimW) {
                const Value *LV = LR->SI->getValueOperand();
                if ((Cand.K == memannot::FieldItem::FK_LenField &&
                     isZeroLenVal(LV)) ||
                    (Cand.K == memannot::FieldItem::FK_EndField &&
                     isa<ConstantPointerNull>(LV->stripPointerCasts()))) {
                  VerifiedLim.insert(LR->SI);
                  LimZero = true;
                }
              }
              if (LimZero || (Obj.IsZeroInit && LimW.empty()) ||
                  isOnNullReturnPath(PR->SI))
                continue;
              AllOk = false;
              break;
            }

            // Empty range write for FK_EndField: end = ptr (range [p, p)).
            if (Cand.K == memannot::FieldItem::FK_EndField) {
              bool EmptyMatch = false;
              for (const StructStoreRec *LR : LimW) {
                if (LR->SI->getValueOperand()->stripPointerCasts() ==
                    PV->stripPointerCasts()) {
                  VerifiedLim.insert(LR->SI);
                  EmptyMatch = true;
                }
              }
              if (EmptyMatch)
                continue;
            }

            // Check fresh base producer (alloc / global / alloca / ABI).
            auto AInfo =
                getStoredPtrAllocInfo(PV, *BK.first, DL, DT, InferredRet,
                                      AssumedRet, &CurObjFields);
            bool PairedOk = false;
            if (AInfo) {
              if (Cand.K == memannot::FieldItem::FK_LenField) {
                if (Cand.ElemSizeOff) {
                  // Runtime element-size field verification:
                  for (const StructStoreRec *LR : LimW) {
                    const Value *LV = LR->SI->getValueOperand();
                    if (isZeroLenVal(LV)) {
                      VerifiedLim.insert(LR->SI);
                      PairedOk = true;
                      continue;
                    }
                    // Case 1: dynamic alloc(n * sz)
                    if (AInfo->Sz.DynElemSize && AInfo->Sz.Count) {
                      for (int Swap = 0; Swap < 2; ++Swap) {
                        const Value *CntV =
                            Swap ? AInfo->Sz.DynElemSize : AInfo->Sz.Count;
                        const Value *EszV =
                            Swap ? AInfo->Sz.Count : AInfo->Sz.DynElemSize;
                        if (!matchesCountVal(LV, CntV,
                                             AInfo->Status ==
                                                 memannot::FS_Assumed))
                          continue;
                        // EszV either stored in EszW or loaded from (Base + *ElemSizeOff)
                        bool EszOk = false;
                        for (const StructStoreRec *ER : EszW) {
                          if (matchesCountVal(ER->SI->getValueOperand(), EszV,
                                              AInfo->Status ==
                                                  memannot::FS_Assumed)) {
                            VerifiedEsz.insert(ER->SI);
                            EszOk = true;
                          }
                        }
                        if (!EszOk && EszW.empty() &&
                            isLoadOfStructField(EszV, BK.second,
                                                *Cand.ElemSizeOff, DL))
                          EszOk = true;
                        if (EszOk) {
                          VerifiedLim.insert(LR->SI);
                          PairedOk = true;
                          if (!AInfo->Sz.DynMulNoWrap)
                            MinSt = memannot::FS_Assumed;
                        }
                      }
                    }
                    // Case 2: constant alloc(ConstBytes) with constant n, sz
                    if (!PairedOk && AInfo->Sz.ConstBytes) {
                      if (auto Kn = extractConstIntVal(LV, DL)) {
                        for (const StructStoreRec *ER : EszW) {
                          if (auto Ksz = extractConstIntVal(
                                  ER->SI->getValueOperand(), DL)) {
                            if (auto Prod = safeMul(*Kn, *Ksz);
                                Prod && *Prod <= *AInfo->Sz.ConstBytes) {
                              VerifiedLim.insert(LR->SI);
                              VerifiedEsz.insert(ER->SI);
                              PairedOk = true;
                            }
                          }
                        }
                      }
                    }
                  }
                } else {
                  for (const StructStoreRec *LR : LimW) {
                    const Value *LV = LR->SI->getValueOperand();
                    bool Match = false;
                    if (isZeroLenVal(LV)) {
                      Match = true;
                    } else if (!AInfo->Sz.DynElemSize && AInfo->Sz.Count &&
                               AInfo->Sz.ElemSize == Cand.ElemSize &&
                               matchesCountVal(LV, AInfo->Sz.Count,
                                               AInfo->Status ==
                                                   memannot::FS_Assumed)) {
                      Match = true;
                    } else if (AInfo->Sz.ConstBytes) {
                      if (auto Kn = extractConstIntVal(LV, DL)) {
                        if (auto Need = safeMul(*Kn, Cand.ElemSize);
                            Need && *Need <= *AInfo->Sz.ConstBytes)
                          Match = true;
                      }
                    }
                    if (Match) {
                      VerifiedLim.insert(LR->SI);
                      PairedOk = true;
                    }
                  }
                  if (!PairedOk && Obj.IsZeroInit && LimW.empty())
                    PairedOk = true;
                }
              } else { // FK_EndField
                for (const StructStoreRec *LR : LimW) {
                  const Value *LV = LR->SI->getValueOperand();
                  if (!LV->getType()->isPointerTy())
                    continue;
                  bool Match =
                      (AInfo->Sz.ByteSz &&
                       isPtrPlusBytes(LV, PV, AInfo->Sz.ByteSz, DL)) ||
                      (AInfo->Sz.ConstBytes &&
                       isPtrPlusConstLE(LV, PV, *AInfo->Sz.ConstBytes, DL)) ||
                      (LV->stripPointerCasts() == PV->stripPointerCasts());
                  if (Match) {
                    VerifiedLim.insert(LR->SI);
                    PairedOk = true;
                  }
                }
                if (!PairedOk && isOnNullReturnPath(PR->SI))
                  PairedOk = true;
              }
              if (PairedOk) {
                if (AInfo->Status == memannot::FS_Assumed)
                  MinSt = memannot::FS_Assumed;
                continue;
              }
            }

            // Coinductive sub-slice copy from an alive (SrcObj, SrcPtrOff, SrcLimOff):
            //   dst->ptr = src->ptr [+ k]; dst->end = src->end; (or dst->len = src->len)
            bool SubSliceOk = false;
            APInt SubOff(DL.getIndexTypeSizeInBits(PV->getType()), 0);
            const Value *PVBase = PV->stripAndAccumulateConstantOffsets(
                DL, SubOff, /*AllowNonInbounds=*/true);
            if (auto *SrcLoad = dyn_cast<LoadInst>(PVBase->stripPointerCasts());
                SrcLoad && !SubOff.isNegative()) {
              const Value *SrcBase = nullptr;
              uint64_t SrcPtrOff = 0;
              SmallVector<uint32_t, 4> SrcObjs;
              if (resolveLoadedField(SrcLoad, SrcBase, SrcPtrOff, SrcObjs)) {
                if (Cand.K == memannot::FieldItem::FK_EndField) {
                  // Case A: paired LimW copies SrcBase's EndOff
                  for (const StructStoreRec *LR : LimW) {
                    auto *LimLoad = dyn_cast<LoadInst>(
                        LR->SI->getValueOperand()->stripPointerCasts());
                    if (!LimLoad)
                      continue;
                    const Value *LimSrcBase = nullptr;
                    uint64_t SrcEndOff = 0;
                    SmallVector<uint32_t, 4> LimSrcObjs;
                    if (!resolveLoadedField(LimLoad, LimSrcBase, SrcEndOff,
                                            LimSrcObjs) ||
                        LimSrcBase != SrcBase)
                      continue;
                    bool AllSrcAlive = true;
                    memannot::FactStatus CopySt = memannot::FS_Proved;
                    for (uint32_t SO : SrcObjs) {
                      auto St = findAlivePair(SO, memannot::FieldItem::FK_EndField,
                                              SrcPtrOff, SrcEndOff, 1,
                                              std::nullopt);
                      if (!St) {
                        AllSrcAlive = false;
                        break;
                      }
                      if (*St == memannot::FS_Assumed)
                        CopySt = memannot::FS_Assumed;
                    }
                    if (AllSrcAlive && SubOff.isZero()) {
                      VerifiedLim.insert(LR->SI);
                      if (CopySt == memannot::FS_Assumed)
                        MinSt = memannot::FS_Assumed;
                      SubSliceOk = true;
                    }
                  }
                  // Case B: same struct reset (b->pos = b->start when (start, end)
                  // is alive on b and end is untouched).
                  if (!SubSliceOk && LimW.empty() && SrcBase == BK.second &&
                      SubOff.isZero()) {
                    if (auto St = findAlivePair(
                            Cand.ObjId, memannot::FieldItem::FK_EndField,
                            SrcPtrOff, Cand.LimOff, 1, std::nullopt)) {
                      if (*St == memannot::FS_Assumed)
                        MinSt = memannot::FS_Assumed;
                      SubSliceOk = true;
                    }
                  }
                } else { // FK_LenField copy: dst->ptr = src->ptr; dst->len = src->len
                  if (SubOff.isZero()) {
                    for (const StructStoreRec *LR : LimW) {
                      auto *LimLoad = dyn_cast<LoadInst>(
                          stripSimpleIntCasts(LR->SI->getValueOperand()));
                      if (!LimLoad)
                        continue;
                      const Value *LimSrcBase = nullptr;
                      uint64_t SrcLenOff = 0;
                      SmallVector<uint32_t, 4> LimSrcObjs;
                      if (!resolveLoadedField(LimLoad, LimSrcBase, SrcLenOff,
                                              LimSrcObjs) ||
                          LimSrcBase != SrcBase)
                        continue;
                      bool AllSrcAlive = true;
                      memannot::FactStatus CopySt = memannot::FS_Proved;
                      for (uint32_t SO : SrcObjs) {
                        auto St = findAlivePair(
                            SO, memannot::FieldItem::FK_LenField, SrcPtrOff,
                            SrcLenOff, Cand.ElemSize, Cand.ElemSizeOff);
                        if (!St) {
                          AllSrcAlive = false;
                          break;
                        }
                        if (*St == memannot::FS_Assumed)
                          CopySt = memannot::FS_Assumed;
                      }
                      if (AllSrcAlive) {
                        VerifiedLim.insert(LR->SI);
                        if (CopySt == memannot::FS_Assumed)
                          MinSt = memannot::FS_Assumed;
                        SubSliceOk = true;
                      }
                    }
                  }
                }
              }
            }
            if (SubSliceOk)
              continue;

            // For FK_EndField, also allow safe cursor updates toward EndOff!
            if (Cand.K == memannot::FieldItem::FK_EndField && LimW.empty() &&
                isSafeCursorPtrStore(PV, BK.second, Cand.PtrOff, Cand.LimOff,
                                     DL, DT, PR->SI))
              continue;

            AllOk = false;
            break;
          }
          if (!AllOk)
            break;

          // Verify remaining LimOff writes in this (Fn, Base).
          for (const StructStoreRec *LR : LimW) {
            if (VerifiedLim.count(LR->SI))
              continue;
            const Value *LV = LR->SI->getValueOperand();
            if (Cand.K == memannot::FieldItem::FK_LenField) {
              if (isShrinkingLenStore(LV, BK.second, Cand.LimOff, DL, DT,
                                      LR->SI))
                continue;
            } else {
              if (isShrinkingEndStore(LV, BK.second, Cand.PtrOff, Cand.LimOff,
                                      DL) ||
                  isLoadOfStructField(LV, BK.second, Cand.PtrOff, DL))
                continue;
            }
            AllOk = false;
            break;
          }
          if (!AllOk)
            break;

          // Verify remaining ElemSizeOff writes (must not increase ElemSizeOff).
          for (const StructStoreRec *ER : EszW) {
            if (VerifiedEsz.count(ER->SI))
              continue;
            if (isShrinkingLenStore(ER->SI->getValueOperand(), BK.second,
                                    *Cand.ElemSizeOff, DL, DT, ER->SI))
              continue;
            AllOk = false;
            break;
          }
          if (!AllOk)
            break;
        }

        if (!AllOk) {
          Cand.Alive = false;
          Changed = true;
        } else if (MinSt != Cand.Status) {
          Cand.Status = MinSt;
          Changed = true;
        }
      }
      if (!Changed)
        break;
    }

    // 2c. Commit all surviving candidates into StructFields.
    for (const GlobalPairCand &Cand : GlobalCands) {
      if (!Cand.Alive)
        continue;
      memannot::FieldItem It;
      It.K = Cand.K;
      It.PtrOff = Cand.PtrOff;
      It.Val = Cand.LimOff;
      It.ElemSize = Cand.ElemSize;
      It.ElemSizeOff = Cand.ElemSizeOff;
      It.OrNull = true;
      It.Status = Cand.Status;
      It.Origin = memannot::FO_Infer;
      auto &Items = StructFields[Cand.ObjId];
      if (!llvm::is_contained(Items, It)) {
        Items.push_back(It);
        if (It.Status == memannot::FS_Proved)
          ++Stats.EscPairsProved;
        else
          ++Stats.EscPairsAssumed;
      }
    }
  }

  // [LLM-generated] 2d. Size-field invariant inference (st=proved):
  //   (a) len_field <= cap_field: when (PtrOff, CapOff) is a proved FK_LenField
  //       pair and every module-wide write to LenOff is 0, cap, shrinking, or
  //       incremented under a dominating len < cap (or <= cap) guard, infer
  //       (PtrOff, LenOff) as a proved FK_LenField pair too.
  //   (b) start <= pos <= last <= end: when (StartOff, EndOff) is a proved
  //       FK_EndField pair and every module-wide write to LastOff stays in
  //       [start, end] (and similarly PosOff in [start, last]), infer
  //       (StartOff, LastOff) and (PosOff, LastOff) as proved FK_EndField pairs.
  {
    auto stripInvVal = [](const Value *V) -> const Value * {
      SmallPtrSet<const Value *, 8> Seen;
      while (V && Seen.insert(V).second) {
        if (auto *C = dyn_cast<CastInst>(V)) {
          V = C->getOperand(0);
          continue;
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
    };

    auto sameFieldVal = [&](const Value *A, const Value *Base, uint64_t Off) -> bool {
      if (isLoadOfStructField(A, Base, Off, DL))
        return true;
      const Value *SA = stripInvVal(A);
      return SA != A && isLoadOfStructField(SA, Base, Off, DL);
    };

    auto isDominatedByCmpToField = [&](const Value *LHS, const Value *Base,
                                       uint64_t BoundOff, bool StrictLT,
                                       const DominatorTree &DT,
                                       const Instruction *At) -> bool {
      const Value *SL = stripInvVal(LHS);
      const BasicBlock *Cur = At->getParent();
      const DomTreeNode *Node = DT.getNode(Cur);
      for (unsigned Depth = 0; Node && Depth < 8; ++Depth) {
        const DomTreeNode *IDom = Node->getIDom();
        if (!IDom)
          break;
        const BasicBlock *PredBB = IDom->getBlock();
        if (auto *BI = dyn_cast<CondBrInst>(PredBB->getTerminator())) {
          if (auto *IC = dyn_cast<ICmpInst>(BI->getCondition())) {
            bool TrueDom =
                DT.dominates(BasicBlockEdge(PredBB, BI->getSuccessor(0)), Cur);
            bool FalseDom =
                DT.dominates(BasicBlockEdge(PredBB, BI->getSuccessor(1)), Cur);
            if (TrueDom != FalseDom) {
              ICmpInst::Predicate P =
                  TrueDom ? IC->getPredicate() : IC->getInversePredicate();
              const Value *Op0 = stripInvVal(IC->getOperand(0));
              const Value *Op1 = stripInvVal(IC->getOperand(1));
              bool Direct = (Op0 == SL && sameFieldVal(Op1, Base, BoundOff));
              bool Swapped = (Op1 == SL && sameFieldVal(Op0, Base, BoundOff));
              if (Swapped)
                P = ICmpInst::getSwappedPredicate(P);
              if (Direct || Swapped) {
                if (StrictLT) {
                  if (P == ICmpInst::ICMP_ULT || P == ICmpInst::ICMP_SLT ||
                      P == ICmpInst::ICMP_NE)
                    return true;
                } else {
                  if (P == ICmpInst::ICMP_ULE || P == ICmpInst::ICMP_SLE ||
                      P == ICmpInst::ICMP_ULT || P == ICmpInst::ICMP_SLT ||
                      P == ICmpInst::ICMP_EQ)
                    return true;
                }
              }
            }
          }
        }
        Node = IDom;
      }
      return false;
    };

    auto decomposePlusConst = [&](const Value *V, const Value *&BaseOut,
                                  uint64_t &AddOut) -> bool {
      if (auto *BO = dyn_cast<BinaryOperator>(V)) {
        if (BO->getOpcode() == Instruction::Add) {
          if (auto *CI = dyn_cast<ConstantInt>(BO->getOperand(1))) {
            if (!CI->isNegative()) {
              BaseOut = BO->getOperand(0);
              AddOut = CI->getZExtValue();
              return true;
            }
          } else if (auto *CI = dyn_cast<ConstantInt>(BO->getOperand(0))) {
            if (!CI->isNegative()) {
              BaseOut = BO->getOperand(1);
              AddOut = CI->getZExtValue();
              return true;
            }
          }
        }
      }
      if (V->getType()->isPointerTy()) {
        APInt Off(DL.getIndexTypeSizeInBits(V->getType()), 0);
        const Value *B = V->stripAndAccumulateConstantOffsets(
            DL, Off, /*AllowNonInbounds=*/true);
        if (B != V && !Off.isNegative()) {
          BaseOut = B;
          AddOut = Off.getZExtValue();
          return true;
        }
      }
      return false;
    };

    for (uint32_t ObjId = 1; ObjId < Objs.size(); ++ObjId) {
      auto SFIt = StructFields.find(ObjId);
      if (SFIt == StructFields.end() || SFIt->second.empty())
        continue;
      if (ObjId >= ObjStores.size() || ObjStores[ObjId].empty())
        continue;

      // Collect all distinct written field offsets on ObjId.
      SmallVector<uint64_t, 8> WrittenOffs;
      DenseMap<uint64_t, SmallVector<const StructStoreRec *, 4>> StoresByOff;
      for (const StructStoreRec &SR : ObjStores[ObjId]) {
        if (SR.Off >= Objs[ObjId].MinDynStoreOff)
          continue;
        auto &Vec = StoresByOff[SR.Off];
        if (Vec.empty())
          WrittenOffs.push_back(SR.Off);
        Vec.push_back(&SR);
      }

      SmallVector<memannot::FieldItem, 4> ProvedSnap;
      for (const memannot::FieldItem &It : SFIt->second)
        if (It.Status == memannot::FS_Proved)
          ProvedSnap.push_back(It);

      auto hasPair = [&](memannot::FieldItem::Kind K, uint64_t POff,
                         uint64_t LOff) {
        for (const memannot::FieldItem &Ex : StructFields[ObjId])
          if (Ex.K == K && Ex.PtrOff == POff && Ex.Val == LOff)
            return true;
        return false;
      };

      // (a) len_field <= cap_field
      for (const memannot::FieldItem &CapIt : ProvedSnap) {
        if (CapIt.K != memannot::FieldItem::FK_LenField)
          continue;
        uint64_t PtrOff = CapIt.PtrOff;
        uint64_t CapOff = CapIt.Val;
        for (uint64_t LenOff : WrittenOffs) {
          if (LenOff == PtrOff || LenOff == CapOff)
            continue;
          if (CapIt.ElemSizeOff && LenOff == *CapIt.ElemSizeOff)
            continue;
          if (hasPair(memannot::FieldItem::FK_LenField, PtrOff, LenOff))
            continue;
          const auto &WS = StoresByOff[LenOff];
          if (WS.empty())
            continue;
          bool AllOk = true;
          auto checkLenVal = [&](auto &Self, const Value *SV,
                                 const StructStoreRec &SR,
                                 const DominatorTree &DT,
                                 unsigned Depth) -> bool {
            if (Depth > 3)
              return false;
            if (!SV->getType()->isIntegerTy() && !SV->getType()->isPointerTy())
              return false;
            if (isZeroLenVal(SV) || sameFieldVal(SV, SR.Base, CapOff) ||
                sameFieldVal(SV, SR.Base, LenOff))
              return true;
            if (isShrinkingLenStore(SV, SR.Base, LenOff, DL, DT, SR.SI))
              return true;
            if (isDominatedByCmpToField(SV, SR.Base, CapOff, /*StrictLT=*/false,
                                        DT, SR.SI))
              return true;
            if (auto *Sel = dyn_cast<SelectInst>(SV)) {
              return Self(Self, Sel->getTrueValue(), SR, DT, Depth + 1) &&
                     Self(Self, Sel->getFalseValue(), SR, DT, Depth + 1);
            }
            const Value *OldV = nullptr;
            uint64_t K = 0;
            if (decomposePlusConst(SV, OldV, K) &&
                sameFieldVal(OldV, SR.Base, LenOff)) {
              if (K == 0)
                return true;
              if (K == 1 && isDominatedByCmpToField(OldV, SR.Base, CapOff,
                                                    /*StrictLT=*/true, DT,
                                                    SR.SI))
                return true;
              if (isDominatedByCmpToField(SV, SR.Base, CapOff,
                                          /*StrictLT=*/false, DT, SR.SI))
                return true;
            }
            return false;
          };
          bool HasNonZero = false;
          for (const StructStoreRec *SR : WS) {
            const Value *SV = SR->SI->getValueOperand();
            if (!isZeroLenVal(SV))
              HasNonZero = true;
            const DominatorTree &DT = getDT(*const_cast<Function *>(SR->F));
            if (!checkLenVal(checkLenVal, SV, *SR, DT, 0)) {
              AllOk = false;
              break;
            }
          }
          if (AllOk && HasNonZero) {
            memannot::FieldItem NewIt = CapIt;
            NewIt.Val = LenOff;
            NewIt.Status = memannot::FS_Proved;
            NewIt.Origin = memannot::FO_Infer;
            StructFields[ObjId].push_back(NewIt);
            ++Stats.EscPairsProved;
            ++Stats.SizeInvPairs;
          }
        }
      }

      // (b) start <= pos <= last <= end
      auto isFixedBaseField = [&](uint64_t Off) -> bool {
        for (const StructStoreRec *SR : StoresByOff[Off]) {
          const Value *SV = SR->SI->getValueOperand();
          if (auto *G = dyn_cast<GEPOperator>(SV)) {
            if (!G->hasAllZeroIndices() &&
                sameFieldVal(G->getPointerOperand(), SR->Base, Off))
              return false;
          }
          const Value *OldV = nullptr;
          uint64_t K = 0;
          if (decomposePlusConst(SV, OldV, K) && K > 0 &&
              sameFieldVal(OldV, SR->Base, Off))
            return false;
        }
        return true;
      };
      auto checkPtrBoundedBy = [&](uint64_t LoOff, uint64_t HiOff,
                                   uint64_t MidOff) -> bool {
        if (!isFixedBaseField(LoOff))
          return false;
        const auto &WS = StoresByOff[MidOff];
        if (WS.empty())
          return false;
        const auto &LoWS = StoresByOff[LoOff];
        bool HasProgress = false;
        for (const StructStoreRec *SR : WS) {
          const Value *SV = SR->SI->getValueOperand();
          if (!SV->getType()->isPointerTy())
            return false;
          if (isa<ConstantPointerNull>(SV->stripPointerCasts()))
            continue;
          if (sameFieldVal(SV, SR->Base, LoOff) ||
              sameFieldVal(SV, SR->Base, HiOff) ||
              sameFieldVal(SV, SR->Base, MidOff))
            continue;
          if (isShrinkingEndStore(SV, SR->Base, LoOff, MidOff, DL))
            continue;
          // Same (Fn, Base) also stores SV into LoOff (e.g. b->start = p; b->last = p;).
          bool SameInitAsLo = false;
          for (const StructStoreRec *LSR : LoWS) {
            if (LSR->F == SR->F && LSR->Base == SR->Base &&
                LSR->SI->getValueOperand()->stripPointerCasts() ==
                    SV->stripPointerCasts()) {
              SameInitAsLo = true;
              break;
            }
          }
          if (SameInitAsLo)
            continue;
          const DominatorTree &DT = getDT(*const_cast<Function *>(SR->F));
          if (isDominatedByCmpToField(SV, SR->Base, HiOff, /*StrictLT=*/false,
                                      DT, SR->SI))
            continue;
          const Value *OldV = nullptr;
          uint64_t K = 0;
          if (decomposePlusConst(SV, OldV, K) &&
              sameFieldVal(OldV, SR->Base, MidOff)) {
            if (K == 0)
              continue;
            if (K == 1 && isDominatedByCmpToField(OldV, SR->Base, HiOff,
                                                  /*StrictLT=*/true, DT,
                                                  SR->SI)) {
              HasProgress = true;
              continue;
            }
            if (isDominatedByCmpToField(SV, SR->Base, HiOff, /*StrictLT=*/false,
                                        DT, SR->SI)) {
              HasProgress = true;
              continue;
            }
          }
          return false;
        }
        return HasProgress;
      };

      for (const memannot::FieldItem &EndIt : ProvedSnap) {
        if (EndIt.K != memannot::FieldItem::FK_EndField)
          continue;
        uint64_t StartOff = EndIt.PtrOff;
        uint64_t EndOff = EndIt.Val;
        SmallVector<uint64_t, 4> ProvedMids;
        for (uint64_t LastOff : WrittenOffs) {
          if (LastOff == StartOff || LastOff == EndOff)
            continue;
          if (hasPair(memannot::FieldItem::FK_EndField, StartOff, LastOff)) {
            ProvedMids.push_back(LastOff);
            continue;
          }
          if (checkPtrBoundedBy(StartOff, EndOff, LastOff)) {
            memannot::FieldItem NewIt = EndIt;
            NewIt.Val = LastOff;
            NewIt.Status = memannot::FS_Proved;
            NewIt.Origin = memannot::FO_Infer;
            StructFields[ObjId].push_back(NewIt);
            ++Stats.EscPairsProved;
            ++Stats.SizeInvPairs;
            ProvedMids.push_back(LastOff);
          }
        }
        // Second hop: pos in [start, last] -> (pos, last) proved!
        for (uint64_t LastOff : ProvedMids) {
          for (uint64_t PosOff : WrittenOffs) {
            if (PosOff == StartOff || PosOff == EndOff || PosOff == LastOff)
              continue;
            if (hasPair(memannot::FieldItem::FK_EndField, PosOff, LastOff))
              continue;
            if (checkPtrBoundedBy(StartOff, LastOff, PosOff)) {
              memannot::FieldItem NewIt = EndIt;
              NewIt.PtrOff = PosOff;
              NewIt.Val = LastOff;
              NewIt.Status = memannot::FS_Proved;
              NewIt.Origin = memannot::FO_Infer;
              StructFields[ObjId].push_back(NewIt);
              ++Stats.EscPairsProved;
              ++Stats.SizeInvPairs;
            }
          }
        }
      }
    }
  }

  // 6. Emit module-level !cheri.struct.fields named metadata (merging any
  //    pre-existing st=assumed sidecar annotations imported by
  //    cheri-link-contracts, with inferred st=proved taking precedence) and
  //    attach !mem.struct_fields / !mem.arg_struct_fields.
  StringMap<SmallVector<memannot::FieldItem, 4>> AnnotByKey;
  std::vector<std::string> AnnotOrder;
  if (NamedMDNode *ExistingNMD =
          M.getNamedMetadata(memannot::StructFieldsNamedMD)) {
    for (MDNode *Op : ExistingNMD->operands()) {
      if (Op->getNumOperands() < 2)
        continue;
      auto *K = dyn_cast<MDString>(Op->getOperand(0));
      auto *V = dyn_cast<MDString>(Op->getOperand(1));
      if (!K || !V || !K->getString().starts_with("type:"))
        continue;
      SmallVector<memannot::FieldItem, 4> Parsed;
      if (!memannot::parseFieldItems(V->getString(), Parsed))
        continue;
      auto &Dest = AnnotByKey[K->getString()];
      if (Dest.empty())
        AnnotOrder.push_back(K->getString().str());
      for (memannot::FieldItem &It : Parsed) {
        if (It.Status != memannot::FS_Assumed)
          continue; // Only sidecar st=assumed entries merge here.
        if (!llvm::is_contained(Dest, It))
          Dest.push_back(It);
      }
    }
    Stats.AnnotStructTypes = AnnotOrder.size();
  }

  if (StructFields.empty() && AnnotOrder.empty())
    return Stats;

  LLVMContext &Ctx = M.getContext();
  NamedMDNode *NMD = M.getOrInsertNamedMetadata(memannot::StructFieldsNamedMD);
  DenseMap<uint32_t, MDNode *> ObjMD;
  StringMap<MDNode *> MergedMD;
  StringSet<> EmittedTypeKeys;

  for (uint32_t ObjId = 1; ObjId < Objs.size(); ++ObjId) {
    auto It = StructFields.find(ObjId);
    if (It == StructFields.end())
      continue;
    // Merge any sidecar st=assumed items for the same type key, letting
    // inferred st=proved items take precedence for the same (K, PtrOff).
    auto AIt = AnnotByKey.find(Objs[ObjId].Key);
    if (AIt != AnnotByKey.end()) {
      for (const memannot::FieldItem &Ann : AIt->second) {
        bool ProvedCovers = false;
        for (const memannot::FieldItem &Inf : It->second) {
          if (Inf.Status == memannot::FS_Proved && Inf.K == Ann.K &&
              Inf.PtrOff == Ann.PtrOff) {
            ProvedCovers = true;
            break;
          }
        }
        if (!ProvedCovers && !llvm::is_contained(It->second, Ann))
          It->second.push_back(Ann);
      }
      EmittedTypeKeys.insert(Objs[ObjId].Key);
    }
    std::string FStr = memannot::printFieldItems(It->second);
    MDNode *Node = MDNode::get(
        Ctx, {MDString::get(Ctx, Objs[ObjId].Key), MDString::get(Ctx, FStr)});
    NMD->addOperand(Node);
    ObjMD[ObjId] = Node;
    Changed = true;
    if (DumpInferredFields) {
      errs() << "inferred_struct_fields: " << Objs[ObjId].Key << " " << FStr
             << "\n";
    }
  }

  auto getMDForPts = [&](const PtsSet &P) -> MDNode * {
    if (P.Unknown || P.Ids.empty())
      return nullptr;
    if (P.Ids.size() == 1 && P.Ids[0].BaseOff == 0) {
      auto It = ObjMD.find(P.Ids[0].ObjId);
      return It == ObjMD.end() ? nullptr : It->second;
    }
    SmallVector<memannot::FieldItem, 4> Combined;
    bool First = true;
    for (const PtsEntry &E : P.Ids) {
      if (E.BaseOff != 0)
        return nullptr;
      auto It = StructFields.find(E.ObjId);
      if (It == StructFields.end() || It->second.empty())
        return nullptr;
      if (First) {
        Combined = It->second;
        First = false;
      } else {
        SmallVector<memannot::FieldItem, 4> Next;
        intersectStructFieldItems(Combined, It->second, Next);
        Combined = std::move(Next);
        if (Combined.empty())
          return nullptr;
      }
    }
    if (Combined.empty())
      return nullptr;
    std::string FStr = memannot::printFieldItems(Combined);
    auto &Slot = MergedMD[FStr];
    if (!Slot) {
      Slot = MDNode::get(
          Ctx, {MDString::get(Ctx, "merged"), MDString::get(Ctx, FStr)});
      NMD->addOperand(Slot);
    }
    return Slot;
  };

  for (GlobalVariable &GV : M.globals()) {
    if (MDNode *MD = getMDForPts(Pts[&GV])) {
      GV.setMetadata(memannot::StructFieldsInstMD, MD);
      ++Stats.AnnotatedVals;
      Changed = true;
    }
  }
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    SmallVector<Metadata *, 8> ArgMDs;
    Type *I32 = Type::getInt32Ty(Ctx);
    for (Argument &A : F.args()) {
      if (!A.getType()->isPointerTy())
        continue;
      if (MDNode *MD = getMDForPts(Pts[&A])) {
        ArgMDs.push_back(ConstantAsMetadata::get(
            ConstantInt::get(I32, A.getArgNo())));
        ArgMDs.push_back(MD);
        ++Stats.AnnotatedVals;
      }
    }
    if (!ArgMDs.empty()) {
      F.setMetadata(memannot::ArgStructFieldsMD, MDNode::get(Ctx, ArgMDs));
      Changed = true;
    }
    for (Instruction &I : instructions(F)) {
      if (!I.getType()->isPointerTy())
        continue;
      if (!isa<LoadInst, CallBase, PHINode, SelectInst, AllocaInst>(&I))
        continue;
      if (MDNode *MD = getMDForPts(Pts[&I])) {
        I.setMetadata(memannot::StructFieldsInstMD, MD);
        ++Stats.AnnotatedVals;
        Changed = true;
      }
    }
  }

  // [LLM-generated] 7. Protective IR llvm.mem.claim tightening for st=assumed
  //    struct-field contracts. When a function loads s->ptr (tagged with
  //    !mem.struct_field !{"struct.X", PtrOff}) covered by an st=assumed
  //    contract AND also loads the corresponding s->len / s->end from the same
  //    struct base pointer s, emit llvm.mem.claim(ptr, bytes, CK_Slice |
  //    CF_Untrusted [| CF_Nullable]) so cheri-bounds-lowering narrows the
  //    capability to the annotated bounds. Never mints st=proved and never
  //    elides any bounds check.
  StringMap<SmallVector<memannot::FieldItem, 4>> AssumedTypeItems;
  for (MDNode *Op : NMD->operands()) {
    if (Op->getNumOperands() < 2)
      continue;
    auto *K = dyn_cast<MDString>(Op->getOperand(0));
    auto *V = dyn_cast<MDString>(Op->getOperand(1));
    if (!K || !V || !K->getString().starts_with("type:"))
      continue;
    StringRef TypeName = K->getString().drop_front(5);
    SmallVector<memannot::FieldItem, 4> Parsed;
    if (!memannot::parseFieldItems(V->getString(), Parsed))
      continue;
    DenseSet<uint64_t> ProvedPtrOffs;
    for (const memannot::FieldItem &It : Parsed)
      if (It.Status == memannot::FS_Proved)
        ProvedPtrOffs.insert(It.PtrOff);
    auto &Dest = AssumedTypeItems[TypeName];
    for (const memannot::FieldItem &It : Parsed) {
      if (It.Status != memannot::FS_Assumed)
        continue;
      if (It.K != memannot::FieldItem::FK_LenField &&
          It.K != memannot::FieldItem::FK_EndField)
        continue;
      if (ProvedPtrOffs.count(It.PtrOff))
        continue;
      if (!llvm::is_contained(Dest, It))
        Dest.push_back(It);
    }
  }

  if (!AssumedTypeItems.empty()) {
    Type *I64 = Type::getInt64Ty(Ctx);
    auto getFieldTag = [](const LoadInst *LI, StringRef &TName,
                          uint64_t &Off) -> bool {
      MDNode *MD = LI->getMetadata(memannot::StructFieldMD);
      if (!MD || MD->getNumOperands() < 2)
        return false;
      auto *S = dyn_cast<MDString>(MD->getOperand(0));
      auto *C = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(1));
      if (!S || !C)
        return false;
      TName = S->getString();
      Off = C->getZExtValue();
      return true;
    };
    auto getLoadBase = [&](const LoadInst *LI, uint64_t ExpectedOff) -> const Value * {
      APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperand()->getType()), 0);
      const Value *B = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, /*AllowNonInbounds=*/true);
      if (Off.isNegative() || Off.getZExtValue() != ExpectedOff)
        return nullptr;
      return B->stripPointerCasts();
    };
    auto toI64 = [&](Value *V, IRBuilder<> &B) -> Value * {
      if (V->getType()->isPointerTy()) {
        if (DL.isFatPointer(V->getType()))
          return B.CreateIntrinsic(Intrinsic::cheri_cap_address_get,
                                   {I64}, {V});
        return B.CreatePtrToInt(V, I64);
      }
      if (V->getType()->isIntegerTy())
        return B.CreateZExtOrTrunc(V, I64);
      return nullptr;
    };

    for (Function &F : M) {
      if (F.isDeclaration() || F.isIntrinsic())
        continue;
      SmallVector<LoadInst *, 16> PtrLoads;
      DenseMap<std::pair<const Value *, uint64_t>, SmallVector<LoadInst *, 2>>
          FieldLoads;
      for (Instruction &I : instructions(F)) {
        auto *LI = dyn_cast<LoadInst>(&I);
        if (!LI)
          continue;
        StringRef TName;
        uint64_t Off = 0;
        if (!getFieldTag(LI, TName, Off))
          continue;
        auto AIt = AssumedTypeItems.find(TName);
        if (AIt == AssumedTypeItems.end() || AIt->second.empty())
          continue;
        const Value *Base = getLoadBase(LI, Off);
        if (!Base)
          continue;
        FieldLoads[{Base, Off}].push_back(LI);
        if (LI->getType()->isPointerTy())
          PtrLoads.push_back(LI);
      }
      if (PtrLoads.empty())
        continue;
      const DominatorTree &DT = getDT(F);
      for (LoadInst *LB : PtrLoads) {
        // Idempotent: skip if LB already feeds a mem.claim.
        bool AlreadyClaimed = false;
        for (const User *U : LB->users()) {
          if (auto *II = dyn_cast<IntrinsicInst>(U))
            if (II->getIntrinsicID() == Intrinsic::mem_claim &&
                II->getArgOperand(0) == LB) {
              AlreadyClaimed = true;
              break;
            }
        }
        if (AlreadyClaimed)
          continue;
        StringRef TName;
        uint64_t PtrOff = 0;
        if (!getFieldTag(LB, TName, PtrOff))
          continue;
        const Value *Base = getLoadBase(LB, PtrOff);
        if (!Base)
          continue;
        auto AIt = AssumedTypeItems.find(TName);
        if (AIt == AssumedTypeItems.end())
          continue;

        for (const memannot::FieldItem &It : AIt->second) {
          if (It.PtrOff != PtrOff)
            continue;
          auto LimIt = FieldLoads.find({Base, It.Val});
          if (LimIt == FieldLoads.end())
            continue;
          // Pick a load LL of LimOff that dominates LB, or is in the same block
          // and dominated by LB (insert claim after the later of LB and LL).
          LoadInst *LL = nullptr;
          Instruction *InsertAfter = nullptr;
          for (LoadInst *Cand : LimIt->second) {
            if (DT.dominates(Cand, LB)) {
              LL = Cand;
              InsertAfter = LB;
              break;
            }
            if (Cand->getParent() == LB->getParent() && DT.dominates(LB, Cand)) {
              LL = Cand;
              InsertAfter = Cand;
              break;
            }
          }
          if (!LL || !InsertAfter)
            continue;

          LoadInst *LE = nullptr;
          if (It.K == memannot::FieldItem::FK_LenField && It.ElemSizeOff) {
            auto EszIt = FieldLoads.find({Base, *It.ElemSizeOff});
            if (EszIt == FieldLoads.end())
              continue;
            for (LoadInst *Cand : EszIt->second) {
              if (DT.dominates(Cand, InsertAfter)) {
                LE = Cand;
                break;
              }
              if (Cand->getParent() == InsertAfter->getParent() &&
                  DT.dominates(InsertAfter, Cand)) {
                LE = Cand;
                InsertAfter = Cand;
                break;
              }
            }
            if (!LE)
              continue;
          }

          Instruction *InsertPt = InsertAfter->getNextNode();
          if (!InsertPt)
            continue;
          IRBuilder<> B(InsertPt);
          Value *Bytes = nullptr;
          SmallPtrSet<const Instruction *, 8> ClaimHelpers;
          auto trackHelper = [&](Value *V) {
            if (auto *I = dyn_cast_or_null<Instruction>(V))
              ClaimHelpers.insert(I);
          };
          if (It.K == memannot::FieldItem::FK_LenField) {
            Value *Len64 = toI64(LL, B);
            trackHelper(Len64);
            Value *Esz64 =
                LE ? toI64(LE, B) : ConstantInt::get(I64, It.ElemSize);
            trackHelper(Esz64);
            if (!Len64 || !Esz64)
              continue;
            Bytes = (It.ElemSize == 1 && !LE)
                        ? Len64
                        : B.CreateMul(Len64, Esz64, "struct.claim.bytes");
            trackHelper(Bytes);
          } else {
            Value *BaseAddr = toI64(LB, B);
            Value *EndAddr = toI64(LL, B);
            trackHelper(BaseAddr);
            trackHelper(EndAddr);
            if (!BaseAddr || !EndAddr)
              continue;
            Value *Diff = B.CreateSub(EndAddr, BaseAddr, "struct.claim.diff");
            Value *Cmp = B.CreateICmpULE(BaseAddr, EndAddr);
            Bytes = B.CreateSelect(Cmp, Diff, ConstantInt::get(I64, 0),
                                   "struct.claim.bytes");
            trackHelper(Diff);
            trackHelper(Cmp);
            trackHelper(Bytes);
          }
          uint64_t Flags = memannot::CK_Slice | memannot::CF_Untrusted |
                           (It.OrNull ? memannot::CF_Nullable : 0);
          Instruction *Claim = cast<Instruction>(B.CreateIntrinsic(
              Intrinsic::mem_claim, {LB->getType()},
              {LB, Bytes, ConstantInt::get(I64, Flags)}, nullptr,
              "struct.claim"));
          ClaimHelpers.insert(Claim);

          SmallVector<Use *, 8> UsesToReplace;
          for (Use &U : LB->uses()) {
            auto *UI = dyn_cast<Instruction>(U.getUser());
            if (!UI || ClaimHelpers.count(UI))
              continue;
            if (auto *II = dyn_cast<IntrinsicInst>(UI))
              if (II->getIntrinsicID() == Intrinsic::mem_fact ||
                  II->getIntrinsicID() == Intrinsic::mem_claim)
                continue;
            if (DT.dominates(Claim, U))
              UsesToReplace.push_back(&U);
          }
          if (UsesToReplace.empty()) {
            // No dominated uses to protect: clean up unused claim.
            Claim->eraseFromParent();
            continue;
          }
          for (Use *U : UsesToReplace)
            U->set(Claim);
          ++Stats.TightenStructField;
          Changed = true;
          break; // Tighten each ptr load at most once.
        }
      }
    }
  }

  return Stats;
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

  // [LLM-generated] Load module-level !cheri.struct.sizes and populate
  // ABI-typed fixed-size struct & array parameter spans (!mem.arg_struct_type,
  // !mem.arg_array_span) so interprocedural propagation & proving can use them.
  StringMap<ModuleStructSize> StructSizes = loadModuleStructSizes(M, DL);
  ArgByteMap AbiStructParamBytes;
  for (Function &F : M) {
    if (F.isDeclaration() || F.isIntrinsic())
      continue;
    if (MDNode *MD = F.getMetadata(memannot::ArgStructTypeMD)) {
      for (unsigned I = 0; I + 1 < MD->getNumOperands(); I += 2) {
        auto *IdxC = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(I));
        auto *NameS = dyn_cast<MDString>(MD->getOperand(I + 1));
        if (!IdxC || !NameS)
          continue;
        unsigned ArgNo = IdxC->getZExtValue();
        if (ArgNo >= F.arg_size() || !F.getArg(ArgNo)->getType()->isPointerTy())
          continue;
        auto SIt = StructSizes.find(NameS->getString());
        if (SIt != StructSizes.end() && SIt->second.FixedPrefix > 0)
          AbiStructParamBytes[F.getArg(ArgNo)] = SIt->second.FixedPrefix;
      }
    }
    if (MDNode *MD = F.getMetadata(memannot::ArgArraySpanMD)) {
      for (unsigned I = 0; I + 1 < MD->getNumOperands(); I += 2) {
        auto *IdxC = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(I));
        auto *BytesC = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(I + 1));
        if (!IdxC || !BytesC || BytesC->isZero())
          continue;
        unsigned ArgNo = IdxC->getZExtValue();
        if (ArgNo >= F.arg_size() || !F.getArg(ArgNo)->getType()->isPointerTy())
          continue;
        auto &Slot = AbiStructParamBytes[F.getArg(ArgNo)];
        Slot = Slot ? std::min(Slot, BytesC->getZExtValue()) : BytesC->getZExtValue();
      }
    }
  }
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
                                     InferredRet, Visited, &ObjFields, 0,
                                     &AbiStructParamBytes, &InferredParamBytes);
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

  // [LLM-generated] 2c. Coinductive struct-pointer field (S, ptr_off) -> ConstBound
  //     inference (greatest fixed point over all visible stores to !mem.struct_field
  //     pointer fields; strictly st=proved only, never uses st=assumed).
  StructPtrFieldMap StructPtrFieldBounds;
  {
    StringSet<> ClobberedStructs;
    StringMap<DenseMap<uint64_t, SmallVector<const StoreInst *, 4>>> PtrStores;
    for (const Function &F : M) {
      if (F.isDeclaration() || F.isIntrinsic())
        continue;
      for (const Instruction &I : instructions(F)) {
        if (auto *MTI = dyn_cast<MemTransferInst>(&I)) {
          const Value *Dst = MTI->getDest()->stripPointerCasts();
          if (auto *Inst = dyn_cast<Instruction>(Dst)) {
            if (MDNode *MD = Inst->getMetadata(memannot::StructTypeMD); MD && MD->getNumOperands() >= 1)
              if (auto *S = dyn_cast<MDString>(MD->getOperand(0)))
                ClobberedStructs.insert(S->getString());
          }
          continue;
        }
        auto *SI = dyn_cast<StoreInst>(&I);
        if (!SI || !SI->getValueOperand()->getType()->isPointerTy())
          continue;
        MDNode *MD = SI->getMetadata(memannot::StructFieldMD);
        if (!MD || MD->getNumOperands() < 2)
          continue;
        auto *S = dyn_cast<MDString>(MD->getOperand(0));
        auto *C = mdconst::dyn_extract_or_null<ConstantInt>(MD->getOperand(1));
        if (!S || !C || C->isNegative())
          continue;
        PtrStores[S->getString()][C->getZExtValue()].push_back(SI);
      }
    }
    // Seed all non-clobbered candidates with >= 1 non-null store.
    for (auto &SKV : PtrStores) {
      if (ClobberedStructs.count(SKV.getKey()))
        continue;
      for (auto &FKV : SKV.second) {
        bool AnyNonNull = false;
        for (const StoreInst *SI : FKV.second)
          if (!isa<ConstantPointerNull>(SI->getValueOperand()))
            AnyNonNull = true;
        if (AnyNonNull)
          StructPtrFieldBounds[SKV.getKey()][FKV.first] =
              std::numeric_limits<uint64_t>::max();
      }
    }
    for (unsigned Iter = 0; Iter < 6; ++Iter) {
      bool ChangedFP = false;
      for (auto &SKV : PtrStores) {
        auto BIt = StructPtrFieldBounds.find(SKV.getKey());
        if (BIt == StructPtrFieldBounds.end())
          continue;
        SmallVector<uint64_t, 4> ToErase;
        for (auto &FKV : BIt->second) {
          uint64_t Off = FKV.first;
          uint64_t NextMin = std::numeric_limits<uint64_t>::max();
          bool Alive = true;
          for (const StoreInst *SI : SKV.second[Off]) {
            const Value *SV = SI->getValueOperand();
            if (isa<ConstantPointerNull>(SV))
              continue;
            const Function &SF = *SI->getFunction();
            SmallPtrSet<const Value *, 16> Visited;
            auto B = computeConstBound(SV, SF, DL, getDT(SF), InferredRet,
                                       Visited, &ObjFields, 0,
                                       &AbiStructParamBytes,
                                       &InferredParamBytes,
                                       &StructPtrFieldBounds, &StructSizes);
            if (!B || B->RemBytes == 0) {
              Alive = false;
              break;
            }
            NextMin = std::min(NextMin, B->RemBytes);
          }
          if (!Alive || NextMin == std::numeric_limits<uint64_t>::max()) {
            ToErase.push_back(Off);
            ChangedFP = true;
          } else if (NextMin != FKV.second) {
            FKV.second = NextMin;
            ChangedFP = true;
          }
        }
        for (uint64_t Off : ToErase)
          BIt->second.erase(Off);
      }
      if (!ChangedFP)
        break;
    }
  }

  // [LLM-generated] Protective llvm.mem.claim tightening on entry for any
  // parameter carrying an st=assumed constant mem.span (never emits
  // !mem.alloc_inbounds).
  {
    Type *I64 = Type::getInt64Ty(M.getContext());
    for (Function &F : M) {
      if (F.isDeclaration() || F.isIntrinsic() || F.empty())
        continue;
      for (Argument &A : F.args()) {
        if (!A.getType()->isPointerTy() || A.use_empty())
          continue;
        if (parseProvedSpanToExpr(F.getAttributes().getParamAttrs(A.getArgNo()), false))
          continue;
        bool OrNull = false;
        auto E = parseAssumedSpanToExpr(F.getAttributes().getParamAttrs(A.getArgNo()), OrNull);
        if (!E || E->K != RetSizeExpr::K_Const || E->C == 0)
          continue;
        bool AlreadyClaimed = false;
        for (const User *U : A.users()) {
          if (auto *II = dyn_cast<IntrinsicInst>(U))
            if (II->getIntrinsicID() == Intrinsic::mem_claim && II->getArgOperand(0) == &A) {
              AlreadyClaimed = true;
              break;
            }
        }
        if (AlreadyClaimed)
          continue;
        IRBuilder<> B(&*F.getEntryBlock().getFirstInsertionPt());
        uint64_t Flags = memannot::CK_Param | memannot::CF_Untrusted |
                         (OrNull ? memannot::CF_Nullable : 0);
        Instruction *Claim = cast<Instruction>(B.CreateIntrinsic(
            Intrinsic::mem_claim, {A.getType()},
            {&A, ConstantInt::get(I64, E->C), ConstantInt::get(I64, Flags)},
            nullptr, "param.claim"));
        SmallVector<Use *, 8> ToRep;
        for (Use &U : A.uses()) {
          auto *UI = dyn_cast<Instruction>(U.getUser());
          if (!UI || UI == Claim)
            continue;
          if (auto *II = dyn_cast<IntrinsicInst>(UI))
            if (II->getIntrinsicID() == Intrinsic::mem_fact ||
                II->getIntrinsicID() == Intrinsic::mem_claim)
              continue;
          ToRep.push_back(&U);
        }
        for (Use *U : ToRep)
          U->set(Claim);
        Changed = true;
      }
    }
  }

  // 3. Standalone constant-size / constant-offset spatial safety proving on
  //    every load and store.
  uint64_t ModTotalLS = 0, ModProvedLS = 0;
  uint64_t ModAlloca = 0, ModGlobal = 0, ModLibc = 0, ModInfAlloc = 0;
  uint64_t ModCallerParam = 0, ModAbiParam = 0, ModAbiStructParam = 0, ModStructPtrField = 0;
  uint64_t ModFixedStructField = 0, ModRangeProved = 0;
  uint64_t ModAbiRet = 0, ModFieldLoad = 0, ModMixed = 0;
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
                                 &ObjFields, 0, &AbiStructParamBytes,
                                 &InferredParamBytes, &StructPtrFieldBounds,
                                 &StructSizes);
      BoundSource ProvenSrc = BoundSource::None;
      if (B && AccessSize <= B->RemBytes) {
        ProvenSrc = B->Src;
      } else if (tryProveDynamicGepBounds(Ptr, AccessSize, F, DL, DT,
                                          InferredRet, &ObjFields,
                                          &AbiStructParamBytes,
                                          &InferredParamBytes, &I,
                                          &StructPtrFieldBounds, &StructSizes)) {
        ProvenSrc = BoundSource::RangeProved;
      } else if (MDNode *SFMD = I.getMetadata(memannot::StructFieldMD);
                 SFMD && SFMD->getNumOperands() >= 2) {
        auto *NameS = dyn_cast<MDString>(SFMD->getOperand(0));
        auto *OffC = mdconst::dyn_extract_or_null<ConstantInt>(SFMD->getOperand(1));
        if (NameS && OffC && !OffC->isNegative()) {
          auto SIt = StructSizes.find(NameS->getString());
          if (SIt != StructSizes.end()) {
            uint64_t Off = OffC->getZExtValue();
            uint64_t FP = SIt->second.FixedPrefix;
            if (Off <= FP && AccessSize <= FP - Off)
              ProvenSrc = BoundSource::FixedStructField;
          }
        }
      }
      if (ProvenSrc == BoundSource::None)
        continue;

      I.setMetadata("mem.alloc_inbounds", InboundsMD);
      Changed = true;
      ++ModProvedLS;
      ++NumProvedLoadsStores;
      switch (ProvenSrc) {
      case BoundSource::CallerParam:
        ++ModCallerParam;
        ++NumProvedAbiParam;
        break;
      case BoundSource::AbiStructParam:
        ++ModAbiStructParam;
        ++NumProvedAbiParam;
        break;
      case BoundSource::StructPtrField:
        ++ModStructPtrField;
        break;
      case BoundSource::FixedStructField:
        ++ModFixedStructField;
        break;
      case BoundSource::RangeProved:
        ++ModRangeProved;
        break;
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

  // 2b. Whole-module struct-level variable-size & escaping array-field pair
  //     inference (emits !cheri.struct.fields / !mem.struct_fields metadata).
  StructFieldInferenceStats SFStats = runStructFieldPairInference(
      M, DL, getDT, InferredRet, AssumedRet, AllocatorFuncs, PoolAllocFuncs,
      ObjFields, Changed);

  // [LLM-generated] 2c. Assumed struct-field contracts from pre-InstCombine
  // !mem.struct_type / !mem.struct_field / !cheri.struct.sizes metadata:
  //   (a) Static/stack FAM objects storing a unique header integer field
  //       (LenOff < FixedPrefix) -> FK_TailLen (st=assumed).
  //   (b) Constant-initialized named %struct.<Name> globals copied into stack
  //       structs (e.g. struct Span s = { data, data + 8 }) -> FK_EndField /
  //       FK_LenField (st=assumed).
  {
    LLVMContext &Ctx = M.getContext();
    auto mergeStructFieldMD = [&](StringRef StructName,
                                  const memannot::FieldItem &Item) -> MDNode * {
      NamedMDNode *NMD =
          M.getOrInsertNamedMetadata(memannot::StructFieldsNamedMD);
      std::string WantKey = ("type:" + StructName).str();
      for (unsigned I = 0, E = NMD->getNumOperands(); I < E; ++I) {
        MDNode *Op = NMD->getOperand(I);
        if (!Op || Op->getNumOperands() < 2)
          continue;
        auto *K = dyn_cast<MDString>(Op->getOperand(0));
        auto *V = dyn_cast<MDString>(Op->getOperand(1));
        if (!K || !V || K->getString() != WantKey)
          continue;
        SmallVector<memannot::FieldItem, 4> Existing;
        memannot::parseFieldItems(V->getString(), Existing);
        for (const memannot::FieldItem &Ex : Existing) {
          if ((Ex.K == Item.K && Ex.PtrOff == Item.PtrOff &&
               Ex.Val == Item.Val) ||
              (Ex.Status == memannot::FS_Proved && Ex.K == Item.K &&
               Ex.PtrOff == Item.PtrOff))
            return Op;
        }
        Existing.push_back(Item);
        MDNode *NewOp = MDNode::get(
            Ctx, {MDString::get(Ctx, WantKey),
                  MDString::get(Ctx, memannot::printFieldItems(Existing))});
        NMD->setOperand(I, NewOp);
        Changed = true;
        return NewOp;
      }
      MDNode *NewOp = MDNode::get(
          Ctx, {MDString::get(Ctx, WantKey),
                MDString::get(Ctx, memannot::printFieldItems({Item}))});
      NMD->addOperand(NewOp);
      Changed = true;
      return NewOp;
    };

    // (a) Static/stack FAM objects with !mem.struct_type and a unique header
    // integer field written via !mem.struct_field.
    StringMap<uint64_t> FamHdrSize;
    if (NamedMDNode *SzNMD = M.getNamedMetadata(memannot::StructSizesNamedMD)) {
      for (const MDNode *Op : SzNMD->operands()) {
        if (!Op || Op->getNumOperands() < 4)
          continue;
        auto *NS = dyn_cast<MDString>(Op->getOperand(0));
        auto *PM = dyn_cast<ConstantAsMetadata>(Op->getOperand(1));
        auto *FM = dyn_cast<ConstantAsMetadata>(Op->getOperand(3));
        auto *PC = PM ? dyn_cast<ConstantInt>(PM->getValue()) : nullptr;
        auto *FC = FM ? dyn_cast<ConstantInt>(FM->getValue()) : nullptr;
        if (NS && PC && FC && !FC->isZero())
          FamHdrSize[NS->getString()] = PC->getZExtValue();
      }
    }
    if (!FamHdrSize.empty()) {
      StringMap<std::set<uint64_t>> FamIntStoreOffs;
      for (Function &F : M) {
        if (F.isDeclaration())
          continue;
        for (Instruction &I : instructions(F)) {
          auto *SI = dyn_cast<StoreInst>(&I);
          if (!SI || !SI->getValueOperand()->getType()->isIntegerTy())
            continue;
          MDNode *MD = SI->getMetadata(memannot::StructFieldMD);
          if (!MD || MD->getNumOperands() < 2)
            continue;
          auto *NS = dyn_cast<MDString>(MD->getOperand(0));
          auto *CM = dyn_cast<ConstantAsMetadata>(MD->getOperand(1));
          auto *CI = CM ? dyn_cast<ConstantInt>(CM->getValue()) : nullptr;
          if (!NS || !CI || CI->isNegative())
            continue;
          auto HIt = FamHdrSize.find(NS->getString());
          if (HIt != FamHdrSize.end() && CI->getZExtValue() < HIt->second)
            FamIntStoreOffs[NS->getString()].insert(CI->getZExtValue());
        }
      }
      for (const auto &KV : FamIntStoreOffs) {
        if (KV.second.size() != 1)
          continue;
        uint64_t LenOff = *KV.second.begin();
        uint64_t HdrOff = FamHdrSize[KV.getKey()];
        memannot::FieldItem It;
        It.K = memannot::FieldItem::FK_TailLen;
        It.PtrOff = HdrOff;
        It.Val = LenOff;
        It.ElemSize = 1;
        It.OrNull = true;
        It.Status = memannot::FS_Assumed;
        It.Origin = memannot::FO_Infer;
        MDNode *Node = mergeStructFieldMD(KV.getKey(), It);
        for (GlobalVariable &GV : M.globals()) {
          if (MDNode *TM = GV.getMetadata(memannot::StructTypeMD))
            if (TM->getNumOperands() >= 1)
              if (auto *TS = dyn_cast<MDString>(TM->getOperand(0));
                  TS && TS->getString() == KV.getKey() &&
                  !GV.getMetadata(memannot::StructFieldsInstMD))
                GV.setMetadata(memannot::StructFieldsInstMD, Node);
        }
      }
    }

    // (b) Constant-initialized named %struct.<Name> globals: detect
    // FK_EndField (ptr @G, gep @G + k) and FK_LenField (ptr @G, int k <= sz).
    for (const GlobalVariable &GV : M.globals()) {
      if (!GV.hasInitializer() || !GV.isConstant())
        continue;
      auto *CS = dyn_cast<ConstantStruct>(GV.getInitializer());
      if (!CS)
        continue;
      StructType *ST = CS->getType();
      if (!ST->hasName() || !ST->getName().starts_with("struct."))
        continue;
      StringRef SName = ST->getName();
      if (SName == "struct.anon" || SName.starts_with("struct.anon."))
        continue;
      const StructLayout *SL = DL.getStructLayout(ST);
      struct PtrSlot { uint64_t Off; const GlobalVariable *Base; uint64_t BaseOff; uint64_t BaseSz; };
      struct IntSlot { uint64_t Off; uint64_t Val; };
      SmallVector<PtrSlot, 4> Ptrs;
      SmallVector<IntSlot, 4> Ints;
      for (unsigned FI = 0, FE = ST->getNumElements(); FI < FE; ++FI) {
        uint64_t FOff = SL->getElementOffset(FI);
        Constant *Elem = CS->getOperand(FI);
        if (Elem->getType()->isPointerTy()) {
          APInt O(64, 0);
          const Value *Root = Elem->stripAndAccumulateConstantOffsets(DL, O, true);
          if (auto *Target = dyn_cast<GlobalVariable>(Root)) {
            Type *TT = Target->getValueType();
            if (TT->isSized() && !O.isNegative()) {
              uint64_t TSz = DL.getTypeAllocSize(TT).getFixedValue();
              Ptrs.push_back({FOff, Target, O.getZExtValue(), TSz});
            }
          }
        } else if (auto *CI = dyn_cast<ConstantInt>(Elem)) {
          if (!CI->isNegative())
            Ints.push_back({FOff, CI->getZExtValue()});
        }
      }
      for (const PtrSlot &P : Ptrs) {
        for (const PtrSlot &E : Ptrs) {
          if (P.Off == E.Off || P.Base != E.Base)
            continue;
          if (E.BaseOff >= P.BaseOff && E.BaseOff <= P.BaseSz) {
            memannot::FieldItem It;
            It.K = memannot::FieldItem::FK_EndField;
            It.PtrOff = P.Off;
            It.Val = E.Off;
            It.ElemSize = 1;
            It.OrNull = true;
            It.Status = memannot::FS_Assumed;
            It.Origin = memannot::FO_Infer;
            mergeStructFieldMD(SName, It);
          }
        }
        for (const IntSlot &N : Ints) {
          if (P.BaseOff + N.Val <= P.BaseSz && N.Val > 0) {
            memannot::FieldItem It;
            It.K = memannot::FieldItem::FK_LenField;
            It.PtrOff = P.Off;
            It.Val = N.Off;
            It.ElemSize = 1;
            It.OrNull = true;
            It.Status = memannot::FS_Assumed;
            It.Origin = memannot::FO_Infer;
            mergeStructFieldMD(SName, It);
          }
        }
      }
    }
  }
  NumVarSizeStructsProved += SFStats.VarStructsProved;
  NumVarSizeStructsAssumed += SFStats.VarStructsAssumed;
  NumEscapingPairsProved += SFStats.EscPairsProved;
  NumEscapingPairsAssumed += SFStats.EscPairsAssumed;
  NumStructMDAnnotatedVals += SFStats.AnnotatedVals;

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
           << " caller_param=" << ModCallerParam
           << " abi_param=" << ModAbiParam
           << " abi_struct_param=" << ModAbiStructParam
           << " struct_ptr_field=" << ModStructPtrField
           << " fixed_struct_field=" << ModFixedStructField
           << " range_proved=" << ModRangeProved
           << " abi_ret=" << ModAbiRet
           << " field_load=" << ModFieldLoad
           << " mixed=" << ModMixed
           << " assumed_roots=" << RootAssumedAllocs.size()
           << " assumed_trans=" << TransitiveAssumedAllocs.size()
           << " tighten_pool_ret=" << ModTightenPoolRet
           << " tighten_assumed_ret=" << ModTightenAssumedRet
           << " tighten_decl_call=" << ModTightenDeclCall
           << " assumed_calls=" << ModAssumedCalls
           << " var_structs_proved=" << SFStats.VarStructsProved
           << " var_structs_assumed=" << SFStats.VarStructsAssumed
           << " esc_pairs_proved=" << SFStats.EscPairsProved
           << " esc_pairs_assumed=" << SFStats.EscPairsAssumed
           << " size_inv_pairs=" << SFStats.SizeInvPairs
           << " annot_struct_types=" << SFStats.AnnotStructTypes
           << " tighten_struct_field=" << SFStats.TightenStructField
           << " struct_md_vals=" << SFStats.AnnotatedVals << "\n";
  }

  return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

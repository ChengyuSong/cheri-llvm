// [LLM-generated] CHERI purecap CFI / WPD codegen: llvm.type.test and
// llvm.type.checked.load are emitted with addrspace(200) (capability) operands
// instead of crashing with an addrspace(0) signature.
// RUN: %riscv64_cheri_purecap_cc1 -O1 -fvisibility=hidden -flto -flto-unit -fsanitize=cfi-icall,cfi-vcall -fsanitize-trap=cfi-icall,cfi-vcall -emit-llvm -o - %s | FileCheck %s --check-prefixes=CFI
// RUN: %riscv64_cheri_purecap_cc1 -O1 -fvisibility=hidden -flto -flto-unit -fsanitize=cfi-icall,cfi-vcall -fsanitize-trap=cfi-icall,cfi-vcall -fwhole-program-vtables -emit-llvm -o - %s | FileCheck %s --check-prefixes=CFI-WPD
// RUN: %riscv64_cheri_purecap_cc1 -O1 -fvisibility=hidden -flto -flto-unit -fwhole-program-vtables -emit-llvm -o - %s | FileCheck %s --check-prefixes=WPD

struct Base {
  virtual int f(int x);
};

typedef int (*fn_ii)(int);

// CFI-LABEL: define {{.*}}@_Z5icallPFiiEi(
// CFI: [[T:%.*]] = {{.*}}call addrspace(200) i1 @llvm.type.test.p200(ptr addrspace(200) %fp, metadata !"_ZTSFiiE")
// CFI: call addrspace(200) void @llvm.ubsantrap(i8 2)
// CFI: declare i1 @llvm.type.test.p200(ptr addrspace(200), metadata)
int icall(fn_ii fp, int x) { return fp(x); }

// CFI-LABEL: define {{.*}}@_Z5vcallP4Base(
// CFI: [[VT:%.*]] = load ptr addrspace(200), ptr addrspace(200) %b
// CFI: call addrspace(200) i1 @llvm.type.test.p200(ptr addrspace(200) [[VT]], metadata !"_ZTS4Base")
// CFI: call addrspace(200) void @llvm.ubsantrap(i8 2)

// CFI-WPD-LABEL: define {{.*}}@_Z5vcallP4Base(
// CFI-WPD: call addrspace(200) { ptr addrspace(200), i1 } @llvm.type.checked.load.p200.p200(ptr addrspace(200) %{{.*}}, i32 0, metadata !"_ZTS4Base")

// WPD-LABEL: define {{.*}}@_Z5vcallP4Base(
// WPD: [[T:%.*]] = {{.*}}call addrspace(200) i1 @llvm.type.test.p200(ptr addrspace(200) %{{.*}}, metadata !"_ZTS4Base")
// WPD: call addrspace(200) void @llvm.assume(i1 [[T]])
int vcall(Base *b) { return b->f(1); }

// CFI-WPD: declare { ptr addrspace(200), i1 } @llvm.type.checked.load.p200.p200(ptr addrspace(200), i32, metadata)

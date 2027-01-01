; [LLM-generated] Allocation-site initialization (UniSan-style): an unsafe
; stack allocation is zeroed right after the alloca, using ABI init facts as
; callee summaries. Only proved facts discharge the zeroing.
;
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-abi-init-stats < %s 2>&1 >/dev/null | FileCheck %s --check-prefix=STATS
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

declare i64 @c_reader(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=r,init=all,st=assumed,org=infer", i64)
declare void @c_writer(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=w,st=assumed,org=infer", i64)
declare void @c_fill(ptr addrspace(200) "mem.inits"="r=0:8,st=proved,org=infer")
declare void @unknown_decl(ptr addrspace(200))

; Local uninitialized read: zero the whole alloca at the allocation site.
; CHECK-LABEL: define i8 @local_read(
; CHECK: %a = alloca [8 x i8]
; CHECK-NEXT: call {{.*}}@llvm.memset{{.*}}(ptr addrspace(200){{.*}} %a, i8 0, i64 8, i1 false)
define i8 @local_read() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  %v = load volatile i8, ptr addrspace(200) %a
  ret i8 %v
}

; Fully written before any read: proved initialized, no zeroing.
; CHECK-LABEL: define i8 @fully_written(
; CHECK: call {{.*}}@llvm.memset{{.*}}(ptr addrspace(200) %a, i8 1, i64 8, i1 false)
; CHECK-NEXT: %v = load i8, ptr addrspace(200) %a
; CHECK-NOT: memset
; CHECK: ret i8
define i8 @fully_written() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  call void @llvm.memset.p200.i64(ptr addrspace(200) %a, i8 1, i64 8, i1 false)
  %v = load i8, ptr addrspace(200) %a
  ret i8 %v
}

; Partial write, then the callee reads all: zero only the never-written suffix.
; CHECK-LABEL: define i64 @partial_then_reader(
; CHECK: getelementptr inbounds i8, ptr addrspace(200) %a, i64 4
; CHECK: call {{.*}}@llvm.memset{{.*}}i64 4, i1 false
define i64 @partial_then_reader() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  store i32 7, ptr addrspace(200) %a
  %r = call i64 @c_reader(ptr addrspace(200) %a, i64 8)
  ret i64 %r
}

; Passed to a writes-only callee, then read locally: the callee initializes it.
; CHECK-LABEL: define i8 @writer_then_read(
; CHECK-NOT: memset
; CHECK: ret i8
define i8 @writer_then_read() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  call void @c_fill(ptr addrspace(200) %a)
  %v = load i8, ptr addrspace(200) %a
  ret i8 %v
}

; Passed to a writes-only callee that may write nothing, then read locally:
; an assumed writes-only fact does not prove initialization, so zero.
; CHECK-LABEL: define i8 @writes_only_then_read(
; CHECK: call {{.*}}@llvm.memset{{.*}}(ptr addrspace(200){{.*}} %a, i8 0, i64 8, i1 false)
define i8 @writes_only_then_read() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  call void @c_writer(ptr addrspace(200) %a, i64 8)
  %v = load i8, ptr addrspace(200) %a
  ret i8 %v
}

; Escape to a declaration with no ABI fact: conservative zeroing.
; CHECK-LABEL: define void @escape_unknown(
; CHECK: call {{.*}}@llvm.memset{{.*}}(ptr addrspace(200){{.*}} %a, i8 0, i64 8, i1 false)
define void @escape_unknown() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  call void @unknown_decl(ptr addrspace(200) %a)
  ret void
}

; Never read: no sink, no zeroing.
; CHECK-LABEL: define void @never_read(
; CHECK-NOT: memset
; CHECK: ret void
define void @never_read() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  store i8 3, ptr addrspace(200) %a
  ret void
}

; STATS: cheri-abi-init-site: {{.*}} stack_seen=7 stack_zeroed=4 stack_zeroed_partial=1 stack_proved_skip=2 stack_no_sink=1

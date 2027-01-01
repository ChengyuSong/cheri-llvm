; [LLM-generated] Initialization CHERI ABI lowering of C and hybrid Rust-C facts,
; by force-initializing (zeroing) bytes that are not statically proved
; initialized, like Rust. Load permission is not stripped.
;  - a defined function whose out-parameter carries "mem.inits" (on the
;    parameter or in the module's contract record) zeroes that range at entry
;    when the post-condition is conditional (when=...) or assumed, or when the
;    body reads the parameter before writing it;
;  - a proved unconditional "mem.inits" whose body does not read before
;    writing skips the zeroing;
;  - a call passing an untouched stack buffer to a callee that reads its
;    parameter (span "init=" requirement, or proved "initreq" in the contract
;    record) zeroes the buffer first;
;  - a proved initialized argument (span init=all, st=proved) discharges that;
;  - a stack buffer that was written before the call is left alone.
; -cheri-abi-init-lowering=false disables this lowering.
;
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-abi-init-lowering=false < %s | FileCheck %s --check-prefix=OFF
; RUN: llc -mtriple=riscv64-unknown-freebsd -mattr=+xcheri,+xcheripurecap -target-abi l64pc128d -filetype=asm < %s -o - | FileCheck %s --check-prefix=ASM

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

declare i8 @c_read_decl(ptr addrspace(200) "mem.span"="n=a1,esz=1,acc=r,init=all,st=assumed,org=infer", i64)
declare i32 @c_fill_decl(ptr addrspace(200) "mem.inits"="r=0:8,when=ret:i32==0,st=proved,org=infer")

; Proved unconditional mem.inits, write only: skip the zeroing.
; CHECK-LABEL: define void @fill(
; CHECK-NOT: memset
; CHECK: store i8 7
; OFF-LABEL: define void @fill(
; OFF-NOT: memset
; ASM-LABEL: fill:
define void @fill(ptr addrspace(200) %out) addrspace(200) {
  store i8 7, ptr addrspace(200) %out
  ret void
}

; Conditional mem.inits (when=ret:i32==0): zero the out-parameter at entry.
; CHECK-LABEL: define i32 @fill_on_success(
; CHECK: call {{.*}}@llvm.memset.p{{.*}}(ptr addrspace(200){{.*}} %out, i8 0, i64 8, i1 false)
; CHECK: br i1 %ok
; OFF-LABEL: define i32 @fill_on_success(
; OFF-NOT: memset
; ASM-LABEL: fill_on_success:
; ASM: csb zero
define i32 @fill_on_success(ptr addrspace(200) "mem.inits"="r=0:8,when=ret:i32==0,st=proved,org=infer" %out, i1 %ok) addrspace(200) {
  br i1 %ok, label %w, label %fail
w:
  store i64 1, ptr addrspace(200) %out
  ret i32 0
fail:
  ret i32 -1
}

; Assumed mem.inits does not discharge: zero at entry.
; CHECK-LABEL: define void @fill_assumed(
; CHECK: call {{.*}}@llvm.memset.p{{.*}}(ptr addrspace(200){{.*}} %out, i8 0, i64 8, i1 false)
define void @fill_assumed(ptr addrspace(200) "mem.inits"="r=0:8,st=assumed,org=infer" %out) addrspace(200) {
  store i8 7, ptr addrspace(200) %out
  ret void
}

; Reads the out-parameter before writing it: zero first, so the read sees 0.
; CHECK-LABEL: define void @fill_reads_first(
; CHECK: call {{.*}}@llvm.memset.p{{.*}}(ptr addrspace(200){{.*}} %out, i8 0, i64 8, i1 false)
; CHECK: load i8, ptr addrspace(200) %out
; ASM-LABEL: fill_reads_first:
; ASM: csb zero
define void @fill_reads_first(ptr addrspace(200) "mem.inits"="r=0:8,st=proved,org=infer" %out) addrspace(200) {
  %old = load i8, ptr addrspace(200) %out
  store i8 %old, ptr addrspace(200) %out
  ret void
}

; Writes, then reads back, proved unconditional: no zeroing.
; CHECK-LABEL: define i8 @write_then_read(
; CHECK-NOT: memset
; CHECK: ret i8
define i8 @write_then_read(ptr addrspace(200) "mem.inits"="r=0:8,st=proved,org=infer" %p) addrspace(200) {
  store i64 42, ptr addrspace(200) %p
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; Untouched stack buffer passed to a declaration that requires initialized input.
; CHECK-LABEL: define i8 @uninit_input(
; CHECK: call {{.*}}@llvm.memset.p{{.*}}(ptr addrspace(200){{.*}} %buf, i8 0, i64 8, i1 false)
; CHECK: call {{.*}}@c_read_decl(ptr addrspace(200) %buf, i64 8)
; OFF-LABEL: define i8 @uninit_input(
; OFF-NOT: memset
; ASM-LABEL: uninit_input:
; ASM: csb zero
define i8 @uninit_input() addrspace(200) {
  %buf = alloca [8 x i8], align 1, addrspace(200)
  %r = call i8 @c_read_decl(ptr addrspace(200) %buf, i64 8)
  ret i8 %r
}

; Declaration out-parameter with a conditional mem.inits: the caller zeroes
; the untouched stack buffer before the call.
; CHECK-LABEL: define i8 @decl_conditional_out(
; CHECK: call {{.*}}@llvm.memset.p{{.*}}(ptr addrspace(200){{.*}} %buf, i8 0, i64 8, i1 false)
; CHECK: call {{.*}}@c_fill_decl(
define i8 @decl_conditional_out() addrspace(200) {
  %buf = alloca [8 x i8], align 1, addrspace(200)
  %rc = call i32 @c_fill_decl(ptr addrspace(200) %buf)
  %v = load i8, ptr addrspace(200) %buf
  ret i8 %v
}

; Proved initialized argument discharges the requirement.
; CHECK-LABEL: define i8 @proved_init_input(
; CHECK-NOT: memset
; CHECK: ret i8
; ASM-LABEL: proved_init_input:
define i8 @proved_init_input() addrspace(200) {
  %buf = alloca [8 x i8], align 1, addrspace(200)
  %r = call i8 @c_read_decl(ptr addrspace(200) "mem.span"="n=c8,esz=1,init=all,st=proved,org=type" %buf, i64 8)
  ret i8 %r
}

; Stack buffer only partly written before the call: the bytes never
; written (here the suffix [1, 8)) are zeroed at the allocation site.
; CHECK-LABEL: define i8 @written_input(
; CHECK: getelementptr inbounds i8, ptr addrspace(200) %buf, i64 1
; CHECK: call {{.*}}@llvm.memset.p{{.*}}(ptr addrspace(200){{.*}} %{{.*}}, i8 0, i64 7, i1 false)
; CHECK: ret i8
define i8 @written_input() addrspace(200) {
  %buf = alloca [8 x i8], align 1, addrspace(200)
  store i8 0, ptr addrspace(200) %buf
  %r = call i8 @c_read_decl(ptr addrspace(200) %buf, i64 8)
  ret i8 %r
}

; No lowered instruction drops Load permission.
; CHECK-NOT: i64 -5

!cheri.contracts.abi = !{!0}
!0 = !{!"def", !"fill", !"arg0", !"mem.inits", !"r=0:8,st=proved,org=infer"}

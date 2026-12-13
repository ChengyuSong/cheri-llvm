; [LLM-generated] An init claim (CF_Init) over a whole stack object is not folded as object-exact by InstCombine
; (its tag check would be lost); the same claim without CF_Init is.
; RUN: opt -S -passes=instcombine < %s | FileCheck %s
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64 immarg)
declare void @esc(ptr addrspace(200))
define ptr addrspace(200) @init(ptr addrspace(200) %x) addrspace(200) {
  %s = alloca [16 x i8], align 16, addrspace(200)
  call void @esc(ptr addrspace(200) %s)
  %q = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %s, i64 16, i64 4352)
  %v = load ptr addrspace(200), ptr addrspace(200) %q, align 16, !nonnull !0
  ret ptr addrspace(200) %v
}
define ptr addrspace(200) @plain(ptr addrspace(200) %x) addrspace(200) {
  %s = alloca [16 x i8], align 16, addrspace(200)
  call void @esc(ptr addrspace(200) %s)
  %q = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %s, i64 16, i64 256)
  %v = load ptr addrspace(200), ptr addrspace(200) %q, align 16, !nonnull !0
  ret ptr addrspace(200) %v
}
!0 = !{}
; CHECK-LABEL: define ptr addrspace(200) @init(
; CHECK: %q = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) {{.*}}%s, i64 16, i64 4352)
; CHECK-NEXT: load ptr addrspace(200), ptr addrspace(200) %q
; CHECK-LABEL: define ptr addrspace(200) @plain(
; CHECK-NOT: @llvm.mem.claim.p200(
; CHECK: ret ptr addrspace(200)

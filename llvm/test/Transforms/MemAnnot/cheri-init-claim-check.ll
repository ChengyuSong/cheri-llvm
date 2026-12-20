; [LLM-generated] Init ABI i0.1 E3: -cheri-init-claim-check tag-checks every load of a non-null capability
; (!nonnull) derived from an untrusted CF_Init claim and traps on an untagged one; CF_Verified does not remove the
; check; nullable loads and claims without CF_Init are not checked; off by default.
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-init-claim-check < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s --check-prefix=OFF
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64 immarg)
declare void @dealloc(ptr addrspace(200))
; CK_RawRef | CF_Untrusted | CF_Init = 5 | 256 | 4096 = 4357
define void @init_claim(ptr addrspace(200) %p) addrspace(200) {
  %q = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 32, i64 4357)
  %b0 = load ptr addrspace(200), ptr addrspace(200) %q, align 16, !nonnull !0
  call void @dealloc(ptr addrspace(200) %b0)
  %g = getelementptr inbounds i8, ptr addrspace(200) %q, i64 16
  %b1 = load ptr addrspace(200), ptr addrspace(200) %g, align 16, !nonnull !0
  call void @dealloc(ptr addrspace(200) %b1)
  %o = load ptr addrspace(200), ptr addrspace(200) %g, align 16
  call void @dealloc(ptr addrspace(200) %o)
  ret void
}
; CF_Verified (1024) added: still checked
define void @verified(ptr addrspace(200) %p) addrspace(200) {
  %q = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 16, i64 5381)
  %b0 = load ptr addrspace(200), ptr addrspace(200) %q, align 16, !nonnull !0
  call void @dealloc(ptr addrspace(200) %b0)
  ret void
}
; no CF_Init (261): not checked
define void @no_init(ptr addrspace(200) %p) addrspace(200) {
  %q = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 16, i64 261)
  %b0 = load ptr addrspace(200), ptr addrspace(200) %q, align 16, !nonnull !0
  call void @dealloc(ptr addrspace(200) %b0)
  ret void
}
!0 = !{}
; CHECK-LABEL: define void @init_claim(
; CHECK: %b0 = load ptr addrspace(200)
; CHECK-NEXT: [[T0:%.*]] = call addrspace(200) i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b0)
; CHECK-NEXT: [[N0:%.*]] = xor i1 [[T0]], true
; CHECK-NEXT: br i1 [[N0]]
; CHECK: call addrspace(200) void @llvm.trap()
; CHECK: %b1 = load ptr addrspace(200)
; CHECK-NEXT: call addrspace(200) i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b1)
; CHECK: %o = load ptr addrspace(200)
; CHECK-NOT: @llvm.cheri.cap.tag.get(ptr addrspace(200) %o)
; CHECK-LABEL: define void @verified(
; CHECK: %b0 = load ptr addrspace(200)
; CHECK-NEXT: call addrspace(200) i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b0)
; CHECK-LABEL: define void @no_init(
; CHECK-NOT: @llvm.cheri.cap.tag.get
; CHECK: ret void
; OFF-NOT: @llvm.cheri.cap.tag.get

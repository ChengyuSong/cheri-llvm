; [LLM-generated] Outside a loop, a dynamic-length check that guards two or
; more accesses is two-versioned: the tagged fast path skips the software
; compare. That turns a panic into a trap, so under panic=unwind the check
; must not be two-versioned. Instead the guarded accesses get one rounded
; narrow and the compare stays. Under panic=abort two-versioning still
; happens.
;
; RUN: opt -passes=cheri-bounds-lowering -cheri-bounds-policy=default -S %s | FileCheck %s --check-prefix=UNWIND
; RUN: opt -passes=cheri-bounds-lowering -cheri-bounds-policy=default -cheri-bounds-panic=abort -S %s | FileCheck %s --check-prefix=ABORT

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare void @panic(i64, i64) addrspace(200) noreturn cold

; UNWIND-LABEL: define i32 @two_guards(
; UNWIND:         %c = icmp ult i64 %i, %n
; UNWIND-NEXT:    br i1 %c, label %ok, label %fail
; UNWIND:       ok:
; UNWIND-NEXT:    [[BYTES:%.*]] = mul nuw nsw i64 %n, 4
; UNWIND-NEXT:    [[ROUND:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %a, i64 [[BYTES]]), !cheri.access_narrow
; UNWIND-NEXT:    %g1 = getelementptr inbounds i32, ptr addrspace(200) [[ROUND]], i64 %i
; UNWIND:         %g2 = getelementptr inbounds i32, ptr addrspace(200) [[ROUND]], i64 %i
; UNWIND-NOT:     @llvm.cheri.cap.tag.get
; UNWIND-NOT:     @llvm.cheri.cap.bounds.set.exact
; UNWIND-NOT:     cheri.slowcheck
; UNWIND:       fail:
; UNWIND-NEXT:    call addrspace(200) void @panic(i64 %i, i64 %n)
;
; ABORT-LABEL: define i32 @two_guards(
; ABORT:         %c = icmp ult i64 %i, %n
; ABORT-NEXT:    [[BYTES:%.*]] = mul nuw nsw i64 %n, 4
; ABORT-NEXT:    [[EXACT:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) %a, i64 [[BYTES]]), !cheri.access_narrow
; ABORT-NEXT:    [[TAG:%.*]] = call addrspace(200) i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) [[EXACT]])
; ABORT-NEXT:    br i1 [[TAG]], label %ok, label %cheri.slowcheck
; ABORT:       ok:
; ABORT-NEXT:    [[CAP:%.*]] = phi ptr addrspace(200) [ [[EXACT]], %{{.*}} ], [ [[ROUND:%.*]], %cheri.slowcheck ]
; ABORT-NEXT:    %g1 = getelementptr i32, ptr addrspace(200) [[CAP]], i64 %i
; ABORT:         %g2 = getelementptr i32, ptr addrspace(200) [[CAP]], i64 %i
; ABORT:       cheri.slowcheck:
; ABORT-NEXT:    [[ROUND]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %a, i64 [[BYTES]]), !cheri.access_narrow
; ABORT-NEXT:    br i1 %c, label %ok, label %fail
define i32 @two_guards(ptr addrspace(200) %a, i64 %n, i64 %i) {
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g1 = getelementptr inbounds i32, ptr addrspace(200) %a, i64 %i, !mem.guard !0
  %v1 = load i32, ptr addrspace(200) %g1, align 4
  %g2 = getelementptr inbounds i32, ptr addrspace(200) %a, i64 %i, !mem.guard !0
  %v2 = load i32, ptr addrspace(200) %g2, align 4
  %s = add i32 %v1, %v2
  ret i32 %s
fail:
  call void @panic(i64 %i, i64 %n) [ "mem.check"(ptr addrspace(200) %a, i64 %n, i64 4, i64 1, i64 0) ]
  unreachable
}

!0 = !{i64 0}
!llvm.module.flags = !{!1}
!1 = !{i32 1, !"cheri.panic", !"unwind"}

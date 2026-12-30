; [LLM-generated] Fallback when a loop cannot be versioned: with a clone
; size limit of 0 the loop is not cloned. The check is not two-versioned (no
; per-iteration tag branch); instead the capability is narrowed once, with a
; rounded narrow before the loop, and the software compare stays.
;
; RUN: opt -passes=cheri-bounds-lowering -cheri-bounds-policy=default -cheri-bounds-loop-version-limit=0 -S %s | FileCheck %s

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare void @panic_bounds_check(i64, i64) addrspace(200) noreturn

; CHECK-LABEL: define i64 @sum_loop_fallback(
; CHECK: entry:
; CHECK-NEXT:   [[ROUND:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %s, i64 %n), !cheri.access_narrow
; CHECK-NEXT:   br label %loop
; CHECK-NOT:    @llvm.cheri.cap.tag.get
; CHECK-NOT:    cheri.fast
; CHECK-NOT:    cheri.slowcheck
; CHECK: loop:
; CHECK:   %cmp = icmp ult i64 %i, %n
; CHECK-NEXT:   br i1 %cmp, label %ok, label %panic
; CHECK: ok:
; CHECK-NEXT:   %gep = getelementptr inbounds nuw i8, ptr addrspace(200) [[ROUND]], i64 %i
; CHECK: panic:
; CHECK-NEXT:   call addrspace(200) void @panic_bounds_check(i64 %i, i64 %n)
define i64 @sum_loop_fallback(ptr addrspace(200) %s, i64 %n, i64 %m) addrspace(200) {
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %ok ]
  %acc = phi i64 [ 0, %entry ], [ %acc2, %ok ]
  %cmp = icmp ult i64 %i, %n
  br i1 %cmp, label %ok, label %panic

ok:
  %gep = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 %i, !mem.guard !1
  %v = load i8, ptr addrspace(200) %gep, align 1
  %z = zext i8 %v to i64
  %acc2 = add i64 %acc, %z
  %inc = add nuw i64 %i, 1
  %done = icmp eq i64 %inc, %m
  br i1 %done, label %exit, label %loop

panic:
  call void @panic_bounds_check(i64 %i, i64 %n) [ "mem.check"(ptr addrspace(200) %s, i64 %n, i64 1, i64 1, i64 0) ]
  unreachable

exit:
  ret i64 %acc2
}

!llvm.module.flags = !{!0}
!0 = !{i32 4, !"cheri.panic", !"abort"}
!1 = !{i64 1}

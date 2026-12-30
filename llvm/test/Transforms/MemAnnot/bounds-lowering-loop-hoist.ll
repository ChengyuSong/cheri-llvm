; [LLM-generated] Verify invariant-loop bounds lowering under default policy:
; 1. Dynamic length (sum_loop): loop versioning. The exact narrow, tag test and
;    rounded narrow run once before the loop, and the preheader branches once on
;    the tag. The fast copy (".cheri.fast") has no bounds check and no tag
;    branch, and its access uses the exact-narrowed capability. The slow copy
;    keeps the software compare and uses the rounded capability.
; 2. Always-exact constant length (sum_loop_const64): csetboundsexact is hoisted
;    to the preheader and the in-loop check is deleted outright (no tag test, no
;    slowcheck, no per-iteration branch).
;
; RUN: opt -passes=cheri-bounds-lowering -cheri-bounds-policy=default -S %s | FileCheck %s

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare void @panic_bounds_check(i64, i64) addrspace(200) noreturn

; CHECK-LABEL: define i64 @sum_loop(
; CHECK: cheri.loop.check:
; CHECK-NEXT:   [[EXACT:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) %s, i64 %n), !cheri.access_narrow
; CHECK-NEXT:   [[TAG:%.*]] = call addrspace(200) i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) [[EXACT]])
; CHECK-NEXT:   [[ROUND:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %s, i64 %n), !cheri.access_narrow
; CHECK-NEXT:   br i1 [[TAG]], label %loop.slow.ph.cheri.fast, label %loop.slow.ph
; CHECK: loop.cheri.fast:
; CHECK-NOT:   br i1 %cmp
; CHECK-NOT:   @llvm.cheri.cap.bounds.set
; CHECK-NOT:   @llvm.cheri.cap.tag.get
; CHECK:   br label %ok.cheri.fast
; CHECK: ok.cheri.fast:
; CHECK-NEXT:   %gep.cheri.fast = getelementptr i8, ptr addrspace(200) [[EXACT]], i64 %i.cheri.fast
; CHECK-NOT:   panic_bounds_check
; CHECK: loop.slow.ph:
; CHECK: loop:
; CHECK:   %cmp = icmp ult i64 %i, %n
; CHECK-NEXT:   br i1 %cmp, label %ok, label %panic
; CHECK: ok:
; CHECK-NEXT:   %gep = getelementptr inbounds nuw i8, ptr addrspace(200) [[ROUND]], i64 %i
; CHECK: panic:
; CHECK-NEXT:   call addrspace(200) void @panic_bounds_check(i64 %i, i64 %n)
define i64 @sum_loop(ptr addrspace(200) %s, i64 %n, i64 %m) addrspace(200) {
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

; CHECK-LABEL: define i64 @sum_loop_const64(
; CHECK: entry:
; CHECK:   [[EX:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) %s, i64 64), !cheri.access_narrow
; CHECK:   br label %loop
; CHECK: loop:
; CHECK-NOT: @llvm.cheri.cap.bounds.set
; CHECK-NOT: @llvm.cheri.cap.tag.get
; CHECK-NOT: icmp ult
; CHECK-NOT: cheri.slowcheck
; CHECK:   %gep = getelementptr i8, ptr addrspace(200) [[EX]], i64 %i
define i64 @sum_loop_const64(ptr addrspace(200) %s, i64 %m) addrspace(200) {
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %ok ]
  %acc = phi i64 [ 0, %entry ], [ %acc2, %ok ]
  %cmp = icmp ult i64 %i, 64
  br i1 %cmp, label %ok, label %panic

ok:
  %gep = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 %i, !mem.guard !2
  %v = load i8, ptr addrspace(200) %gep, align 1
  %z = zext i8 %v to i64
  %acc2 = add i64 %acc, %z
  %inc = add nuw i64 %i, 1
  %done = icmp eq i64 %inc, %m
  br i1 %done, label %exit, label %loop

panic:
  call void @panic_bounds_check(i64 %i, i64 64) [ "mem.check"(ptr addrspace(200) %s, i64 64, i64 1, i64 2, i64 0) ]
  unreachable

exit:
  ret i64 %acc2
}

!llvm.module.flags = !{!0}
!0 = !{i32 4, !"cheri.panic", !"abort"}
!1 = !{i64 1}
!2 = !{i64 2}

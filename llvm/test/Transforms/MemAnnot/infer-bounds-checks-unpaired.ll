; [LLM-generated] C bounds recognizer, round 6 (detection recall):
; - unpaired strength (11 -> kind 721408): the compare alone proves the guarded
;   access lies in [base, base + n * esz); no claim that n is the object's
;   size, nothing assumed (-cheri-infer-bounds-unpaired).
; - field-array rebase: a loop over s->a[i] (constant start c > 0) is proved
;   from base s + c, materialized as %infer.base.
; - append loops: a variable start i = n proved non-negative (range, phis,
;   nsw) and an exit count C - n with n <= C at loop entry are widened
;   structurally so the bound cancels.
; Refusals that must hold with unpaired on: signed index without a
; non-negative proof, non-strict variable limit, access wider than an
; element, access not dominated by the check, start without proof.
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=3 {{.*}} match_const_n=1 {{.*}} match_check_range=1 {{.*}} match_unpaired=1
; STATS-SAME: rebased=1
; OFF: matched=2 {{.*}} match_unpaired=0
; OFF-SAME: rebased=1

; CHECK-LABEL: define i32 @unpaired_external(
; CHECK: "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4, i64 {{[0-9]+}}, i64 721408)
; CHECK-LABEL: define void @rebase_field(
; CHECK: %infer.base = getelementptr i8, ptr addrspace(200) %s, i64 8
; CHECK: "mem.check"(ptr addrspace(200) %infer.base, i64 16, i64 4, i64 {{[0-9]+}}, i64 459264)
; CHECK-LABEL: define void @append(
; CHECK: "mem.check"(ptr addrspace(200) %arr, i64 20, i64 4, i64 {{[0-9]+}}, i64 197120)
; CHECK-LABEL: define void @append_no_nonneg(
; CHECK-NOT: mem.check
; CHECK-LABEL: define void @append_no_guard(
; CHECK-NOT: mem.check
; CHECK-LABEL: define i32 @signed_no_nonneg(
; CHECK-NOT: mem.check
; CHECK-LABEL: define i32 @non_strict(
; CHECK-NOT: mem.check
; CHECK-LABEL: define i64 @wide_access(
; CHECK-NOT: mem.check
; CHECK-LABEL: define i32 @not_dominated(
; CHECK-NOT: mem.check
; CHECK-LABEL: declare
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.trap() noreturn
@g = external addrspace(200) global i64

define i32 @unpaired_external(ptr addrspace(200) %p, i64 %i) {
entry:
  %n = load i64, ptr addrspace(200) @g
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %a
  ret i32 %v
}

define void @rebase_field(ptr addrspace(200) %s) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %off = shl nuw nsw i64 %i, 2
  %o8 = add nuw nsw i64 %off, 8
  %a = getelementptr inbounds i8, ptr addrspace(200) %s, i64 %o8
  store i32 0, ptr addrspace(200) %a
  %i.next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %i.next, 16
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

define void @append(ptr addrspace(200) %np, ptr addrspace(200) %src) {
entry:
  %arr = alloca [20 x i32], align 4, addrspace(200)
  %n = load i32, ptr addrspace(200) %np, !range !0
  %g = icmp slt i32 %n, 20
  br i1 %g, label %pre, label %exit
pre:
  %ns = sext i32 %n to i64
  br label %loop
loop:
  %i = phi i64 [ %ns, %pre ], [ %i.next, %loop ]
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %arr, i64 %i
  store i32 1, ptr addrspace(200) %a
  %i.next = add nsw i64 %i, 1
  %done = icmp eq i64 %i.next, 20
  br i1 %done, label %exit, label %loop
exit:
  call void @use(ptr addrspace(200) %arr)
  ret void
}

define void @append_no_nonneg(ptr addrspace(200) %np, ptr addrspace(200) %src) {
entry:
  %arr = alloca [20 x i32], align 4, addrspace(200)
  %n = load i32, ptr addrspace(200) %np
  %g = icmp slt i32 %n, 20
  br i1 %g, label %pre, label %exit
pre:
  %ns = sext i32 %n to i64
  br label %loop
loop:
  %i = phi i64 [ %ns, %pre ], [ %i.next, %loop ]
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %arr, i64 %i
  store i32 1, ptr addrspace(200) %a
  %i.next = add nsw i64 %i, 1
  %done = icmp eq i64 %i.next, 20
  br i1 %done, label %exit, label %loop
exit:
  call void @use(ptr addrspace(200) %arr)
  ret void
}

define void @append_no_guard(ptr addrspace(200) %np, ptr addrspace(200) %src) {
entry:
  %arr = alloca [20 x i32], align 4, addrspace(200)
  %n = load i32, ptr addrspace(200) %np, !range !1
  %ns = sext i32 %n to i64
  br label %loop
loop:
  %i = phi i64 [ %ns, %entry ], [ %i.next, %loop ]
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %arr, i64 %i
  store i32 1, ptr addrspace(200) %a
  %i.next = add nsw i64 %i, 1
  %done = icmp eq i64 %i.next, 20
  br i1 %done, label %exit, label %loop
exit:
  call void @use(ptr addrspace(200) %arr)
  ret void
}

define i32 @signed_no_nonneg(ptr addrspace(200) %p, i64 %i, i64 %n) {
entry:
  %c = icmp slt i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %a
  ret i32 %v
}

define i32 @non_strict(ptr addrspace(200) %p, i64 %i) {
entry:
  %n = load i64, ptr addrspace(200) @g
  %c = icmp ule i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %a
  ret i32 %v
}

define i64 @wide_access(ptr addrspace(200) %p, i64 %i) {
entry:
  %n = load i64, ptr addrspace(200) @g
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %p, i64 %i
  %v = load i64, ptr addrspace(200) %a
  ret i64 %v
}

define i32 @not_dominated(ptr addrspace(200) %p, i64 %i, i64 %n, i1 %z) {
entry:
  br i1 %z, label %chk, label %ok
chk:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %a
  ret i32 %v
}

declare void @use(ptr addrspace(200))
!0 = !{i32 0, i32 64}
!1 = !{i32 0, i32 64}

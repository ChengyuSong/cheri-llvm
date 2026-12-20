; [LLM-generated] Round 9 local proofs (proven from the IR only):
; - signed index non-negative by IR structure (phi cycles over add nsw from 0);
; - an index extended from <= 32 bits cannot wrap i * esz;
; - rotated pointer loop p + st <u e with the entry guarded (e = x + 4k, k > 0);
; - lower bound: *(p - 4) after p >u q, p and q 4-aligned;
; - n != 0 guarding a hardening trap before d[0].
; Negative: a signed index from a parameter start, an unguarded rotated loop,
; *(p - 8) with only 4-byte alignment, n != 0 before abort().
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=4 {{.*}} loop_ptr_lt=1 lower_ptr=1
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.trap()
declare void @abort() noreturn
declare i1 @more()

; CHECK-LABEL: define {{.*}}@nn_phi(
; CHECK: "mem.check"
define void @nn_phi(ptr addrspace(200) %p, i32 %n, i1 %c) {
entry:
  br label %head
head:
  %i = phi i32 [ 0, %entry ], [ %i.be, %latch ]
  %cmp = icmp slt i32 %i, %n
  br i1 %cmp, label %body, label %out
body:
  %ix = sext i32 %i to i64
  %g = getelementptr i32, ptr addrspace(200) %p, i64 %ix
  store i32 0, ptr addrspace(200) %g, align 4
  %m = call i1 @more()
  br i1 %m, label %inc, label %latch
inc:
  %i1 = add nsw i32 %i, 1
  br label %latch
latch:
  %i.be = phi i32 [ %i1, %inc ], [ %i, %body ]
  %again = call i1 @more()
  br i1 %again, label %head, label %out
out:
  ret void
}

; CHECK-LABEL: define {{.*}}@nn_param(
; CHECK-NOT: "mem.check"
define void @nn_param(ptr addrspace(200) %p, i32 %s, i32 %n) {
entry:
  br label %head
head:
  %i = phi i32 [ %s, %entry ], [ %i1, %body ]
  %cmp = icmp slt i32 %i, %n
  br i1 %cmp, label %body, label %out
body:
  %ix = sext i32 %i to i64
  %g = getelementptr i32, ptr addrspace(200) %p, i64 %ix
  store i32 0, ptr addrspace(200) %g, align 4
  %i1 = add nsw i32 %i, 1
  br label %head
out:
  ret void
}

; CHECK-LABEL: define {{.*}}@set_ones(
; CHECK: "mem.check"
define void @set_ones(ptr addrspace(200) %x, i32 %k) {
entry:
  %ke = sext i32 %k to i64
  %off = shl nsw i64 %ke, 2
  %e = getelementptr inbounds i8, ptr addrspace(200) %x, i64 %off
  %pos = icmp sgt i32 %k, 0
  br i1 %pos, label %body, label %out
body:
  %p = phi ptr addrspace(200) [ %x, %entry ], [ %pn, %body ]
  %pn = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 4
  store i32 -1, ptr addrspace(200) %p, align 4
  %lt = icmp ult ptr addrspace(200) %pn, %e
  br i1 %lt, label %body, label %out
out:
  ret void
}

; CHECK-LABEL: define {{.*}}@set_ones_noguard(
; CHECK-NOT: "mem.check"
define void @set_ones_noguard(ptr addrspace(200) %x, i32 %k) {
entry:
  %ke = sext i32 %k to i64
  %off = shl nsw i64 %ke, 2
  %e = getelementptr inbounds i8, ptr addrspace(200) %x, i64 %off
  br label %body
body:
  %p = phi ptr addrspace(200) [ %x, %entry ], [ %pn, %body ]
  %pn = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 4
  store i32 -1, ptr addrspace(200) %p, align 4
  %lt = icmp ult ptr addrspace(200) %pn, %e
  br i1 %lt, label %body, label %out
out:
  ret void
}

; CHECK-LABEL: define {{.*}}@lower(
; CHECK: "mem.check"
define i32 @lower(ptr addrspace(200) align 4 %q, ptr addrspace(200) align 4 %p) {
entry:
  %gt = icmp ugt ptr addrspace(200) %p, %q
  br i1 %gt, label %ok, label %no
ok:
  %pm = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -4
  %v = load i32, ptr addrspace(200) %pm, align 4
  ret i32 %v
no:
  ret i32 0
}

; CHECK-LABEL: define {{.*}}@lower_far(
; CHECK-NOT: "mem.check"
define i32 @lower_far(ptr addrspace(200) align 4 %q, ptr addrspace(200) align 4 %p) {
entry:
  %gt = icmp ugt ptr addrspace(200) %p, %q
  br i1 %gt, label %ok, label %no
ok:
  %pm = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -8
  %v = load i32, ptr addrspace(200) %pm, align 4
  ret i32 %v
no:
  ret i32 0
}

; CHECK-LABEL: define {{.*}}@front_trap(
; CHECK: "mem.check"
define i8 @front_trap(ptr addrspace(200) %d, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %v = load i8, ptr addrspace(200) %d, align 1
  ret i8 %v
}

; CHECK-LABEL: define {{.*}}@front_abort(
; CHECK-NOT: "mem.check"
define i8 @front_abort(ptr addrspace(200) %d, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %bad, label %ok
bad:
  call void @abort()
  unreachable
ok:
  %v = load i8, ptr addrspace(200) %d, align 1
  ret i8 %v
}

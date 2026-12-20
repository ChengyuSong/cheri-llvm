; [LLM-generated] Round 9 local proofs, part 2:
; - a folded clamp: memcpy length umin(len, n) is a check with limit n (no
;   failure edge; the label sits right before the copy);
; - a rotated loop whose test guards the next iteration through a header phi
;   (index phi = tested value on that path); such accesses are labeled but not
;   tagged as guarded, since the fact holds on that path only. They are
;   reported as path_fact and not counted in matched (audit fix).
; Negative: a plain memcpy length; a phi whose latch value is not the tested one.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=1 {{.*}} clamp=1 phi_fwd=3 {{.*}} path_fact=3
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.memcpy.p200.p200.i64(ptr addrspace(200), ptr addrspace(200), i64, i1)
declare i64 @llvm.umin.i64(i64, i64)

; CHECK-LABEL: define {{.*}}@clamp(
; CHECK: "mem.check"(ptr addrspace(200) %d, i64 %n, i64 1,
; CHECK-NEXT: call {{.*}}@llvm.memcpy
define void @clamp(ptr addrspace(200) %d, ptr addrspace(200) %s, i64 %len, i64 %n) {
entry:
  %m = call i64 @llvm.umin.i64(i64 %len, i64 %n)
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) %d, ptr addrspace(200) %s, i64 %m, i1 false)
  ret void
}

; CHECK-LABEL: define {{.*}}@noclamp(
; CHECK-NOT: "mem.check"
define void @noclamp(ptr addrspace(200) %d, ptr addrspace(200) %s, i64 %len) {
entry:
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) %d, ptr addrspace(200) %s, i64 %len, i1 false)
  ret void
}

; CHECK-LABEL: define {{.*}}@phi_fwd(
; CHECK: "mem.check"
; CHECK: "mem.check"
; CHECK-NOT: !mem.guard
define i64 @phi_fwd(ptr addrspace(200) %p, i64 %n, i64 %s) {
entry:
  %c0 = icmp ult i64 %s, %n
  br i1 %c0, label %body, label %out
body:
  %i = phi i64 [ %s, %entry ], [ %i1, %latch ]
  %g = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 %i
  %v = load i8, ptr addrspace(200) %g, align 1
  %hit = icmp eq i8 %v, 37
  br i1 %hit, label %out, label %latch
latch:
  %i1 = add i64 %i, 1
  %c = icmp ult i64 %i1, %n
  br i1 %c, label %body, label %out
out:
  %r = phi i64 [ 0, %entry ], [ %i, %body ], [ %i1, %latch ]
  ret i64 %r
}

; CHECK-LABEL: define {{.*}}@phi_other(
; CHECK: "mem.check"
; CHECK-NOT: "mem.check"
define i64 @phi_other(ptr addrspace(200) %p, i64 %n, i64 %s, i64 %t) {
entry:
  %c0 = icmp ult i64 %s, %n
  br i1 %c0, label %body, label %out
body:
  %i = phi i64 [ %s, %entry ], [ %t, %latch ]
  %g = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 %i
  %v = load i8, ptr addrspace(200) %g, align 1
  %hit = icmp eq i8 %v, 37
  br i1 %hit, label %out, label %latch
latch:
  %i1 = add i64 %i, 1
  %c = icmp ult i64 %i1, %n
  br i1 %c, label %body, label %out
out:
  %r = phi i64 [ 0, %entry ], [ %i, %body ], [ %i1, %latch ]
  ret i64 %r
}

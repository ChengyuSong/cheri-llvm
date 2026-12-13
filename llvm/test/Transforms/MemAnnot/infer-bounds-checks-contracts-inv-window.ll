; [LLM-generated] RC-66 step 7: assumed !cheri.inv records (s0.4) in the
; lowering, under -cheri-contract-inv. The recognizer reads the end item
; (p=0,e=@16) of the assumed record of "struct S" as a per-read pair (the
; RC-56/58 'v' machinery, keyed by the record's TBAA type): a limit
; (e - b) / 8 read from one S pairs with b, and the pair gets a run-time check
; (cheri.spec.pair.ok, a failure traps); the record is never trusted.
; The CHERI lowering applies the window rule: a check moves to the first read
; of the same two fields that dominates it with no writer on the way (win_loop:
; the in-loop reread is checked once, in entry), and a later read with no
; writer since a check needs none (win: a store to a local alloca in between
; is not a writer). Negatives (both reads keep their checks): a call
; (neg_call), a field write (neg_field), a store through another pointer that
; may alias (neg_other), an escape of the object (neg_escape). Off (no
; -cheri-contract-inv): the record is not read, no checks, the checks stay
; unpaired (721408). (-cheri-spec-vec-verify-all: every candidate is verified,
; not only those whose checks run less often than the use.)
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-inv -cheri-spec-vec-verify-all -cheri-infer-bounds-stats < %s 2> %t.err | FileCheck %s --check-prefix=ON
; RUN: FileCheck %s --check-prefix=ONST < %t.err
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-spec-vec-verify-all < %s | FileCheck %s --check-prefix=OFF

; ONST: spec_rt_vec=10 spec_rt_vec_window=1 spec_rt_vec_hoisted=2
; OFF-NOT: cheri.spec.pair.ok
; OFF-NOT: i64 527872)

; ON-LABEL: define i64 @win(
; ON:       %ep1 = load
; ON-NEXT:  call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %bp1)
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:       "mem.check"(ptr addrspace(200) %bp1, i64 %sz1, i64 8, i64 {{[0-9]+}}, i64 527872)
; ON-NOT:   cheri.spec.pair.ok
; ON:       "mem.check"(ptr addrspace(200) %bp2, i64 %sz2, i64 8, i64 {{[0-9]+}}, i64 527872)
; ON-LABEL: define i64 @neg_call(
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:       call {{.*}}void @clobber()
; ON:       %ep2 = load
; ON-NEXT:  call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %bp2)
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON-LABEL: define i64 @neg_field(
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:       store ptr addrspace(200) %p1, ptr addrspace(200) %ea1
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON-LABEL: define i64 @neg_other(
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:       store i64 %x1, ptr addrspace(200) %q
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON-LABEL: define i64 @neg_escape(
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:       store ptr addrspace(200) %s, ptr addrspace(200) @g
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON-LABEL: define i64 @win_loop(
; ON:       entry:
; ON:       %ep0 = load
; ON-NEXT:  call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %bp0)
; ON:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:       loop:
; ON-NOT:   cheri.spec.pair.ok
; ON:       "mem.check"(ptr addrspace(200) %bp, i64 %sz, i64 8, i64 {{[0-9]+}}, i64 527872)
; ON:       ret i64

target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@g = internal addrspace(200) global ptr addrspace(200) null
@lg = internal addrspace(200) global i64 0
declare void @clobber()
declare void @llvm.trap()
declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))
define i64 @win(ptr addrspace(200) %s, ptr addrspace(200) %q, i64 %i1, i64 %i2) {
entry:
  %loc = alloca i64, align 8, addrspace(200)
  %bp1 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea1 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep1 = load ptr addrspace(200), ptr addrspace(200) %ea1, align 16, !tbaa !4
  %d1 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep1, ptr addrspace(200) %bp1)
  %sz1 = ashr exact i64 %d1, 3
  %c1 = icmp ult i64 %i1, %sz1
  br i1 %c1, label %ok1, label %trap1
trap1:
  call void @llvm.trap()
  unreachable
ok1:
  %p1 = getelementptr inbounds i64, ptr addrspace(200) %bp1, i64 %i1
  %x1 = load i64, ptr addrspace(200) %p1, align 8
  store i64 %x1, ptr addrspace(200) %loc, align 8
  %bp2 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea2 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep2 = load ptr addrspace(200), ptr addrspace(200) %ea2, align 16, !tbaa !4
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep2, ptr addrspace(200) %bp2)
  %sz2 = ashr exact i64 %d2, 3
  %c2 = icmp ult i64 %i2, %sz2
  br i1 %c2, label %ok2, label %trap2
trap2:
  call void @llvm.trap()
  unreachable
ok2:
  %p2 = getelementptr inbounds i64, ptr addrspace(200) %bp2, i64 %i2
  %x2 = load i64, ptr addrspace(200) %p2, align 8
  %r = add i64 %x1, %x2
  ret i64 %r
}
define i64 @neg_call(ptr addrspace(200) %s, ptr addrspace(200) %q, i64 %i1, i64 %i2) {
entry:
  %loc = alloca i64, align 8, addrspace(200)
  %bp1 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea1 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep1 = load ptr addrspace(200), ptr addrspace(200) %ea1, align 16, !tbaa !4
  %d1 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep1, ptr addrspace(200) %bp1)
  %sz1 = ashr exact i64 %d1, 3
  %c1 = icmp ult i64 %i1, %sz1
  br i1 %c1, label %ok1, label %trap1
trap1:
  call void @llvm.trap()
  unreachable
ok1:
  %p1 = getelementptr inbounds i64, ptr addrspace(200) %bp1, i64 %i1
  %x1 = load i64, ptr addrspace(200) %p1, align 8
  call void @clobber()
  %bp2 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea2 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep2 = load ptr addrspace(200), ptr addrspace(200) %ea2, align 16, !tbaa !4
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep2, ptr addrspace(200) %bp2)
  %sz2 = ashr exact i64 %d2, 3
  %c2 = icmp ult i64 %i2, %sz2
  br i1 %c2, label %ok2, label %trap2
trap2:
  call void @llvm.trap()
  unreachable
ok2:
  %p2 = getelementptr inbounds i64, ptr addrspace(200) %bp2, i64 %i2
  %x2 = load i64, ptr addrspace(200) %p2, align 8
  %r = add i64 %x1, %x2
  ret i64 %r
}
define i64 @neg_field(ptr addrspace(200) %s, ptr addrspace(200) %q, i64 %i1, i64 %i2) {
entry:
  %loc = alloca i64, align 8, addrspace(200)
  %bp1 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea1 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep1 = load ptr addrspace(200), ptr addrspace(200) %ea1, align 16, !tbaa !4
  %d1 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep1, ptr addrspace(200) %bp1)
  %sz1 = ashr exact i64 %d1, 3
  %c1 = icmp ult i64 %i1, %sz1
  br i1 %c1, label %ok1, label %trap1
trap1:
  call void @llvm.trap()
  unreachable
ok1:
  %p1 = getelementptr inbounds i64, ptr addrspace(200) %bp1, i64 %i1
  %x1 = load i64, ptr addrspace(200) %p1, align 8
  store ptr addrspace(200) %p1, ptr addrspace(200) %ea1, align 16, !tbaa !4
  %bp2 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea2 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep2 = load ptr addrspace(200), ptr addrspace(200) %ea2, align 16, !tbaa !4
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep2, ptr addrspace(200) %bp2)
  %sz2 = ashr exact i64 %d2, 3
  %c2 = icmp ult i64 %i2, %sz2
  br i1 %c2, label %ok2, label %trap2
trap2:
  call void @llvm.trap()
  unreachable
ok2:
  %p2 = getelementptr inbounds i64, ptr addrspace(200) %bp2, i64 %i2
  %x2 = load i64, ptr addrspace(200) %p2, align 8
  %r = add i64 %x1, %x2
  ret i64 %r
}
define i64 @neg_other(ptr addrspace(200) %s, ptr addrspace(200) %q, i64 %i1, i64 %i2) {
entry:
  %loc = alloca i64, align 8, addrspace(200)
  %bp1 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea1 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep1 = load ptr addrspace(200), ptr addrspace(200) %ea1, align 16, !tbaa !4
  %d1 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep1, ptr addrspace(200) %bp1)
  %sz1 = ashr exact i64 %d1, 3
  %c1 = icmp ult i64 %i1, %sz1
  br i1 %c1, label %ok1, label %trap1
trap1:
  call void @llvm.trap()
  unreachable
ok1:
  %p1 = getelementptr inbounds i64, ptr addrspace(200) %bp1, i64 %i1
  %x1 = load i64, ptr addrspace(200) %p1, align 8
  store i64 %x1, ptr addrspace(200) %q, align 8
  %bp2 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea2 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep2 = load ptr addrspace(200), ptr addrspace(200) %ea2, align 16, !tbaa !4
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep2, ptr addrspace(200) %bp2)
  %sz2 = ashr exact i64 %d2, 3
  %c2 = icmp ult i64 %i2, %sz2
  br i1 %c2, label %ok2, label %trap2
trap2:
  call void @llvm.trap()
  unreachable
ok2:
  %p2 = getelementptr inbounds i64, ptr addrspace(200) %bp2, i64 %i2
  %x2 = load i64, ptr addrspace(200) %p2, align 8
  %r = add i64 %x1, %x2
  ret i64 %r
}
define i64 @neg_escape(ptr addrspace(200) %s, ptr addrspace(200) %q, i64 %i1, i64 %i2) {
entry:
  %loc = alloca i64, align 8, addrspace(200)
  %bp1 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea1 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep1 = load ptr addrspace(200), ptr addrspace(200) %ea1, align 16, !tbaa !4
  %d1 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep1, ptr addrspace(200) %bp1)
  %sz1 = ashr exact i64 %d1, 3
  %c1 = icmp ult i64 %i1, %sz1
  br i1 %c1, label %ok1, label %trap1
trap1:
  call void @llvm.trap()
  unreachable
ok1:
  %p1 = getelementptr inbounds i64, ptr addrspace(200) %bp1, i64 %i1
  %x1 = load i64, ptr addrspace(200) %p1, align 8
  store ptr addrspace(200) %s, ptr addrspace(200) @g, align 16
  %bp2 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea2 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep2 = load ptr addrspace(200), ptr addrspace(200) %ea2, align 16, !tbaa !4
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep2, ptr addrspace(200) %bp2)
  %sz2 = ashr exact i64 %d2, 3
  %c2 = icmp ult i64 %i2, %sz2
  br i1 %c2, label %ok2, label %trap2
trap2:
  call void @llvm.trap()
  unreachable
ok2:
  %p2 = getelementptr inbounds i64, ptr addrspace(200) %bp2, i64 %i2
  %x2 = load i64, ptr addrspace(200) %p2, align 8
  %r = add i64 %x1, %x2
  ret i64 %r
}

!cheri.inv = !{!10}
!0 = !{!"omnipotent char", !1, i64 0}
!1 = !{!"Simple C/C++ TBAA"}
!2 = !{!"any pointer", !0, i64 0}
!5 = !{!"struct S", !2, i64 0, !2, i64 16}
!3 = !{!5, !2, i64 0}
!4 = !{!5, !2, i64 16}
!10 = !{i64 1234, !"struct S", i64 32, !5, !"p=0,e=@16,esz=8,acc=rw,ornull", !"st=assumed,org=src"}
define i64 @win_loop(ptr addrspace(200) %s, i64 %n) {
entry:
  %bp0 = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea0 = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep0 = load ptr addrspace(200), ptr addrspace(200) %ea0, align 16, !tbaa !4
  %d0 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep0, ptr addrspace(200) %bp0)
  %sz0 = ashr exact i64 %d0, 3
  %e0 = icmp eq i64 %sz0, 0
  br i1 %e0, label %exit, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %acc = phi i64 [ 0, %entry ], [ %acc1, %ok ]
  %bp = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !3
  %ea = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ea, align 16, !tbaa !4
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %acc1 = add i64 %acc, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  %r = phi i64 [ 0, %entry ], [ %acc1, %ok ]
  ret i64 %r
}

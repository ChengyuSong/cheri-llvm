; [LLM-generated] RC-55: -cheri-contract-diff-multiple. A vector copy's byte
; count is cap.diff(src.e, src.b); it is a multiple of the element size when
; (src.b, src.e) is itself a proven pair of that element size (here: the
; class's own field fact, as an inductive hypothesis), not only when SCEV
; shows the low bits clear.
; struct V { int *b; int *e; } (TBAA base V, fields 0 and 16).
; - pos: dst = {d, d + n}, d = malloc(n), n = src.e - src.b: proven, esz 4;
;   refused with the rule off.
; - odd: n + 2 bytes: refused.
; - swapped: src.b - src.e (the pair's difference the wrong way round):
;   refused.
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/pos.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=POS
; RUN: cat %t/lib.ll %t/pos.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace -cheri-contract-diff-multiple=false 2>&1 | FileCheck %s --check-prefix=NEG
; RUN: cat %t/lib.ll %t/odd.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=NEG
; RUN: cat %t/lib.ll %t/swapped.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=NEG
; RUN: cat %t/lib.ll %t/pos.ll | opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-infer-narrow | opt -passes=verify -disable-output

; POS: PROVED field-end V B=0 E=16 esz=4
; POS-DAG: establish/update: store in v_make []: field-end-fact <- diff-of-pair-multiple <- count-pair:alloc_bytes
; POS-DAG: establish/update: store in v_init []: count-pair:elem_count
; POS: preserve: {{.*}}writers: v_init v_make

; NEG-NOT: PROVED field-end V B=0 E=16 esz=4
; NEG: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: pair store: values not a proven pair: v_make []

;--- lib.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) allocsize(0)
declare void @llvm.trap()
declare void @llvm.memcpy.p200.p200.i64(ptr addrspace(200), ptr addrspace(200), i64, i1)
declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

; struct V { int *b; int *e; }
define internal void @v_init(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  ret void
}

define internal i32 @v_front(ptr addrspace(200) %v) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !9
  %c = icmp eq ptr addrspace(200) %b, %e
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
entry:
  %t = alloca [32 x i8], align 16, addrspace(200)
  %v = alloca [32 x i8], align 16, addrspace(200)
  %n = zext i32 %argc to i64
  call void @v_init(ptr addrspace(200) %t, i64 %n)
  call void @v_make(ptr addrspace(200) %v, ptr addrspace(200) %t, i64 %n)
  %a = call i32 @v_front(ptr addrspace(200) %t)
  %b = call i32 @v_front(ptr addrspace(200) %v)
  %r = add i32 %a, %b
  ret i32 %r
}

!0 = !{!"Simple C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!7 = !{!"V", !2, i64 0, !2, i64 16}
!8 = !{!7, !2, i64 0}
!9 = !{!7, !2, i64 16}
!11 = !{!"int", !1, i64 0}
!10 = !{!11, !11, i64 0}
;--- pos.ll
; A copy of src: n = src.e - src.b bytes; d = new(n); dst = {d, d + n}.
define internal void @v_make(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %unused) {
  %sb = load ptr addrspace(200), ptr addrspace(200) %src, align 16, !tbaa !8
  %sep = getelementptr inbounds i8, ptr addrspace(200) %src, i64 16
  %se = load ptr addrspace(200), ptr addrspace(200) %sep, align 16, !tbaa !9
  %n = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %se, ptr addrspace(200) %sb)
  %d = call ptr addrspace(200) @malloc(i64 %n)
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) align 4 %d, ptr addrspace(200) align 4 %sb, i64 %n, i1 false)
  %e = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %dst, align 16, !tbaa !8
  %dep = getelementptr inbounds i8, ptr addrspace(200) %dst, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %dep, align 16, !tbaa !9
  ret void
}
;--- odd.ll
; Two bytes more than the source: not a multiple of 4.
define internal void @v_make(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %unused) {
  %sb = load ptr addrspace(200), ptr addrspace(200) %src, align 16, !tbaa !8
  %sep = getelementptr inbounds i8, ptr addrspace(200) %src, i64 16
  %se = load ptr addrspace(200), ptr addrspace(200) %sep, align 16, !tbaa !9
  %n0 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %se, ptr addrspace(200) %sb)
  %n = add i64 %n0, 2
  %d = call ptr addrspace(200) @malloc(i64 %n)
  %e = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %dst, align 16, !tbaa !8
  %dep = getelementptr inbounds i8, ptr addrspace(200) %dst, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %dep, align 16, !tbaa !9
  ret void
}
;--- swapped.ll
; src.b - src.e: the difference of a pair taken the wrong way round.
define internal void @v_make(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %unused) {
  %sb = load ptr addrspace(200), ptr addrspace(200) %src, align 16, !tbaa !8
  %sep = getelementptr inbounds i8, ptr addrspace(200) %src, i64 16
  %se = load ptr addrspace(200), ptr addrspace(200) %sep, align 16, !tbaa !9
  %n = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %sb, ptr addrspace(200) %se)
  %d = call ptr addrspace(200) @malloc(i64 %n)
  %e = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %dst, align 16, !tbaa !8
  %dep = getelementptr inbounds i8, ptr addrspace(200) %dst, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %dep, align 16, !tbaa !9
  ret void
}

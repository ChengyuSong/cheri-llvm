; [LLM-generated] Round 10: whole-program field contracts (CheriContractFacts).
; struct S { int *data; long len; } (TBAA base S, fields 0 and 16) and
; struct V { int *b; int *e; } (TBAA base V, fields 0 and 16).
; Proven when every store to either field keeps the pair consistent:
; - S: data/len stored together from malloc(n << 2) and n (esz 4); len
;   lowered alone to umin(len, k). Then i < len on data[i] is loaded_pair.
; - V: b/e stored together from malloc(n << 2) and b + n (esz 4); e lowered
;   alone to e - 4 after e != b. Then b != e before *b (front) and the
;   p != e loop from b (with a call that may not return in it) are proven.
; Each negative input adds one function and must block the contracts:
; - unseen: a store through an unknown pointer with no TBAA tag;
; - escape: the address of a field passed to an unseen function;
; - pun: a char-typed store through an unknown pointer;
; - grow: len stored alone with a value not shown <= the old len.
; RUN: rm -rf %t && split-file %s %t
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats < %t/base.ll 2>%t/base.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t/base.stats
; RUN: opt -S -passes=cheri-contract-facts < %t/base.ll | FileCheck %s --check-prefix=MD
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %t/base.ll 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: cat %t/base.ll %t/unseen.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=NONE
; RUN: cat %t/base.ll %t/escape.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=NONE
; RUN: cat %t/base.ll %t/pun.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=NONE
; RUN: cat %t/base.ll %t/grow.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=GROW
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-infer-narrow < %t/base.ll | opt -passes=verify -disable-output

; MD: !cheri.field.contracts = !{![[A:[0-9]+]], ![[B:[0-9]+]]}
; MD: ![[A]] = !{!"count", ![[S:[0-9]+]], i64 0, i64 16, i64 4}
; MD: ![[B]] = !{!"end", ![[V:[0-9]+]], i64 0, i64 16, i64 4}

; CHECK-LABEL: define i32 @s_get(
; CHECK: "mem.check"(ptr addrspace(200) %d, i64 %n, i64 4,
; CHECK-LABEL: define i32 @v_front(
; CHECK: "mem.check"(ptr addrspace(200) %b,
; CHECK-LABEL: define i32 @v_sum(
; CHECK: "mem.check"

; STATS: cheri-contract-facts: {{.*}} field_count=1 {{.*}} field_end=1
; STATS: matched=3 {{.*}}match_loaded_pair=1 {{.*}} order_contract=2
; OFF: matched=0
; NONE: field_count=0 {{.*}} field_end=0
; NONE: matched=0
; GROW: field_count=0 {{.*}} field_end=1
; GROW: matched=2 {{.*}}match_loaded_pair=0

;--- base.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) allocsize(0)
declare void @llvm.trap()

; struct S { int *data; long len; }; struct V { int *b; int *e; }

define void @s_init(ptr addrspace(200) %s, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %d, ptr addrspace(200) %s, align 16, !tbaa !5
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  store i64 %n, ptr addrspace(200) %lp, align 8, !tbaa !6
  ret void
}

define void @s_shrink(ptr addrspace(200) %s, i64 %k) {
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %old = load i64, ptr addrspace(200) %lp, align 8, !tbaa !6
  %new = call i64 @llvm.umin.i64(i64 %old, i64 %k)
  store i64 %new, ptr addrspace(200) %lp, align 8, !tbaa !6
  ret void
}

define i32 @s_get(ptr addrspace(200) %s, i64 %i) {
entry:
  %d = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !tbaa !5
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %n = load i64, ptr addrspace(200) %lp, align 8, !tbaa !6
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr i32, ptr addrspace(200) %d, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 0
}

define void @v_init(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  ret void
}

define void @v_pop(ptr addrspace(200) %v) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !9
  %c = icmp eq ptr addrspace(200) %b, %e
  br i1 %c, label %out, label %pop
pop:
  %e1 = getelementptr inbounds i8, ptr addrspace(200) %e, i64 -4
  store ptr addrspace(200) %e1, ptr addrspace(200) %ep, align 16, !tbaa !9
  br label %out
out:
  ret void
}

define i32 @v_front(ptr addrspace(200) %v) {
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

define i32 @v_sum(ptr addrspace(200) %v) mustprogress {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !9
  br label %head
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %p1, %body ]
  %s = phi i32 [ 0, %entry ], [ %s1, %body ]
  %c = icmp eq ptr addrspace(200) %p, %e
  br i1 %c, label %out, label %body
body:
  %x = load i32, ptr addrspace(200) %p, align 4, !tbaa !10
  %s1 = add i32 %s, %x
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 4
  call void @ext_ro()
  br label %head
out:
  ret i32 %s
}
declare void @ext_ro() memory(read)
declare i64 @llvm.umin.i64(i64, i64)

!0 = !{!"Simple C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"long", !1, i64 0}
!4 = !{!"S", !2, i64 0, !3, i64 16}
!5 = !{!4, !2, i64 0}
!6 = !{!4, !3, i64 16}
!7 = !{!"V", !2, i64 0, !2, i64 16}
!8 = !{!7, !2, i64 0}
!9 = !{!7, !2, i64 16}
!11 = !{!"int", !1, i64 0}
!10 = !{!11, !11, i64 0}
;--- unseen.ll
define void @unseen(ptr addrspace(200) %q, ptr addrspace(200) %x) {
  store ptr addrspace(200) %x, ptr addrspace(200) %q, align 16
  ret void
}
;--- escape.ll
declare void @ext(ptr addrspace(200))
define void @escape(ptr addrspace(200) %s) {
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  call void @ext(ptr addrspace(200) %lp)
  ret void
}
;--- pun.ll
define void @pun(ptr addrspace(200) %q) {
  store i8 0, ptr addrspace(200) %q, align 1, !tbaa !12
  ret void
}
!12 = !{!1, !1, i64 0}
;--- grow.ll
define void @s_grow(ptr addrspace(200) %s, i64 %k) {
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %old = load i64, ptr addrspace(200) %lp, align 8, !tbaa !6
  %new = add i64 %old, %k
  store i64 %new, ptr addrspace(200) %lp, align 8, !tbaa !6
  ret void
}

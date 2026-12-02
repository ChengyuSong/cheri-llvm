; [LLM-generated] Round 11: whole-program field invariants (CheriContractFacts as
; an LTO data-flow analysis). The module is a whole program: @main is the only
; root; everything else is internal.
; struct S { int *data; long len; } (TBAA base S, fields 0 and 16) and
; struct V { int *b; int *e; } (TBAA base V, fields 0 and 16).
; Positive (pos.ll):
; - S: data/len established together from malloc(n << 2) and n, lowered by
;   umin in s_shrink (also through an indirect call and a recursive SCC),
;   and copied whole by memcpy from another S with the fact. A long store
;   through @poke into another object, a readonly sink and a readonly call do
;   not break it. Then i < len on data[i] in s_get is loaded_pair.
; - V: b/e established from malloc(n << 2) and b + n, e lowered by 4 after
;   e != b. Then b != e before *b and the p != e loop are proven.
; Each negative replaces @extra and must break the S fact (V stays):
; - alias: a long store through a pointer reloaded from memory into S.len;
; - unknown: S escapes to an exported global and an unknown call runs;
; - partial: a 16-byte memcpy into S;
; - sink: S passed to an unsummarized external function;
; - scc: a recursive SCC that grows len between its calls;
; - indirect: an indirect call resolved to a function that grows len.
; unknown-local: the same unknown call with S not escaped keeps the fact.
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/pos.ll > %t/pos.all.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats < %t/pos.all.ll 2>%t/pos.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t/pos.stats
; RUN: opt -S -passes=cheri-contract-facts < %t/pos.all.ll | FileCheck %s --check-prefix=MD
; RUN: opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=TRACE
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-infer-narrow < %t/pos.all.ll | opt -passes=verify -disable-output
; RUN: cat %t/lib.ll %t/unknown-local.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=LOCAL
; RUN: cat %t/lib.ll %t/alias.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,ALIAS
; RUN: cat %t/lib.ll %t/unknown.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,UNKNOWN
; RUN: cat %t/lib.ll %t/partial.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,PARTIAL
; RUN: cat %t/lib.ll %t/sink.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,SINK
; RUN: cat %t/lib.ll %t/scc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,SCC
; RUN: cat %t/lib.ll %t/indirect.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,INDIRECT

; CHECK-LABEL: define internal i32 @s_get(
; CHECK: "mem.check"(ptr addrspace(200) %d, i64 %n, i64 4,
; CHECK-LABEL: define internal i32 @v_front(
; CHECK: "mem.check"(ptr addrspace(200) %b,
; CHECK-LABEL: define internal i32 @v_sum(
; CHECK: "mem.check"

; STATS: cheri-contract-facts: {{.*}} field_count=1 {{.*}} field_end=1 {{.*}} outside_writes=0
; STATS: matched=3 {{.*}}match_loaded_pair=1 {{.*}} order_contract=2

; MD-LABEL: define internal i32 @s_get(
; MD: %d = load {{.*}}, !cheri.ffact ![[SF:[0-9]+]]
; MD-LABEL: define internal i32 @v_front(
; MD: %b = load {{.*}}, !cheri.ffact ![[VF:[0-9]+]]
; MD-DAG: ![[SF]] = !{![[SC:[0-9]+]]}
; MD-DAG: ![[SC]] = !{!"count", ![[S:[0-9]+]], i64 0, i64 16, i64 4}
; MD-DAG: ![[S]] = !{!"S",
; MD-DAG: ![[VF]] = !{![[VC:[0-9]+]]}
; MD-DAG: ![[VC]] = !{!"end", ![[V:[0-9]+]], i64 0, i64 16, i64 4}
; MD-DAG: ![[V]] = !{!"V",

; TRACE: PROVED field-count S B=0 L=16 esz=4
; TRACE-DAG: store in s_shrink []: count lowered (<= old count)
; TRACE-DAG: store in s_init []: count-pair:elem_count <- pair window closed on all 1 path(s)
; TRACE-DAG: memcpy in main [entry]: whole-object copy from a class with the fact
; TRACE: preserve: not reachable by outside code; 3 field store(s) checked above, {{.*}} 1 whole-object copies; writers: main s_init s_shrink
; TRACE: PROVED field-end V B=0 E=16 esz=4
; TRACE-DAG: store in v_pop [pop]: end lowered by esz after begin != end

; OFF: matched=0

; LOCAL: cheri-contract-facts: {{.*}} field_count=1 {{.*}} field_end=1 {{.*}} outside_writes=1
; LOCAL: matched=3 {{.*}}match_loaded_pair=1

; NEG: REFUSED field-count S B=0 L=16 esz=4
; ALIAS-SAME: store that may alias a field (TBAA does not separate): extra
; UNKNOWN-SAME: (escaped) e.g. @g: escaped: reachable by outside code, which may write it (first outside call: extra
; PARTIAL-SAME: partial memcpy (does not cover both fields): extra
; SINK-SAME: (escaped) {{.*}}escaped: reachable by outside code, which may write it (first outside call: extra
; SCC-SAME: count stored alone (read of the class in a torn window: rg2 []): rg2
; INDIRECT-SAME: count stored alone (function exits with the object torn): s_grow
; NEG: cheri-contract-facts: {{.*}} field_count=0 {{.*}} field_end=1
; NEG: matched=2 {{.*}}match_loaded_pair=0

;--- lib.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) allocsize(0)
declare void @llvm.trap()
declare void @llvm.memcpy.p200.p200.i64(ptr addrspace(200), ptr addrspace(200), i64, i1)
declare i64 @llvm.umin.i64(i64, i64)
declare void @ext_ro() memory(read)
declare void @sink_ro(ptr addrspace(200) captures(none)) memory(argmem: read)

; struct S { int *data; long len; }; struct V { int *b; int *e; }
define internal void @s_init(ptr addrspace(200) %s, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %d, ptr addrspace(200) %s, align 16, !tbaa !5
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  store i64 %n, ptr addrspace(200) %lp, align 8, !tbaa !6
  ret void
}

define internal void @s_shrink(ptr addrspace(200) %s, i64 %k) {
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %old = load i64, ptr addrspace(200) %lp, align 8, !tbaa !6
  %new = call i64 @llvm.umin.i64(i64 %old, i64 %k)
  store i64 %new, ptr addrspace(200) %lp, align 8, !tbaa !6
  ret void
}

define internal i32 @s_get(ptr addrspace(200) %s, i64 %i) {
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

define internal void @v_init(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  ret void
}

define internal void @v_pop(ptr addrspace(200) %v) {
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

define internal i32 @v_sum(ptr addrspace(200) %v) mustprogress {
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

; A long store through a pointer only ever bound to %other (another object).
define internal void @poke(ptr addrspace(200) %q, i64 %x) {
  store i64 %x, ptr addrspace(200) %q, align 8, !tbaa !12
  ret void
}

; Mutually recursive shrinkers (an SCC that preserves the S fact).
define internal void @rs1(ptr addrspace(200) %s, i64 %k) {
  call void @s_shrink(ptr addrspace(200) %s, i64 %k)
  %z = icmp eq i64 %k, 0
  br i1 %z, label %done, label %more
more:
  %k1 = sub i64 %k, 1
  call void @rs2(ptr addrspace(200) %s, i64 %k1)
  br label %done
done:
  ret void
}
define internal void @rs2(ptr addrspace(200) %s, i64 %k) {
  call void @rs1(ptr addrspace(200) %s, i64 %k)
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
entry:
  %s = alloca [32 x i8], align 16, addrspace(200)
  %t = alloca [32 x i8], align 16, addrspace(200)
  %v = alloca [32 x i8], align 16, addrspace(200)
  %other = alloca [32 x i8], align 16, addrspace(200)
  %fp = alloca ptr addrspace(200), align 16, addrspace(200)
  %n = zext i32 %argc to i64
  call void @s_init(ptr addrspace(200) %s, i64 %n)
  call void @s_init(ptr addrspace(200) %t, i64 8)
  ; whole-object copy of a fact-carrying S into S
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) align 16 %s, ptr addrspace(200) align 16 %t, i64 32, i1 false)
  call void @s_shrink(ptr addrspace(200) %s, i64 3)
  call void @rs1(ptr addrspace(200) %s, i64 5)
  ; indirect call resolved to s_shrink
  store ptr addrspace(200) @s_shrink, ptr addrspace(200) %fp, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) %fp, align 16
  call void %f(ptr addrspace(200) %s, i64 2)
  call void @poke(ptr addrspace(200) %other, i64 99)
  call void @sink_ro(ptr addrspace(200) %s)
  call void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v)
  %a = call i32 @s_get(ptr addrspace(200) %s, i64 1)
  call void @v_init(ptr addrspace(200) %v, i64 %n)
  call void @v_pop(ptr addrspace(200) %v)
  %b = call i32 @v_front(ptr addrspace(200) %v)
  %c = call i32 @v_sum(ptr addrspace(200) %v)
  %r1 = add i32 %a, %b
  %r = add i32 %r1, %c
  ret i32 %r
}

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
!12 = !{!3, !3, i64 0}
;--- pos.ll
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  ret void
}
;--- unknown-local.ll
declare void @ext_any()
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  call void @ext_any()
  ret void
}
;--- alias.ll
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %slot = alloca ptr addrspace(200), align 16, addrspace(200)
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  store ptr addrspace(200) %lp, ptr addrspace(200) %slot, align 16
  %q = load ptr addrspace(200), ptr addrspace(200) %slot, align 16
  store i64 1000, ptr addrspace(200) %q, align 8, !tbaa !12
  ret void
}
;--- unknown.ll
@g = addrspace(200) global ptr addrspace(200) null, align 16
declare void @ext_any()
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  store ptr addrspace(200) %s, ptr addrspace(200) @g, align 16
  call void @ext_any()
  ret void
}
;--- partial.ll
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %src = alloca [32 x i8], align 16, addrspace(200)
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) align 16 %s, ptr addrspace(200) align 16 %src, i64 16, i1 false)
  ret void
}
;--- sink.ll
declare void @sink(ptr addrspace(200))
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  call void @sink(ptr addrspace(200) %s)
  ret void
}
;--- scc.ll
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  call void @rg1(ptr addrspace(200) %s, i64 3)
  ret void
}
define internal void @rg1(ptr addrspace(200) %s, i64 %k) {
  %z = icmp eq i64 %k, 0
  br i1 %z, label %done, label %more
more:
  %k1 = sub i64 %k, 1
  call void @rg2(ptr addrspace(200) %s, i64 %k1)
  br label %done
done:
  ret void
}
define internal void @rg2(ptr addrspace(200) %s, i64 %k) {
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %old = load i64, ptr addrspace(200) %lp, align 8, !tbaa !6
  %new = add i64 %old, 1
  store i64 %new, ptr addrspace(200) %lp, align 8, !tbaa !6
  call void @rg1(ptr addrspace(200) %s, i64 %k)
  ret void
}
;--- indirect.ll
define internal void @s_grow(ptr addrspace(200) %s, i64 %k) {
  %lp = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %old = load i64, ptr addrspace(200) %lp, align 8, !tbaa !6
  %new = add i64 %old, %k
  store i64 %new, ptr addrspace(200) %lp, align 8, !tbaa !6
  ret void
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %fp = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) @s_grow, ptr addrspace(200) %fp, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) %fp, align 16
  call void %f(ptr addrspace(200) %s, i64 5)
  ret void
}

; [LLM-generated] Round 12: demand-driven contract proofs. For each (begin,
; end) read that feeds a check, CheriContractFacts walks backward over the
; reaching writes (MemorySSA in a function, callee exits and call sites across
; functions) and proves the pair consistent at that read. The module is a whole
; program: @main is the only root.
; struct V { int *b; int *e; int *cap; } is set up by v_init, then v_reset
; replaces b, calls @note (which writes other memory) while V is torn, and
; restores e. v_front reads (b, e) and checks b != e before *b.
; - pos: the transient inconsistency in v_reset is restored before the read:
;   proven, and the recognizer matches v_front with the fact.
; - disjoint: a store to V.cap through a pointer computed in another function
;   (no TBAA tag): disjoint constant field offsets: proven.
; - torn: b replaced, and one path returns before e is restored: refused.
; - escaped + pos: V is published in @gp before setup; no outside code runs
;   after: proven.
; - escaped + alias: a store to V.e through the pointer reloaded from @gp:
;   refused, with or without TBAA.
; - escaped + tbaa: an int store through that pointer; only TBAA separates it
;   from b: refused with -cheri-contract-tbaa off, proven with it on.
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/local.ll %t/pos.ll > %t/pos.all.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-infer-bounds-stats < %t/pos.all.ll 2>%t/pos.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t/pos.stats
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-demand < %t/pos.all.ll | FileCheck %s --check-prefix=MD
; RUN: opt -disable-output -passes=cheri-contract-facts -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-demand -cheri-contract-facts-trace < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=TRACE
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-infer-bounds-stats < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-infer-narrow < %t/pos.all.ll | opt -passes=verify -disable-output
; RUN: cat %t/lib.ll %t/local.ll %t/disjoint.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=PROVEN,DISJ
; RUN: cat %t/lib.ll %t/escaped.ll %t/pos.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=PROVEN
; RUN: cat %t/lib.ll %t/local.ll %t/torn.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,TORN
; RUN: cat %t/lib.ll %t/escaped.ll %t/alias.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,ALIAS
; RUN: cat %t/lib.ll %t/escaped.ll %t/alias.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-tbaa -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,ALIAS
; RUN: cat %t/lib.ll %t/escaped.ll %t/tbaa.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=NEG,ALIAS
; RUN: cat %t/lib.ll %t/escaped.ll %t/tbaa.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-tbaa -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefixes=PROVEN,TBAA
;
; [LLM-generated] RC-42 mod/ref (-cheri-contract-modref): the call of @extra
; in disjoint is skipped whole (its points-to summary writes V + 32 only);
; the escaped-alias store is still refused (V is reached through the
; escaped pointer: any escaped object).
; RUN: cat %t/lib.ll %t/local.ll %t/disjoint.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=MRDISJ
; RUN: cat %t/lib.ll %t/escaped.ll %t/alias.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=MRALIAS

; CHECK-LABEL: define internal i32 @v_front(
; CHECK: "mem.check"(ptr addrspace(200) %b,

; STATS: cheri-contract-facts: {{.*}} demand_proved=3
; STATS: matched=1 {{.*}} order_contract=1

; MD-LABEL: define internal i32 @v_front(
; MD: %b = load {{.*}}, !cheri.dfact ![[F:[0-9]+]]
; MD-DAG: ![[F]] = !{![[E1:[0-9]+]], ![[E2:[0-9]+]], ![[E4:[0-9]+]]}
; MD-DAG: ![[E4]] = !{!"end", i64 16, i64 4}

; TRACE: PROVED read end pair esz=4 at v_front [entry] (+16)
; TRACE-NEXT: enter v_reset at exit v_reset []
; TRACE-NEXT: store field2 in v_reset []
; TRACE-NEXT: end stored alone at v_reset []: pair checked there
; TRACE-NEXT: store field1 in v_reset []
; TRACE-NEXT: pair established at v_reset []: count-pair:elem_count
; TRACE: REFUSED read end pair esz=8 at v_front [entry] (+16): stored values not a proven pair at v_reset []
; TRACE: no-alias arguments used: callee-summary={{[0-9]+}} field-offsets={{[0-9]+}}

; OFF: matched=0

; PROVEN: PROVED read end pair esz=4 at v_front [entry] (+16)
; DISJ-NEXT: enter extra at exit extra []
; DISJ-NEXT: enter set_cap at exit set_cap []
; TBAA-NEXT: enter extra at exit extra []
; PROVEN: no-alias arguments used:
; DISJ-SAME: field-offsets=
; TBAA-SAME: tbaa=
; PROVEN: demand_proved=3
; PROVEN: matched=1 {{.*}} order_contract=1

; MRDISJ: PROVED read end pair esz=4 at v_front [entry] (+16)
; MRDISJ-NOT: enter extra
; MRDISJ: no-alias arguments used: {{.*}}fs-modref={{[1-9]}}
; MRDISJ: demand_proved=3
; MRDISJ: matched=1 {{.*}} order_contract=1
; MRALIAS-NOT: PROVED read
; MRALIAS: REFUSED read end pair esz=1 at v_front [entry] (+16): store that may alias a field: extra [] [modref: field in an unknown escaped object]
; MRALIAS: demand_proved=0
; MRALIAS: matched=0

; NEG-NOT: PROVED read
; TORN: REFUSED read end pair esz=1 at v_front [entry] (+16): pair values from different activations
; ALIAS: REFUSED read end pair esz=1 at v_front [entry] (+16): store that may alias a field: extra []
; NEG: demand_proved=0
; NEG: matched=0

;--- lib.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@gp = internal addrspace(200) global ptr addrspace(200) null, align 16
@cnt = internal addrspace(200) global i64 0, align 8

declare ptr addrspace(200) @malloc(i64) allocsize(0)
declare void @llvm.trap()
declare void @ext_take(ptr addrspace(200))

; struct V { int *b; int *e; int *cap; } (fields 0, 16, 32)
define internal void @v_init(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  %cp = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  store ptr addrspace(200) %e, ptr addrspace(200) %cp, align 16, !tbaa !13
  ret void
}

; An out-of-line call while V is torn (b new, e old); it writes other memory.
define internal void @note() {
  %c = load i64, ptr addrspace(200) @cnt, align 8
  %c1 = add i64 %c, 1
  store i64 %c1, ptr addrspace(200) @cnt, align 8
  ret void
}

; Transient inconsistency, restored before any read.
define internal void @v_reset(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  call void @note()
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  %cp = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  store ptr addrspace(200) %e, ptr addrspace(200) %cp, align 16, !tbaa !13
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
  %v = alloca [48 x i8], align 16, addrspace(200)
  %n = zext i32 %argc to i64
  call void @setup(ptr addrspace(200) %v)
  call void @v_init(ptr addrspace(200) %v, i64 %n)
  call void @v_reset(ptr addrspace(200) %v, i64 %n)
  call void @extra(ptr addrspace(200) %v, i64 %n)
  %r = call i32 @v_front(ptr addrspace(200) %v)
  ret i32 %r
}

!0 = !{!"Simple C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!7 = !{!"V", !2, i64 0, !2, i64 16, !2, i64 32}
!8 = !{!7, !2, i64 0}
!9 = !{!7, !2, i64 16}
!13 = !{!7, !2, i64 32}
!11 = !{!"int", !1, i64 0}
!10 = !{!11, !11, i64 0}
;--- local.ll
define internal void @setup(ptr addrspace(200) %v) {
  ret void
}
;--- escaped.ll
; V escapes: its address is published in @gp, which outside code may read and
; rewrite (ext_take runs before V is set up).
define internal void @setup(ptr addrspace(200) %v) {
  store ptr addrspace(200) %v, ptr addrspace(200) @gp, align 16
  call void @ext_take(ptr addrspace(200) @gp)
  ret void
}
;--- pos.ll
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
  ret void
}
;--- disjoint.ll
; A store to the cap field through a pointer computed in another function:
; field-sensitive points-to (V + 32) shows it misses b and e (no TBAA tag).
define internal void @set_cap(ptr addrspace(200) %q, ptr addrspace(200) %x) {
  %cp = getelementptr inbounds i8, ptr addrspace(200) %q, i64 32
  store ptr addrspace(200) %x, ptr addrspace(200) %cp, align 16
  ret void
}
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
  call void @set_cap(ptr addrspace(200) %v, ptr addrspace(200) null)
  ret void
}
;--- torn.ll
; b is replaced, and on one path the function returns before e is restored.
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  %small = icmp ult i64 %n, 4
  br i1 %small, label %out, label %fix
fix:
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  br label %out
out:
  ret void
}
;--- alias.ll
; A store of the e field through the escaped pointer reloaded from @gp.
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
  %p = load ptr addrspace(200), ptr addrspace(200) @gp, align 16
  %ep = getelementptr inbounds i8, ptr addrspace(200) %p, i64 16
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !8
  %bogus = getelementptr inbounds i8, ptr addrspace(200) %b, i64 4096
  store ptr addrspace(200) %bogus, ptr addrspace(200) %ep, align 16, !tbaa !9
  ret void
}
;--- tbaa.ll
; An int store through the escaped pointer: only TBAA (int vs. V's pointer
; fields) separates it from b.
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
  %p = load ptr addrspace(200), ptr addrspace(200) @gp, align 16
  store i32 7, ptr addrspace(200) %p, align 4, !tbaa !10
  ret void
}

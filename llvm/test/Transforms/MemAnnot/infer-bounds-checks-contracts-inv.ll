; [LLM-generated] RC-66: -cheri-contract-inv, object (type) invariants of the
; ABI-SPATIAL s0.4 draft. The module and the S / V structs are those of
; infer-bounds-checks-contracts-fields.ll (lib.ll, pos.ll, alias.ll copied):
; struct S { int *data; long len; } and struct V { int *b; int *e; }.
; - pos: both types' field pairs are proved for every object of the type, so
;   each gets one !cheri.inv record (st=proved,org=infer) and no per-load
;   !cheri.ffact is written; the recognizer pairs i < len on data[i] from the
;   record (loaded_pair), as it did from the per-load facts. With
;   -cheri-contract-demand the pair is found only through the record.
; - alias: a long store through a reloaded pointer may write S.len, so S has
;   no record (refused); V keeps its record.
; - an assumed record never pairs; a proved record from another producer
;   (org=spec) pairs without the prover (the recognizer reads the ABI record).
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/pos.ll > %t/pos.all.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-inv -cheri-infer-bounds-stats < %t/pos.all.ll 2>%t/pos.stats | FileCheck %s --check-prefix=MD
; RUN: FileCheck %s --check-prefix=STATS < %t/pos.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-infer-bounds-stats < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=DEMAND
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-inv -cheri-infer-bounds-stats < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=DEMANDINV
; RUN: cat %t/lib.ll %t/alias.ll | opt -S -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-inv -cheri-infer-bounds-stats 2>%t/alias.stats | FileCheck %s --check-prefix=ALIASMD
; RUN: cat %t/lib.ll %t/fsapart.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=FSAPART
; RUN: cat %t/lib.ll %t/fsapart.ll | opt -disable-output -passes=cheri-contract-facts -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=FSAPARTOFF
; RUN: cat %t/lib.ll %t/fsalias.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=FSALIAS
; RUN: cat %t/lib.ll %t/dead.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=DEAD
; RUN: cat %t/lib.ll %t/dead.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=DEADOFF
; RUN: cat %t/lib.ll %t/pushphi.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=PUSH
; RUN: cat %t/lib.ll %t/pushphi2.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=PUSHNEG
; RUN: cat %t/lib.ll %t/slot.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=SLOT
; RUN: cat %t/lib.ll %t/slotneg.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=SLOTNEG
; RUN: cat %t/lib.ll %t/deadphi.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=DEADPHI
; RUN: cat %t/lib.ll %t/deadphineg.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=DEADPHINEG
; RUN: cat %t/lib.ll %t/pushphi.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=PUSHOFF
; RUN: cat %t/lib.ll %t/allocpair.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=ALLOC
; RUN: cat %t/lib.ll %t/allocneg.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=ALLOCNEG
; RUN: cat %t/lib.ll %t/allocpair.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=ALLOCOFF
; RUN: cat %t/lib.ll %t/rocall.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=ROCALL
; RUN: cat %t/lib.ll %t/rocall.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=ROCALLOFF
; RUN: cat %t/lib.ll %t/nocapw.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=NOCAPW
; RUN: cat %t/lib.ll %t/rocap.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=ROCAP
; RUN: cat %t/lib.ll %t/fspriv.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=FSPRIV
; RUN: cat %t/lib.ll %t/fspriv.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=FSPRIVOFF
; RUN: cat %t/lib.ll %t/fsprivneg.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=FSPRIVNEG
; RUN: cat %t/lib.ll %t/mspos.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=MSVAR
; RUN: cat %t/lib.ll %t/mspos.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=MSVAROFF
; RUN: cat %t/lib.ll %t/msneg.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=MSVARNEG
; RUN: cat %t/lib.ll %t/deadneg.ll | opt -disable-output -passes=cheri-contract-facts -cheri-contract-inv -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=DEADNEG
; RUN: FileCheck %s --check-prefix=ALIAS < %t/alias.stats
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-inv < %t/pos.all.ll | sed -e 's/st=proved,org=infer/st=assumed,org=spec/' | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-inv -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=ASSUMED
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-inv < %t/pos.all.ll | sed -e 's/org=infer/org=spec/' | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-inv -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=GIVEN

; MD-NOT: !cheri.ffact
; MD: !cheri.inv = !{![[R1:[0-9]+]], ![[R0:[0-9]+]]}
; MD-DAG: ![[R0]] = !{i64 {{-?[0-9]+}}, !"V", i64 0, !{{[0-9]+}}, !"p=0,e=@16,esz=4,acc=rw,ornull", !"st=proved,org=infer"}
; MD-DAG: ![[R1]] = !{i64 {{-?[0-9]+}}, !"S", i64 0, !{{[0-9]+}}, !"p=0,n=@16,esz=4,acc=rw,ornull", !"st=proved,org=infer"}

; STATS: cheri-contract-facts: {{.*}} inv_types=2 inv_items=2 inv_types_refused=0
; STATS: matched=3 {{.*}}match_loaded_pair=1 {{.*}} inv_used=

; DEMAND: matched=2 {{.*}}match_loaded_pair=0
; DEMANDINV: inv_types=2
; DEMANDINV: matched=3 {{.*}}match_loaded_pair=1

; ALIASMD: !cheri.inv = !{![[A0:[0-9]+]]}
; ALIASMD: ![[A0]] = !{i64 {{-?[0-9]+}}, !"V",
; ALIAS: inv_types=1 inv_items=1 inv_types_refused=1
; ALIAS: match_loaded_pair=0

; RC-66 step 4 rules (only under -cheri-contract-inv):
; - fsapart: a pointer-tagged store TBAA cannot separate from V's fields goes
;   to %cell, which shares V's points-to class (a select) but not its
;   field-sensitive points-to set: V stays proved; without the option the
;   old rule refuses V.
; - fsalias (unsound-looking): the same store through the select itself, at
;   V's end offset, may hit %v's end field: V is refused.
; - dead: begin of a local V written alone (an unproven value), then the
;   object's lifetime ends before any read: no partner needed, V stays.
; - deadneg: the same, but the torn local V is read before it dies.
; FSAPART: inv_types=2 inv_items=2 inv_types_refused=0
; FSAPARTOFF: field_end=0
; FSALIAS: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: store that may alias a field (TBAA does not separate): extra
; DEAD: inv_types=2 inv_items=2 inv_types_refused=0
; DEADOFF: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: begin stored alone (function exits with the object torn): extra
; DEADNEG: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: begin stored alone (read of the class in a torn window: extra
; RC-66 step 5 rules (struct W { int *b, *e, *cap; }, esz 4):
; - pushphi: end = phi(end + 4 under end != cap, end itself): proved (the
;   old rules need a unique-predecessor reload and refuse it, PUSHOFF).
; - pushphi2 (unsound-looking): end + 8 under only end != cap: refused.
; - slot: an out-of-line helper writes (b, e, cap) of a fresh buffer and the
;   same e into a local slot through its closure; the caller stores the slot
;   back to e: proved. slotneg: the helper puts e + 4 in the slot: refused.
; - deadphi: begin stored alone into a select of two local W objects, then
;   return: proved. deadphineg: lifetime.end of one of the two, then a read
;   of the other: refused (a lifetime.end only ends a single-object root).
; PUSH: PROVED field-end W B=0 E=16 esz=4
; PUSHOFF: REFUSED field-end W B=0 E=16 esz=4 {{.*}}: end stored alone
; PUSHNEG: REFUSED field-end W B=0 E=16 esz=4 {{.*}}: end stored alone
; SLOT: PROVED field-end W B=0 E=16 esz=4
; SLOTNEG: REFUSED field-end W B=0 E=16 esz=4 {{.*}}: end stored alone
; DEADPHI: PROVED field-end W B=0 E=16 esz=4
; DEADPHINEG: REFUSED field-end W B=0 E=16 esz=4 {{.*}}: begin stored alone (read of the class in a torn window
; - allocpair: begin = (d + bytes) - 4 * (bytes >>exact 2) with
;   d = malloc(bytes), end = d + bytes: the linear forms cancel to
;   (d, d + size) (the old rules refuse, ALLOCOFF). allocneg (unsound-looking):
;   the same with a non-exact shift (bytes may not be a multiple of 4, so
;   begin need not be d): refused.
; ALLOC: PROVED field-end W B=0 E=16 esz=4
; ALLOCOFF: REFUSED field-end W B=0 E=16 esz=4 {{.*}}: pair store: values not a proven pair
; ALLOCNEG: REFUSED field-end W B=0 E=16 esz=4 {{.*}}: pair store: values not a proven pair
; - RC-66 step 6, escapes: rocall (pos): the V object is passed to an unseen
;   call that may write any memory, but the parameter is captures(none) and
;   readonly: the object stays private (only pointers held in it become
;   unknown); option off: escaped (ROCALLOFF). Negatives: captures(none) but
;   writable (nocapw), readonly but capturable (rocap): escaped, with the cause.
; ROCALL: PROVED field-end V B=0 E=16 esz=4
; ROCALLOFF: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: escaped: reachable by outside code, which may write it (first outside call: {{[^;]*}}){{$}}
; NOCAPW: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: escaped: {{.*}}; cause: argument of an unseen call
; ROCAP: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: escaped: {{.*}}; cause: argument of an unseen call
; - fspriv (pos): passing both %lv (a V object) and %ov to one helper
;   unifies them, and %ov goes to an unseen writing call, so the class is the
;   unknown one; the field-sensitive points-to places every V field access in
;   %lv / main's %v, not escaped: proved (option off: escaped, FSPRIVOFF).
;   fsprivneg: %lv itself goes to the unseen call: escaped.
; FSPRIV: PROVED field-end V B=0 E=16 esz=4 in class#0 (escaped)
; FSPRIVOFF: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: escaped: reachable by outside code
; FSPRIVNEG: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: escaped: reachable by outside code, which may write it ({{.*}}); cause: argument of an unseen call
; - RC-66 step 7: a memset of a run-time length (mspos) into %cell, which the
;   select joins with the V objects' class: the field-sensitive points-to puts
;   it in %cell only, no V object: apart; option off: refused. msneg: the same
;   memset through the select (may be a V object): refused.
; MSVAR: PROVED field-end V B=0 E=16 esz=4
; MSVAROFF-NOT: PROVED field-end V B=0 E=16 esz=4
; MSVARNEG: REFUSED field-end V B=0 E=16 esz=4 {{.*}}: memset into the class
; ASSUMED: match_loaded_pair=0
; GIVEN: match_loaded_pair=1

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
!13 = !{!2, !2, i64 0}
!14 = !{!"W", !2, i64 0, !2, i64 16, !2, i64 32}
!15 = !{!14, !2, i64 0}
!16 = !{!14, !2, i64 16}
!17 = !{!14, !2, i64 32}
;--- pos.ll
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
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
;--- fsapart.ll
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %cell = alloca [32 x i8], align 16, addrspace(200)
  %c = icmp eq ptr addrspace(200) %s, null
  %p = select i1 %c, ptr addrspace(200) %v, ptr addrspace(200) %cell
  call void @sink_ro(ptr addrspace(200) %p)
  %q = getelementptr inbounds i8, ptr addrspace(200) %cell, i64 16
  store ptr addrspace(200) null, ptr addrspace(200) %q, align 16, !tbaa !13
  ret void
}
;--- fsalias.ll
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %cell = alloca [32 x i8], align 16, addrspace(200)
  %c = icmp eq ptr addrspace(200) %s, null
  %p = select i1 %c, ptr addrspace(200) %v, ptr addrspace(200) %cell
  call void @sink_ro(ptr addrspace(200) %p)
  %q = getelementptr inbounds i8, ptr addrspace(200) %p, i64 16
  store ptr addrspace(200) null, ptr addrspace(200) %q, align 16, !tbaa !13
  ret void
}
;--- dead.ll
declare void @llvm.lifetime.start.p200(ptr addrspace(200))
declare void @llvm.lifetime.end.p200(ptr addrspace(200))
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %lv = alloca [32 x i8], align 16, addrspace(200)
  call void @llvm.lifetime.start.p200(ptr addrspace(200) %lv)
  call void @v_init(ptr addrspace(200) %lv, i64 4)
  %x = call i32 @v_front(ptr addrspace(200) %lv)
  %d = call ptr addrspace(200) @malloc(i64 64)
  store ptr addrspace(200) %d, ptr addrspace(200) %lv, align 16, !tbaa !8
  call void @llvm.lifetime.end.p200(ptr addrspace(200) %lv)
  ret void
}
;--- deadneg.ll
declare void @llvm.lifetime.start.p200(ptr addrspace(200))
declare void @llvm.lifetime.end.p200(ptr addrspace(200))
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %lv = alloca [32 x i8], align 16, addrspace(200)
  call void @llvm.lifetime.start.p200(ptr addrspace(200) %lv)
  call void @v_init(ptr addrspace(200) %lv, i64 4)
  %d = call ptr addrspace(200) @malloc(i64 64)
  store ptr addrspace(200) %d, ptr addrspace(200) %lv, align 16, !tbaa !8
  %x = call i32 @v_front(ptr addrspace(200) %lv)
  call void @llvm.lifetime.end.p200(ptr addrspace(200) %lv)
  ret void
}
;--- pushphi.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %c = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %d, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
define internal void @w_push(ptr addrspace(200) %w, i1 %s) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %ne = icmp ne ptr addrspace(200) %e, %c
  br i1 %ne, label %fast, label %slow
fast:
  %e1 = getelementptr inbounds i8, ptr addrspace(200) %e, i64 4
  br label %join
slow:
  br label %join
join:
  %p = phi ptr addrspace(200) [ %e1, %fast ], [ %e, %slow ]
  store ptr addrspace(200) %p, ptr addrspace(200) %ep, align 16, !tbaa !16
  ret void
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w = alloca [48 x i8], align 16, addrspace(200)
  call void @w_init(ptr addrspace(200) %w, i64 8)
  call void @w_push(ptr addrspace(200) %w, i1 true)
  %x = call i32 @w_front(ptr addrspace(200) %w)
  ret void
}
;--- pushphi2.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %c = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %d, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
define internal void @w_push(ptr addrspace(200) %w, i1 %s) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %ne = icmp ne ptr addrspace(200) %e, %c
  br i1 %ne, label %fast, label %slow
fast:
  %e1 = getelementptr inbounds i8, ptr addrspace(200) %e, i64 8
  br label %join
slow:
  br label %join
join:
  %p = phi ptr addrspace(200) [ %e1, %fast ], [ %e, %slow ]
  store ptr addrspace(200) %p, ptr addrspace(200) %ep, align 16, !tbaa !16
  ret void
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w = alloca [48 x i8], align 16, addrspace(200)
  call void @w_init(ptr addrspace(200) %w, i64 8)
  call void @w_push(ptr addrspace(200) %w, i1 true)
  %x = call i32 @w_front(ptr addrspace(200) %w)
  ret void
}
;--- slot.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %c = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %d, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
; the out-of-line slow path: a fresh buffer, then the new end into *slot
define internal void @w_grow(ptr addrspace(200) %clo) {
  %slot = load ptr addrspace(200), ptr addrspace(200) %clo, align 16
  %wp = getelementptr inbounds i8, ptr addrspace(200) %clo, i64 16
  %w = load ptr addrspace(200), ptr addrspace(200) %wp, align 16
  %d = call ptr addrspace(200) @malloc(i64 64)
  %c = getelementptr inbounds i8, ptr addrspace(200) %d, i64 64
  %ne = getelementptr inbounds i8, ptr addrspace(200) %d, i64 4
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %ne, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  store ptr addrspace(200) %ne, ptr addrspace(200) %slot, align 16
  ret void
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w = alloca [48 x i8], align 16, addrspace(200)
  %end = alloca ptr addrspace(200), align 16, addrspace(200)
  %clo = alloca [32 x i8], align 16, addrspace(200)
  call void @w_init(ptr addrspace(200) %w, i64 8)
  store ptr addrspace(200) %end, ptr addrspace(200) %clo, align 16
  %wp = getelementptr inbounds i8, ptr addrspace(200) %clo, i64 16
  store ptr addrspace(200) %w, ptr addrspace(200) %wp, align 16
  call void @w_grow(ptr addrspace(200) %clo)
  %x = load ptr addrspace(200), ptr addrspace(200) %end, align 16
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %x, ptr addrspace(200) %ep, align 16, !tbaa !16
  %y = call i32 @w_front(ptr addrspace(200) %w)
  ret void
}
;--- slotneg.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %c = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %d, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
; the out-of-line slow path: a fresh buffer, then the new end into *slot
define internal void @w_grow(ptr addrspace(200) %clo) {
  %slot = load ptr addrspace(200), ptr addrspace(200) %clo, align 16
  %wp = getelementptr inbounds i8, ptr addrspace(200) %clo, i64 16
  %w = load ptr addrspace(200), ptr addrspace(200) %wp, align 16
  %d = call ptr addrspace(200) @malloc(i64 64)
  %c = getelementptr inbounds i8, ptr addrspace(200) %d, i64 64
  %ne = getelementptr inbounds i8, ptr addrspace(200) %d, i64 4
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %ne, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  %ne2 = getelementptr inbounds i8, ptr addrspace(200) %ne, i64 4
  store ptr addrspace(200) %ne2, ptr addrspace(200) %slot, align 16
  ret void
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w = alloca [48 x i8], align 16, addrspace(200)
  %end = alloca ptr addrspace(200), align 16, addrspace(200)
  %clo = alloca [32 x i8], align 16, addrspace(200)
  call void @w_init(ptr addrspace(200) %w, i64 8)
  store ptr addrspace(200) %end, ptr addrspace(200) %clo, align 16
  %wp = getelementptr inbounds i8, ptr addrspace(200) %clo, i64 16
  store ptr addrspace(200) %w, ptr addrspace(200) %wp, align 16
  call void @w_grow(ptr addrspace(200) %clo)
  %x = load ptr addrspace(200), ptr addrspace(200) %end, align 16
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %x, ptr addrspace(200) %ep, align 16, !tbaa !16
  %y = call i32 @w_front(ptr addrspace(200) %w)
  ret void
}
;--- deadphi.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %c = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %d, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
declare void @llvm.lifetime.end.p200(ptr addrspace(200))
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w1 = alloca [48 x i8], align 16, addrspace(200)
  %w2 = alloca [48 x i8], align 16, addrspace(200)
  call void @w_init(ptr addrspace(200) %w1, i64 8)
  call void @w_init(ptr addrspace(200) %w2, i64 8)
  %x = call i32 @w_front(ptr addrspace(200) %w1)
  %c = icmp eq ptr addrspace(200) %s, null
  %p = select i1 %c, ptr addrspace(200) %w1, ptr addrspace(200) %w2
  %d = call ptr addrspace(200) @malloc(i64 64)
  store ptr addrspace(200) %d, ptr addrspace(200) %p, align 16, !tbaa !15
  ret void
}
;--- deadphineg.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %c = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %d, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %c, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  %c = load ptr addrspace(200), ptr addrspace(200) %cp, align 16, !tbaa !17
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
declare void @llvm.lifetime.end.p200(ptr addrspace(200))
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w1 = alloca [48 x i8], align 16, addrspace(200)
  %w2 = alloca [48 x i8], align 16, addrspace(200)
  call void @w_init(ptr addrspace(200) %w1, i64 8)
  call void @w_init(ptr addrspace(200) %w2, i64 8)
  %x = call i32 @w_front(ptr addrspace(200) %w1)
  %c = icmp eq ptr addrspace(200) %s, null
  %p = select i1 %c, ptr addrspace(200) %w1, ptr addrspace(200) %w2
  %d = call ptr addrspace(200) @malloc(i64 64)
  store ptr addrspace(200) %d, ptr addrspace(200) %p, align 16, !tbaa !15
  call void @llvm.lifetime.end.p200(ptr addrspace(200) %w1)
  %y = call i32 @w_front(ptr addrspace(200) %w2)
  ret void
}
;--- allocpair.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 4
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %t = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %bytes
  %k = ashr exact i64 %bytes, 2
  %neg = sub nsw i64 0, %k
  %b = getelementptr inbounds i32, ptr addrspace(200) %t, i64 %neg
  store ptr addrspace(200) %b, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %t, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %t, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w = alloca [48 x i8], align 16, addrspace(200)
  %n = ptrtoint ptr addrspace(200) %s to i64
  call void @w_init(ptr addrspace(200) %w, i64 %n)
  %x = call i32 @w_front(ptr addrspace(200) %w)
  ret void
}
;--- allocneg.ll
define internal void @w_init(ptr addrspace(200) %w, i64 %n) {
  %bytes = shl nuw i64 %n, 4
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %t = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %bytes
  %k = ashr i64 %bytes, 2
  %neg = sub nsw i64 0, %k
  %b = getelementptr inbounds i32, ptr addrspace(200) %t, i64 %neg
  store ptr addrspace(200) %b, ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  store ptr addrspace(200) %t, ptr addrspace(200) %ep, align 16, !tbaa !16
  %cp = getelementptr inbounds i8, ptr addrspace(200) %w, i64 32
  store ptr addrspace(200) %t, ptr addrspace(200) %cp, align 16, !tbaa !17
  ret void
}
define internal i32 @w_front(ptr addrspace(200) %w) {
  %b = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !15
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !16
  %z = icmp eq ptr addrspace(200) %b, %e
  br i1 %z, label %bad, label %ok
bad:
  ret i32 0
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %w = alloca [48 x i8], align 16, addrspace(200)
  %n = ptrtoint ptr addrspace(200) %s to i64
  call void @w_init(ptr addrspace(200) %w, i64 %n)
  %x = call i32 @w_front(ptr addrspace(200) %w)
  ret void
}
;--- rocall.ll
declare void @ext(ptr addrspace(200) captures(none) readonly)
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %lv = alloca [32 x i8], align 16, addrspace(200)
  call void @v_init(ptr addrspace(200) %lv, i64 4)
  %x = call i32 @v_front(ptr addrspace(200) %lv)
  call void @ext(ptr addrspace(200) %lv)
  ret void
}
;--- nocapw.ll
declare void @ext(ptr addrspace(200) captures(none))
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %lv = alloca [32 x i8], align 16, addrspace(200)
  call void @v_init(ptr addrspace(200) %lv, i64 4)
  %x = call i32 @v_front(ptr addrspace(200) %lv)
  call void @ext(ptr addrspace(200) %lv)
  ret void
}
;--- rocap.ll
declare void @ext(ptr addrspace(200) readonly)
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %lv = alloca [32 x i8], align 16, addrspace(200)
  call void @v_init(ptr addrspace(200) %lv, i64 4)
  %x = call i32 @v_front(ptr addrspace(200) %lv)
  call void @ext(ptr addrspace(200) %lv)
  ret void
}
;--- fspriv.ll
declare void @ext(ptr addrspace(200))
define internal void @touch(ptr addrspace(200) %p) {
  %x = load i8, ptr addrspace(200) %p, align 1
  ret void
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %lv = alloca [32 x i8], align 16, addrspace(200)
  %ov = alloca [32 x i8], align 16, addrspace(200)
  call void @v_init(ptr addrspace(200) %lv, i64 4)
  %x = call i32 @v_front(ptr addrspace(200) %lv)
  call void @touch(ptr addrspace(200) %lv)
  call void @touch(ptr addrspace(200) %ov)
  call void @ext(ptr addrspace(200) %ov)
  ret void
}
;--- fsprivneg.ll
declare void @ext(ptr addrspace(200))
define internal void @touch(ptr addrspace(200) %p) {
  %x = load i8, ptr addrspace(200) %p, align 1
  ret void
}
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  %lv = alloca [32 x i8], align 16, addrspace(200)
  %ov = alloca [32 x i8], align 16, addrspace(200)
  call void @v_init(ptr addrspace(200) %lv, i64 4)
  %x = call i32 @v_front(ptr addrspace(200) %lv)
  call void @touch(ptr addrspace(200) %lv)
  call void @touch(ptr addrspace(200) %ov)
  call void @ext(ptr addrspace(200) %lv)
  ret void
}
;--- mspos.ll
declare void @llvm.memset.p200.i64(ptr addrspace(200), i8, i64, i1)
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v, i64 %n) {
  %cell = alloca [32 x i8], align 16, addrspace(200)
  %c = icmp eq ptr addrspace(200) %s, null
  %p = select i1 %c, ptr addrspace(200) %v, ptr addrspace(200) %cell
  call void @sink_ro(ptr addrspace(200) %p)
  call void @llvm.memset.p200.i64(ptr addrspace(200) %cell, i8 0, i64 %n, i1 false)
  ret void
}
;--- msneg.ll
declare void @llvm.memset.p200.i64(ptr addrspace(200), i8, i64, i1)
define internal void @extra(ptr addrspace(200) %s, ptr addrspace(200) %v, i64 %n) {
  %cell = alloca [32 x i8], align 16, addrspace(200)
  %c = icmp eq ptr addrspace(200) %s, null
  %p = select i1 %c, ptr addrspace(200) %v, ptr addrspace(200) %cell
  call void @sink_ro(ptr addrspace(200) %p)
  call void @llvm.memset.p200.i64(ptr addrspace(200) %p, i8 0, i64 %n, i1 false)
  ret void
}

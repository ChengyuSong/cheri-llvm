; [LLM-generated] RC-66 step 8: assumed !cheri.inv records (clang
; cheri_span_fields, st=assumed,org=src) are hypotheses the prover tries to
; discharge (ABI-OBJINV-DRAFT 2.8 / 4.3). The module is lib.ll of
; infer-bounds-checks-contracts-inv.ll (struct S { int *data; long len; },
; struct V { int *b; int *e; }) plus assumed records for S and V.
; - up: both types are proved for every object, so both assumed records are
;   rewritten st=proved,org=infer (items in the proved form, new TID).
; - upneg (the unsound variant): @extra stores 1000 through a pointer that
;   may be S.len; S is refused, so S's assumed record stays assumed (and
;   checked); V is still upgraded.
; - upguard: an item the prover does not prove (V with esz=8) or an item it
;   does not handle (S with an if= guard) leaves the record assumed.
; - off: without -cheri-contract-inv the records are untouched.
; RUN: rm -rf %t && split-file %S/infer-bounds-checks-contracts-inv.ll %t && split-file %s %t
; RUN: cat %t/lib.ll %t/pos.ll %t/recs.ll | opt -S -passes=cheri-contract-facts -cheri-contract-inv -cheri-infer-bounds-stats 2>%t/up.stats | FileCheck %s --check-prefix=UP
; RUN: FileCheck %s --check-prefix=UPST < %t/up.stats
; RUN: cat %t/lib.ll %t/alias.ll %t/recs.ll | opt -S -passes=cheri-contract-facts -cheri-contract-inv -cheri-infer-bounds-stats 2>%t/neg.stats | FileCheck %s --check-prefix=NEG
; RUN: FileCheck %s --check-prefix=NEGST < %t/neg.stats
; RUN: cat %t/lib.ll %t/pos.ll %t/recsguard.ll | opt -S -passes=cheri-contract-facts -cheri-contract-inv -cheri-infer-bounds-stats 2>%t/guard.stats | FileCheck %s --check-prefix=GUARD
; RUN: FileCheck %s --check-prefix=GUARDST < %t/guard.stats
; RUN: cat %t/lib.ll %t/pos.ll %t/recs.ll | opt -S -passes=cheri-contract-facts -cheri-infer-bounds-stats 2>/dev/null | FileCheck %s --check-prefix=OFF

; UP: !cheri.inv = !{![[U0:[0-9]+]], ![[U1:[0-9]+]], !{{[0-9]+}}, !{{[0-9]+}}}
; UP-DAG: ![[U0]] = !{i64 {{-?[0-9]+}}, !"S", i64 24, !{{[0-9]+}}, !"p=0,n=@16,esz=4,acc=rw,ornull", !"st=proved,org=infer"}
; UP-DAG: ![[U1]] = !{i64 {{-?[0-9]+}}, !"V", i64 32, !{{[0-9]+}}, !"p=0,e=@16,esz=4,acc=rw,ornull", !"st=proved,org=infer"}
; UPST: inv_types=2 inv_items=2 inv_types_refused=0 inv_upgraded=2

; NEG: !cheri.inv = !{![[N0:[0-9]+]], ![[N1:[0-9]+]], !{{[0-9]+}}}
; NEG-DAG: ![[N0]] = !{i64 1, !"S", i64 24, !{{[0-9]+}}, !"p=0,n=@16,esz=4", !"st=assumed,org=src"}
; NEG-DAG: ![[N1]] = !{i64 {{-?[0-9]+}}, !"V", i64 32, !{{[0-9]+}}, !"p=0,e=@16,esz=4,acc=rw,ornull", !"st=proved,org=infer"}
; NEGST: inv_types=1 inv_items=1 inv_types_refused=1 inv_upgraded=1

; GUARD-DAG: !{i64 3, !"S", i64 24, !{{[0-9]+}}, !"p=0,n=@16,esz=4,if=@0:1&1=1", !"st=assumed,org=src"}
; GUARD-DAG: !{i64 4, !"V", i64 32, !{{[0-9]+}}, !"p=0,e=@16,esz=8", !"st=assumed,org=src"}
; GUARDST: inv_upgraded=0

; OFF: !cheri.inv = !{![[O0:[0-9]+]], ![[O1:[0-9]+]]}
; OFF-DAG: ![[O0]] = !{i64 1, !"S", i64 24, !{{[0-9]+}}, !"p=0,n=@16,esz=4", !"st=assumed,org=src"}
; OFF-DAG: ![[O1]] = !{i64 2, !"V", i64 32, !{{[0-9]+}}, !"p=0,e=@16,esz=4", !"st=assumed,org=src"}

;--- recs.ll
!cheri.inv = !{!90, !91}
!90 = !{i64 1, !"S", i64 24, !4, !"p=0,n=@16,esz=4", !"st=assumed,org=src"}
!91 = !{i64 2, !"V", i64 32, !7, !"p=0,e=@16,esz=4", !"st=assumed,org=src"}
;--- recsguard.ll
!cheri.inv = !{!90, !91}
!90 = !{i64 3, !"S", i64 24, !4, !"p=0,n=@16,esz=4,if=@0:1&1=1", !"st=assumed,org=src"}
!91 = !{i64 4, !"V", i64 32, !7, !"p=0,e=@16,esz=8", !"st=assumed,org=src"}

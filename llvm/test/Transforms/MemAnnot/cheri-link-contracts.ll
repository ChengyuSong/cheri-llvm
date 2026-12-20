; [LLM-generated] RC-84: cheri-link-contracts checks this module's imported
; declarations and call sites against other modules' contract records and
; imports confirmed definition facts as org=sum, keeping the exporter's
; status (assumed stays assumed).
; RUN: opt -S -passes=cheri-emit-contracts -cheri-contracts-out=%t.lib < %S/Inputs/cheri-contracts-lib.ll
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%t.lib -cheri-link-contracts-stats < %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=REP < %t.err
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%t.lib -cheri-abi-mismatch=error < %s 2>%t.errmode >/dev/null; FileCheck %s --check-prefix=ERRMODE < %t.errmode
; RUN: not opt -disable-output -passes=cheri-link-contracts -cheri-contract-records=%t.lib -cheri-abi-mismatch=error < %s

declare i64 @lib_read(ptr)
declare void @lib_fill(ptr)
declare void @lib_consume(ptr)
declare ptr @lib_new()
declare void @lib_assumed(ptr)
declare void @lib_init(ptr)
declare void @lib_esz(ptr)
declare void @lib_missing()
declare void @nowhere()
declare i64 @lib_init_prefix(ptr)

; clean: read-only argument, compatible borrow
define i64 @use_read(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=all,st=proved,org=type" %p) {
  %v = call i64 @lib_read(ptr %p)
  ret i64 %v
}

; mismatch: read-only argument, callee writes
define void @use_fill_shared(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=all,st=proved,org=type" %p) {
  call void @lib_fill(ptr %p)
  ret void
}

; clean: writable argument, callee writes
define void @use_fill_mut(ptr "mem.span"="n=c1,esz=16,acc=rw,nn,init=all,st=proved,org=type" %p) {
  call void @lib_fill(ptr %p)
  ret void
}

; mismatch: borrowed argument, callee consumes
define void @use_consume(ptr "mem.own"="k=borrow,st=proved,org=type" %p) {
  call void @lib_consume(ptr %p)
  ret void
}

; mismatch: element size
define void @use_esz(ptr "mem.span"="n=c4,esz=8,acc=rw,st=proved,org=type" %p) {
  call void @lib_esz(ptr %p)
  ret void
}

; mismatch: uninitialized stack object passed to an init= requirement
define void @use_uninit() {
  %m = alloca [16 x i8]
  call void @lib_init(ptr %m)
  ret void
}

; clean: initialized argument passed to an init= requirement
define void @use_init(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=all,st=proved,org=type" %p) {
  call void @lib_init(ptr %p)
  ret void
}

define ptr @use_new() {
  %p = call ptr @lib_new()
  ret ptr %p
}

define void @use_assumed(ptr %p) {
  call void @lib_assumed(ptr %p)
  ret void
}

define void @use_missing() {
  call void @lib_missing()
  ret void
}

; clean: larger single-object span with init=0:12 subsumes esz=8,init=all
define i64 @use_prefix_ok(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=0:12,st=proved,org=type" %p) {
  %v = call i64 @lib_init_prefix(ptr %p)
  ret i64 %v
}

; mismatch: narrower single-object span (esz=4 < esz=8)
define i64 @use_prefix_narrow(ptr "mem.span"="n=c1,esz=4,acc=r,nn,init=all,st=proved,org=type" %p) {
  %v = call i64 @lib_init_prefix(ptr %p)
  ret i64 %v
}

; mismatch: partial init=0:4 does not cover esz=8,init=all
define i64 @use_prefix_part_init(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=0:4,st=proved,org=type" %p) {
  %v = call i64 @lib_init_prefix(ptr %p)
  ret i64 %v
}

define void @use_nowhere() {
  call void @nowhere()
  ret void
}

; CHECK-DAG: declare i64 @lib_read(ptr "mem.own"="k=borrow,st=proved,org=sum" "mem.span"="n=c1,esz=16,acc=r,nn,init=0:12,st=proved,org=sum")
; CHECK-DAG: declare "mem.own"="k=own,fam=malloc,uniq,st=proved,org=sum" ptr @lib_new()
; CHECK-DAG: declare void @lib_assumed(ptr "mem.own"="k=borrow,st=assumed,org=sum")
; CHECK-DAG: declare void @lib_consume(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=sum")

; REP-DAG: remark: cheri-link-contracts: ok: [call in @use_read (forwarded parameter)] @lib_read arg0: mem.span compatible
; REP-DAG: warning: cheri-link-contracts: mismatch: [call in @use_fill_shared (forwarded parameter)] @lib_fill arg0: definition writes through an object the caller passes read-only
; REP-DAG: remark: cheri-link-contracts: ok: [call in @use_fill_mut (forwarded parameter)] @lib_fill arg0: write access compatible
; REP-DAG: warning: cheri-link-contracts: mismatch: [call in @use_consume (forwarded parameter)] @lib_consume arg0: caller passes a borrowed pointer, the definition consumes
; REP-DAG: warning: cheri-link-contracts: mismatch: [call in @use_esz (forwarded parameter)] @lib_esz arg0: element size esz=8 differs from esz=4
; REP-DAG: warning: cheri-link-contracts: mismatch: [call in @use_uninit] @lib_init arg0: caller passes an uninitialized stack object
; REP-DAG: remark: cheri-link-contracts: ok: [call in @use_init (forwarded parameter)] @lib_init arg0: mem.span compatible
; REP-DAG: remark: cheri-link-contracts: ok: [call in @use_prefix_ok (forwarded parameter)] @lib_init_prefix arg0: mem.span compatible
; REP-DAG: warning: cheri-link-contracts: mismatch: [call in @use_prefix_narrow (forwarded parameter)] @lib_init_prefix arg0: caller passes a narrower span (esz=4) than the definition requires (esz=8)
; REP-DAG: warning: cheri-link-contracts: mismatch: [call in @use_prefix_part_init (forwarded parameter)] @lib_init_prefix arg0: importer's initialized bytes do not cover the definition's init= requirement
; REP-DAG: remark: cheri-link-contracts: no-record: @nowhere is imported but no contract record defines it
; REP-DAG: cheri-link-contracts: imported-symbols=
; ERRMODE: error: cheri-link-contracts: mismatch:

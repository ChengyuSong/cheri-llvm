; [LLM-generated] ABI v0.3 2.14: a module that uses only the new spellings
; writes no cheri-memsafety-legacy stats line. RC-63: a moved-into Box
; parameter is "mem.own" k=consume (was a parameter "alloc-family"); the
; "mem.free" bundle carries its info word (16781312 = proved, origin type).
;
; RUN: rm -f %t.stats && opt -disable-output -passes=cheri-bounds-lowering -cheri-invalidate=loan+free -cheri-invalidate-stats-out=%t.stats < %s && FileCheck %s < %t.stats
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @use(ptr addrspace(200))
declare void @eat(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type")
declare void @dealloc(ptr addrspace(200) allocptr, i64, i64) allockind("free") "alloc-family"="__rust_alloc"

define void @f(ptr addrspace(200) %b, ptr addrspace(200) %p) {
  call void @eat(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type" %b)
  call void @dealloc(ptr addrspace(200) %p, i64 16, i64 16) [ "mem.free"(ptr addrspace(200) %p, i64 16781312) ]
  call void @use(ptr addrspace(200) null)
  ret void
}

; CHECK: cheri-invalidate:
; CHECK-NOT: cheri-memsafety-legacy

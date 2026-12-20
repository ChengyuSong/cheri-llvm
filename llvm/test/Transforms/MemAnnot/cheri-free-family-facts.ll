; [LLM-generated] ABI u0.2 5.1-5.7 (C/C++ free and allocator-family facts):
; - -cheri-free-facts: every deallocation call without a "mem.free" bundle gets
;   one on its freed pointer, info = assumed, origin spec (3072); realloc
;   gets none (on failure the old block stays live); a call that already has
;   one is left alone. Off: no bundle.
; - spec entries for operator new / delete name their family; the aligned and
;   array forms are their own families (as in LLVM's MemoryBuiltins).
; - -cheri-alloc-family-check: a pointer of one family reaching a free or a
;   consume,fam= parameter of another is reported (=1), and with =2 an
;   llvm.trap is planted just before that call. The Rust into_raw entry
;   (k=retain,fam=__rust_alloc) reaching a C function that frees with free()
;   is the case from the RC-70 interop IR.
; - own: the malloc-then-null-test shape (icmp p, null captures the address
;   only) is now own,uniq.
; RUN: opt -S -passes=cheri-temporal-own -cheri-temporal-own -cheri-free-facts -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-temporal-own -cheri-temporal-own < %s | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-temporal-own -cheri-temporal-own -cheri-alloc-family-check=2 < %s 2>%t.warn | FileCheck %s --check-prefix=TRAP
; RUN: FileCheck %s --check-prefix=WARN < %t.warn

target triple = "riscv64-unknown-freebsd16"

declare noalias ptr @malloc(i64) allockind("alloc,uninitialized") allocsize(0) "alloc-family"="malloc"
declare void @free(ptr allocptr noundef)
declare ptr @realloc(ptr, i64)
declare noalias nonnull ptr @_Znwm(i64)
declare noalias nonnull ptr @_Znam(i64)
declare noalias nonnull ptr @_ZnwmSt11align_val_t(i64, i64)
declare void @_ZdlPv(ptr)
declare void @_ZdaPvm(ptr, i64)
declare void @_ZdlPvSt11align_val_t(ptr, i64)
declare void @rs_dealloc(ptr allocptr) allockind("free") "alloc-family"="__rust_alloc"
declare void @abort() noreturn

; CHECK-DAG: declare noalias nonnull "mem.own"="k=own,fam=_Znwm,st=assumed,org=spec" ptr @_Znwm(i64)
; CHECK-DAG: declare noalias nonnull "mem.own"="k=own,fam=_Znam,st=assumed,org=spec" ptr @_Znam(i64)
; CHECK-DAG: declare noalias nonnull "mem.own"="k=own,fam=_ZnwmSt11align_val_t,st=assumed,org=spec" ptr @_ZnwmSt11align_val_t(i64, i64)
; CHECK-DAG: declare void @_ZdlPv(ptr "mem.own"="k=consume,fam=_Znwm,st=assumed,org=spec")
; CHECK-DAG: declare void @_ZdaPvm(ptr "mem.own"="k=consume,fam=_Znam,st=assumed,org=spec", i64)
; CHECK-DAG: declare void @_ZdlPvSt11align_val_t(ptr "mem.own"="k=consume,fam=_ZnwmSt11align_val_t,st=assumed,org=spec", i64)
; CHECK-DAG: declare "mem.own"="k=own,fam=malloc,st=assumed,org=spec" ptr @realloc(ptr "mem.own"="k=consume,fam=malloc,st=assumed,org=spec", i64)

; CHECK-LABEL: define void @frees(
; CHECK: call void @free(ptr %a) [ "mem.free"(ptr %a, i64 3072) ]
; CHECK: call void @_ZdlPv(ptr %b) [ "mem.free"(ptr %b, i64 3072) ]
; CHECK: call void @_ZdaPvm(ptr %c, i64 8) [ "mem.free"(ptr %c, i64 3072) ]
; CHECK: call void @_ZdlPvSt11align_val_t(ptr %d, i64 64) [ "mem.free"(ptr %d, i64 3072) ]
; CHECK: call ptr @realloc(ptr %e, i64 32){{$}}
; CHECK: call void @rs_dealloc(ptr %f) [ "mem.free"(ptr %f, i64 16778240) ]
; OFF-LABEL: define void @frees(
; OFF-NOT: mem.free"(ptr %a
; OFF: ret void
define void @frees(ptr %a, ptr %b, ptr %c, ptr %d, ptr %e, ptr %f) {
  call void @free(ptr %a)
  call void @_ZdlPv(ptr %b)
  call void @_ZdaPvm(ptr %c, i64 8)
  call void @_ZdlPvSt11align_val_t(ptr %d, i64 64)
  %r = call ptr @realloc(ptr %e, i64 32)
  call void @rs_dealloc(ptr %f) [ "mem.free"(ptr %f, i64 16778240) ]
  ret void
}

; C side of the Rust interop case: frees what it is given (consume,fam=malloc).
; CHECK: define void @c_take(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define void @c_take(ptr %p) {
  call void @free(ptr %p)
  ret void
}

; Rust side: Box::into_raw passed to c_take (rustc: k=retain,fam=__rust_alloc).
; TRAP-LABEL: define void @rs_give(
; TRAP-NEXT: call void @llvm.trap()
; TRAP-NEXT: call void @c_take(
; WARN: warning: allocator family mismatch in rs_give: argument 0 of c_take is fam=__rust_alloc, released as fam=malloc (trap planted)
define void @rs_give(ptr %b) {
  call void @c_take(ptr "mem.own"="k=retain,fam=__rust_alloc,st=proved,org=type" %b)
  ret void
}

; new / free in C++: _Znwm released by free.
; TRAP-LABEL: define void @new_free(
; TRAP: call void @llvm.trap()
; TRAP-NEXT: call void @free(
; WARN: warning: allocator family mismatch in new_free: argument 0 of free is fam=_Znwm, released as fam=malloc (trap planted)
define void @new_free() {
  %p = call ptr @_Znwm(i64 8)
  call void @free(ptr %p)
  ret void
}

; array new / scalar delete: distinct families.
; WARN: warning: allocator family mismatch in newa_del: argument 0 of _ZdlPv is fam=_Znam, released as fam=_Znwm (trap planted)
define void @newa_del() {
  %p = call ptr @_Znam(i64 8)
  call void @_ZdlPv(ptr %p)
  ret void
}

; matching families: no trap.
; TRAP-LABEL: define void @new_del(
; TRAP-NOT: llvm.trap
; TRAP: ret void
define void @new_del() {
  %p = call ptr @_Znwm(i64 8)
  call void @_ZdlPv(ptr %p)
  ret void
}

; malloc, null test, store, return: own,uniq (the null test is no capture).
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @t_new(i64 %x)
define ptr @t_new(i64 %x) {
  %p = call ptr @malloc(i64 8)
  %z = icmp eq ptr %p, null
  br i1 %z, label %bad, label %ok
bad:
  call void @abort()
  unreachable
ok:
  store i64 %x, ptr %p
  ret ptr %p
}

; STATS: own_free_facts=8 own_fam_checked=6 own_fam_mismatch=3

; [LLM-generated] RC-67: -cheri-temporal-own infers "mem.own" ownership facts
; (temporal ABI t0.2 3.1, 5.1) from bodies and writes them on signatures with
; st=proved,org=infer: k=consume on a parameter freed on every path (directly,
; through a callee's proved consume parameter, or vacuously on a null edge),
; k=own,uniq on a return that is always a fresh, uncaptured allocation (or a
; callee's proved own return) or null. Each rule has a refused variant. An
; assumed fact of the same kind is upgraded; another kind refuses.
; RC-67 t0.3 (Rust semantics): consume is ownership transfer (also a move
; into an owned object or out as the own return); shared borrow (read only,
; not freed, not kept), exclusive borrow,mut (writes; every caller passes an
; identified, uncaptured object no other argument is based on), and
; borrowed,from=aN (return derived only from argument N by address
; arithmetic). Section "RC-67 t0.3" below.
; REQUIRES: riscv-registered-target
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks < %s | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks < %s > %t.off.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own=false < %s > %t.off2.ll
; RUN: cmp %t.off.ll %t.off2.ll
; The pipeline run (RISC-V target callback) at the start of full LTO, before
; the LTO inliner; without the option no pass is added.
; RUN: opt -S -mtriple=riscv64 -passes='lto<O2>' -cheri-temporal-own < %s | FileCheck %s --check-prefix=LTO
; RUN: opt -S -mtriple=riscv64 -passes='lto<O2>' < %s | FileCheck %s --check-prefix=OFF
; LTO: define void @c_chain(ptr {{.*}}"mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
; LTO: define void @n_chain(ptr captures(none) %p)
; LTO: define noalias "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @o_chain(i1 %c)

; OFF-NOT: org=infer

@g = global ptr null

declare noalias ptr @malloc(i64) #0
declare void @free(ptr allocptr captures(none) noundef) #1
declare void @ext()

; consume: freed on the only path
; CHECK: define void @c_free(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define void @c_free(ptr %p) {
  call void @free(ptr %p)
  ret void
}

; consume: the null edge needs no free
; CHECK: define void @c_ifnull(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define void @c_ifnull(ptr %p) {
  %z = icmp eq ptr %p, null
  br i1 %z, label %out, label %f
f:
  call void @free(ptr %p)
  br label %out
out:
  ret void
}

; consume across a call boundary: the callee's proved consume parameter
; CHECK: define void @c_chain(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define void @c_chain(ptr %p) {
  call void @c_free(ptr %p)
  ret void
}

; refused: one path returns with the block alive
; CHECK: define void @n_path(ptr %p, i1 %c)
define void @n_path(ptr %p, i1 %c) {
  br i1 %c, label %f, label %out
f:
  call void @free(ptr %p)
  br label %out
out:
  ret void
}

; refused: the null test is on another pointer
; CHECK: define void @n_othernull(ptr %p, ptr "mem.own"="k=borrow,st=proved,org=infer" %q)
define void @n_othernull(ptr %p, ptr %q) {
  %z = icmp eq ptr %q, null
  br i1 %z, label %out, label %f
f:
  call void @free(ptr %p)
  br label %out
out:
  ret void
}

; refused: @ext may unwind before the free
; CHECK: define void @n_unwind(ptr %p)
define void @n_unwind(ptr %p) {
  call void @ext()
  call void @free(ptr %p)
  ret void
}

; refused across a call boundary: the callee does not always free
; CHECK: define void @n_chain(ptr %p)
define void @n_chain(ptr %p) {
  call void @n_path(ptr %p, i1 true)
  ret void
}

; refused: an interposable (weak) definition
; CHECK: define weak void @n_weak(ptr %p)
define weak void @n_weak(ptr %p) {
  call void @free(ptr %p)
  ret void
}

; own,uniq: a fresh allocation, written through but never captured
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @o_new(i64 %n)
define ptr @o_new(i64 %n) {
  %p = call ptr @malloc(i64 %n)
  store i8 0, ptr %p
  ret ptr %p
}

; own across a call boundary, and null on another path
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @o_chain(i1 %c)
define ptr @o_chain(i1 %c) {
  %q = call ptr @o_new(i64 8)
  %r = select i1 %c, ptr %q, ptr null
  ret ptr %r
}

; refused: a copy is stored into a global before return
; CHECK: define ptr @no_cap(i64 %n)
define ptr @no_cap(i64 %n) {
  %p = call ptr @malloc(i64 %n)
  store ptr %p, ptr @g
  ret ptr %p
}

; refused: freed before it is returned
; CHECK: define ptr @no_freed(i64 %n)
define ptr @no_freed(i64 %n) {
  %p = call ptr @malloc(i64 %n)
  call void @free(ptr %p)
  ret ptr %p
}

; refused: one path returns a parameter (not an allocation)
; RC-78: own is still refused, but %a is a borrow (returned on one path,
; not a capture)
; CHECK: define ptr @no_mixed(ptr "mem.own"="k=borrow,st=proved,org=infer" %a, i1 %c)
define ptr @no_mixed(ptr %a, i1 %c) {
  %p = call ptr @malloc(i64 8)
  %r = select i1 %c, ptr %p, ptr %a
  ret ptr %r
}

; upgrade: an assumed consume that the body proves
; CHECK: define void @u_free(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define void @u_free(ptr "mem.own"="k=consume,fam=malloc,st=assumed,org=src" %p) {
  call void @free(ptr %p)
  ret void
}

; no upgrade: the body does not free it (the fact stays assumed, a hint)
; CHECK: define void @u_keep(ptr "mem.own"="k=consume,st=assumed,org=src" %p)
define void @u_keep(ptr "mem.own"="k=consume,st=assumed,org=src" %p) {
  store ptr %p, ptr @g
  ret void
}

; refused: an existing fact of another kind
; CHECK: define void @u_conf(ptr "mem.own"="k=borrow,st=assumed,org=src" %p)
define void @u_conf(ptr "mem.own"="k=borrow,st=assumed,org=src" %p) {
  call void @free(ptr %p)
  ret void
}


; ---- RC-67 t0.3 (Rust semantics) ----
declare void @extp(ptr)

; consume by a move into an object the function owns (a consume parameter)
; CHECK: define void @c_store(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %box, ptr "mem.own"="k=consume,st=proved,org=infer" %item)
define void @c_store(ptr %box, ptr %item) {
  store ptr %item, ptr %box
  call void @free(ptr %box)
  ret void
}

; consume by a move into a fresh allocation returned as own
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @c_into_new(ptr "mem.own"="k=consume,st=proved,org=infer" %item)
define ptr @c_into_new(ptr %item) {
  %n = call ptr @malloc(i64 16)
  store ptr %item, ptr %n
  ret ptr %n
}

; a returned parameter: RC-78 gives a borrow of the argument returned to
; the caller (borrowed,from=a0), not consume and own
; CHECK: define "mem.own"="k=borrowed,from=a0,st=proved,org=infer" ptr @c_ret(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define ptr @c_ret(ptr %p) {
  ret ptr %p
}

; refused: stored into a global (not owned), and into a parameter the
; function does not own
; CHECK: define void @n_store_global(ptr %item)
define void @n_store_global(ptr %item) {
  store ptr %item, ptr @g
  ret void
}
; RC-67 t0.4 (3.4): the slot behind %dst holds %item when the call returns:
; an output entry borrowed from argument 1
; CHECK: define internal void @n_store_param(ptr "mem.own"="k=borrow,mut,st=proved,org=infer;k=borrowed,from=a1,at=out@0,st=proved,org=infer" %dst, ptr %item)
define internal void @n_store_param(ptr %dst, ptr %item) {
  store ptr %item, ptr %dst
  ret void
}
define void @n_store_param_caller(ptr %it) {
  %d = alloca ptr
  call void @n_store_param(ptr %d, ptr %it)
  ret void
}

; refused own: a moved-in parameter freed before it is returned (consume
; still holds: it is freed on every path)
; CHECK: define ptr @n_freed_ret(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define ptr @n_freed_ret(ptr %p) {
  call void @free(ptr %p)
  ret ptr %p
}

; shared borrow: only read, directly and through a callee's proved borrow
; CHECK: define i32 @b_read(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define i32 @b_read(ptr %p) {
  %v = load i32, ptr %p
  ret i32 %v
}
; CHECK: define i32 @b_readcall(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define i32 @b_readcall(ptr %p) {
  %v = call i32 @b_read(ptr %p)
  ret i32 %v
}
; refused: passed to an unknown callee (may free or keep it)
; CHECK: define void @nb_ext(ptr %p)
define void @nb_ext(ptr %p) {
  call void @extp(ptr %p)
  ret void
}
; written by an exported function (exclusivity not provable): RC-78 gives
; the shared borrow
; CHECK: define void @nb_write(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define void @nb_write(ptr %p) {
  store i32 0, ptr %p
  ret void
}

; exclusive borrow: written; the only caller passes a fresh local that no
; other argument is based on and that is not captured before the call
; CHECK: define internal void @bm_set(ptr "mem.own"="k=borrow,mut,st=proved,org=infer" %p, ptr "mem.own"="k=borrow,st=proved,org=infer" %q)
define internal void @bm_set(ptr %p, ptr %q) {
  %v = load i32, ptr %q
  store i32 %v, ptr %p
  ret void
}
define i32 @bm_caller(ptr %src) {
  %a = alloca i32
  call void @bm_set(ptr %a, ptr %src)
  %v = load i32, ptr %a
  ret i32 %v
}
; refused: the same local is also passed as the other argument
; RC-78: no exclusivity, so the shared borrow
; CHECK: define internal void @nbm_alias(ptr "mem.own"="k=borrow,st=proved,org=infer" %p, ptr "mem.own"="k=borrow,st=proved,org=infer" %q)
define internal void @nbm_alias(ptr %p, ptr %q) {
  %v = load i32, ptr %q
  store i32 %v, ptr %p
  ret void
}
define void @nbm_alias_caller() {
  %a = alloca i32
  call void @nbm_alias(ptr %a, ptr %a)
  ret void
}
; refused: the local's address was stored into a global before the call
; RC-78: no exclusivity, so the shared borrow
; CHECK: define internal void @nbm_cap(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define internal void @nbm_cap(ptr %p) {
  store i32 1, ptr %p
  ret void
}
define void @nbm_cap_caller() {
  %a = alloca i32
  store ptr %a, ptr @g
  call void @nbm_cap(ptr %a)
  ret void
}

; return borrows from argument 0 (address arithmetic only)
; RC-78: %s is returned, which is not a capture: shared borrow
; CHECK: define "mem.own"="k=borrowed,from=a0,st=proved,org=infer" ptr @f_gep(ptr "mem.own"="k=borrow,st=proved,org=infer" %s, i1 %c)
define ptr @f_gep(ptr %s, i1 %c) {
  %f = getelementptr i8, ptr %s, i64 16
  %r = select i1 %c, ptr %f, ptr null
  ret ptr %r
}
; refused: a pointer loaded from the argument's object (reachable, not
; derived), and a return from either of two arguments
; CHECK: define ptr @nf_load(ptr "mem.own"="k=borrow,st=proved,org=infer" %s)
define ptr @nf_load(ptr %s) {
  %p = load ptr, ptr %s
  ret ptr %p
}
; RC-78: returned parameters are borrows
; CHECK: define ptr @nf_two(ptr "mem.own"="k=borrow,st=proved,org=infer" %a, ptr "mem.own"="k=borrow,st=proved,org=infer" %b, i1 %c)
define ptr @nf_two(ptr %a, ptr %b, i1 %c) {
  %r = select i1 %c, ptr %a, ptr %b
  ret ptr %r
}

; STATS: cheri-temporal-own: <stdin> own_consume=8 own_ret=3 own_borrow=15 own_borrow_mut=2 own_borrowed_from=2 own_libc_spec_facts=2 own_libc_spec_would_clear=0 own_last_use=1 own_upgraded=1 own_proved_all=31 own_assumed_all=4 frees=11 own_consume_sites=1 own_ret_sites=1 own_out_slot=1 own_out_when=0 own_out_inout=0 own_ret_field=0 own_ret_field_when=0 own_out_spec=0 own_caller_field=0 own_caller_slot=0
; STATS-SAME: own_refused_borrow__captured=3
; STATS-SAME: own_refused_borrow__passed_to_a_call_that_may_free_or_keep_it=3
; STATS-SAME: own_refused_borrowed__argument_freed_or_moved=1
; STATS-SAME: own_refused_borrowed__return_not_derived_only_from_one_argument=2
; STATS-SAME: own_refused_conflicts_with_an_existing_mem_own=1
; STATS-SAME: own_refused_consume__interposable_definition=1
; STATS-SAME: own_refused_consume__may_unwind_before_the_free=1
; STATS-SAME: own_refused_consume__not_freed_on_every_path=2
; STATS-SAME: own_refused_own__allocation_captured_before_return=1
; STATS-SAME: own_refused_own__freed_before_return=1
; STATS-SAME: own_refused_own__not_every_return_is_a_fresh_allocation=1

attributes #0 = { allockind("alloc,uninitialized") allocsize(0) "alloc-family"="malloc" nounwind }
attributes #1 = { allockind("free") "alloc-family"="malloc" nounwind }

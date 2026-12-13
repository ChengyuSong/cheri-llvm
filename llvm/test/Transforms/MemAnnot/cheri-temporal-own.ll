; [LLM-generated] RC-67: -cheri-temporal-own infers "mem.own" ownership facts
; (temporal ABI t0.2 3.1, 5.1) from bodies and writes them on signatures with
; st=proved,org=infer: k=consume on a parameter freed on every path (directly,
; through a callee's proved consume parameter, or vacuously on a null edge),
; k=own,uniq on a return that is always a fresh, uncaptured allocation (or a
; callee's proved own return) or null. Each rule has a refused variant. An
; assumed fact of the same kind is upgraded; another kind refuses.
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
; CHECK: define void @n_othernull(ptr %p, ptr %q)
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
; CHECK: define ptr @no_mixed(ptr %a, i1 %c)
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

; STATS: cheri-temporal-own: <stdin> own_consume=4 own_ret=2 own_upgraded=1 own_proved_all=6 own_assumed_all=2 frees=9 own_consume_sites=1 own_ret_sites=1
; STATS-SAME: own_refused_conflicts_with_an_existing_mem_own=1
; STATS-SAME: own_refused_consume__interposable_definition=1
; STATS-SAME: own_refused_consume__may_unwind_before_the_free=1
; STATS-SAME: own_refused_consume__not_freed_on_every_path=2
; STATS-SAME: own_refused_own__allocation_captured_before_return=1
; STATS-SAME: own_refused_own__freed_before_return=1
; STATS-SAME: own_refused_own__not_every_return_is_a_fresh_allocation=1

attributes #0 = { allockind("alloc,uninitialized") allocsize(0) "alloc-family"="malloc" nounwind }
attributes #1 = { allockind("free") "alloc-family"="malloc" nounwind }

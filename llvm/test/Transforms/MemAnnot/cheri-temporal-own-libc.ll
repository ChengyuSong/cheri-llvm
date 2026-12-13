; [LLM-generated] RC-67 step 3 (-cheri-temporal-own, temporal ABI t0.3):
; - libc spec: assumed "mem.own" facts (org=spec) on libc declarations only;
;   they never make a proved fact (sb_len stays refused; the counterfactual
;   "would clear" is only counted), are not written on a definition of the
;   same name or on call sites, and a call to a spec'd consume parameter
;   gets no last-use fact.
; - linkonce_odr / weak_odr definitions (C++ inline, decision c) prove
;   ownership facts per file; linkonce (not ODR) and weak stay refused.
; - last use: at a call to a proved consume parameter, "mem.dead"(ptr R) on
;   llvm.mem.fact after the call when no use of R (or of a value derived from
;   it) is reachable after the call; refused when one is (later use, loop).
; RUN: opt -S -passes=cheri-temporal-own -cheri-temporal-own -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks < %s > %t.off.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own=false < %s > %t.off2.ll
; RUN: cmp %t.off.ll %t.off2.ll

declare noalias ptr @malloc(i64) #0
declare void @free(ptr allocptr noundef) #1
declare i64 @strlen(ptr)
declare i32 @fclose(ptr)
declare ptr @strchr(ptr, i32)
declare ptr @strdup(ptr)
declare void @use(ptr)

; CHECK: declare noalias "mem.own"="k=own,fam=malloc,st=assumed,org=spec" ptr @malloc(i64)
; CHECK: declare void @free(ptr allocptr noundef "mem.own"="k=consume,fam=malloc,st=assumed,org=spec")
; CHECK: declare i64 @strlen(ptr "mem.own"="k=borrow,st=assumed,org=spec")
; CHECK: declare i32 @fclose(ptr "mem.own"="k=consume,st=assumed,org=spec")
; CHECK: declare "mem.own"="k=borrowed,from=a0,st=assumed,org=spec" ptr @strchr(ptr "mem.own"="k=borrow,st=assumed,org=spec", i32)
; CHECK: declare "mem.own"="k=own,fam=malloc,st=assumed,org=spec" ptr @strdup(ptr "mem.own"="k=borrow,st=assumed,org=spec")

; refused: the only blocker is an assumed libc-spec borrow (counted as
; would-clear, not proved)
; CHECK: define i64 @sb_len(ptr %s)
define i64 @sb_len(ptr %s) {
  %n = call i64 @strlen(ptr %s)
  ret i64 %n
}
; a definition named like a libc function gets no spec fact (only its own
; inferred ones)
; CHECK: define i64 @strnlen(ptr "mem.own"="k=borrow,st=proved,org=infer" %s, i64 %n)
define i64 @strnlen(ptr %s, i64 %n) {
  %c = load i8, ptr %s
  ret i64 %n
}

; ODR definitions prove per file; linkonce (not ODR) is refused
; CHECK: define linkonce_odr void @lo_free(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define linkonce_odr void @lo_free(ptr %p) {
  call void @free(ptr %p)
  ret void
}
; CHECK: define weak_odr i32 @wo_read(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define weak_odr i32 @wo_read(ptr %p) {
  %v = load i32, ptr %p
  ret i32 %v
}
; CHECK: define linkonce void @ln_free(ptr %p)
define linkonce void @ln_free(ptr %p) {
  call void @free(ptr %p)
  ret void
}

; last use: the consume call is the last use of %p
; CHECK-LABEL: define void @lu_ok(
; CHECK: call void @lo_free(ptr %p)
; CHECK-NEXT: call void @llvm.mem.fact() [ "mem.dead"(ptr %p, i64 16778240) ]
define void @lu_ok(i64 %n) {
  %p = call ptr @malloc(i64 %n)
  call void @lo_free(ptr %p)
  ret void
}
; refused: %q (derived from %p) is used after the call
; CHECK-LABEL: define void @lu_later(
; CHECK: call void @lo_free(ptr %p)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @lu_later(ptr %x, i64 %n) {
  %p = call ptr @malloc(i64 %n)
  %q = getelementptr i8, ptr %p, i64 8
  call void @lo_free(ptr %p)
  call void @use(ptr %q)
  ret void
}
; refused: in a loop, the earlier use is reachable again
; CHECK-LABEL: define void @lu_loop(
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @lu_loop(ptr %p, i1 %c) {
entry:
  br label %l
l:
  call void @use(ptr %p)
  call void @lo_free(ptr %p)
  br i1 %c, label %l, label %out
out:
  ret void
}
; proved: a list walk; each iteration's %cur is a new instance (the loop
; re-enters its defining block), %cur->next is read before the call
; CHECK-LABEL: define void @lu_list(
; CHECK: call void @lo_free(ptr %cur)
; CHECK-NEXT: call void @llvm.mem.fact() [ "mem.dead"(ptr %cur, i64 16778240) ]
define void @lu_list(ptr %head) {
entry:
  %e = icmp eq ptr %head, null
  br i1 %e, label %out, label %l
l:
  %cur = phi ptr [ %head, %entry ], [ %nx, %l ]
  %nx = load ptr, ptr %cur
  call void @lo_free(ptr %cur)
  %d = icmp eq ptr %nx, null
  br i1 %d, label %out, label %l
out:
  ret void
}
; refused: %prev carries the freed %cur into the next iteration
; CHECK-LABEL: define void @lu_prev(
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @lu_prev(ptr %head) {
entry:
  br label %l
l:
  %cur = phi ptr [ %head, %entry ], [ %nx, %l ]
  %prev = phi ptr [ null, %entry ], [ %cur, %l ]
  call void @use(ptr %prev)
  %nx = load ptr, ptr %cur
  call void @lo_free(ptr %cur)
  %d = icmp eq ptr %nx, null
  br i1 %d, label %out, label %l
out:
  ret void
}
; refused: an assumed (spec) consume parameter gives no last use
; CHECK-LABEL: define void @lu_spec(
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @lu_spec(ptr %f) {
  %r = call i32 @fclose(ptr %f)
  ret void
}

; STATS: cheri-temporal-own: <stdin> {{.*}}own_libc_spec_facts=8 own_libc_spec_would_clear=1 own_last_use=2
; STATS-SAME: own_refused_borrow__passed_to_a_libc_spec_borrow__assumed_=1
; STATS-SAME: own_refused_consume__interposable_definition=1 own_refused_consume__may_unwind_before_the_free=1
; STATS-SAME: own_refused_last_use__the_caller_uses_the_pointer_after_the_call=3

attributes #0 = { allockind("alloc,uninitialized") allocsize(0) "alloc-family"="malloc" nounwind }
attributes #1 = { allockind("free") "alloc-family"="malloc" nounwind }

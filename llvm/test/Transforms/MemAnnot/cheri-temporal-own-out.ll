; [LLM-generated] RC-67 step 4 (-cheri-temporal-own, temporal ABI t0.4 3.4,
; 3.5): output entries. Shapes taken from rc67/ir-check (clang and rustc IR
; of this tree): sret slots (make_p2, f_res_u32), C out-parameters
; (my_asprintf, my_getline), direct aggregate returns (f_pair, f_res_box /
; f_res_ref, make_p1), and their callers. Each rule has a refused variant.
; The library out-parameter specs are assumed (org=spec) on declarations.
; RUN: opt -S -passes=cheri-temporal-own -cheri-temporal-own -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks < %s > %t.off.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own=false < %s > %t.off2.ll
; RUN: cmp %t.off.ll %t.off2.ll

; plain ptr stands for ptr addrspace(200): a 16-byte capability, so DataLayout
; offsets are those of the checked IR ({ ptr, ptr }: 0 and 16)
target datalayout = "e-m:e-p:128:128:128:64-i64:64-i128:128-n32:64-S128"

declare noalias ptr @malloc(i64) #0
declare void @free(ptr allocptr noundef) #1
declare ptr @realloc(ptr allocptr, i64) #2
declare void @keep(ptr)
@g = global ptr null
@S = internal constant i32 7

; ---- sret / noalias slots (t0.4 3.4) ----
; two fresh blocks stored into an sret slot at 0 and 16 (make_p2)
; CHECK: define void @p2(ptr noalias sret([32 x i8]) "mem.own"="k=borrow,mut,st=proved,org=infer;k=own,fam=malloc,uniq,at=out@0,st=proved,org=infer;k=own,fam=malloc,uniq,at=out@16,st=proved,org=infer" %r, i64 %n)
define void @p2(ptr noalias sret([32 x i8]) %r, i64 %n) {
  %a = call ptr @malloc(i64 %n)
  %b = call ptr @malloc(i64 %n)
  store ptr %a, ptr %r, align 16
  %f = getelementptr inbounds i8, ptr %r, i64 16
  store ptr %b, ptr %f, align 16
  ret void
}
; refused: the same block in two slots (not uniq; neither slot is an output)
; CHECK: define void @n_p2_same(ptr noalias sret([32 x i8]) "mem.own"="k=borrow,mut,st=proved,org=infer" %r, i64 %n)
define void @n_p2_same(ptr noalias sret([32 x i8]) %r, i64 %n) {
  %a = call ptr @malloc(i64 %n)
  store ptr %a, ptr %r, align 16
  %f = getelementptr inbounds i8, ptr %r, i64 16
  store ptr %a, ptr %f, align 16
  ret void
}
; refused: the block is also kept in a global
; CHECK: define void @n_p_kept(ptr noalias sret([16 x i8]) "mem.own"="k=borrow,mut,st=proved,org=infer" %r, i64 %n)
define void @n_p_kept(ptr noalias sret([16 x i8]) %r, i64 %n) {
  %a = call ptr @malloc(i64 %n)
  store ptr %a, ptr @g
  store ptr %a, ptr %r, align 16
  ret void
}
; Result<Box, u32> (f_res_u32): tag i32 at 0 stored once in the join block
; through a phi; the box at 16 only on Ok -> when=out@0:i32==0
; CHECK: define void @res_u32(ptr noalias sret([32 x i8]) "mem.own"="k=borrow,mut,st=proved,org=infer;k=own,fam=malloc,uniq,at=out@16,when=out@0:i32==0,st=proved,org=infer" %r, i64 %x)
define void @res_u32(ptr noalias sret([32 x i8]) %r, i64 %x) {
start:
  %c = icmp eq i64 %x, 0
  br i1 %c, label %err, label %ok
err:
  %e = getelementptr inbounds i8, ptr %r, i64 4
  store i32 7, ptr %e, align 4
  br label %done
ok:
  %b = call ptr @malloc(i64 8)
  %f = getelementptr inbounds i8, ptr %r, i64 16
  store ptr %b, ptr %f, align 16
  br label %done
done:
  %t = phi i32 [ 0, %ok ], [ 1, %err ]
  store i32 %t, ptr %r, align 16
  ret void
}
; refused: the tag does not separate the paths (both store 0)
; CHECK: define void @n_res_tag(ptr noalias sret([32 x i8]) "mem.own"="k=borrow,mut,st=proved,org=infer" %r, i64 %x)
define void @n_res_tag(ptr noalias sret([32 x i8]) %r, i64 %x) {
start:
  %c = icmp eq i64 %x, 0
  br i1 %c, label %err, label %ok
err:
  br label %done
ok:
  %b = call ptr @malloc(i64 8)
  %f = getelementptr inbounds i8, ptr %r, i64 16
  store ptr %b, ptr %f, align 16
  br label %done
done:
  store i32 0, ptr %r, align 16
  ret void
}

; ---- C out-parameters (no noalias; the caller discharges exclusivity) ----
; asprintf-like: the slot is filled only when 0 is returned
; RC-78: the out pointer is written but neither captured nor freed: shared borrow
; CHECK: define i32 @my_asprintf(ptr "mem.own"="k=borrow,st=proved,org=infer;k=own,fam=malloc,uniq,at=out@0,when=ret:i32==0,st=proved,org=infer" %strp, i64 %n)
define i32 @my_asprintf(ptr %strp, i64 %n) {
entry:
  %p = call ptr @malloc(i64 %n)
  %z = icmp eq ptr %p, null
  br i1 %z, label %fail, label %ok
ok:
  store ptr %p, ptr %strp, align 16
  br label %fail
fail:
  %rv = phi i32 [ 0, %ok ], [ -1, %entry ]
  ret i32 %rv
}
; refused: no guard (the failure path returns the same value)
; RC-78: shared borrow of the out pointer
; CHECK: define i32 @n_asprintf(ptr "mem.own"="k=borrow,st=proved,org=infer" %strp, i64 %n)
define i32 @n_asprintf(ptr %strp, i64 %n) {
entry:
  %p = call ptr @malloc(i64 %n)
  %z = icmp eq ptr %p, null
  br i1 %z, label %fail, label %ok
ok:
  store ptr %p, ptr %strp, align 16
  br label %fail
fail:
  ret i32 0
}
; getline-like (my_getline): the old value is read (inout); realloc ends it,
; so the failure path (-1) is excluded by the guard
; RC-78: shared borrow of the out pointer
; CHECK: define i64 @my_getline(ptr "mem.own"="k=borrow,st=proved,org=infer;k=own,fam=malloc,uniq,at=out@0,inout,when=ret:i64==0,st=proved,org=infer" %lp)
define i64 @my_getline(ptr %lp) {
entry:
  %old = load ptr, ptr %lp, align 16
  %z = icmp eq ptr %old, null
  br i1 %z, label %grow, label %have
grow:
  %c = call ptr @realloc(ptr %old, i64 64)
  %cz = icmp eq ptr %c, null
  br i1 %cz, label %ret, label %st
st:
  store ptr %c, ptr %lp, align 16
  br label %have
have:
  br label %ret
ret:
  %rv = phi i64 [ 0, %have ], [ -1, %grow ]
  ret i64 %rv
}
; refused: the old value is kept elsewhere
; CHECK: define void @n_inout_kept(ptr "mem.own"="k=borrow,st=proved,org=infer" %lp)
define void @n_inout_kept(ptr %lp) {
  %old = load ptr, ptr %lp, align 16
  call void @keep(ptr %old)
  ret void
}
; strtol-like: the slot points into argument 0
; RC-78: shared borrow of the out pointer
; CHECK: define void @my_end(ptr %s, ptr "mem.own"="k=borrow,st=proved,org=infer;k=borrowed,from=a0,at=out@0,st=proved,org=infer" %end)
define void @my_end(ptr %s, ptr %end) {
  %q = getelementptr inbounds i8, ptr %s, i64 3
  store ptr %q, ptr %end, align 16
  ret void
}
; refused: written through an unknown call
; CHECK: define void @n_unknown(ptr %out)
define void @n_unknown(ptr %out) {
  %a = call ptr @malloc(i64 8)
  store ptr %a, ptr %out, align 16
  call void @keep(ptr %out)
  ret void
}

; ---- direct aggregate returns (t0.4 3.5) ----
; (Box, Box) as { ptr, ptr } (f_pair)
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,at=@0,st=proved,org=infer;k=own,fam=malloc,uniq,at=@16,st=proved,org=infer" { ptr, ptr } @pair()
define { ptr, ptr } @pair() {
  %a = call ptr @malloc(i64 8)
  %b = call ptr @malloc(i64 8)
  %1 = insertvalue { ptr, ptr } poison, ptr %a, 0
  %2 = insertvalue { ptr, ptr } %1, ptr %b, 1
  ret { ptr, ptr } %2
}
; Result<Box, &'static A> as { i128, ptr } (f_res_ref): own only when the
; i128 tag at 0 is 0
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,at=@16,when=ret@0:i128==0,st=proved,org=infer" { i128, ptr } @res_ref(i64 %x)
define { i128, ptr } @res_ref(i64 %x) {
start:
  %c = icmp eq i64 %x, 0
  br i1 %c, label %err, label %ok
ok:
  %b = call ptr @malloc(i64 8)
  br label %done
err:
  br label %done
done:
  %t = phi i128 [ 0, %ok ], [ 1, %err ]
  %p = phi ptr [ %b, %ok ], [ @S, %err ]
  %1 = insertvalue { i128, ptr } poison, i128 %t, 0
  %2 = insertvalue { i128, ptr } %1, ptr %p, 1
  ret { i128, ptr } %2
}
; refused: the aggregate is loaded, not built by insertvalue
; CHECK: define { ptr, ptr } @n_loaded(ptr "mem.own"="k=borrow,st=proved,org=infer" %q)
define { ptr, ptr } @n_loaded(ptr %q) {
  %v = load { ptr, ptr }, ptr %q
  ret { ptr, ptr } %v
}
; refused: the same block in both fields
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,at=@0,st=proved,org=infer" { ptr, ptr } @n_pair_same()
define { ptr, ptr } @n_pair_same() {
  %a = call ptr @malloc(i64 8)
  %1 = insertvalue { ptr, ptr } poison, ptr %a, 0
  %2 = insertvalue { ptr, ptr } %1, ptr %a, 1
  ret { ptr, ptr } %2
}

; ---- caller side ----
; extractvalue of an unguarded own field: an own result (use_box_int)
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @use_pair()
define ptr @use_pair() {
  %r = call { ptr, ptr } @pair()
  %a = extractvalue { ptr, ptr } %r, 0
  %b = extractvalue { ptr, ptr } %r, 1
  call void @free(ptr %b)
  ret ptr %a
}
; refused: a guarded field (the guard is not discharged by this pass)
; CHECK: define ptr @n_use_res_ref(i64 %x)
define ptr @n_use_res_ref(i64 %x) {
  %r = call { i128, ptr } @res_ref(i64 %x)
  %b = extractvalue { i128, ptr } %r, 1
  ret ptr %b
}
; the one load of an exclusive local slot after the call (use_getline shape)
; CHECK: define "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @use_slot()
define ptr @use_slot() {
  %s = alloca ptr, align 16
  call void @slot_fill(ptr %s)
  %v = load ptr, ptr %s, align 16
  ret ptr %v
}
; v2: exclusivity now uses an order-insensitive IR escape walk; the slot of n_use_slot is also passed to keep, so slot_fill gets the shared borrow
; CHECK: define internal void @slot_fill(ptr "mem.own"="k=borrow,st=proved,org=infer;k=own,fam=malloc,uniq,at=out@0,st=proved,org=infer" %o)
define internal void @slot_fill(ptr %o) {
  %a = call ptr @malloc(i64 8)
  store ptr %a, ptr %o, align 16
  ret void
}
; refused: the slot is also passed to another call (not exclusive)
; CHECK: define ptr @n_use_slot()
define ptr @n_use_slot() {
  %s = alloca ptr, align 16
  call void @slot_fill(ptr %s)
  call void @keep(ptr %s)
  %v = load ptr, ptr %s, align 16
  ret ptr %v
}

; ---- library out-parameter specs (assumed, declarations only) ----
; CHECK: declare i64 @getline(ptr "mem.own"="k=borrow,mut,st=assumed,org=spec;k=own,fam=malloc,at=out@0,inout,st=assumed,org=spec", ptr "mem.own"="k=borrow,mut,st=assumed,org=spec", ptr "mem.own"="k=borrow,st=assumed,org=spec")
declare i64 @getline(ptr, ptr, ptr)
; CHECK: declare i32 @asprintf(ptr "mem.own"="k=borrow,mut,st=assumed,org=spec;k=own,fam=malloc,at=out@0,when=ret:i32!=-1,st=assumed,org=spec", ptr "mem.own"="k=borrow,st=assumed,org=spec", ...)
declare i32 @asprintf(ptr, ptr, ...)
; CHECK: declare i32 @posix_memalign(ptr "mem.own"="k=borrow,mut,st=assumed,org=spec;k=own,fam=malloc,at=out@0,when=ret:i32==0,st=assumed,org=spec", i64, i64)
declare i32 @posix_memalign(ptr, i64, i64)
; CHECK: declare i32 @getaddrinfo(ptr "mem.own"="k=borrow,st=assumed,org=spec", ptr "mem.own"="k=borrow,st=assumed,org=spec", ptr "mem.own"="k=borrow,st=assumed,org=spec", ptr "mem.own"="k=borrow,mut,st=assumed,org=spec;k=own,at=out@0,when=ret:i32==0,st=assumed,org=spec")
declare i32 @getaddrinfo(ptr, ptr, ptr, ptr)
; CHECK: declare i64 @strtol(ptr "mem.own"="k=borrow,st=assumed,org=spec", ptr "mem.own"="k=borrow,mut,st=assumed,org=spec;k=borrowed,from=a0,at=out@0,st=assumed,org=spec", i32)
declare i64 @strtol(ptr, ptr, i32)
; an assumed spec output never proves a caller's own return
; CHECK: define ptr @n_use_getline(ptr %fp)
define ptr @n_use_getline(ptr %fp) {
  %s = alloca ptr, align 16
  %n = alloca i64, align 8
  store ptr null, ptr %s, align 16
  %r = call i64 @getline(ptr %s, ptr %n, ptr %fp)
  %v = load ptr, ptr %s, align 16
  ret ptr %v
}

; STATS: cheri-temporal-own: <stdin>
; STATS-SAME: own_out_slot=7 own_out_when=3 own_out_inout=1 own_ret_field=4 own_ret_field_when=1 own_out_spec=5 own_caller_field=2 own_caller_slot=1

attributes #0 = { allockind("alloc,uninitialized") allocsize(0) "alloc-family"="malloc" }
attributes #1 = { allockind("free") "alloc-family"="malloc" }
attributes #2 = { allockind("realloc") allocsize(1) "alloc-family"="malloc" }

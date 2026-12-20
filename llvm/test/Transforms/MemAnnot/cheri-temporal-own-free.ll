; [LLM-generated] RC-67 step 5 (-cheri-temporal-own, temporal ABI t0.4 3.2,
; 3.4, 3.5): a library free (proved by library contract) of a value the
; caller provably owns is a last-use site: "mem.dead"(R, proved|infer) after
; it when no use of R is reachable. Owned: an allocation, a proved own call
; result, an unguarded own field (extractvalue), the one load of an own
; out-slot, or a when= entry whose guard holds at the free (a branch on an
; icmp of the guard value, or on trunc to i1 when the guard values are 0/1:
; the callee's constants, or rustc's !range on a tag load). Shapes from
; rc67/ir-check (call_pair, use_res_ref, call_res_u32, use_getline). Each
; rule has a refused variant; an assumed library spec never proves.
; RUN: opt -S -passes=cheri-temporal-own -cheri-temporal-own -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks < %s > %t.off.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own=false < %s > %t.off2.ll
; RUN: cmp %t.off.ll %t.off2.ll

; plain ptr stands for ptr addrspace(200) (16 bytes)
target datalayout = "e-m:e-p:128:128:128:64-i64:64-i128:128-n32:64-S128"

declare noalias ptr @malloc(i64) #0
declare void @free(ptr allocptr noundef) #1
declare void @use(ptr)
declare i64 @getline(ptr, ptr, ptr)
declare { ptr, ptr } @ext_pair()
@S = internal constant i32 7

define { ptr, ptr } @pair() {
  %a = call ptr @malloc(i64 8)
  %b = call ptr @malloc(i64 8)
  %1 = insertvalue { ptr, ptr } poison, ptr %a, 0
  %2 = insertvalue { ptr, ptr } %1, ptr %b, 1
  ret { ptr, ptr } %2
}
; unguarded own fields (call_pair)
; CHECK-LABEL: define void @f_field()
; CHECK: call void @free(ptr %a)
; CHECK-NEXT: call void @llvm.mem.fact() [ "mem.dead"(ptr %a, i64 16778240) ]
; CHECK: call void @free(ptr %b)
; CHECK-NEXT: call void @llvm.mem.fact() [ "mem.dead"(ptr %b, i64 16778240) ]
define void @f_field() {
  %r = call { ptr, ptr } @pair()
  %a = extractvalue { ptr, ptr } %r, 0
  %b = extractvalue { ptr, ptr } %r, 1
  call void @free(ptr %a)
  call void @free(ptr %b)
  ret void
}
; refused: the callee has no fact (a declaration)
; CHECK-LABEL: define void @n_field()
; CHECK: call void @free(ptr %a)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_field() {
  %r = call { ptr, ptr } @ext_pair()
  %a = extractvalue { ptr, ptr } %r, 0
  call void @free(ptr %a)
  ret void
}

define internal void @slot_fill(ptr %o) {
  %a = call ptr @malloc(i64 8)
  store ptr %a, ptr %o, align 16
  ret void
}
; the one load of an own out-slot
; CHECK-LABEL: define void @f_slot()
; CHECK: call void @free(ptr %v)
; CHECK-NEXT: mem.dead"(ptr %v,
define void @f_slot() {
  %s = alloca ptr, align 16
  call void @slot_fill(ptr %s)
  %v = load ptr, ptr %s, align 16
  call void @free(ptr %v)
  ret void
}
; refused: the slot is also passed elsewhere (not exclusive)
; CHECK-LABEL: define void @n_slot()
; CHECK: call void @free(ptr %v)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_slot() {
  %s = alloca ptr, align 16
  call void @slot_fill(ptr %s)
  call void @use(ptr %s)
  %v = load ptr, ptr %s, align 16
  call void @free(ptr %v)
  ret void
}

define ptr @mk() {
  %a = call ptr @malloc(i64 8)
  ret ptr %a
}
define weak ptr @mk_weak() {
  %a = call ptr @malloc(i64 8)
  ret ptr %a
}
; a proved own call result
; CHECK-LABEL: define void @f_call()
; CHECK: call void @free(ptr %p)
; CHECK-NEXT: mem.dead"(ptr %p,
define void @f_call() {
  %p = call ptr @mk()
  call void @free(ptr %p)
  ret void
}
; refused: the callee is interposable (no proved own)
; CHECK-LABEL: define void @n_call()
; CHECK: call void @free(ptr %p)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_call() {
  %p = call ptr @mk_weak()
  call void @free(ptr %p)
  ret void
}
; refused: a parameter (moved in: consume, but not owned by this frame)
; CHECK-LABEL: define void @n_param(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
; CHECK: call void @free(ptr %p)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_param(ptr %p) {
  call void @free(ptr %p)
  ret void
}

; Result<Box, &'static A> as { i128, ptr } (f_res_ref / use_res_ref)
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
; guard ret@0:i128==0 discharged on the false edge of trunc to i1
; CHECK-LABEL: define void @f_guard_field(i64 %x)
; CHECK: call void @free(ptr %b)
; CHECK-NEXT: mem.dead"(ptr %b,
define void @f_guard_field(i64 %x) {
  %r = call { i128, ptr } @res_ref(i64 %x)
  %t = extractvalue { i128, ptr } %r, 0
  %b = extractvalue { i128, ptr } %r, 1
  %e = trunc i128 %t to i1
  br i1 %e, label %iserr, label %isok
isok:
  call void @free(ptr %b)
  br label %out
iserr:
  br label %out
out:
  ret void
}
; refused: the free is on the Err edge (the guard does not hold)
; CHECK-LABEL: define void @n_guard_field(i64 %x)
; CHECK: call void @free(ptr %b)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_guard_field(i64 %x) {
  %r = call { i128, ptr } @res_ref(i64 %x)
  %t = extractvalue { i128, ptr } %r, 0
  %b = extractvalue { i128, ptr } %r, 1
  %e = trunc i128 %t to i1
  br i1 %e, label %iserr, label %isok
iserr:
  call void @free(ptr %b)
  br label %out
isok:
  br label %out
out:
  ret void
}

; asprintf-like out-slot, when=ret:i32==0
define internal i32 @my_asprintf(ptr %strp, i64 %n) {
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
; guard discharged by icmp eq 0 on the call result
; CHECK-LABEL: define void @f_guard_ret()
; CHECK: call void @free(ptr %v)
; CHECK-NEXT: mem.dead"(ptr %v,
define void @f_guard_ret() {
  %s = alloca ptr, align 16
  %r = call i32 @my_asprintf(ptr %s, i64 8)
  %ok = icmp eq i32 %r, 0
  br i1 %ok, label %yes, label %no
yes:
  %v = load ptr, ptr %s, align 16
  call void @free(ptr %v)
  br label %no
no:
  ret void
}
; refused: no test of the result
; CHECK-LABEL: define void @n_guard_ret()
; CHECK: call void @free(ptr %v)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_guard_ret() {
  %s = alloca ptr, align 16
  %r = call i32 @my_asprintf(ptr %s, i64 8)
  %v = load ptr, ptr %s, align 16
  call void @free(ptr %v)
  ret void
}

; Result<Box, u32> through sret (f_res_u32 / call_res_u32): tag i32 at 0
define internal void @res_u32(ptr noalias sret([32 x i8]) %r, i64 %x) {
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
; guard out@0:i32==0 discharged by trunc of the tag load with !range [0,2)
; (RC-71: rustc marks a trusted !range with !mem.valid; a bare !range is a
; front-end assertion, see cheri-temporal-premises.ll)
; CHECK-LABEL: define void @f_guard_out(i64 %x)
; CHECK: call void @free(ptr %v)
; CHECK-NEXT: mem.dead"(ptr %v,
define void @f_guard_out(i64 %x) {
  %s = alloca [32 x i8], align 16
  call void @res_u32(ptr %s, i64 %x)
  %t = load i32, ptr %s, align 16, !range !0, !mem.valid !1
  %e = trunc i32 %t to i1
  br i1 %e, label %iserr, label %isok
isok:
  %g = getelementptr inbounds i8, ptr %s, i64 16
  call void @llvm.mem.fact() [ "mem.move"(ptr %g, i64 0) ]
  %v = load ptr, ptr %g, align 16
  call void @free(ptr %v)
  br label %out
iserr:
  br label %out
out:
  ret void
}
; the same without !range: proved from the callee's tag stores (0 and 1).
; RC-67 step 6 (the !range basis is kept, user decision 2026-12-12): the
; callee's stores to out@0 reaching every return decide the tag values
; CHECK-LABEL: define void @guard_out_norange(i64 %x)
; CHECK: call void @free(ptr %v)
; CHECK-NEXT: mem.dead"(ptr %v,
define void @guard_out_norange(i64 %x) {
  %s = alloca [32 x i8], align 16
  call void @res_u32(ptr %s, i64 %x)
  %t = load i32, ptr %s, align 16
  %e = trunc i32 %t to i1
  br i1 %e, label %iserr, label %isok
isok:
  %g = getelementptr inbounds i8, ptr %s, i64 16
  %v = load ptr, ptr %g, align 16
  call void @free(ptr %v)
  br label %out
iserr:
  br label %out
out:
  ret void
}

; a declaration callee with !range on the tag load: proved by the !range
; basis (rustc static guarantee, user decision 2026-12-12)
; the declaration carries the proved entry its producer (rustc) wrote
declare void @decl_res_u32(ptr noalias sret([32 x i8]) "mem.own"="k=borrow,mut,st=proved,org=type;k=own,fam=malloc,uniq,at=out@16,when=out@0:i32==0,st=proved,org=type", i64)
; CHECK-LABEL: define void @guard_out_decl(i64 %x)
; CHECK: call void @free(ptr %v)
; CHECK-NEXT: mem.dead"(ptr %v,
define void @guard_out_decl(i64 %x) {
  %s = alloca [32 x i8], align 16
  call void @decl_res_u32(ptr %s, i64 %x)
  %t = load i32, ptr %s, align 16, !range !0, !mem.valid !1
  %e = trunc i32 %t to i1
  br i1 %e, label %iserr, label %isok
isok:
  %g = getelementptr inbounds i8, ptr %s, i64 16
  %v = load ptr, ptr %g, align 16
  call void @free(ptr %v)
  br label %out
iserr:
  br label %out
out:
  ret void
}

; refused: the callee stores a non-constant tag, and no !range
define internal void @res_u32_var(ptr noalias sret([32 x i8]) %r, i64 %x) {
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
  %t0 = phi i32 [ 0, %ok ], [ 1, %err ]
  %tx = trunc i64 %x to i32
  %t = select i1 %c, i32 %t0, i32 %tx
  store i32 %t, ptr %r, align 16
  ret void
}
; CHECK-LABEL: define void @n_guard_out_var(i64 %x)
; CHECK: call void @free(ptr %v)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_guard_out_var(i64 %x) {
  %s = alloca [32 x i8], align 16
  call void @res_u32_var(ptr %s, i64 %x)
  %t = load i32, ptr %s, align 16
  %e = trunc i32 %t to i1
  br i1 %e, label %iserr, label %isok
isok:
  %g = getelementptr inbounds i8, ptr %s, i64 16
  %v = load ptr, ptr %g, align 16
  call void @free(ptr %v)
  br label %out
iserr:
  br label %out
out:
  ret void
}

; refused: an assumed library spec output (getline) never proves (use_getline)
; CHECK-LABEL: define void @n_spec(ptr %fp)
; CHECK: call void @free(ptr %v)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @n_spec(ptr %fp) {
  %s = alloca ptr, align 16
  %n = alloca i64, align 8
  store ptr null, ptr %s, align 16
  %r = call i64 @getline(ptr %s, ptr %n, ptr %fp)
  %v = load ptr, ptr %s, align 16
  call void @free(ptr %v)
  ret void
}

; an allocation freed in the same frame
; CHECK-LABEL: define void @f_alloc()
; CHECK: call void @free(ptr %p)
; CHECK-NEXT: mem.dead"(ptr %p,
define void @f_alloc() {
  %p = call ptr @malloc(i64 8)
  call void @free(ptr %p)
  ret void
}

declare void @llvm.mem.fact()

; STATS: cheri-temporal-own: <stdin> {{.*}} own_last_use=10 
; STATS-SAME: own_free_owned_alloc=1 own_free_owned_call=1 own_free_owned_field=3 own_free_owned_slot=5 own_guard_discharged=5
; STATS-SAME: own_refused_free__value_not_provably_owned_by_the_caller=8

!0 = !{i32 0, i32 2}
!1 = !{}

attributes #0 = { allockind("alloc,uninitialized") allocsize(0) "alloc-family"="malloc" }
attributes #1 = { allockind("free") "alloc-family"="malloc" }

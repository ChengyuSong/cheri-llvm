; [LLM-generated] RC-71 (unified ABI u0.2 3.1, the premise rule): front-end
; assertions are never premises for a proved fact. C restrict (LLVM noalias)
; no longer proves k=borrow,mut; a bare !range (clang _Bool) no longer decides
; a when= guard. rustc restates its guarantees in our vocabulary: a proved
; k=borrow,mut,org=type on &mut T, and !mem.valid on a trusted !range load;
; with those the Rust proofs are unchanged. sret (the ABI's fresh return slot)
; stays exclusive.
; RUN: opt -S -passes=cheri-temporal-own -cheri-temporal-own -cheri-contract-facts-trace < %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=TRACE --allow-empty < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @free(ptr allocptr captures(none)) allockind("free") "alloc-family"="malloc"
declare ptr @malloc(i64) allockind("alloc,uninitialized") allocsize(0) "alloc-family"="malloc"

; C restrict, exported: writes through %a, so only exclusivity could make it a
; borrow; noalias is an assumption, so it is refused (no fact at all).
; RC-78: exclusivity is only needed for borrow,mut; the written %a gets the
; shared borrow, still without using noalias
; CHECK-LABEL: define void @c_restrict(ptr noalias "mem.own"="k=borrow,st=proved,org=infer" %a, ptr noalias "mem.own"="k=borrow,st=proved,org=infer" %b)
; TRACE-NOT: REFUSED c_restrict#0
define void @c_restrict(ptr noalias %a, ptr noalias %b) {
  %v = load i64, ptr %b, align 8
  store i64 %v, ptr %a, align 8
  ret void
}

; the same body from rustc (&mut u64): the mirrored fact is kept, not refused
; CHECK-LABEL: define void @r_mut(ptr noalias "mem.own"="k=borrow,mut,st=proved,org=type" %a, ptr noalias "mem.own"="k=borrow,st=proved,org=infer" %b)
; TRACE-NOT: REFUSED r_mut#0
define void @r_mut(ptr noalias "mem.own"="k=borrow,mut,st=proved,org=type" %a, ptr noalias %b) {
  %v = load i64, ptr %b, align 8
  store i64 %v, ptr %a, align 8
  ret void
}

; an assumed or inferred borrow,mut is not a trusted producer's fact either
; RC-78: the body proves only the shared borrow, which conflicts with the
; assumed borrow,mut: the assumed fact stays as it is (a hint)
; CHECK-LABEL: define void @src_mut(ptr noalias "mem.own"="k=borrow,mut,st=assumed,org=src" %a)
; TRACE-NOT: REFUSED src_mut#0
define void @src_mut(ptr noalias "mem.own"="k=borrow,mut,st=assumed,org=src" %a) {
  store i64 1, ptr %a, align 8
  ret void
}

; sret: exclusive by the ABI lowering (a fresh caller slot)
; CHECK-LABEL: define void @c_sret(ptr noalias sret(i64) "mem.own"="k=borrow,mut,st=proved,org=infer" %r)
define void @c_sret(ptr noalias sret(i64) %r) {
  store i64 2, ptr %r, align 8
  ret void
}

; a when= guard decided by a 1-bit tag load of a declaration's out-slot
declare void @decl_res(ptr noalias sret([32 x i8]) "mem.own"="k=borrow,mut,st=proved,org=type;k=own,fam=malloc,uniq,at=out@16,when=out@0:i8==0,st=proved,org=type", i64)

; rustc's tag load: !range plus the mirror !mem.valid -> the free is a proved last use
; CHECK-LABEL: define void @r_guard(i64 %x)
; CHECK: call {{.*}}@free(ptr %v)
; CHECK-NEXT: mem.dead"(ptr %v,
define void @r_guard(i64 %x) {
  %s = alloca [32 x i8], align 16
  call void @decl_res(ptr %s, i64 %x)
  %t = load i8, ptr %s, align 16, !range !0, !noundef !1, !mem.valid !1
  %e = trunc i8 %t to i1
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

; the clang _Bool shape: !range !{i8 0, i8 2} !noundef but no mirror -> not
; owned at the free, no mem.dead
; CHECK-LABEL: define void @c_bool_guard(i64 %x)
; CHECK: call {{.*}}@free(ptr %v)
; CHECK-NOT: mem.dead
; CHECK: ret void
define void @c_bool_guard(i64 %x) {
  %s = alloca [32 x i8], align 16
  call void @decl_res(ptr %s, i64 %x)
  %t = load i8, ptr %s, align 16, !range !0, !noundef !1
  %e = trunc nuw i8 %t to i1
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

!0 = !{i8 0, i8 2}
!1 = !{}

; [LLM-generated] spatial CHERI ABI lowering of "mem.span" facts through
; the existing llvm.mem.claim path, and consumption/stripping of the C
; inference pass's !mem.alloc_inbounds metadata.
;  - st=assumed parameter spans sized by an argument (n=aK, n=bK,
;    len=aK,unit=n|b, n=aK+C) or by an end-pointer argument (rng=aK, n=eK)
;    become entry CK_Param claims, narrowed with bounds.set;
;  - st=assumed return spans become CK_Ret claims before each return (defined
;    functions) or after each call (declarations);
;  - st=proved spans are discharged: nothing is inserted;
;  - a CK_Ret claim whose pointer carries a proved C !mem.alloc_inbounds
;    access fact is discharged like a rustc "mem.alloc_inbounds" fact.
;
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s --check-prefix=STRIP --implicit-check-not='!mem.alloc_inbounds' --implicit-check-not='llvm.mem.claim'
; STRIP: define
; RUN: opt -S -passes=cheri-infer-alloc-const,cheri-bounds-lowering < %s | FileCheck %s --check-prefix=PIPE
; RUN: llc -mtriple=riscv64-unknown-freebsd -mattr=+xcheri,+xcheripurecap -target-abi l64pc128 -filetype=asm < %s -o - | FileCheck %s --check-prefix=ASM

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

; n=a1: count of 4-byte elements in argument 1.
; CHECK-LABEL: define i32 @arg_count(
; CHECK:         [[B:%.*]] = mul i64 %n, 4
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 [[B]]), !cheri.entry_narrow
; CHECK:         load i32, ptr addrspace(200) [[N]]
; ASM-LABEL: arg_count:
; ASM:         csetbounds
define i32 @arg_count(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,st=assumed,org=src" %p, i64 %n) addrspace(200) {
  %v = load i32, ptr addrspace(200) %p
  ret i32 %v
}

; len=a1,unit=b: argument 1 counts bytes.
; CHECK-LABEL: define i8 @arg_bytes(
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %len), !cheri.entry_narrow
; CHECK:         load i8, ptr addrspace(200) [[N]]
; ASM-LABEL: arg_bytes:
; ASM:         csetbounds
define i8 @arg_bytes(ptr addrspace(200) "mem.span"="len=a1,unit=b,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %len) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; len=a1,unit=n with esz=2.
; CHECK-LABEL: define i16 @arg_count_unit_n(
; CHECK:         [[B:%.*]] = mul i64 %n, 2
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 [[B]]), !cheri.entry_narrow
define i16 @arg_count_unit_n(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=2,acc=rw,st=assumed,org=infer" %p, i64 %n) addrspace(200) {
  %v = load i16, ptr addrspace(200) %p
  ret i16 %v
}

; len=a1+c8: argument bytes plus a constant.
; CHECK-LABEL: define i8 @arg_plus_const(
; CHECK:         [[B:%.*]] = add i64 %n, 8
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 [[B]]), !cheri.entry_narrow
define i8 @arg_plus_const(ptr addrspace(200) "mem.span"="len=a1+c8,unit=b,esz=1,acc=r,st=assumed,org=infer" %p, i64 %n) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; rng=a1: [p, end) with end = argument 1. The length computation reads the
; unclaimed p.
; CHECK-LABEL: define i8 @end_ptr(
; CHECK:         [[E:%.*]] = ptrtoint ptr addrspace(200) %end to i64
; CHECK-NEXT:    [[S:%.*]] = ptrtoint ptr addrspace(200) %p to i64
; CHECK-NEXT:    [[B:%.*]] = sub i64 [[E]], [[S]]
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 [[B]]), !cheri.entry_narrow
; CHECK:         load i8, ptr addrspace(200) [[N]]
define i8 @end_ptr(ptr addrspace(200) "mem.span"="rng=a1,esz=1,acc=rw,st=assumed,org=infer" %p, ptr addrspace(200) %end) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; n=e1: old spelling of the end-pointer form.
; CHECK-LABEL: define i8 @end_ptr_old(
; CHECK:         sub i64
; CHECK-NEXT:    call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 {{%.*}}), !cheri.entry_narrow
define i8 @end_ptr_old(ptr addrspace(200) "mem.span"="n=e1,esz=1,acc=rw,st=assumed,org=infer" %p, ptr addrspace(200) %end) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; [LLM-generated] st=proved argument-sized parameter span on external function
; (callers unknown): must still narrow so proofs never drop hardware enforcement.
; CHECK-LABEL: define i32 @proved_arg(
; CHECK:         [[B:%.*]] = mul i64 %n, 4
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 [[B]]), !cheri.entry_narrow
; CHECK:         load i32, ptr addrspace(200) [[N]]
; ASM-LABEL: proved_arg:
; ASM:         csetbounds
; ASM:         cret
define i32 @proved_arg(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,init=all,st=proved,org=type" %p, i64 %n) addrspace(200) {
  %v = load i32, ptr addrspace(200) %p
  ret i32 %v
}

; Constant st=assumed parameter span, without the inference pass: claimed here.
; CHECK-LABEL: define i8 @const_assumed(
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 32), !cheri.entry_narrow
; With the inference pass, which claims it first: still exactly one narrow.
; PIPE-LABEL: define i8 @const_assumed(
; PIPE:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 32), !cheri.entry_narrow
; PIPE-NOT:     bounds.set
; PIPE:         ret i8
define i8 @const_assumed(ptr addrspace(200) "mem.span"="n=c32,esz=1,acc=r,st=assumed,org=src" %p) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; st=assumed return span sized by argument 0.
; CHECK-LABEL: define {{.*}}ptr addrspace(200) @ret_assumed(
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %n), !cheri.contract_narrow
; CHECK-NEXT:    ret ptr addrspace(200) [[N]]
define "mem.span"="n=b0,esz=1,acc=rw,ornull,st=assumed,org=src" ptr addrspace(200) @ret_assumed(i64 %n, ptr addrspace(200) %p) addrspace(200) {
  ret ptr addrspace(200) %p
}

; [LLM-generated] st=proved return span on unconstrained parameter %p:
; incoming bounds unknown, so must still narrow.
; CHECK-LABEL: define {{.*}}ptr addrspace(200) @ret_proved(
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %n), !cheri.contract_narrow
; CHECK-NEXT:    ret ptr addrspace(200) [[N]]
define "mem.span"="n=b0,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr addrspace(200) @ret_proved(i64 %n, ptr addrspace(200) %p) addrspace(200) {
  ret ptr addrspace(200) %p
}

; Declared function with an st=assumed return span: claimed at the call.
declare "mem.span"="n=b1,esz=1,acc=rw,ornull,st=assumed,org=src" ptr addrspace(200) @ext_assumed(ptr addrspace(200), i64)
; CHECK-LABEL: define i8 @call_decl(
; CHECK:         [[P:%.*]] = call addrspace(200) ptr addrspace(200) @ext_assumed(
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) [[P]], i64 %n), !cheri.contract_narrow
; CHECK-NEXT:    [[V:%.*]] = load i8, ptr addrspace(200) [[N]]
define i8 @call_decl(ptr addrspace(200) %pool, i64 %n) addrspace(200) {
  %p = call addrspace(200) ptr addrspace(200) @ext_assumed(ptr addrspace(200) %pool, i64 %n)
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; A CK_Ret claim (untrusted) on %slot.
; With the proved C access fact on the load through %slot, the claim is
; discharged, as with a rustc mem.alloc_inbounds fact.
; CHECK-LABEL: define ptr addrspace(200) @ret_claim_proved(
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %slot, i64 16), !cheri.contract_narrow
; CHECK-NEXT:    ret ptr addrspace(200) [[N]]
define ptr addrspace(200) @ret_claim_proved(ptr addrspace(200) %slot) addrspace(200) {
  %p = load ptr addrspace(200), ptr addrspace(200) %slot, !mem.alloc_inbounds !0
  %c = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %slot, i64 16, i64 264)
  ret ptr addrspace(200) %c
}

; The same claim without the fact is narrowed.
; CHECK-LABEL: define ptr addrspace(200) @ret_claim_unproved(
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %slot, i64 16), !cheri.contract_narrow
; CHECK-NEXT:    ret ptr addrspace(200) [[N]]
define ptr addrspace(200) @ret_claim_unproved(ptr addrspace(200) %slot) addrspace(200) {
  %p = load ptr addrspace(200), ptr addrspace(200) %slot
  %c = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %slot, i64 16, i64 264)
  ret ptr addrspace(200) %c
}

; A CK_Param claim is never discharged, even with the fact.
; CHECK-LABEL: define ptr addrspace(200) @param_claim_proved(
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 16), !cheri.entry_narrow
define ptr addrspace(200) @param_claim_proved(ptr addrspace(200) %p) addrspace(200) {
  %c = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 16, i64 265)
  %q = getelementptr i8, ptr addrspace(200) %c, i64 0
  store i8 1, ptr addrspace(200) %q, !mem.alloc_inbounds !0
  ret ptr addrspace(200) %c
}

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64 immarg)

!0 = !{}

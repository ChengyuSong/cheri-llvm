; [LLM-generated] Positive and negative tests for generalized claim discharge:
;   1. isSelfCheckedLocalAccessClaim with pure non-exiting scalar intrinsics
;      (bswap/fshl) and nested constant-offset sub-claims.
;   2. isConfinedSubClaimOfNarrowedParent (confined sub-claim of a kept
;      narrowed parent, e.g. base64 8B/6B chunks inside 32B/24B chunks).
;   3. isDischargedLoopSuffixClaim for multi-block loops, direct constant-offset
;      loads, kept chunk claims, "mem.check" operand bundles, and re-narrowed
;      exit PHIs (e.g. crc32fast slice-by-16 and base64 decode).
;
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-bounds-policy=default -cheri-bounds-panic=abort %s | FileCheck %s

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64)
declare i64 @llvm.bswap.i64(i64)
declare void @may_exit_call()
declare void @escape_ptr(ptr addrspace(200))

; 1a. POSITIVE: self-checked local-access claim with intervening pure scalar
; intrinsic (@llvm.bswap.i64) and nested constant-offset sub-claims covering
; [0, 14) -> both parent and sub-claims discharged.
; CHECK-LABEL: define i64 @local_bswap_and_subclaims(
; CHECK-NOT:   @llvm.cheri.cap.bounds.set
; CHECK:       ret i64
define i64 @local_bswap_and_subclaims(ptr addrspace(200) %p) addrspace(200) {
  %c0 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 14, i64 261)
  %s0 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %c0, i64 14, i64 261)
  %v0 = load i64, ptr addrspace(200) %s0, align 1
  %b0 = call i64 @llvm.bswap.i64(i64 %v0)
  %g1 = getelementptr inbounds nuw i8, ptr addrspace(200) %c0, i64 6
  %s1 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %g1, i64 8, i64 261)
  %v1 = load i64, ptr addrspace(200) %s1, align 1
  %b1 = call i64 @llvm.bswap.i64(i64 %v1)
  %r = xor i64 %b0, %b1
  ret i64 %r
}

; 1b. NEGATIVE: intervening non-pure call (@may_exit_call) between start and
; end accesses -> must NOT discharge.
; CHECK-LABEL: define i64 @local_intervening_call_kept(
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 14)
define i64 @local_intervening_call_kept(ptr addrspace(200) %p) addrspace(200) {
  %c0 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 14, i64 261)
  %v0 = load i64, ptr addrspace(200) %c0, align 1
  call void @may_exit_call()
  %g1 = getelementptr inbounds nuw i8, ptr addrspace(200) %c0, i64 6
  %v1 = load i64, ptr addrspace(200) %g1, align 1
  %r = xor i64 %v0, %v1
  ret i64 %r
}

; 2a. POSITIVE: confined sub-claims (8B at +0 and +8) of a kept 16B parent
; across conditional early-exit branch -> parent (16B) kept, sub-claims (8B)
; discharged.
; CHECK-LABEL: define i8 @confined_subclaim_of_kept_parent(
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 16)
; CHECK-NOT:   @llvm.cheri.cap.bounds.set.i64({{.*}}, i64 8)
define i8 @confined_subclaim_of_kept_parent(ptr addrspace(200) %p, i1 %cond) addrspace(200) {
entry:
  %parent = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 16, i64 261)
  %sub0 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %parent, i64 8, i64 261)
  %a0 = load i8, ptr addrspace(200) %sub0, align 1
  br i1 %cond, label %cont, label %err
cont:
  %g8 = getelementptr inbounds nuw i8, ptr addrspace(200) %parent, i64 8
  %sub1 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %g8, i64 8, i64 261)
  %a1 = load i8, ptr addrspace(200) %sub1, align 1
  %sum = add i8 %a0, %a1
  ret i8 %sum
err:
  ret i8 0
}

; 2b. NEGATIVE: sub-claim with dynamic index (not statically confined) ->
; MUST still narrow the 8B sub-claim!
; CHECK-LABEL: define i8 @unconfined_dynamic_subclaim_kept(
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 16)
; CHECK:       @llvm.cheri.cap.bounds.set.i64({{.*}}, i64 8)
define i8 @unconfined_dynamic_subclaim_kept(ptr addrspace(200) %p, i64 %idx, i1 %cond) addrspace(200) {
entry:
  %parent = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 16, i64 261)
  %sub0 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %parent, i64 8, i64 261)
  %g = getelementptr inbounds nuw i8, ptr addrspace(200) %sub0, i64 %idx
  %a0 = load i8, ptr addrspace(200) %g, align 1
  br i1 %cond, label %cont, label %err
cont:
  %g8 = getelementptr inbounds nuw i8, ptr addrspace(200) %parent, i64 8
  %a1 = load i8, ptr addrspace(200) %g8, align 1
  %sum = add i8 %a0, %a1
  ret i8 %sum
err:
  ret i8 0
}

; 2c. NEGATIVE: escaping sub-claim (passed to @escape_ptr) -> MUST narrow!
; CHECK-LABEL: define void @escaping_subclaim_kept(
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 16)
; CHECK:       @llvm.cheri.cap.bounds.set.i64({{.*}}, i64 8)
define void @escaping_subclaim_kept(ptr addrspace(200) %p, i1 %cond) addrspace(200) {
entry:
  %parent = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 16, i64 261)
  %sub0 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %parent, i64 8, i64 261)
  br i1 %cond, label %cont, label %err
cont:
  call void @escape_ptr(ptr addrspace(200) %sub0)
  ret void
err:
  ret void
}

; 3a. POSITIVE: multi-block shrinking loop-carried suffix claim with direct
; constant-offset loads [0, 16) and re-narrowed exit PHI (crc32fast pattern).
; Entry narrow and exit-PHI narrow stay; in-loop suffix claim is discharged.
; CHECK-LABEL: define i8 @multiblock_suffix_direct_loads(
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %n)
; CHECK-LABEL: body:
; CHECK-NOT:   @llvm.cheri.cap.bounds.set
; CHECK-LABEL: exit:
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %ep, i64 %el)
define i8 @multiblock_suffix_direct_loads(ptr addrspace(200) %p, i64 %n) addrspace(200) {
entry:
  %init = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %n, i64 265)
  %ok = icmp ugt i64 %n, 15
  br i1 %ok, label %hdr, label %exit

hdr:
  %phi = phi ptr addrspace(200) [ %init, %entry ], [ %next, %latch ]
  %len = phi i64 [ %n, %entry ], [ %len_next, %latch ]
  %acc = phi i8 [ 0, %entry ], [ %acc1, %latch ]
  br label %body

body:
  %b0 = load i8, ptr addrspace(200) %phi, align 1
  %g15 = getelementptr inbounds nuw i8, ptr addrspace(200) %phi, i64 15
  %b15 = load i8, ptr addrspace(200) %g15, align 1
  %acc1 = xor i8 %b0, %b15
  %len_next = add i64 %len, -16
  %step = getelementptr inbounds nuw i8, ptr addrspace(200) %phi, i64 16
  %next = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %step, i64 %len_next, i64 261)
  %more = icmp ugt i64 %len_next, 15
  br i1 %more, label %latch, label %exit

latch:
  br label %hdr

exit:
  %ep = phi ptr addrspace(200) [ %init, %entry ], [ %next, %body ]
  %el = phi i64 [ %n, %entry ], [ %len_next, %body ]
  %res = phi i8 [ 0, %entry ], [ %acc1, %body ]
  %ec = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %ep, i64 %el, i64 265)
  %t = load i8, ptr addrspace(200) %ec, align 1
  %out = xor i8 %res, %t
  ret i8 %out
}

; 3b. NEGATIVE: shrinking loop-carried suffix where exit PHI escapes directly
; without re-narrowing -> suffix claim MUST NOT be discharged!
; CHECK-LABEL: define ptr addrspace(200) @multiblock_suffix_unre_narrowed_exit_kept(
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %n)
; CHECK-LABEL: body:
; CHECK:       @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %step, i64 %len_next)
define ptr addrspace(200) @multiblock_suffix_unre_narrowed_exit_kept(ptr addrspace(200) %p, i64 %n) addrspace(200) {
entry:
  %init = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %n, i64 265)
  %ok = icmp ugt i64 %n, 15
  br i1 %ok, label %hdr, label %exit

hdr:
  %phi = phi ptr addrspace(200) [ %init, %entry ], [ %next, %latch ]
  %len = phi i64 [ %n, %entry ], [ %len_next, %latch ]
  br label %body

body:
  %b0 = load i8, ptr addrspace(200) %phi, align 1
  %len_next = add i64 %len, -16
  %step = getelementptr inbounds nuw i8, ptr addrspace(200) %phi, i64 16
  %next = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %step, i64 %len_next, i64 261)
  %more = icmp ugt i64 %len_next, 15
  br i1 %more, label %latch, label %exit

latch:
  br label %hdr

exit:
  %ep = phi ptr addrspace(200) [ %init, %entry ], [ %next, %body ]
  ret ptr addrspace(200) %ep
}

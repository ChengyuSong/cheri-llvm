; [LLM-generated] Tests sound discharge of:
;   1. Non-escaping constant-size local-access claims whose same-block
;      constant-offset loads/stores cover [0, Bytes) (e.g. chunks_exact(4)).
;   2. Shrinking loop-carried suffix claims on a PHI whose entry capability is
;      already narrowed to the initial remaining length and whose other uses are
;      discharged local-access claims.
;   3. Negative cases: partial coverage, escaping pointer, dynamic GEP, and
;      external CK_Param on a function Argument must NOT be discharged.
; RUN: opt -passes=cheri-bounds-lowering -S %s | FileCheck %s

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64 immarg)
declare void @sink(ptr addrspace(200))

; Positive 1 + 2: chunks_exact(4) loop on an already-narrowed chunk.
; Entry narrows once to %n; inside the loop, neither the 4-byte chunk claim nor
; the shrinking suffix claim emits bounds.set.
; CHECK-LABEL: define i32 @chunks_exact_4(
; CHECK:       entry:
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %n)
; CHECK:       loop:
; CHECK-NOT:     bounds.set
; CHECK:       exit:
define i32 @chunks_exact_4(ptr addrspace(200) %p, i64 %n) addrspace(200) {
entry:
  %chunk = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %n, i64 261)
  br label %loop

loop:
  %cur = phi ptr addrspace(200) [ %chunk, %entry ], [ %rem_c, %loop ]
  %rem = phi i64 [ %n, %entry ], [ %rem_next, %loop ]
  %acc = phi i32 [ 0, %entry ], [ %acc_next, %loop ]
  %rem_next = add i64 %rem, -4
  %next = getelementptr inbounds nuw i8, ptr addrspace(200) %cur, i64 4
  %fst = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %cur, i64 4, i64 265)
  %rem_c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %next, i64 %rem_next, i64 261)
  %b0 = load i8, ptr addrspace(200) %fst, align 1
  %p1 = getelementptr inbounds nuw i8, ptr addrspace(200) %fst, i64 1
  %b1 = load i8, ptr addrspace(200) %p1, align 1
  %p2 = getelementptr inbounds nuw i8, ptr addrspace(200) %fst, i64 2
  %b2 = load i8, ptr addrspace(200) %p2, align 1
  %p3 = getelementptr inbounds nuw i8, ptr addrspace(200) %fst, i64 3
  %b3 = load i8, ptr addrspace(200) %p3, align 1
  %z0 = zext i8 %b0 to i32
  %z1 = zext i8 %b1 to i32
  %z2 = zext i8 %b2 to i32
  %z3 = zext i8 %b3 to i32
  %s01 = add i32 %z0, %z1
  %s23 = add i32 %z2, %z3
  %s = add i32 %s01, %s23
  %acc_next = add i32 %acc, %s
  %done = icmp eq i64 %rem_next, 0
  br i1 %done, label %exit, label %loop

exit:
  ret i32 %acc_next
}

; Negative 1: partial coverage (claims 4 bytes, only loads byte 0) -> must narrow.
; CHECK-LABEL: define i8 @partial_coverage_must_narrow(
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 4)
define i8 @partial_coverage_must_narrow(ptr addrspace(200) %p) addrspace(200) {
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 4, i64 256)
  %v = load i8, ptr addrspace(200) %c, align 1
  ret i8 %v
}

; Negative 2: escaping pointer -> must narrow.
; CHECK-LABEL: define void @escaping_must_narrow(
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 4)
define void @escaping_must_narrow(ptr addrspace(200) %p) addrspace(200) {
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 4, i64 256)
  store i32 7, ptr addrspace(200) %c, align 4
  call void @sink(ptr addrspace(200) %c)
  ret void
}

; Negative 3: dynamic GEP -> must narrow.
; CHECK-LABEL: define i8 @dynamic_gep_must_narrow(
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 4)
define i8 @dynamic_gep_must_narrow(ptr addrspace(200) %p, i64 %i) addrspace(200) {
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 4, i64 256)
  %g = getelementptr i8, ptr addrspace(200) %c, i64 %i
  %v = load i8, ptr addrspace(200) %g, align 1
  ret i8 %v
}

; Negative 4: external CK_Param on Argument -> must narrow (boundary contract).
; CHECK-LABEL: define i32 @param_arg_must_narrow(
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 4), !cheri.entry_narrow
define i32 @param_arg_must_narrow(ptr addrspace(200) "mem.span"="n=c1,esz=4,acc=r,st=assumed,org=infer" %p) addrspace(200) {
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; [LLM-generated] RUN: llc --filetype=asm -mtriple=riscv64-unknown-freebsd -target-abi=l64pc128d -mattr=+xcheri,+xcheripurecap < %s | FileCheck %s
; A volatile read of a slice reference (as in core::hint::black_box) rebuilds
; the fat pointer with llvm.cheri.cap.untagged.from.int. On RV64 the
; intermediate capability must be c128, or selection of
; llvm.cheri.cap.high.set fails.
target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

define ptr addrspace(200) @untagged_slice(i128 %v) addrspace(200) {
; CHECK-LABEL: untagged_slice:
; CHECK:       csethigh a0, a0, a1
; CHECK:       cret
  %c = call ptr addrspace(200) @llvm.cheri.cap.untagged.from.int.i128(i128 %v)
  ret ptr addrspace(200) %c
}

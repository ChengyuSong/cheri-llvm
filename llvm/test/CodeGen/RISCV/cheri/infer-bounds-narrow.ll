; [LLM-generated] Round 3 trial: an inferred C check (cheri-infer-bounds-checks)
; flowing through RISCVCheriBoundsLowering with -cheri-infer-narrow on the
; purecap target. The C compare and its "?" path stay; the table load goes
; through a csetboundsexact of 112 bytes (clamped to what the capability
; still covers). Without -cheri-infer-narrow there is no csetbounds.
; RUN: llc -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-infer-narrow < %s | FileCheck %s
; RUN: llc -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks < %s | FileCheck %s --check-prefix=OFF
; OFF-NOT: csetbounds

; CHECK-LABEL: wday:
; CHECK:         li [[SIX:a[0-9]]], 6
; CHECK-NEXT:    bgeu [[SIX]], a1, .LBB0_2
; CHECK:         cmove a0, a2
; CHECK-NEXT:    cret
; CHECK:         cincoffset a0, a0, 384
; CHECK-NEXT:    cgetlen [[L:a[0-9]]], a0
; CHECK-NEXT:    cgetoffset [[O:a[0-9]]], a0
; CHECK:         li {{a[0-9]}}, 112
; CHECK:         csetboundsexact a0, a0, {{a[0-9]}}
; CHECK:         cincoffset a0, a0, a1
; CHECK-NEXT:    clc a0, 0(a0)
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

; Like strftime %a: (w < 0 || w >= 7) ? "?" : t->wday[w], wday a 7-entry
; table of pointers at offset 384.
define ptr addrspace(200) @wday(ptr addrspace(200) %t, i32 %w, ptr addrspace(200) %q) {
entry:
  %f = getelementptr inbounds i8, ptr addrspace(200) %t, i64 384
  %c = icmp ugt i32 %w, 6
  br i1 %c, label %skip, label %ok
ok:
  %x = zext nneg i32 %w to i64
  %p = getelementptr inbounds [16 x i8], ptr addrspace(200) %f, i64 %x
  %v = load ptr addrspace(200), ptr addrspace(200) %p, align 16
  ret ptr addrspace(200) %v
skip:
  ret ptr addrspace(200) %q
}

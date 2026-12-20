; [LLM-generated] RC-53: PEI floats the emergency scavenging slot down when it
; rounds the frame up to the stack alignment. The move must keep the slot's
; own alignment. Here the outgoing argument area is 24 bytes and the frame is
; realigned to 128, so a plain move left the 16-byte capability slot at
; 24(sp), and the frame wipe's csc to it trapped (misaligned store) on QEMU.
; Found running zlib's test driver built purecap with full LTO.
; RUN: llc -mtriple=riscv64 -mattr=+xcheri,+xcheripurecap,+c,+d \
; RUN:   -target-abi l64pc128d < %s | FileCheck %s
; RUN: llc -mtriple=riscv64 -mattr=+xcheri,+xcheripurecap,+c,+d \
; RUN:   -target-abi l64pc128d -stop-after=prolog-epilog < %s \
; RUN:   | FileCheck %s --check-prefix=MIR

; CHECK-LABEL: f:
; CHECK:       andi a0, sp, -128
; CHECK:       csc zero, 32(sp)
; CHECK-NOT:   csc zero, 24(sp)
; CHECK:       cincoffset sp, s0, -496

; The scavenging slot: 16 bytes, aligned to 16, offset a multiple of 16.
; MIR-LABEL: stack:
; MIR:      - { id: 3, name: '', type: spill-slot, offset: -70240, size: 16, alignment: 16,

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @use(ptr addrspace(200))
declare void @many(i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64)

define void @f() {
  %big = alloca [70000 x i8], align 128, addrspace(200)
  call void @use(ptr addrspace(200) %big)
  call void @many(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, i64 9, i64 10, i64 11)
  ret void
}

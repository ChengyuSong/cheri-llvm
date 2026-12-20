; [LLM-generated] ABI u0.2 5.1: with -cheri-free-facts a C free() gets an
; assumed "mem.free" (origin spec), so the late stage runs the same clears as
; for a Rust dealloc: free-log record before the call, caller-saved
; capability registers zeroed after it, and a callee-saved register that still
; holds the freed pointer loses its tag (t_uaf) or is nulled when dead
; (t_consume). Off: none of these.
; RUN: llc -mtriple=riscv64 -mattr=+64bit,+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -target-abi l64pc128d -O2 -cheri-free-facts < %s | FileCheck %s
; RUN: llc -mtriple=riscv64 -mattr=+64bit,+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -target-abi l64pc128d -O2 < %s | FileCheck %s --check-prefix=OFF
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @free(ptr addrspace(200) allocptr noundef) addrspace(200) allockind("free") "alloc-family"="malloc"

; CHECK-LABEL: t_uaf:
; CHECK: __cheri_free_log4
; CHECK: ccall free
; CHECK-NEXT: cmove t0, zero
; CHECK: ccleartag s0, s0
; CHECK-NEXT: cld a0, 0(s0)
; OFF-LABEL: t_uaf:
; OFF-NOT: free_log
; OFF: ccall free
; OFF-NEXT: cld a0, 0(s0)
define i64 @t_uaf(ptr addrspace(200) %p) addrspace(200) {
  call void @free(ptr addrspace(200) %p)
  %v = load i64, ptr addrspace(200) %p
  ret i64 %v
}

; CHECK-LABEL: t_consume:
; CHECK: ccall free
; CHECK: cmove s0, zero
define i64 @t_consume(ptr addrspace(200) %b) addrspace(200) {
  %v = load i64, ptr addrspace(200) %b
  call void @free(ptr addrspace(200) %b)
  ret i64 %v
}

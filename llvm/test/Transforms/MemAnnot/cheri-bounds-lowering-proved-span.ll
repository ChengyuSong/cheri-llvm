; [LLM-generated] Proved-span narrowing rules:
;  1. External proved param span narrows (callers unknown).
;  2. Internal proved param span skips narrow when every caller passes a
;     capability already bounded to that exact extent (alloca / mem.claim).
;  3. Internal proved param span narrows when a caller passes a wider or
;     unbounded capability.
;  4. Monotone claim narrowing: an inflated second claim after a narrower claim
;     still emits csetbounds (hardware clears tag, never widens).
; RUN: opt -passes=cheri-bounds-lowering -S %s | FileCheck %s

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64 immarg)

; External function: callers unknown -> must narrow.
; CHECK-LABEL: define i8 @ext_proved_param(
; CHECK: [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 8), !cheri.entry_narrow
; CHECK: load i8, ptr addrspace(200) [[N]]
define i8 @ext_proved_param(ptr addrspace(200) "mem.span"="n=c8,esz=1,acc=r,nn,init=all,st=proved,org=type" %p) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; Internal callee whose only caller passes an exact 8-byte alloca -> skip narrow.
; CHECK-LABEL: define internal i8 @internal_proved_bounded(
; CHECK-NOT: bounds.set
; CHECK: load i8, ptr addrspace(200) %p
define internal i8 @internal_proved_bounded(ptr addrspace(200) "mem.span"="n=c8,esz=1,acc=r,nn,init=all,st=proved,org=type" %p) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

define i8 @caller_exact_alloca() addrspace(200) {
  %a = alloca [8 x i8], align 1, addrspace(200)
  %r = call addrspace(200) i8 @internal_proved_bounded(ptr addrspace(200) %a)
  ret i8 %r
}

; Internal callee whose caller passes a wider 16-byte alloca -> must narrow to 8.
; CHECK-LABEL: define internal i8 @internal_proved_wider_caller(
; CHECK: [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 8), !cheri.entry_narrow
; CHECK: load i8, ptr addrspace(200) [[N]]
define internal i8 @internal_proved_wider_caller(ptr addrspace(200) "mem.span"="n=c8,esz=1,acc=r,nn,init=all,st=proved,org=type" %p) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

define i8 @caller_wider_alloca() addrspace(200) {
  %a = alloca [16 x i8], align 1, addrspace(200)
  %r = call addrspace(200) i8 @internal_proved_wider_caller(ptr addrspace(200) %a)
  ret i8 %r
}

; Monotone narrowing: 4-byte claim followed by inflated 8-byte claim emits both
; bounds.set calls (second csetbounds cannot widen on CHERI).
; CHECK-LABEL: define i8 @monotone_inflated_claim(
; CHECK: [[C1:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %a, i64 4)
; CHECK: [[C2:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) [[C1]], i64 8)
; CHECK: load i8, ptr addrspace(200) [[C2]]
define i8 @monotone_inflated_claim() addrspace(200) {
  %a = alloca [16 x i8], align 1, addrspace(200)
  %c1 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %a, i64 4, i64 261)
  %c2 = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %c1, i64 8, i64 261)
  %v = load i8, ptr addrspace(200) %c2
  ret i8 %v
}

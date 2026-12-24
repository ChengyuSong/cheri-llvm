; [LLM-generated] Part 2: Pure-IR unsigned range & bounded loop induction proofs
; on known-size globals, allocas, and ABI-span params, strictly ignoring !range.
;
; RUN: opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-stats %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@lut256 = internal addrspace(200) constant [256 x i32] zeroinitializer, align 4
@lut16 = internal addrspace(200) constant [16 x i32] zeroinitializer, align 4

; CHECK-LABEL: define i32 @lut_zext_i8(
; CHECK: load i32, ptr addrspace(200) %p, align 4, !mem.alloc_inbounds !{{[0-9]+}}
define i32 @lut_zext_i8(i8 %b) {
entry:
  %idx = zext i8 %b to i64
  %p = getelementptr [256 x i32], ptr addrspace(200) @lut256, i64 0, i64 %idx
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; CHECK-LABEL: define i64 @alloca_and_mask(
; CHECK: load i64, ptr addrspace(200) %p, align 8, !mem.alloc_inbounds !{{[0-9]+}}
define i64 @alloca_and_mask(i64 %x) {
entry:
  %a = alloca [16 x i64], align 8, addrspace(200)
  %m = and i64 %x, 15
  %p = getelementptr [16 x i64], ptr addrspace(200) %a, i64 0, i64 %m
  %v = load i64, ptr addrspace(200) %p, align 8
  ret i64 %v
}

; CHECK-LABEL: define i32 @loop_bounded_iv(
; CHECK: load i32, ptr addrspace(200) %p, align 4, !mem.alloc_inbounds !{{[0-9]+}}
define i32 @loop_bounded_iv() {
entry:
  br label %loop
loop:
  %iv = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi i32 [ 0, %entry ], [ %sum, %loop ]
  %p = getelementptr [16 x i32], ptr addrspace(200) @lut16, i64 0, i64 %iv
  %v = load i32, ptr addrspace(200) %p, align 4
  %sum = add i32 %acc, %v
  %next = add i64 %iv, 1
  %cond = icmp ult i64 %next, 16
  br i1 %cond, label %loop, label %exit
exit:
  ret i32 %sum
}

; CHECK-LABEL: define i32 @dom_icmp_guard(
; CHECK: load i32, ptr addrspace(200) %p, align 4, !mem.alloc_inbounds !{{[0-9]+}}
define i32 @dom_icmp_guard(i64 %i) {
entry:
  %ok = icmp ult i64 %i, 16
  br i1 %ok, label %in, label %out
in:
  %p = getelementptr [16 x i32], ptr addrspace(200) @lut16, i64 0, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
out:
  ret i32 0
}

; NEGATIVE TEST: !range metadata on load MUST be strictly ignored!
; CHECK-LABEL: define i32 @neg_range_md_ignored(
; CHECK: %v = load i32, ptr addrspace(200) %p, align 4{{$}}
define i32 @neg_range_md_ignored(ptr addrspace(200) %src) {
entry:
  %r = load i32, ptr addrspace(200) %src, align 4, !range !0
  %idx = zext i32 %r to i64
  %p = getelementptr [16 x i32], ptr addrspace(200) @lut16, i64 0, i64 %idx
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

!0 = !{i32 0, i32 4}

; STATS: cheri-infer-alloc-const:{{.*}}range_proved=4

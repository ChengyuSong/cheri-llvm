; [LLM-generated] RC-65: claims an earlier run handed to llvm.mem.claim
; (!mem.claim.req) are tried again after inlining, per TU
; (cheri-safety-claims-post-inline, OptimizerEarly) and after the full-LTO
; inliner (cheri-safety-claims-lto-late, FullLinkTimeOptimizationLast). New
; over the call-site run: the visible callers of an internal function, and a
; prefix (k elements) of a proved n-element fact under a dominating checked
; k <= n. Only proved facts count; an unproven claim keeps its llvm.mem.claim.
; RUN: rm -f %t.stats %t.lto.stats %t.pipe.stats
; RUN: opt -passes=cheri-safety-claims-post-inline -cheri-invalidate-stats-out=%t.stats -S %s | FileCheck %s
; RUN: FileCheck --check-prefix=STATS %s < %t.stats
; RUN: opt -passes=cheri-safety-claims-lto-late -cheri-invalidate-stats-out=%t.lto.stats -disable-output %s
; RUN: FileCheck --check-prefix=LATE %s < %t.lto.stats
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@pool = internal addrspace(200) global [256 x i32] zeroinitializer, align 4

; Every (visible, direct) call passes a stack array of n i32: proved.
; CHECK-LABEL: define internal i32 @sum(
; CHECK-NOT: @llvm.mem.claim
; CHECK: ret
define internal i32 @sum(ptr addrspace(200) %p, i64 %n) addrspace(200) {
  %b = shl i64 %n, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

; One call passes 4 i32 for 8: not proved.
; CHECK-LABEL: define internal i32 @sum_short_callee(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define internal i32 @sum_short_callee(ptr addrspace(200) %p, i64 %n) addrspace(200) {
  %b = shl i64 %n, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

; A prefix: k <= n is checked and dominates the claim; p has a proved
; n-element span.
; CHECK-LABEL: define i32 @prefix(
; CHECK-NOT: @llvm.mem.claim
; CHECK: ret
define i32 @prefix(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=proved,org=type" %p, i64 %n, i64 %k) addrspace(200) {
entry:
  %bad = icmp ugt i64 %k, %n
  br i1 %bad, label %out, label %body
body:
  %b = shl i64 %k, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
out:
  ret i32 -1
}

; No check of k against n: not proved.
; CHECK-LABEL: define i32 @prefix_nocheck(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define i32 @prefix_nocheck(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=proved,org=type" %p, i64 %n, i64 %k) addrspace(200) {
  %b = shl i64 %k, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

; The check is on one path only (it does not dominate the claim): not proved.
; CHECK-LABEL: define i32 @prefix_side(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define i32 @prefix_side(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=proved,org=type" %p, i64 %n, i64 %k, i1 %f) addrspace(200) {
entry:
  br i1 %f, label %chk, label %join
chk:
  %bad = icmp ugt i64 %k, %n
  br i1 %bad, label %out, label %join
join:
  %b = shl i64 %k, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
out:
  ret i32 -1
}

; A checked k <= n with only an assumed n-element fact: not proved.
; CHECK-LABEL: define i32 @prefix_assumed(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define i32 @prefix_assumed(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=assumed,org=src" %p, i64 %n, i64 %k) addrspace(200) {
entry:
  %bad = icmp ugt i64 %k, %n
  br i1 %bad, label %out, label %body
body:
  %b = shl i64 %k, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
out:
  ret i32 -1
}

; A buffer the inliner exposed: the claim's pointer is the C pool (a global
; of 1024 bytes), 16 bytes claimed: proved from the object's own extent.
; CHECK-LABEL: define i32 @from_pool(
; CHECK-NOT: @llvm.mem.claim
; CHECK: ret
define i32 @from_pool() addrspace(200) {
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) @pool, i64 16, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

define i32 @main() addrspace(200) {
  %a = alloca [8 x i32], align 4, addrspace(200)
  %s = alloca [4 x i32], align 4, addrspace(200)
  %r1 = call i32 @sum(ptr addrspace(200) %a, i64 8)
  %r2 = call i32 @sum(ptr addrspace(200) %s, i64 4)
  %r3 = call i32 @sum_short_callee(ptr addrspace(200) %a, i64 8)
  %r4 = call i32 @sum_short_callee(ptr addrspace(200) %s, i64 8)
  %x = add i32 %r1, %r2
  %y = add i32 %r3, %r4
  %z = add i32 %x, %y
  ret i32 %z
}

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64) addrspace(200)

!0 = !{!"valid_slice(p, n) of sum_raw at lib.rs:1:1", i64 4, i64 4, i64 1, i64 0}

; STATS: cheri-safety-claims-post-inline: {{.*}} pending=7 proved=3 unproven=4 proved_param=1 proved_alloc=1 proved_ret=0 proved_c_contract=0 proved_caller=1 via_bound_check=1 unproven_lib=0 c_facts=0
; LATE: cheri-safety-claims-lto-late: {{.*}} pending=7 proved=3 unproven=4 proved_param=1 proved_alloc=1 proved_ret=0 proved_c_contract=1 proved_caller=0 via_bound_check=1 unproven_lib=0 c_facts=1

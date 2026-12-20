; [LLM-generated] RC-64 item 3: under full LTO, cheri-safety-claims-lto tries
; again each claim an earlier run handed to llvm.mem.claim (!mem.claim.req),
; now also from the whole-program caller contracts the C/C++ contract prover
; proves (count/extent of the caller's own parameter at every call), with
; nonnull and alignment taken from every call. A proved claim's llvm.mem.claim
; is dropped; an assumed source contract proves nothing.
; RUN: rm -f %t.stats
; RUN: opt -passes=cheri-safety-claims-lto -cheri-invalidate-stats-out=%t.stats -S %s | FileCheck %s
; RUN: FileCheck --check-prefix=STATS %s < %t.stats
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@table = internal addrspace(200) global [16 x i32] zeroinitializer, align 4

; Every call passes a buffer of n i32: proved from the C callers.
; CHECK-LABEL: @rs_sum(
; CHECK-NOT: @llvm.mem.claim
; CHECK: ret
define internal i32 @rs_sum(ptr addrspace(200) %p, i64 %n) addrspace(200) {
  %b = shl i64 %n, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

; The claim is about k, the callers' facts about n: stays.
; CHECK-LABEL: @rs_prefix(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define internal i32 @rs_prefix(ptr addrspace(200) %p, i64 %n, i64 %k) addrspace(200) {
  %b = shl i64 %k, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

; An assumed source contract (mem_contract.h) on the parameter proves nothing.
; CHECK-LABEL: @assumed_only(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define i32 @assumed_only(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=assumed,org=src" %p, i64 %n) addrspace(200) {
  %b = shl i64 %n, 2
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %b, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

; An assumed C source contract (mem_contract.h) every call meets: upgraded to
; proved (origin: caller). assumed_only's (external, callers unseen) is not.
; CHECK-LABEL: define internal i32 @c_mean(
; CHECK-SAME: "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=proved,org=caller"
define internal i32 @c_mean(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=assumed,org=src" %p, i64 %n) addrspace(200) {
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; Too short a buffer at one call: stays assumed.
; CHECK-LABEL: define internal i32 @c_short(
; CHECK-SAME: st=assumed,org=src
define internal i32 @c_short(ptr addrspace(200) "mem.span"="n=a1,esz=4,acc=r,nn,al=4,st=assumed,org=src" %p, i64 %n) addrspace(200) {
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

define i32 @c_main(i64 %k) addrspace(200) {
  %a = alloca [8 x i32], align 4, addrspace(200)
  %c = alloca [10 x i32], align 4, addrspace(200)
  %r1 = call i32 @rs_sum(ptr addrspace(200) %a, i64 8)
  %r2 = call i32 @rs_sum(ptr addrspace(200) @table, i64 16)
  %r3 = call i32 @rs_prefix(ptr addrspace(200) %c, i64 10, i64 %k)
  %m1 = call i32 @c_mean(ptr addrspace(200) %a, i64 8)
  %m2 = call i32 @c_short(ptr addrspace(200) %a, i64 9)
  %s1 = add i32 %r1, %r2
  %s2 = add i32 %s1, %r3
  ret i32 %s2
}

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64) addrspace(200)

!0 = !{!"valid_slice(p, n) of sum_raw at lib.rs:1:1", i64 4, i64 4, i64 1, i64 0}

; STATS: cheri-contract-upgrades: {{.*}} assumed=3 upgraded=1 c_facts=1
; STATS: cheri-safety-claims-lto: {{.*}} pending=3 proved=1 unproven=2 proved_param=0 proved_alloc=0 proved_ret=0 proved_c_contract=1 proved_caller=0 via_bound_check=0 unproven_lib=0 c_facts=1

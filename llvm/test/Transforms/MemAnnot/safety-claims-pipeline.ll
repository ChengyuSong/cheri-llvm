; [LLM-generated] RC-65: the re-proof runs in both pipelines after the
; inliner. The claim's pointer comes from an internal function returning the
; pool: unknown before inlining, the pool (1024 bytes) after it.
; REQUIRES: riscv-registered-target
; RUN: rm -f %t.o2 %t.lto %t.o0
; RUN: opt -mattr=+xcheri,+xcheripurecap -target-abi l64pc128d -passes='default<O2>' -cheri-invalidate-stats-out=%t.o2 -S %s | FileCheck --check-prefix=IR %s
; RUN: FileCheck --check-prefix=O2 %s < %t.o2
; RUN: opt -mattr=+xcheri,+xcheripurecap -target-abi l64pc128d -passes='lto<O2>' -cheri-invalidate-stats-out=%t.lto -S %s | FileCheck --check-prefix=IR %s
; RUN: FileCheck --check-prefix=LTO %s < %t.lto
; RUN: opt -mattr=+xcheri,+xcheripurecap -target-abi l64pc128d -passes='default<O0>' -cheri-invalidate-stats-out=%t.o0 -S %s | FileCheck --check-prefix=O0IR %s
; RUN: not grep cheri-safety-claims %t.o0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@pool = internal addrspace(200) global [256 x i32] zeroinitializer, align 4

define internal ptr addrspace(200) @get() addrspace(200) {
  ret ptr addrspace(200) @pool
}

; IR-LABEL: define {{.*}}i32 @use(
; IR-NOT: @llvm.mem.claim
; IR: ret
; O0IR-LABEL: define i32 @use(
; O0IR: @llvm.mem.claim
define i32 @use() addrspace(200) {
  %p = call ptr addrspace(200) @get()
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 16, i64 265), !mem.claim.req !0
  %v = load i32, ptr addrspace(200) %c, align 4
  ret i32 %v
}

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64) addrspace(200)

!0 = !{!"valid_slice(p, n) of sum_raw at lib.rs:1:1", i64 4, i64 4, i64 1, i64 0}

; O2: cheri-safety-claims-post-inline: {{.*}} pending=1 proved=1 unproven=0 proved_param=0 proved_alloc=1
; LTO: cheri-safety-claims-lto: {{.*}} pending=1 proved=0 unproven=1
; LTO: cheri-safety-claims-lto-late: {{.*}} pending=1 proved=1 unproven=0 proved_param=0 proved_alloc=1

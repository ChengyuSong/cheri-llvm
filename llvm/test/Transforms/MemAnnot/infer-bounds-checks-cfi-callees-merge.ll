; [LLM-generated] RC-51: !cheri.cfi.callees (the targets a lowered CFI check
; allows at a call) is not kept by LLVM when calls are merged. SimplifyCFG
; sinks the two calls below into one, whose callee may be either %f or %g:
; the merged call keeps no set (the contract pass then treats it as unchecked)
; rather than one that misses targets. This holds for a set that only one of
; the calls has, for two different sets, or for two equal sets.
; RUN: opt -S -passes='simplifycfg<sink-common-insts>' < %s | FileCheck %s
; RUN: sed -e 's/void %g(i32 1)$/&, !cheri.cfi.callees !1/' %s | opt -S -passes='simplifycfg<sink-common-insts>' | FileCheck %s
; RUN: sed -e 's/void %g(i32 1)$/&, !cheri.cfi.callees !0/' %s | opt -S -passes='simplifycfg<sink-common-insts>' | FileCheck %s

; CHECK-LABEL: define void @merge(
; CHECK: call addrspace(200) void %{{.*}}(i32 1){{$}}
; CHECK-NOT: call addrspace(200) void
; CHECK: ret void

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

define internal void @fa(i32 %x) addrspace(200) {
  ret void
}

define internal void @fb(i32 %x) addrspace(200) {
  ret void
}

define void @merge(i1 %c, ptr addrspace(200) %f, ptr addrspace(200) %g) addrspace(200) {
entry:
  br i1 %c, label %a, label %b
a:
  call addrspace(200) void %f(i32 1), !cheri.cfi.callees !0
  br label %j
b:
  call addrspace(200) void %g(i32 1)
  br label %j
j:
  ret void
}

!0 = !{ptr addrspace(200) @fa}
!1 = !{ptr addrspace(200) @fb}

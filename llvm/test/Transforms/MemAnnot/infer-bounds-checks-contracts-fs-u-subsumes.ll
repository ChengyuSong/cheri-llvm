; [LLM-generated] RC-38: in the field-sensitive points-to, a set that holds
; the unknown location drops the escaped functions and constant objects in it
; (-cheri-contract-fs-u-subsumes, on by default with -cheri-contract-devirt
; since RC-38; =false turns it off). Unknown already stands for every escaped
; object. Here %p is @vt (escaped, constant) or a pointer from outside. With
; =false the store through %p also writes the outside value into @vt, and the
; call through @vt[0] is open. By default @vt is dropped from %p's set: a store
; into a constant object would be UB, so the store only reaches outside
; memory, and the call is resolved to @fa.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-fs-u-subsumes=false -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ON
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-fs-u-subsumes=true -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ON

; OFF: cheri-contract-trace: open icall {{.*}} at main []
; OFF: icalls_resolved=0 icalls_open=1
; ON: cheri-contract-trace: resolved main [] -> fa{{$}}
; ON: icalls_resolved=1 icalls_open=0

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@cnt = internal addrspace(200) global i64 0, align 8
@vt = internal addrspace(200) constant [1 x ptr addrspace(200)] [ptr addrspace(200) @fa], align 16

declare void @ext_take(ptr addrspace(200))
declare ptr addrspace(200) @ext_get()

define internal void @fa(ptr addrspace(200) %p) {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  ; @vt escapes; %p is either @vt or a pointer from outside
  call void @ext_take(ptr addrspace(200) @vt)
  %u = call ptr addrspace(200) @ext_get()
  %c = icmp eq i32 %argc, 1
  %p = select i1 %c, ptr addrspace(200) @vt, ptr addrspace(200) %u
  ; a store through %p: into @vt it would be UB, so it goes to outside memory
  store ptr addrspace(200) %u, ptr addrspace(200) %p, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) @vt, align 16
  call void %f(ptr addrspace(200) null)
  ret i32 0
}

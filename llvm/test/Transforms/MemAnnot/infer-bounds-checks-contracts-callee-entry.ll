; [LLM-generated] RC-40: -cheri-contract-callee-entry reads the callee value of
; an indirect call as the function entries it may hold. A data object in its
; points-to set is dropped (a capability without execute permission traps when
; called; undefined in C), and a function at an unknown offset counts as the
; function (a sentry cannot be offset; any other offset traps). Without the
; flag both calls below are open: %f may be @dg (data) and %g is @fb at an
; unknown offset. With it they resolve to @fa and @fb, and @fb's body is bound
; at the call (before, it ran nowhere in the model although it may be called).
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-callee-entry -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ON
; RC-51: only a capability callee is read this way. Without CHERI (no
; capability in the datalayout) a code pointer may be a data address or point
; into a function, so the same module with integer pointers stays open.
; RUN: sed -e 's/ addrspace(200)//g' -e 's/^target datalayout.*/target datalayout = "e-m:e-p:64:64-i64:64-i128:128-n32:64-S128"/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-callee-entry -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=OFF

; OFF-DAG: cheri-contract-trace: open icall {{.*}} at main []
; OFF: icalls_resolved=0 icalls_open=2
; ON-DAG: cheri-contract-trace: resolved main [] -> fa{{$}}
; ON-DAG: cheri-contract-trace: resolved main [] -> fb{{$}}
; ON: icalls_resolved=2 icalls_open=0

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@cnt = internal addrspace(200) global i64 0, align 8
@dg = internal addrspace(200) global [4 x i64] zeroinitializer, align 16

define internal void @fa(ptr addrspace(200) %p) {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}

define internal void @fb(ptr addrspace(200) %p) {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  %c = icmp eq i32 %argc, 1
  ; @fa or a data object: calling @dg traps
  %f = select i1 %c, ptr addrspace(200) @fa, ptr addrspace(200) @dg
  call void %f(ptr addrspace(200) null)
  ; @fb at an unknown offset: only offset 0 can be called
  %i = sext i32 %argc to i64
  %g = getelementptr i8, ptr addrspace(200) @fb, i64 %i
  call void %g(ptr addrspace(200) null)
  ret i32 0
}

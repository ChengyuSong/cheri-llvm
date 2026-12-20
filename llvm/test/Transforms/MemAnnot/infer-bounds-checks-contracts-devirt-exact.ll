; [LLM-generated] RC-51: -cheri-contract-devirt reads only definitions the
; program is sure to run. main makes two indirect calls: one through the
; constant @tbl (holds @fa) and one through the pointer @get returns (@fb).
; - pos: @tbl is an internal constant and @get an internal function: both
;   calls resolve.
; - a weak (or externally_initialized) constant may hold another value at run
;   time (another definition wins at link time, or the loader writes it), so its
;   initializer is not read: the call through @tbl is open.
; - a linkonce_odr (or weak) @get may be replaced at link time by another
;   definition (not exact, LLVM's derefinement), so its body is not read: the
;   call through what it returns is open.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=POS
; RUN: sed -e 's/^@tbl = internal/@tbl = weak/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=WEAKG
; RUN: sed -e 's/^@tbl = internal addrspace(200)/@tbl = internal addrspace(200) externally_initialized/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=WEAKG
; RUN: sed -e 's/^define internal ptr addrspace(200) @get/define linkonce_odr ptr addrspace(200) @get/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=ODR
; RUN: sed -e 's/^define internal ptr addrspace(200) @get/define weak ptr addrspace(200) @get/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=ODR

; POS-DAG: cheri-contract-trace: resolved main [] -> fa{{$}}
; POS-DAG: cheri-contract-trace: resolved main [] -> fb{{$}}
; POS: icalls_resolved=2 icalls_open=0
; WEAKG-DAG: cheri-contract-trace: open icall {{.*}} at main []
; WEAKG-DAG: cheri-contract-trace: resolved main [] -> fb{{$}}
; WEAKG: icalls_resolved=1 icalls_open=1
; ODR-DAG: cheri-contract-trace: resolved main [] -> fa{{$}}
; ODR-DAG: cheri-contract-trace: open icall {{.*}} at main []
; ODR: icalls_resolved=1 icalls_open=1

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@cnt = internal addrspace(200) global i64 0, align 8
@tbl = internal addrspace(200) constant ptr addrspace(200) @fa, align 16

define internal void @fa(ptr addrspace(200) %p) {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}

define internal void @fb(ptr addrspace(200) %p) {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}

define internal ptr addrspace(200) @get() {
  ret ptr addrspace(200) @fb
}

define i32 @main() {
  %f = load ptr addrspace(200), ptr addrspace(200) @tbl, align 16
  call void %f(ptr addrspace(200) null)
  %g = call ptr addrspace(200) @get()
  call void %g(ptr addrspace(200) null)
  ret i32 0
}

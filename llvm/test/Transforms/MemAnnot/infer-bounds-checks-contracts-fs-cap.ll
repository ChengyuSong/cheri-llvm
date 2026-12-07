; [LLM-generated] RC-37: a field-sensitive points-to set with more than N
; locations falls back to unknown (-cheri-contract-fs-cap=N, with
; -cheri-contract-devirt; RC-38: default 128, 0 turns it off). The stack and heap objects in it
; escape, exactly as if unseen code could reach them, and then fold into
; the unknown location; globals, constants and functions stay as they are.
; - heap3: the callee is loaded from one of three heap objects. Cap 2: the
;   three objects escape and the call is open (sound). Cap 3: resolved.
; - glob3: the same through three globals: resolved with cap 2 as well.
; - default (128) and 0: both resolved; the cap stats are printed only when
;   the option is given.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-fs-cap=0 -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=CAP0
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-fs-cap=2 -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=CAP2
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-fs-cap=3 -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=CAP3

; OFF-DAG: cheri-contract-trace: resolved heap3 [entry] -> fa fb{{$}}
; OFF-DAG: cheri-contract-trace: resolved glob3 [entry] -> fa fb{{$}}
; OFF: icalls_resolved=2 icalls_open=0
; OFF-NOT: fs_cap_sets

; CAP0-DAG: cheri-contract-trace: resolved heap3 [entry] -> fa fb{{$}}
; CAP0-DAG: cheri-contract-trace: resolved glob3 [entry] -> fa fb{{$}}
; CAP0: icalls_resolved=2 icalls_open=0
; CAP0-NOT: fs_cap_sets

; CAP2-DAG: cheri-contract-trace: open icall {{.*}} at heap3 [entry]
; CAP2-DAG: cheri-contract-trace: resolved glob3 [entry] -> fa fb{{$}}
; CAP2-NOT: resolved heap3
; CAP2: icalls_resolved=1 icalls_open=1 fs_cap_sets=1 fs_cap_escaped=3

; CAP3-DAG: cheri-contract-trace: resolved heap3 [entry] -> fa fb{{$}}
; CAP3-DAG: cheri-contract-trace: resolved glob3 [entry] -> fa fb{{$}}
; CAP3: icalls_resolved=2 icalls_open=0 fs_cap_sets=0 fs_cap_escaped=0

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@cnt = internal addrspace(200) global i64 0, align 8
@g1 = internal addrspace(200) global ptr addrspace(200) @fa, align 16
@g2 = internal addrspace(200) global ptr addrspace(200) @fb, align 16
@g3 = internal addrspace(200) global ptr addrspace(200) @fa, align 16

declare ptr addrspace(200) @malloc(i64) allocsize(0)

define internal void @fa(ptr addrspace(200) %p) {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @fb(ptr addrspace(200) %p) {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}

; one of three heap objects
define internal void @heap3(i32 %k) noinline {
entry:
  %a = call ptr addrspace(200) @malloc(i64 16)
  store ptr addrspace(200) @fa, ptr addrspace(200) %a, align 16
  %b = call ptr addrspace(200) @malloc(i64 16)
  store ptr addrspace(200) @fb, ptr addrspace(200) %b, align 16
  %c = call ptr addrspace(200) @malloc(i64 16)
  store ptr addrspace(200) @fa, ptr addrspace(200) %c, align 16
  %k1 = icmp eq i32 %k, 1
  %ab = select i1 %k1, ptr addrspace(200) %a, ptr addrspace(200) %b
  %k2 = icmp eq i32 %k, 2
  %o = select i1 %k2, ptr addrspace(200) %c, ptr addrspace(200) %ab
  %f = load ptr addrspace(200), ptr addrspace(200) %o, align 16
  call void %f(ptr addrspace(200) null)
  ret void
}

; one of three globals
define internal void @glob3(i32 %k) noinline {
entry:
  %k1 = icmp eq i32 %k, 1
  %ab = select i1 %k1, ptr addrspace(200) @g1, ptr addrspace(200) @g2
  %k2 = icmp eq i32 %k, 2
  %o = select i1 %k2, ptr addrspace(200) @g3, ptr addrspace(200) %ab
  %f = load ptr addrspace(200), ptr addrspace(200) %o, align 16
  call void %f(ptr addrspace(200) null)
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  call void @heap3(i32 %argc)
  call void @glob3(i32 %argc)
  ret i32 0
}

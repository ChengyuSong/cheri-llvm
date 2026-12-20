; [LLM-generated] RC-37: per-call-site heap objects for allocator wrappers in
; the field-sensitive points-to (-cheri-contract-heap-context, off by
; default; with -cheri-contract-devirt). A wrapper is found from the IR: it
; returns one fresh allocation (or null), from an allocation call or a call
; of another wrapper, not in a loop, and uses it only as an address, in
; compares, or as the result. Each call of a wrapper then names its own copy
; of the wrapper's object.
; - case_mk: two objects from @mk hold @fa and @fb; the call through the
;   first is resolved to @fa only with the switch (fa fb without).
; - case_mk2: the same through @mk2, a wrapper of @mk.
; - case_keep: @mkkeep also stores the allocation in @keep: not a wrapper,
;   fa fb either way.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-heap-context -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ON

; OFF-NOT: alloc wrapper
; OFF-DAG: cheri-contract-trace: resolved case_mk [] -> fa fb{{$}}
; OFF-DAG: cheri-contract-trace: resolved case_mk2 [] -> fa fb{{$}}
; OFF-DAG: cheri-contract-trace: resolved case_keep [] -> fa fb{{$}}
; OFF: icalls_resolved=3 icalls_open=0
; OFF-NOT: fs_alloc_wrappers

; ON-DAG: cheri-contract-trace: alloc wrapper mk site mk [entry]
; ON-DAG: cheri-contract-trace: alloc wrapper mk2 site mk2 []
; ON-NOT: alloc wrapper mkkeep
; ON-DAG: cheri-contract-trace: resolved case_mk [] -> fa{{$}}
; ON-DAG: cheri-contract-trace: resolved case_mk2 [] -> fa{{$}}
; ON-DAG: cheri-contract-trace: resolved case_keep [] -> fa fb{{$}}
; ON: icalls_resolved=3 icalls_open=0 fs_alloc_wrappers=2 fs_heap_copies=5

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@cnt = internal addrspace(200) global i64 0, align 8
@keep = internal addrspace(200) global ptr addrspace(200) null, align 16

declare ptr addrspace(200) @malloc(i64) allocsize(0)

define internal void @fa(ptr addrspace(200) %p) {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @fb(ptr addrspace(200) %p) {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}

; an allocator wrapper: returns one fresh, zeroed allocation (or null)
define internal ptr addrspace(200) @mk(i64 %n) noinline {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %z = icmp eq ptr addrspace(200) %p, null
  br i1 %z, label %out, label %init
init:
  store ptr addrspace(200) null, ptr addrspace(200) %p, align 16
  br label %out
out:
  %r = phi ptr addrspace(200) [ null, %entry ], [ %p, %init ]
  ret ptr addrspace(200) %r
}

; a wrapper of the wrapper
define internal ptr addrspace(200) @mk2() noinline {
  %p = call ptr addrspace(200) @mk(i64 32)
  ret ptr addrspace(200) %p
}

; not a wrapper: it also keeps the allocation in @keep
define internal ptr addrspace(200) @mkkeep() noinline {
  %p = call ptr addrspace(200) @malloc(i64 32)
  store ptr addrspace(200) %p, ptr addrspace(200) @keep, align 16
  ret ptr addrspace(200) %p
}

define internal void @case_mk() noinline {
  %a = call ptr addrspace(200) @mk(i64 32)
  store ptr addrspace(200) @fa, ptr addrspace(200) %a, align 16
  %b = call ptr addrspace(200) @mk(i64 32)
  store ptr addrspace(200) @fb, ptr addrspace(200) %b, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) %a, align 16
  call void %f(ptr addrspace(200) %a)
  ret void
}

define internal void @case_mk2() noinline {
  %c = call ptr addrspace(200) @mk2()
  store ptr addrspace(200) @fa, ptr addrspace(200) %c, align 16
  %d = call ptr addrspace(200) @mk2()
  store ptr addrspace(200) @fb, ptr addrspace(200) %d, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) %c, align 16
  call void %f(ptr addrspace(200) %c)
  ret void
}

define internal void @case_keep() noinline {
  %e = call ptr addrspace(200) @mkkeep()
  store ptr addrspace(200) @fa, ptr addrspace(200) %e, align 16
  %g = call ptr addrspace(200) @mkkeep()
  store ptr addrspace(200) @fb, ptr addrspace(200) %g, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) %e, align 16
  call void %f(ptr addrspace(200) %e)
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  call void @case_mk()
  call void @case_mk2()
  call void @case_keep()
  ret i32 0
}

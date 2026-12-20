; [LLM-generated] RC-43: -cheri-contract-escape-narrow (with
; -cheri-contract-devirt) tightens the field-sensitive points-to solve:
; - a write into a constant global after its initializer is dropped (a store
;   to a constant is undefined): @tbl keeps @fa only, so the call through it
;   resolves to @fa (without the flag, also to the @fb stored through %p);
; - a callee loaded from a receiver's vtable (*(*p + K)) or from the
;   receiver itself (obj->fn(obj): *(p + K)) is bound only with receiver
;   locations whose fields can yield it: @ha runs on @oa only and @hc on @da
;   only, so the calls in them resolve to @ga and @gc (without the flag, also
;   to @gb and @gd);
; - a virtual call that lost its CFI callee metadata (a phi of guarded vtable
;   pointers) is resolved from the guards: each value's address equals
;   @va + 16 on an edge that dominates its phi use, so the call reads @va's
;   entry at 16, @hb. In @sunk2 one value has no guard: the call stays open.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-escape-narrow -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ON

; OFF-DAG: cheri-contract-trace: resolved main [] -> fa fb{{$}}
; OFF-DAG: cheri-contract-trace: resolved ha [] -> ga gb{{$}}
; OFF-DAG: cheri-contract-trace: resolved hc [] -> gc gd{{$}}
; OFF-DAG: cheri-contract-trace: open icall {{.*}} at sunk [join] in sunk:
; OFF-DAG: cheri-contract-trace: open icall {{.*}} at sunk2 [join] in sunk2:
; OFF: icalls_resolved=5 icalls_open=2
; OFF-NOT: icalls_guarded
; ON-DAG: cheri-contract-trace: resolved main [] -> fa{{$}}
; ON-DAG: cheri-contract-trace: resolved main [] -> ha hb{{$}}
; ON-DAG: cheri-contract-trace: resolved main [] -> hc hd{{$}}
; ON-DAG: cheri-contract-trace: resolved ha [] -> ga{{$}}
; ON-DAG: cheri-contract-trace: resolved hc [] -> gc{{$}}
; ON-DAG: cheri-contract-trace: resolved sunk [join] -> hb{{$}}
; ON-DAG: cheri-contract-trace: open icall {{.*}} at sunk2 [join] in sunk2:
; ON: icalls_resolved=6 icalls_open=1 fs_recv_narrowed=2 icalls_guarded=1

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@cnt = internal addrspace(200) global i64 0, align 8
; a constant table and a writable one
@tbl = internal addrspace(200) constant [1 x ptr addrspace(200)] [ptr addrspace(200) @fa], align 16
@wtbl = internal addrspace(200) global [1 x ptr addrspace(200)] zeroinitializer, align 16
; vtables and objects (the vptr at offset 0, a function pointer at 16)
@va = internal addrspace(200) constant [2 x ptr addrspace(200)] [ptr addrspace(200) @ha, ptr addrspace(200) @hb], align 16
@vb = internal addrspace(200) constant [2 x ptr addrspace(200)] [ptr addrspace(200) @hb, ptr addrspace(200) @ha], align 16
@oa = internal addrspace(200) global { ptr addrspace(200), ptr addrspace(200) } { ptr addrspace(200) @va, ptr addrspace(200) @ga }, align 16
@ob = internal addrspace(200) global { ptr addrspace(200), ptr addrspace(200) } { ptr addrspace(200) @vb, ptr addrspace(200) @gb }, align 16
; C objects with their own function pointer at 0
@da = internal addrspace(200) global { ptr addrspace(200), ptr addrspace(200) } { ptr addrspace(200) @hc, ptr addrspace(200) @gc }, align 16
@db = internal addrspace(200) global { ptr addrspace(200), ptr addrspace(200) } { ptr addrspace(200) @hd, ptr addrspace(200) @gd }, align 16

define internal void @fa() {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @fb() {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @ga() {
  store i64 3, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @gb() {
  store i64 4, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @gc() {
  store i64 5, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @gd() {
  store i64 6, ptr addrspace(200) @cnt, align 8
  ret void
}

; virtual: the callee at slot 0 of the receiver's vtable; calls the
; function pointer at 16 of its receiver
define internal void @ha(ptr addrspace(200) %this) {
  %q = getelementptr inbounds i8, ptr addrspace(200) %this, i64 16
  %g = load ptr addrspace(200), ptr addrspace(200) %q, align 16
  call void %g()
  ret void
}
define internal void @hb(ptr addrspace(200) %this) {
  ret void
}
; C-style: obj->fn(obj); calls the function pointer at 16 of obj
define internal void @hc(ptr addrspace(200) %obj) {
  %q = getelementptr inbounds i8, ptr addrspace(200) %obj, i64 16
  %g = load ptr addrspace(200), ptr addrspace(200) %q, align 16
  call void %g()
  ret void
}
define internal void @hd(ptr addrspace(200) %obj) {
  ret void
}

; a virtual call sunk below two CFI guards: the vtable pointer is a phi of
; values whose addresses equal @va + 16
define internal void @sunk(ptr addrspace(200) %o1, ptr addrspace(200) %o2, i1 %c) {
entry:
  br i1 %c, label %l1, label %l2
l1:
  %v1 = load ptr addrspace(200), ptr addrspace(200) %o1, align 16
  %a1 = ptrtoaddr ptr addrspace(200) %v1 to i64
  %e1 = icmp eq i64 %a1, ptrtoaddr (ptr addrspace(200) getelementptr (i8, ptr addrspace(200) @va, i64 16) to i64), !cheri.cfi.guard !0
  br i1 %e1, label %join, label %trap
l2:
  %v2 = load ptr addrspace(200), ptr addrspace(200) %o2, align 16
  %a2 = ptrtoaddr ptr addrspace(200) %v2 to i64
  %e2 = icmp eq i64 %a2, ptrtoaddr (ptr addrspace(200) getelementptr (i8, ptr addrspace(200) @va, i64 16) to i64), !cheri.cfi.guard !0
  br i1 %e2, label %join, label %trap
trap:
  call void @llvm.trap()
  unreachable
join:
  %v = phi ptr addrspace(200) [ %v1, %l1 ], [ %v2, %l2 ]
  %o = phi ptr addrspace(200) [ %o1, %l1 ], [ %o2, %l2 ]
  %fn = load ptr addrspace(200), ptr addrspace(200) %v, align 16
  call void %fn(ptr addrspace(200) %o)
  ret void
}

; only the first value is guarded
define internal void @sunk2(ptr addrspace(200) %o1, ptr addrspace(200) %o2, i1 %c) {
entry:
  br i1 %c, label %l1, label %l2
l1:
  %v1 = load ptr addrspace(200), ptr addrspace(200) %o1, align 16
  %a1 = ptrtoaddr ptr addrspace(200) %v1 to i64
  %e1 = icmp ne i64 %a1, ptrtoaddr (ptr addrspace(200) getelementptr (i8, ptr addrspace(200) @va, i64 16) to i64), !cheri.cfi.guard !0
  br i1 %e1, label %trap, label %join
l2:
  %v2 = load ptr addrspace(200), ptr addrspace(200) %o2, align 16
  br label %join
trap:
  call void @llvm.trap()
  unreachable
join:
  %v = phi ptr addrspace(200) [ %v1, %l1 ], [ %v2, %l2 ]
  %o = phi ptr addrspace(200) [ %o1, %l1 ], [ %o2, %l2 ]
  %fn = load ptr addrspace(200), ptr addrspace(200) %v, align 16
  call void %fn(ptr addrspace(200) %o)
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  %c = icmp eq i32 %argc, 1
  ; a store that may hit the constant table (undefined if it does)
  %p = select i1 %c, ptr addrspace(200) @tbl, ptr addrspace(200) @wtbl
  store ptr addrspace(200) @fb, ptr addrspace(200) %p, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) @tbl, align 16
  call void %f()
  ; a virtual call on @oa or @ob: @ha only runs on @oa
  %r = select i1 %c, ptr addrspace(200) @oa, ptr addrspace(200) @ob
  %vp = load ptr addrspace(200), ptr addrspace(200) %r, align 16
  %vf = load ptr addrspace(200), ptr addrspace(200) %vp, align 16
  call void %vf(ptr addrspace(200) %r)
  ; obj->fn(obj) on @da or @db: @hc only runs on @da
  %d = select i1 %c, ptr addrspace(200) @da, ptr addrspace(200) @db
  %df = load ptr addrspace(200), ptr addrspace(200) %d, align 16
  call void %df(ptr addrspace(200) %d)
  ; the sunk call on objects from unseen code
  call void @sunk(ptr addrspace(200) %argv, ptr addrspace(200) %argv, i1 %c)
  call void @sunk2(ptr addrspace(200) %argv, ptr addrspace(200) %argv, i1 %c)
  ret i32 0
}

declare void @llvm.trap()

!0 = !{}

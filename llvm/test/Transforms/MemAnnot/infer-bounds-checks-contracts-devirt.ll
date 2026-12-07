; [LLM-generated] Round 13: indirect (virtual) calls resolved from the linked IR
; (-cheri-contract-devirt). The read of V's (b, e) pair in v_front comes after
; @extra makes a virtual call through @obj's vptr, passing V.
; @obj = { vptr, other }: setup stores the vptr (into the internal constant
; vtable @vt) and, in the other field, a pointer returned by outside code.
; A field-insensitive points-to merges the vtable slot with that unseen pointer,
; so the call is open and the read is refused. The field-sensitive points-to
; keeps the vptr cell apart: the call resolves to @vf_note (writes @cnt only).
; - pos: resolved, the pair is proven (only with -cheri-contract-devirt).
; - escaped: @obj is handed to outside code before the call, which may rewrite
;   its vptr: the call stays open and the read is refused.
; - switch off: identical to r12 (refused).
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/obj.ll %t/pos.ll > %t/pos.all.ll
; RUN: cat %t/lib.ll %t/obj.ll %t/esc.ll > %t/esc.all.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=POS
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/pos.all.ll 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/esc.all.ll 2>&1 | FileCheck %s --check-prefix=ESC
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-infer-narrow < %t/pos.all.ll | opt -passes=verify -disable-output

; POS: PROVED read end pair esz=4 at v_front [entry] (+16)
; POS: resolved extra [] -> vf_note
; POS: demand_proved=3 {{.*}} icalls_resolved=1 icalls_open=0
; POS: matched=1 {{.*}} order_contract=1

; OFF: REFUSED read end pair esz=1 at v_front [entry] (+16): bodyless call may write the escaped object: indirect in extra []
; OFF-NOT: PROVED read end pair
; OFF: demand_proved=0
; OFF: matched=0

; ESC: REFUSED read end pair esz=1 at v_front [entry] (+16): bodyless call may write the escaped object: indirect in extra []
; ESC-NOT: PROVED read end pair
; ESC: open indirect calls: 1 callee value may come from unseen code {{.*}}@obj [{{.*}}call ext_take at setup
; ESC: demand_proved=0 {{.*}} icalls_resolved=0 icalls_open=1
; ESC: matched=0

;--- lib.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@gp = internal addrspace(200) global ptr addrspace(200) null, align 16
@cnt = internal addrspace(200) global i64 0, align 8

declare ptr addrspace(200) @malloc(i64) allocsize(0)
declare void @llvm.trap()
declare void @ext_take(ptr addrspace(200))
declare ptr addrspace(200) @ext_get()

; struct V { int *b; int *e; int *cap; } (fields 0, 16, 32)
define internal void @v_init(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  %cp = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  store ptr addrspace(200) %e, ptr addrspace(200) %cp, align 16, !tbaa !13
  ret void
}

; An out-of-line call while V is torn (b new, e old); it writes other memory.
define internal void @note() {
  %c = load i64, ptr addrspace(200) @cnt, align 8
  %c1 = add i64 %c, 1
  store i64 %c1, ptr addrspace(200) @cnt, align 8
  ret void
}

; Transient inconsistency, restored before any read.
define internal void @v_reset(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  call void @note()
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  %cp = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  store ptr addrspace(200) %e, ptr addrspace(200) %cp, align 16, !tbaa !13
  ret void
}

define internal i32 @v_front(ptr addrspace(200) %v) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !9
  %c = icmp eq ptr addrspace(200) %b, %e
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
entry:
  %v = alloca [48 x i8], align 16, addrspace(200)
  %n = zext i32 %argc to i64
  call void @setup(ptr addrspace(200) %v)
  call void @v_init(ptr addrspace(200) %v, i64 %n)
  call void @v_reset(ptr addrspace(200) %v, i64 %n)
  call void @extra(ptr addrspace(200) %v, i64 %n)
  %r = call i32 @v_front(ptr addrspace(200) %v)
  ret i32 %r
}

!0 = !{!"Simple C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!7 = !{!"V", !2, i64 0, !2, i64 16, !2, i64 32}
!8 = !{!7, !2, i64 0}
!9 = !{!7, !2, i64 16}
!13 = !{!7, !2, i64 32}
!11 = !{!"int", !1, i64 0}
!10 = !{!11, !11, i64 0}
;--- obj.ll
; vtable: offset-to-top, RTTI, then the two virtual slots (16 bytes each)
@vt = internal unnamed_addr addrspace(200) constant { [4 x ptr addrspace(200)] } { [4 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) null, ptr addrspace(200) @vf_note, ptr addrspace(200) @vf_other] }, align 16
@obj = internal addrspace(200) global [32 x i8] zeroinitializer, align 16

define internal void @vf_note(ptr addrspace(200) %this, ptr addrspace(200) %v) {
  %c = load i64, ptr addrspace(200) @cnt, align 8
  %c1 = add i64 %c, 1
  store i64 %c1, ptr addrspace(200) @cnt, align 8
  ret void
}
; never installed in a reachable vptr slot read: overwrites V.e
define internal void @vf_other(ptr addrspace(200) %this, ptr addrspace(200) %v) {
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) null, ptr addrspace(200) %ep, align 16
  ret void
}
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
  %vp = load ptr addrspace(200), ptr addrspace(200) @obj, align 16
  %f = load ptr addrspace(200), ptr addrspace(200) %vp, align 16
  call void %f(ptr addrspace(200) @obj, ptr addrspace(200) %v)
  ret void
}
;--- pos.ll
define internal void @setup(ptr addrspace(200) %v) {
  store ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt, i64 32), ptr addrspace(200) @obj, align 16
  %u = call ptr addrspace(200) @ext_get()
  %o1 = getelementptr inbounds i8, ptr addrspace(200) @obj, i64 16
  store ptr addrspace(200) %u, ptr addrspace(200) %o1, align 16
  ret void
}
;--- esc.ll
define internal void @setup(ptr addrspace(200) %v) {
  store ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt, i64 32), ptr addrspace(200) @obj, align 16
  %u = call ptr addrspace(200) @ext_get()
  %o1 = getelementptr inbounds i8, ptr addrspace(200) @obj, i64 16
  store ptr addrspace(200) %u, ptr addrspace(200) %o1, align 16
  call void @ext_take(ptr addrspace(200) @obj)
  ret void
}

; [LLM-generated] Temporal CHERI ABI lowering of ownership and escape facts that C
; inference records only in the module contract record (!cheri.contracts.abi),
; without "mem.own" signature attributes and without cheri-temporal-own:
;  - a capability argument whose callee parameter is k=borrow (or an assumed
;    k=retain) in the contract record loses Global permission, as does a
;    defined function's k=borrow parameter and a k=borrowed return;
;  - a stack object passed with a call-site k=borrow,st=assumed record entry
;    loses Global permission when neither the call nor the callee states
;    ownership;
;  - a call to a proved k=consume callee recorded in the contract record that
;    frees its argument becomes a "mem.free" event;
;  - with -cheri-invalidate-noreuse, a capability argument passed for a callee
;    parameter with an "escape" contract fact gets the cheri_note_escape note
;    of rustc's mem.escape_unknown facts; without the flag, or for a callee
;    parameter without an escape fact, no note is emitted.
; Precedence stays call site > signature > contract record.
;
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-abi-temporal-lowering=false < %s | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate-noreuse -cheri-invalidate-stats-out=%t.nr < %s | FileCheck %s --check-prefix=NR
; RUN: FileCheck %s --check-prefix=NRSTAT < %t.nr
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate-stats-out=%t.off < %s | FileCheck %s --check-prefix=NONR
; RUN: FileCheck %s --check-prefix=NOSTAT --allow-empty < %t.off

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

declare void @c_borrow(ptr addrspace(200))
declare void @c_retain_assumed(ptr addrspace(200))
declare void @c_retain_proved(ptr addrspace(200))
declare ptr addrspace(200) @c_view_decl(ptr addrspace(200))
declare void @free(ptr addrspace(200))
declare void @c_keep(ptr addrspace(200))
declare void @c_no_keep(ptr addrspace(200))
declare void @c_keep_assumed(ptr addrspace(200))

; Contract-record borrow on the callee signature.
; CHECK-LABEL: define void @call_record_borrow(
; CHECK: [[N:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
; CHECK: call {{.*}}@c_borrow(ptr addrspace(200) [[N]])
; OFF-LABEL: define void @call_record_borrow(
; OFF-NOT: perms.and
define void @call_record_borrow(ptr addrspace(200) %p) addrspace(200) {
  call void @c_borrow(ptr addrspace(200) %p)
  ret void
}

; Contract-record assumed retain is narrowed like a borrow.
; CHECK-LABEL: define void @call_record_assumed_retain(
; CHECK: call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
define void @call_record_assumed_retain(ptr addrspace(200) %p) addrspace(200) {
  call void @c_retain_assumed(ptr addrspace(200) %p)
  ret void
}

; Contract-record proved retain is a hand-off and keeps Global.
; CHECK-LABEL: define void @call_record_proved_retain(
; CHECK-NOT: perms.and
; CHECK: call {{.*}}@c_retain_proved(ptr addrspace(200) %p)
define void @call_record_proved_retain(ptr addrspace(200) %p) addrspace(200) {
  call void @c_retain_proved(ptr addrspace(200) %p)
  ret void
}

; A signature attribute wins over the contract record: the record says
; borrow, the signature says proved retain, so Global is kept.
; CHECK-LABEL: define void @signature_wins(
; CHECK-NOT: perms.and
; CHECK: call {{.*}}@c_sig_retain(ptr addrspace(200) %p)
declare void @c_sig_retain(ptr addrspace(200) "mem.own"="k=retain,st=proved,org=type")
define void @signature_wins(ptr addrspace(200) %p) addrspace(200) {
  call void @c_sig_retain(ptr addrspace(200) %p)
  ret void
}

; Borrowed parameter recorded only in the contract record is local in the body.
; CHECK-LABEL: define i8 @record_borrowed_param(
; CHECK: [[N:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
; CHECK: load i8, ptr addrspace(200) [[N]]
; OFF-LABEL: define i8 @record_borrowed_param(
; OFF-NOT: perms.and
define i8 @record_borrowed_param(ptr addrspace(200) %p) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; Borrowed return recorded only in the contract record is local.
; CHECK-LABEL: @record_view_of(
; CHECK: [[R:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %q, i64 -2)
; CHECK: ret ptr addrspace(200) [[R]]
define ptr addrspace(200) @record_view_of(ptr addrspace(200) %p) addrspace(200) {
  %q = getelementptr i8, ptr addrspace(200) %p, i64 1
  ret ptr addrspace(200) %q
}

; Borrowed return of a declaration recorded in the contract record.
; CHECK-LABEL: define i8 @use_record_view_decl(
; CHECK: [[C:%.*]] = call {{.*}}@c_view_decl(
; CHECK: [[R:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) [[C]], i64 -2)
; CHECK: load i8, ptr addrspace(200) [[R]]
define i8 @use_record_view_decl(ptr addrspace(200) %p) addrspace(200) {
  %c = call ptr addrspace(200) @c_view_decl(ptr addrspace(200) %p)
  %v = load i8, ptr addrspace(200) %c
  ret i8 %v
}

declare void @c_takes(ptr addrspace(200), ptr addrspace(200))

; Call-site record entry k=borrow,st=assumed: the stack object loses Global,
; the heap pointer passed in the same position of another call does not.
; CHECK-LABEL: define void @call_record_stack_borrow(
; CHECK: [[N:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %buf, i64 -2)
; CHECK: call {{.*}}@c_takes(ptr addrspace(200) [[N]], ptr addrspace(200) %heap)
; CHECK: call {{.*}}@c_takes(ptr addrspace(200) %heap, ptr addrspace(200) %buf2)
; OFF-LABEL: define void @call_record_stack_borrow(
; OFF-NOT: perms.and
define void @call_record_stack_borrow(ptr addrspace(200) %heap) addrspace(200) {
  %buf = alloca [16 x i8], align 16, addrspace(200)
  call void @c_takes(ptr addrspace(200) %buf, ptr addrspace(200) %heap)
  %buf2 = alloca [16 x i8], align 16, addrspace(200)
  call void @c_takes(ptr addrspace(200) %heap, ptr addrspace(200) %buf2)
  ret void
}

define void @c_release(ptr addrspace(200) %p) addrspace(200) {
  call void @free(ptr addrspace(200) %p)
  ret void
}
define ptr addrspace(200) @c_leak(ptr addrspace(200) %p) addrspace(200) {
  ret ptr addrspace(200) %p
}
define void @c_release_assumed(ptr addrspace(200) %p) addrspace(200) {
  call void @free(ptr addrspace(200) %p)
  ret void
}

; Proved freeing consume recorded only in the contract record: the caller's
; frame copy is cleared after the call.
; CHECK-LABEL: define i8 @after_record_consume(
; CHECK: call {{.*}}@c_release(
; CHECK: @llvm.cheri.cap.tag.clear(
; CHECK: store ptr addrspace(200) {{.*}}, ptr addrspace(200) %s
; CHECK: %q = load ptr addrspace(200), ptr addrspace(200) %s
; OFF-LABEL: define i8 @after_record_consume(
; OFF-NOT: tag.clear
define i8 @after_record_consume(ptr addrspace(200) %h) addrspace(200) {
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) %h, ptr addrspace(200) %s, align 16
  call void @c_release(ptr addrspace(200) %h)
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %v = load i8, ptr addrspace(200) %q
  ret i8 %v
}

; Non-freeing consume: nothing is cleared.
; CHECK-LABEL: define i8 @after_record_leak(
; CHECK-NOT: tag.clear
; CHECK: ret i8
define i8 @after_record_leak(ptr addrspace(200) %h) addrspace(200) {
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) %h, ptr addrspace(200) %s, align 16
  %l = call ptr addrspace(200) @c_leak(ptr addrspace(200) %h)
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %v = load i8, ptr addrspace(200) %q
  ret i8 %v
}

; Assumed consume: not proved, adds nothing.
; CHECK-LABEL: define i8 @after_record_assumed_consume(
; CHECK-NOT: tag.clear
; CHECK: ret i8
define i8 @after_record_assumed_consume(ptr addrspace(200) %h) addrspace(200) {
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) %h, ptr addrspace(200) %s, align 16
  call void @c_release_assumed(ptr addrspace(200) %h)
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %v = load i8, ptr addrspace(200) %q
  ret i8 %v
}

; Escape contract fact (proved): noted at the call under -cheri-invalidate-noreuse.
; NR-LABEL: define void @call_escape(
; NR: call {{.*}}@cheri_note_escape(ptr addrspace(200) %p)
; NR: call {{.*}}@c_keep(ptr addrspace(200) %p)
; CHECK-LABEL: define void @call_escape(
; CHECK-NOT: cheri_note_escape
; NONR-LABEL: define void @call_escape(
; NONR-NOT: cheri_note_escape
define void @call_escape(ptr addrspace(200) %p) addrspace(200) {
  call void @c_keep(ptr addrspace(200) %p)
  ret void
}

; Escape contract fact (assumed): also noted (adds protection).
; NR-LABEL: define void @call_assumed_escape(
; NR: call {{.*}}@cheri_note_escape(ptr addrspace(200) %p)
; NR: call {{.*}}@c_keep_assumed(ptr addrspace(200) %p)
define void @call_assumed_escape(ptr addrspace(200) %p) addrspace(200) {
  call void @c_keep_assumed(ptr addrspace(200) %p)
  ret void
}

; No escape fact on the callee parameter: no note.
; NR-LABEL: define void @call_no_escape(
; NR-NOT: cheri_note_escape
; NR: ret void
define void @call_no_escape(ptr addrspace(200) %p) addrspace(200) {
  call void @c_no_keep(ptr addrspace(200) %p)
  ret void
}

; NRSTAT: cheri-noreuse: {{.*}} notes=2
; NOSTAT-NOT: cheri-noreuse:

!cheri.contracts.abi = !{!0, !1, !2, !3, !4, !5, !6, !7, !8, !9, !10, !11, !12, !13, !14}
!0 = !{!"cheri-abi-contracts", !"1", !"contracts.ll"}
!1 = !{!"decl", !"c_borrow", !"arg0", !"mem.own", !"k=borrow,st=proved,org=infer"}
!2 = !{!"decl", !"c_retain_assumed", !"arg0", !"mem.own", !"k=retain,st=assumed,org=src"}
!3 = !{!"decl", !"c_retain_proved", !"arg0", !"mem.own", !"k=retain,st=proved,org=type"}
!4 = !{!"decl", !"c_sig_retain", !"arg0", !"mem.own", !"k=borrow,st=proved,org=infer"}
!5 = !{!"def", !"record_borrowed_param", !"arg0", !"mem.own", !"k=borrow,st=proved,org=infer"}
!6 = !{!"def", !"record_view_of", !"ret", !"mem.own", !"k=borrowed,from=a0,st=assumed,org=infer"}
!7 = !{!"decl", !"c_view_decl", !"ret", !"mem.own", !"k=borrowed,from=a0,st=assumed,org=infer"}
!8 = !{!"call", !"c_takes", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"call_record_stack_borrow", !"arg"}
!9 = !{!"def", !"c_release", !"arg0", !"mem.own", !"k=consume,fam=malloc,st=proved,org=infer"}
!10 = !{!"def", !"c_leak", !"arg0", !"mem.own", !"k=consume,fam=malloc,st=proved,org=infer"}
!11 = !{!"def", !"c_release_assumed", !"arg0", !"mem.own", !"k=consume,fam=malloc,st=assumed,org=spec"}
!12 = !{!"decl", !"c_keep", !"arg0", !"escape", !"st=proved,org=infer"}
!13 = !{!"decl", !"c_keep_assumed", !"arg0", !"escape", !"st=assumed,org=src"}
!14 = !{!"decl", !"c_no_keep", !"arg0", !"mem.own", !"k=borrow,st=proved,org=infer"}

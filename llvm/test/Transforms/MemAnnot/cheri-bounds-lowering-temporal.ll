; [LLM-generated] Temporal CHERI ABI lowering of C and hybrid Rust-C signature facts
; through the existing safe-Rust mechanisms:
;  - a capability argument whose callee parameter is "mem.own" k=borrow (C
;    facts sit on the callee signature) loses Global permission, as a
;    call-site borrow already does (candperm ~1);
;  - a defined function's k=borrow parameter is local inside the body;
;  - a return "mem.own" k=borrowed is local before each return of a defined
;    function and after each call of a declaration;
;  - a call to a proved k=consume callee that frees its argument becomes a
;    "mem.free" event, so the existing free invalidation clears the caller's
;    frame copy; a consume that returns its argument (Box::leak shape) and an
;    assumed consume add nothing.
; -cheri-abi-temporal-lowering=false disables the new lowering.
;
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-abi-temporal-lowering=false < %s | FileCheck %s --check-prefix=OFF
; RUN: llc -mtriple=riscv64-unknown-freebsd -mattr=+xcheri,+xcheripurecap -target-abi l64pc128d -filetype=asm < %s -o - | FileCheck %s --check-prefix=ASM

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

declare void @c_borrow(ptr addrspace(200) "mem.own"="k=borrow,st=proved,org=infer")
declare void @c_retain_assumed(ptr addrspace(200) "mem.own"="k=retain,st=assumed,org=src")
declare void @c_retain_proved(ptr addrspace(200) "mem.own"="k=retain,st=proved,org=type")
declare "mem.own"="k=borrowed,from=a0,st=assumed,org=infer" ptr addrspace(200) @c_view_decl(ptr addrspace(200))
declare void @free(ptr addrspace(200) "mem.own"="k=consume,fam=malloc,st=assumed,org=spec")

; Callee-signature borrow: the call site carries no fact.
; CHECK-LABEL: define void @call_callee_borrow(
; CHECK: [[N:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
; CHECK: call {{.*}}@c_borrow(ptr addrspace(200) [[N]])
; OFF-LABEL: define void @call_callee_borrow(
; OFF-NOT: perms.and
; ASM-LABEL: call_callee_borrow:
; ASM: candperm
define void @call_callee_borrow(ptr addrspace(200) %p) addrspace(200) {
  call void @c_borrow(ptr addrspace(200) %p)
  ret void
}

; Assumed retain on the callee signature is narrowed like a borrow.
; CHECK-LABEL: define void @call_assumed_retain(
; CHECK: call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
define void @call_assumed_retain(ptr addrspace(200) %p) addrspace(200) {
  call void @c_retain_assumed(ptr addrspace(200) %p)
  ret void
}

; Proved retain is a hand-off and keeps Global.
; CHECK-LABEL: define void @call_proved_retain(
; CHECK-NOT: perms.and
; CHECK: call {{.*}}@c_retain_proved(ptr addrspace(200) %p)
define void @call_proved_retain(ptr addrspace(200) %p) addrspace(200) {
  call void @c_retain_proved(ptr addrspace(200) %p)
  ret void
}

; Borrowed parameter of a defined function is local in the body.
; CHECK-LABEL: define i8 @borrowed_param(
; CHECK: [[N:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
; CHECK: load i8, ptr addrspace(200) [[N]]
; OFF-LABEL: define i8 @borrowed_param(
; OFF-NOT: perms.and
define i8 @borrowed_param(ptr addrspace(200) "mem.own"="k=borrow,st=proved,org=infer" %p) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; Borrowed return of a defined function is local.
; CHECK-LABEL: @view_of(
; CHECK: [[R:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %q, i64 -2)
; CHECK: ret ptr addrspace(200) [[R]]
; ASM-LABEL: view_of:
; ASM: candperm
define "mem.own"="k=borrowed,from=a0,st=proved,org=infer" ptr addrspace(200) @view_of(ptr addrspace(200) %p) addrspace(200) {
  %q = getelementptr i8, ptr addrspace(200) %p, i64 1
  ret ptr addrspace(200) %q
}

; Borrowed return of a declaration is local after the call (assumed: adds protection).
; CHECK-LABEL: define i8 @use_view_decl(
; CHECK: [[C:%.*]] = call {{.*}}@c_view_decl(
; CHECK: [[R:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) [[C]], i64 -2)
; CHECK: load i8, ptr addrspace(200) [[R]]
define i8 @use_view_decl(ptr addrspace(200) %p) addrspace(200) {
  %c = call ptr addrspace(200) @c_view_decl(ptr addrspace(200) %p)
  %v = load i8, ptr addrspace(200) %c
  ret i8 %v
}

define void @c_release(ptr addrspace(200) "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p) addrspace(200) {
  call void @free(ptr addrspace(200) %p)
  ret void
}
define ptr addrspace(200) @c_leak(ptr addrspace(200) "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p) addrspace(200) {
  ret ptr addrspace(200) %p
}
define void @c_release_assumed(ptr addrspace(200) "mem.own"="k=consume,fam=malloc,st=assumed,org=spec" %p) addrspace(200) {
  call void @free(ptr addrspace(200) %p)
  ret void
}

; Proved freeing consume: the caller's frame copy is cleared after the call.
; CHECK-LABEL: define i8 @after_consume(
; CHECK: call {{.*}}@c_release(
; CHECK: @llvm.cheri.cap.tag.clear(
; CHECK: store ptr addrspace(200) {{.*}}, ptr addrspace(200) %s
; CHECK: %q = load ptr addrspace(200), ptr addrspace(200) %s
; OFF-LABEL: define i8 @after_consume(
; OFF-NOT: tag.clear
define i8 @after_consume(ptr addrspace(200) %h) addrspace(200) {
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) %h, ptr addrspace(200) %s, align 16
  call void @c_release(ptr addrspace(200) %h)
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %v = load i8, ptr addrspace(200) %q
  ret i8 %v
}

; Non-freeing consume: nothing is cleared.
; CHECK-LABEL: define i8 @after_leak(
; CHECK-NOT: tag.clear
; CHECK: ret i8
define i8 @after_leak(ptr addrspace(200) %h) addrspace(200) {
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) %h, ptr addrspace(200) %s, align 16
  %l = call ptr addrspace(200) @c_leak(ptr addrspace(200) %h)
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %v = load i8, ptr addrspace(200) %q
  ret i8 %v
}

; Assumed consume: not proved, adds nothing.
; CHECK-LABEL: define i8 @after_assumed_consume(
; CHECK-NOT: tag.clear
; CHECK: ret i8
define i8 @after_assumed_consume(ptr addrspace(200) %h) addrspace(200) {
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) %h, ptr addrspace(200) %s, align 16
  call void @c_release_assumed(ptr addrspace(200) %h)
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %v = load i8, ptr addrspace(200) %q
  ret i8 %v
}

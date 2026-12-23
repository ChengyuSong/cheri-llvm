; [LLM-generated] RC-78: local temporal role inference fixes (-cheri-temporal-own).
; 1. A function that returns one of its own pointer parameters (strcpy,
;    operator=, setbuf, ...) returns a borrow of that argument: the return
;    gets k=borrowed,from=aK and the parameter a borrow, not k=own,uniq and
;    k=consume. Returning a parameter is not a capture.
; 2. An exported pointer parameter that is written through but neither
;    captured nor freed gets the shared k=borrow; k=borrow,mut still needs
;    sret, a trusted org=type fact, or the local-linkage exclusivity proof.
; 3. An unused pointer parameter gets k=borrow. A missing role stays unknown.
; REQUIRES: riscv-registered-target
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own -cheri-contract-facts-trace < %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=TRACE --allow-empty < %t.err
; RUN: opt -S -passes=cheri-infer-bounds-checks < %s | FileCheck %s --check-prefix=OFF
; OFF-NOT: org=infer

@g = global ptr null

declare void @free(ptr allocptr captures(none)) allockind("free") "alloc-family"="malloc"
declare void @extp(ptr)

; 1. strcpy shape: writes through %dst, returns %dst
; CHECK: define "mem.own"="k=borrowed,from=a0,st=proved,org=infer" ptr @my_strcpy(ptr "mem.own"="k=borrow,st=proved,org=infer" %dst, ptr "mem.own"="k=borrow,st=proved,org=infer" %src)
define ptr @my_strcpy(ptr %dst, ptr %src) {
entry:
  br label %loop
loop:
  %d = phi ptr [ %dst, %entry ], [ %dn, %loop ]
  %s = phi ptr [ %src, %entry ], [ %sn, %loop ]
  %c = load i8, ptr %s
  store i8 %c, ptr %d
  %dn = getelementptr i8, ptr %d, i64 1
  %sn = getelementptr i8, ptr %s, i64 1
  %z = icmp eq i8 %c, 0
  br i1 %z, label %done, label %loop
done:
  ret ptr %dst
}

; 1. returns %p advanced (citrus_bcs.c:94 shape): not a capture
; CHECK: define "mem.own"="k=borrowed,from=a0,st=proved,org=infer" ptr @skip(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define ptr @skip(ptr %p) {
  %q = getelementptr i8, ptr %p, i64 1
  %c = load i8, ptr %p
  %r = icmp eq i8 %c, 32
  %s = select i1 %r, ptr %q, ptr %p
  ret ptr %s
}

; 1. returned parameter that is stored into a global is still captured:
;    no borrow on %p, but the return is still derived from %p
; CHECK: define "mem.own"="k=borrowed,from=a0,st=proved,org=infer" ptr @ret_kept(ptr %p)
define ptr @ret_kept(ptr %p) {
  store ptr %p, ptr @g
  ret ptr %p
}

; 1. returned parameter freed before the return: consume stays (freed on
;    every path), the borrowed-from return is refused
; CHECK: define ptr @ret_freed(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
; TRACE: REFUSED ret_freed#from: borrowed: argument freed or moved
define ptr @ret_freed(ptr %p) {
  call void @free(ptr %p)
  ret ptr %p
}

; 1. an interposable definition gets no proved role
; CHECK: define weak ptr @ret_weak(ptr %p)
define weak ptr @ret_weak(ptr %p) {
  ret ptr %p
}

; 2. exported, written through, not captured: shared borrow, not borrow,mut
;    (noalias is not used)
; CHECK: define void @set_exported(ptr noalias "mem.own"="k=borrow,st=proved,org=infer" %p, i32 %v)
define void @set_exported(ptr noalias %p, i32 %v) {
  store i32 %v, ptr %p
  ret void
}

; 2. written through and passed to an unknown callee: still no role
; CHECK: define void @set_escape(ptr %p, i32 %v)
define void @set_escape(ptr %p, i32 %v) {
  store i32 %v, ptr %p
  call void @extp(ptr %p)
  ret void
}

; 2. written through and stored into a global: captured, no role
; CHECK: define void @set_captured(ptr %p, i32 %v)
define void @set_captured(ptr %p, i32 %v) {
  store i32 %v, ptr %p
  store ptr %p, ptr @g
  ret void
}

; 2. sret stays exclusive
; CHECK: define void @sret_set(ptr noalias sret(i32) "mem.own"="k=borrow,mut,st=proved,org=infer" %r)
define void @sret_set(ptr noalias sret(i32) %r) {
  store i32 1, ptr %r
  ret void
}

; 2. local linkage with the exclusivity proof stays exclusive
; CHECK: define internal void @local_set(ptr "mem.own"="k=borrow,mut,st=proved,org=infer" %p)
define internal void @local_set(ptr %p) {
  store i32 1, ptr %p
  ret void
}
define void @local_set_caller() {
  %a = alloca i32
  call void @local_set(ptr %a)
  ret void
}

; 3. unused pointer parameter: shared borrow
; CHECK: define void @unused(ptr "mem.own"="k=borrow,st=proved,org=infer" %p, i32 %x)
define void @unused(ptr %p, i32 %x) {
  ret void
}

; 3. unused, but interposable: no proved role
; CHECK: define weak void @unused_weak(ptr %p)
define weak void @unused_weak(ptr %p) {
  ret void
}

; [LLM-generated] Init-only placeholder spans from cheri-infer-init.
; When a pointer parameter has no span yet, cheri-infer-init records the
; constant bytes read before any write as
; "n=c1,esz=<hi>,...,init=...,st=assumed,org=infer". That prefix is a minimum
; the caller must supply initialized, not necessarily the extent. A
; NUL-terminated walk reads past it, so lowering must not narrow the
; parameter to the prefix. The placeholder stays on the parameter, so
; initialization lowering still zeroes an unproved caller buffer.
; A constant init span whose accesses stay inside the prefix, and a span
; whose size is the parameter's fixed struct size, are extents and still
; narrow. A dynamic length span is unchanged.
;
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-bounds-policy=narrow < %s | FileCheck %s

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

; String walk: the loop reads past byte 0. Do not narrow to 1.
; CHECK-LABEL: define i32 @str_walk(
; CHECK-NOT: bounds.set{{.*}}i64 1
; CHECK: "mem.span"="n=c1,esz=1,acc=r,init=all,st=assumed,org=infer"
define i32 @str_walk(ptr addrspace(200) "mem.span"="n=c1,esz=1,acc=r,init=all,st=assumed,org=infer" %s) addrspace(200) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %s, %entry ], [ %next, %loop ]
  %c = load i8, ptr addrspace(200) %p
  %next = getelementptr i8, ptr addrspace(200) %p, i64 1
  %done = icmp eq i8 %c, 0
  br i1 %done, label %exit, label %loop
exit:
  %r = zext i8 %c to i32
  ret i32 %r
}

; Only the first byte is read. The 1-byte prefix is the extent: keep the narrow.
; CHECK-LABEL: define i8 @one_byte(
; CHECK: call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 1)
define i8 @one_byte(ptr addrspace(200) "mem.span"="n=c1,esz=1,acc=r,init=all,st=assumed,org=infer" %p) addrspace(200) {
  %v = load i8, ptr addrspace(200) %p
  ret i8 %v
}

; Fixed 16-byte object, accesses inside it. Keep the narrow.
; CHECK-LABEL: define i32 @fixed16(
; CHECK: call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 16)
define i32 @fixed16(ptr addrspace(200) "mem.span"="n=c1,esz=16,acc=r,init=all,st=assumed,org=infer" %p) addrspace(200) {
  %a = load i32, ptr addrspace(200) %p
  %q = getelementptr i8, ptr addrspace(200) %p, i64 12
  %b = load i32, ptr addrspace(200) %q
  %r = add i32 %a, %b
  ret i32 %r
}

; Dynamic length span with an init requirement still narrows to the length.
; CHECK-LABEL: define i32 @dyn_len(
; CHECK: call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %buf, i64 %size)
define i32 @dyn_len(ptr addrspace(200) "mem.span"="len=a1,unit=b,esz=1,acc=r,init=all,st=assumed,org=infer" %buf, i64 %size) addrspace(200) {
  %v = load i8, ptr addrspace(200) %buf
  %r = zext i8 %v to i32
  ret i32 %r
}

; Caller passes an untouched stack buffer to a declaration that carries
; the same init-only placeholder. Initialization lowering still zeroes it.
declare i32 @str_decl(ptr addrspace(200) "mem.span"="n=c1,esz=1,acc=r,init=all,st=assumed,org=infer")

; CHECK-LABEL: define i32 @call_str_decl(
; CHECK: call addrspace(200) void @llvm.memset{{.*}}i64 8
; CHECK: call addrspace(200) i32 @str_decl(
define i32 @call_str_decl() addrspace(200) {
  %buf = alloca [8 x i8], align 1, addrspace(200)
  %r = call addrspace(200) i32 @str_decl(ptr addrspace(200) %buf)
  ret i32 %r
}

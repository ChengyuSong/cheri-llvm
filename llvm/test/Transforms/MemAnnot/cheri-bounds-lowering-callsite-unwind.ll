; [LLM-generated] Item 2: under panic=unwind, a call-site length lie in a Rust
; caller branches to Rust's panic_bounds_check (not llvm.trap), while a C caller
; branches to llvm.trap.
;
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-bounds-policy=default -cheri-bounds-panic=unwind < %s | FileCheck %s

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

%struct.Rec = type { [4 x i8], [8 x i8] }

declare void @_RNvNtCs1u5vVQ2WQ9_4core9panicking18panic_bounds_check(i64, i64, ptr addrspace(200)) addrspace(200)
declare void @lib_fill(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=sum", i64) addrspace(200)

; Rust caller (_R-mangled): software compare calls panic_bounds_check(n, 4, loc).
; CHECK-LABEL: define void @_RNvCs1_4test10rust_call(
; CHECK:         %cs.len.lie = icmp ugt i64 %n, 4
; CHECK:         br i1 %cs.len.lie, label %[[PANIC:[^,]+]], label %[[OK:[^ ]+]]
; CHECK:       [[PANIC]]:
; CHECK-NEXT:    call addrspace(200) void @_RNvNtCs1u5vVQ2WQ9_4core9panicking18panic_bounds_check(i64 %n, i64 4, ptr addrspace(200) @.cheri.cs.panic.loc)
; CHECK-NEXT:    unreachable
define void @_RNvCs1_4test10rust_call(i64 %n) addrspace(200) {
  %r = alloca %struct.Rec, align 1, addrspace(200)
  %hdr = getelementptr inbounds %struct.Rec, ptr addrspace(200) %r, i32 0, i32 0
  call void @lib_fill(ptr addrspace(200) %hdr, i64 %n), !mem.call_field_extent !0
  ret void
}

; C caller: software compare calls llvm.trap.
; CHECK-LABEL: define void @c_call(
; CHECK:         %cs.len.lie = icmp ugt i64 %n, 4
; CHECK:         call addrspace(200) void @llvm.trap()
; CHECK-NEXT:    unreachable
define void @c_call(i64 %n) addrspace(200) {
  %r = alloca %struct.Rec, align 1, addrspace(200)
  %hdr = getelementptr inbounds %struct.Rec, ptr addrspace(200) %r, i32 0, i32 0
  call void @lib_fill(ptr addrspace(200) %hdr, i64 %n), !mem.call_field_extent !0
  ret void
}

!0 = !{i32 0, i64 4}

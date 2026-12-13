; [LLM-generated] ABI u0.2 5.5: mem_contract.h ownership forms carry their
; allocator family as a string argument after the integers: RS_BOX(p, T)
; writes "__rust_alloc", RS_OWN(p, T, "malloc") / RS_RET_OWN(T, "_Znwm") a C
; or C++ allocator. A consume without a string (older headers) still means a
; Rust Box (fam=__rust_alloc).
; RUN: opt -S -passes=mem-contract-c < %s | FileCheck %s
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@s.own = private unnamed_addr addrspace(200) constant [16 x i8] c"mem.own.consume\00", section "llvm.metadata"
@s.file = private unnamed_addr addrspace(200) constant [4 x i8] c"t.c\00", section "llvm.metadata"
@f.rust = private unnamed_addr addrspace(200) constant [13 x i8] c"__rust_alloc\00", section "llvm.metadata"
@f.malloc = private unnamed_addr addrspace(200) constant [7 x i8] c"malloc\00", section "llvm.metadata"
@f.new = private unnamed_addr addrspace(200) constant [6 x i8] c"_Znwm\00", section "llvm.metadata"
@a.box = private unnamed_addr addrspace(200) constant { i32, i64, i64, ptr addrspace(200) } { i32 1, i64 8, i64 8, ptr addrspace(200) @f.rust }, section "llvm.metadata"
@a.own = private unnamed_addr addrspace(200) constant { i32, i64, i64, ptr addrspace(200) } { i32 1, i64 8, i64 8, ptr addrspace(200) @f.malloc }, section "llvm.metadata"
@a.retown = private unnamed_addr addrspace(200) constant { i32, i64, i64, ptr addrspace(200) } { i32 0, i64 8, i64 8, ptr addrspace(200) @f.new }, section "llvm.metadata"
@a.old = private unnamed_addr addrspace(200) constant { i32, i64, i64 } { i32 1, i64 8, i64 8 }, section "llvm.metadata"
@llvm.global.annotations = appending addrspace(200) global [4 x { ptr addrspace(200), ptr addrspace(200), ptr addrspace(200), i32, ptr addrspace(200) }] [
  { ptr addrspace(200), ptr addrspace(200), ptr addrspace(200), i32, ptr addrspace(200) } { ptr addrspace(200) @c_drop_box, ptr addrspace(200) @s.own, ptr addrspace(200) @s.file, i32 1, ptr addrspace(200) @a.box },
  { ptr addrspace(200), ptr addrspace(200), ptr addrspace(200), i32, ptr addrspace(200) } { ptr addrspace(200) @c_take, ptr addrspace(200) @s.own, ptr addrspace(200) @s.file, i32 2, ptr addrspace(200) @a.own },
  { ptr addrspace(200), ptr addrspace(200), ptr addrspace(200), i32, ptr addrspace(200) } { ptr addrspace(200) @cxx_make, ptr addrspace(200) @s.own, ptr addrspace(200) @s.file, i32 3, ptr addrspace(200) @a.retown },
  { ptr addrspace(200), ptr addrspace(200), ptr addrspace(200), i32, ptr addrspace(200) } { ptr addrspace(200) @c_drop_old, ptr addrspace(200) @s.own, ptr addrspace(200) @s.file, i32 4, ptr addrspace(200) @a.old }
], section "llvm.metadata"

; CHECK: declare void @c_drop_box(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=assumed,org=src") addrspace(200)
declare void @c_drop_box(ptr addrspace(200)) addrspace(200)
; CHECK: declare void @c_take(ptr addrspace(200) "mem.own"="k=consume,fam=malloc,st=assumed,org=src") addrspace(200)
declare void @c_take(ptr addrspace(200)) addrspace(200)
; CHECK: declare "mem.own"="k=own,fam=_Znwm,st=assumed,org=src" ptr addrspace(200) @cxx_make() addrspace(200)
declare ptr addrspace(200) @cxx_make() addrspace(200)
; CHECK: declare void @c_drop_old(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=assumed,org=src") addrspace(200)
declare void @c_drop_old(ptr addrspace(200)) addrspace(200)

; [LLM-generated] Part 3: Interprocedural call-site parameter span fixed-point
; propagation (from ABI-typed struct param -> internal callee -> internal leaf)
; + explicit ABI proved mem.span, with negative tests for address-taken external
; functions and st=assumed parameter contracts.
;
; RUN: opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-stats %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

%struct.Big = type { [64 x i8] }

; CHECK-LABEL: define internal i8 @leaf_helper(
; CHECK: load i8, ptr addrspace(200) %p, align 1, !mem.alloc_inbounds !{{[0-9]+}}
define internal i8 @leaf_helper(ptr addrspace(200) %q) {
entry:
  %p = getelementptr i8, ptr addrspace(200) %q, i64 15
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

; CHECK-LABEL: define internal i8 @mid_helper(
; CHECK: load i8, ptr addrspace(200) %p0, align 1, !mem.alloc_inbounds !{{[0-9]+}}
define internal i8 @mid_helper(ptr addrspace(200) %sub) {
entry:
  %p0 = getelementptr i8, ptr addrspace(200) %sub, i64 8
  %a = load i8, ptr addrspace(200) %p0, align 1
  %b = call i8 @leaf_helper(ptr addrspace(200) %p0)
  %r = add i8 %a, %b
  ret i8 %r
}

; External entry taking ABI-typed %struct.Big *h (!mem.arg_struct_type)
; CHECK-LABEL: define i8 @entry_abi_struct(
; CHECK: load i8, ptr addrspace(200) %p, align 1, !mem.alloc_inbounds !{{[0-9]+}}
define i8 @entry_abi_struct(ptr addrspace(200) %h) !mem.arg_struct_type !0 {
entry:
  %p = getelementptr i8, ptr addrspace(200) %h, i64 16
  %a = load i8, ptr addrspace(200) %p, align 1
  %b = call i8 @mid_helper(ptr addrspace(200) %p)
  %r = add i8 %a, %b
  ret i8 %r
}

; External function with explicit ABI st=proved mem.span
; CHECK-LABEL: define i8 @entry_abi_span(
; CHECK: load i8, ptr addrspace(200) %p, align 1, !mem.alloc_inbounds !{{[0-9]+}}
define i8 @entry_abi_span(ptr addrspace(200) "mem.span"="n=c32,esz=1,acc=r,st=proved,org=type" %buf) {
entry:
  %p = getelementptr i8, ptr addrspace(200) %buf, i64 31
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

; NEGATIVE TEST 1: External function with NO ABI contract MUST NOT be proved!
; CHECK-LABEL: define i8 @neg_ext_no_abi(
; CHECK: %v = load i8, ptr addrspace(200) %p, align 1{{$}}
define i8 @neg_ext_no_abi(ptr addrspace(200) %buf) {
entry:
  %p = getelementptr i8, ptr addrspace(200) %buf, i64 4
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

; NEGATIVE TEST 2: st=assumed parameter contract MUST NEVER emit !mem.alloc_inbounds!
; CHECK-LABEL: define i8 @neg_assumed_span(
; CHECK: %v = load i8, ptr addrspace(200) %p, align 1{{$}}
define i8 @neg_assumed_span(ptr addrspace(200) "mem.span"="n=c32,esz=1,acc=r,st=assumed,org=src" %buf) {
entry:
  %p = getelementptr i8, ptr addrspace(200) %buf, i64 4
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

!0 = !{i32 0, !"struct.Big"}
!cheri.struct.sizes = !{!1}
!1 = !{!"struct.Big", i64 64, i64 64, i1 false}

; STATS: cheri-infer-alloc-const:{{.*}}total_ls=6 proved_ls=4{{.*}}caller_param=2 abi_param=1 abi_struct_param=1

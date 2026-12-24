; [LLM-generated] Test cross-TU propagation of inferred allocator return contracts
; through cheri-emit-contracts -> cheri-link-contracts -> cheri-infer-alloc-const
; and downstream cheri-infer-bounds-checks.
; RUN: split-file %s %t
; RUN: opt -passes=cheri-infer-alloc-const,cheri-emit-contracts -cheri-contracts-out=%t/a.contracts -disable-output %t/a.ll
; RUN: opt -passes=cheri-link-contracts,cheri-infer-alloc-const -cheri-contract-records=%t/a.contracts -S %t/b.ll -o - | FileCheck %s

;--- a.ll
declare ptr @malloc(i64)

define ptr @my_alloc(i64 %n) {
entry:
  %p = call ptr @malloc(i64 %n)
  ret ptr %p
}

;--- b.ll
; CHECK: declare "mem.span"="n=b0,esz=1,acc=rw,ornull,st=proved,org=sum" ptr @my_alloc(i64)
declare ptr @my_alloc(i64)

define i32 @use_my_alloc() {
entry:
  %p = call ptr @my_alloc(i64 64)
  %q = getelementptr i8, ptr %p, i64 60
  ; CHECK: %v = load i32, ptr %q, align 4, !mem.alloc_inbounds !0
  %v = load i32, ptr %q, align 4
  ; OOB (offset 62 + 4 > 64) must NOT be tagged
  ; CHECK: %bad = load i32, ptr %q2, align 4{{$}}
  %q2 = getelementptr i8, ptr %p, i64 62
  %bad = load i32, ptr %q2, align 4
  %s = add i32 %v, %bad
  ret i32 %s
}

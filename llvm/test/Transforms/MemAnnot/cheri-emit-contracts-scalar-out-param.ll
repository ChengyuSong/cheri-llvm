; [LLM-generated] A scalar size_t *pos out-parameter whose loaded value is
; compared with a size is not a buffer of that size, and neither is an
; unrelated pointer parameter near the size. Only the buffer immediately
; before the position out-parameter is associated with the size.
; RUN: opt -S -passes=cheri-emit-contracts -cheri-contracts-out=%t.rec < %s > /dev/null
; RUN: FileCheck %s < %t.rec

target datalayout = "e-m:e-p:64:64-i64:64-i128:128-n32:64-S128"

define i32 @decode(ptr %allocator, ptr %in, ptr %in_pos, i64 %in_size, ptr %out, ptr %out_pos, i64 %out_size, ptr %code) {
entry:
  %p = load i64, ptr %in_pos
  %c1 = icmp ugt i64 %p, %in_size
  %q = load i64, ptr %out_pos
  %c2 = icmp ugt i64 %q, %out_size
  %r = call i32 %code(ptr %allocator, ptr %in, ptr %in_pos, i64 %in_size, ptr %out, ptr %out_pos, i64 %out_size)
  ret i32 %r
}

; CHECK-DAG: "def" "decode" "arg1" "mem.span" "n=a3,esz=1,acc=r,st=proved,org=infer"
; CHECK-DAG: "def" "decode" "arg4" "mem.span" "n=a6,esz=1,acc=r,st=proved,org=infer"
; CHECK-NOT: "def" "decode" "arg0" "mem.span" "n=a3
; CHECK-NOT: "def" "decode" "arg2" "mem.span" "n=a3
; CHECK-NOT: "def" "decode" "arg5" "mem.span" "n=a6

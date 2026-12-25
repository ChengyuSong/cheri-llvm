; [LLM-generated] A C parameter span inferred as st=assumed is promoted to
; st=proved only when every access through the parameter stays inside it.
; An escaping store, and a span whose accesses reach length + 16, are handled
; without promoting an unsound span.
; RUN: opt -S -passes=cheri-emit-contracts -cheri-contracts-out=%t.rec < %s > /dev/null
; RUN: FileCheck %s < %t.rec

target datalayout = "e-m:e-p:64:64-i64:64-i128:128-n32:64-S128"
target triple = "riscv64-unknown-unknown-elf"

@saved = global ptr null

; All accesses are constant offsets within 32 bytes: proved.
define i32 @key_ok(ptr "mem.span"="n=c1,esz=32,acc=r,init=all,st=assumed,org=infer" %k) {
  %a = load i64, ptr %k
  %p = getelementptr i8, ptr %k, i64 24
  %b = load i64, ptr %p
  %s = add i64 %a, %b
  %r = trunc i64 %s to i32
  ret i32 %r
}

; The pointer is stored to a global: it escapes, stays assumed.
define void @key_escape(ptr "mem.span"="n=c1,esz=32,acc=r,init=all,st=assumed,org=infer" %k) {
  %a = load i64, ptr %k
  store ptr %k, ptr @saved
  ret void
}

; Access past 16 bytes: the 16-byte span is not proved.
define i64 @key_short(ptr "mem.span"="n=c1,esz=16,acc=r,init=all,st=assumed,org=infer" %k) {
  %p = getelementptr i8, ptr %k, i64 16
  %b = load i64, ptr %p
  ret i64 %b
}

; Writes mlen bytes at offset 16 and 16 bytes at offset 0: span is a1+16.
define void @seal(ptr "mem.span"="len=a1,unit=b,esz=1,acc=w,st=assumed,org=infer" %c, i64 %mlen) {
  call void @llvm.memset.p0.i64(ptr %c, i8 0, i64 16, i1 false)
  %p = getelementptr i8, ptr %c, i64 16
  call void @llvm.memset.p0.i64(ptr %p, i8 1, i64 %mlen, i1 false)
  ret void
}

declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)

; CHECK-DAG: "def" "key_ok" "arg0" "mem.span" "n=c1,esz=32,acc=r,init=all,st=proved,org=infer"
; CHECK-DAG: "def" "key_escape" "arg0" "mem.span" "n=c1,esz=32,acc=r,init=all,st=assumed,org=infer"
; CHECK-DAG: "def" "key_short" "arg0" "mem.span" "n=c1,esz=16,acc=r,init=all,st=assumed,org=infer"
; CHECK-DAG: "def" "seal" "arg0" "mem.span" "len=a1+16,unit=b,esz=1,acc=w,st=proved,org=infer"

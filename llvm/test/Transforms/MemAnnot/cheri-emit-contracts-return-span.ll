; [LLM-generated] RC-105: return span of a serialize-like function whose
; out-parameter and allocation size are two loads of the same slot, and the
; struct pointer/length pair uses the target pointer size.
; RUN: opt -S -passes=cheri-emit-contracts -cheri-contracts-out=%t.rec < %s | FileCheck %s --check-prefix=REC

target datalayout = "e-m:e-p:64:64-i64:64-i128:128-n32:64-S128"
target triple = "riscv64-unknown-unknown-elf"

declare ptr @malloc(i64)

; REC: !{!"def", !"ser_noname", !"ret", !"mem.span", !"len=out:a1,unit=b,nn,st=assumed,org=infer"}
define ptr @ser_noname(ptr %db, ptr %out) {
entry:
  %p = getelementptr i8, ptr %db, i64 8
  %13 = load ptr, ptr %p
  %14 = load i64, ptr %13
  store i64 %14, ptr %out
  %16 = load i64, ptr %13
  %m = call ptr @malloc(i64 %16)
  ret ptr %m
}


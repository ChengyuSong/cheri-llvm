; [LLM-generated] C bounds recognizer v1: "mem.check" may sit on llvm.mem.fact
; only for an inferred C check (CHKF_Inferred = 512 in a constant kind, five
; operands). Every other "mem.check" on llvm.mem.fact is still rejected.
; RUN: split-file %s %t
; RUN: opt -passes=verify -disable-output %t/good.ll
; RUN: not opt -passes=verify -disable-output %t/bad.ll 2>&1 | FileCheck %s

;--- good.ll
declare void @llvm.mem.fact()
declare void @abort() noreturn

define void @good(ptr %p, i64 %n, i32 %m) {
  call void @llvm.mem.fact() [ "mem.check"(ptr %p, i64 %n, i64 1, i64 4611686018427387904, i64 66048) ]
  call void @llvm.mem.fact() [ "mem.check"(ptr %p, i32 %m, i64 4, i64 4611686018427387905, i64 512) ]
  call void @abort() [ "mem.check"(ptr %p, i64 %n, i64 4, i64 4611686018427387906, i64 131584) ]
  ret void
}

;--- bad.ll
declare void @llvm.mem.fact()

define void @bad(ptr %p, ptr %q, i64 %n, i64 %k) {
; CHECK: "mem.check" belongs on a check's failure call, not on llvm.mem.fact
  call void @llvm.mem.fact() [ "mem.check"(ptr %p, i64 %n, i64 1, i64 1, i64 0) ]
; CHECK: "mem.check" belongs on a check's failure call, not on llvm.mem.fact
  call void @llvm.mem.fact() [ "mem.check"(ptr %p, i64 %n, i64 1, i64 1, i64 %k) ]
; CHECK: "mem.check" belongs on a check's failure call, not on llvm.mem.fact
  call void @llvm.mem.fact() [ "mem.check"(ptr %p, i64 %n, i64 1, i64 1, i64 512, ptr %q, i64 %n) ]
; CHECK: "mem.check" belongs on a check's failure call, not on llvm.mem.fact
  call void @llvm.mem.fact() [ "mem.check"(ptr %p, i64 %n, i64 1, i64 1, i64 256) ]
  ret void
}

; [LLM-generated] llvm.type.test, llvm.public.type.test and
; llvm.type.checked.load are overloaded on their pointer types; the old
; unmangled names are upgraded to the p0 variants.
; RUN: llvm-as < %s | llvm-dis | FileCheck %s

; CHECK: call i1 @llvm.type.test.p0(ptr %p, metadata !"t")
; CHECK: call i1 @llvm.public.type.test.p0(ptr %p, metadata !"t")
; CHECK: call { ptr, i1 } @llvm.type.checked.load.p0.p0(ptr %p, i32 0, metadata !"t")
define void @f(ptr %p) {
  %a = call i1 @llvm.type.test(ptr %p, metadata !"t")
  %b = call i1 @llvm.public.type.test(ptr %p, metadata !"t")
  %c = call {ptr, i1} @llvm.type.checked.load(ptr %p, i32 0, metadata !"t")
  ret void
}

; CHECK: declare i1 @llvm.type.test.p0(ptr, metadata)
; CHECK: declare i1 @llvm.public.type.test.p0(ptr, metadata)
; CHECK: declare { ptr, i1 } @llvm.type.checked.load.p0.p0(ptr, i32, metadata)
declare i1 @llvm.type.test(ptr, metadata)
declare i1 @llvm.public.type.test(ptr, metadata)
declare {ptr, i1} @llvm.type.checked.load(ptr, i32, metadata)

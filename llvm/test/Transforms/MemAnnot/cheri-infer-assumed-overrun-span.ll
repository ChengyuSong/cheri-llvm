; [LLM-generated] Fix 1: assumed parameter span and struct-field pairing
; must come from the paired length/end parameter or field even when the body
; overruns it (e.g. n + 4 or end + 4), and recovered checks must not derive
; an inflated extent from the buggy overrun expression.
;
; RUN: opt -S -passes=cheri-infer-bounds-checks < %s | FileCheck %s

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

; Loop overrunning n by +4 still gets an assumed span paired with arg 1 (%n).
; CHECK-LABEL: define void @fill_overrun_loop(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n)
define void @fill_overrun_loop(ptr addrspace(200) %p, i64 %n) addrspace(200) {
entry:
  %lim = add i64 %n, 4
  %cmp0 = icmp eq i64 %lim, 0
  br i1 %cmp0, label %exit, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %gep = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 85, ptr addrspace(200) %gep, align 1
  %inc = add nuw i64 %i, 1
  %done = icmp eq i64 %inc, %lim
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; memset with n + 4 still gets an assumed span paired with arg 1 (%n).
; CHECK-LABEL: define void @fill_overrun_memset(ptr addrspace(200) "mem.span"="len=a1,unit=b,esz=1,acc=w,st=assumed,org=infer" %p, i64 %n)
define void @fill_overrun_memset(ptr addrspace(200) %p, i64 %n) addrspace(200) {
entry:
  %lim = add i64 %n, 4
  call void @llvm.memset.p200.i64(ptr addrspace(200) %p, i8 85, i64 %lim, i1 false)
  ret void
}

; End-field overrun (q < s->end + 4) must NOT emit an inflated mem.check
; using (end + 4) - begin, and must infer assumed FK_EndField on struct.Span.
; CHECK-LABEL: define void @fill_end_overrun(
; CHECK-NOT: @llvm.mem.check
; CHECK: ret void
define void @fill_end_overrun(ptr addrspace(200) %s) addrspace(200) !mem.arg_struct_type !0 {
entry:
  %begin = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !mem.struct_field !1
  %end.slot = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %end = load ptr addrspace(200), ptr addrspace(200) %end.slot, align 16, !mem.struct_field !2
  %end4 = getelementptr inbounds i8, ptr addrspace(200) %end, i64 4
  %cmp0 = icmp ult ptr addrspace(200) %begin, %end4
  br i1 %cmp0, label %loop, label %exit
loop:
  %q = phi ptr addrspace(200) [ %begin, %entry ], [ %next, %loop ]
  store i8 85, ptr addrspace(200) %q, align 1
  %next = getelementptr inbounds i8, ptr addrspace(200) %q, i64 1
  %cmp = icmp ult ptr addrspace(200) %next, %end4
  br i1 %cmp, label %loop, label %exit
exit:
  ret void
}

declare void @llvm.memset.p200.i64(ptr addrspace(200), i8, i64, i1) addrspace(200)

; CHECK: !cheri.struct.fields = !{[[SF:![0-9]+]]}
; CHECK: [[SF]] = !{!"type:struct.Span", !"p=0,e=@16,esz=1,acc=rw,ornull,st=assumed,org=infer"}

!0 = !{i64 0, !"struct.Span"}
!1 = !{!"struct.Span", i64 0}
!2 = !{!"struct.Span", i64 16}

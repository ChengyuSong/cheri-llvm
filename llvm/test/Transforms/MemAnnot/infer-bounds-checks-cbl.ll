; [LLM-generated] C bounds recognizer v1 with the late CHERI pass: an
; inferred C check (CHKF_Inferred) is kept under every policy. The compare,
; the branch, the abort and the error return survive; no narrow is inserted
; for it; every annotation is still stripped. A front-end check in the same
; function gets the same decision as without the recognizer.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-bounds-policy=off < %s | FileCheck %s --check-prefixes=CHECK,MIXED
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-bounds-policy=narrow < %s | FileCheck %s --check-prefixes=CHECK,MIXED
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-bounds-policy=elide < %s | FileCheck %s --check-prefixes=CHECK,MIXED
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-bounds-policy=ub < %s | FileCheck %s --check-prefixes=CHECK,MIXED
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-bounds-policy=drop < %s | FileCheck %s --check-prefixes=CHECK,MIXED-DROP
; The front-end check alone, for comparison with the same MIXED lines.
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-bounds-policy=elide < %s | FileCheck %s --check-prefix=MIXED
; RUN: rm -f %t.a %t.b
; RUN: opt -disable-output -passes=cheri-bounds-lowering -cheri-bounds-policy=elide -cheri-bounds-stats-out=%t.a < %s
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-bounds-policy=elide -cheri-bounds-stats-out=%t.b < %s
; RUN: FileCheck %s --check-prefix=STATS-A < %t.a
; RUN: FileCheck %s --check-prefix=STATS-B < %t.b
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) allockind("alloc,uninitialized") allocsize(0) memory(inaccessiblemem: readwrite)
declare void @abort() noreturn
declare void @panic(i64, i64) noreturn cold

; CHECK-NOT: mem.
; CHECK-NOT: llvm.mem.fact
; STATS-A: removed=0 {{.*}} uncovered=1 {{.*}} inferred_kept=0
; STATS-B: removed=0 {{.*}} uncovered=1 {{.*}} inferred_kept=4

define void @abort_check(i64 %n, i64 %i) {
; CHECK-LABEL: define void @abort_check(
; CHECK:         %c = icmp ult i64 %i, %n
; CHECK-NEXT:    br i1 %c, label %ok, label %fail
; CHECK:       ok:
; CHECK-NEXT:    %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
; CHECK-NEXT:    store i8 1, ptr addrspace(200) %g
; CHECK:       fail:
; CHECK-NEXT:    call addrspace(200) void @abort(){{$}}
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; if (i >= n) return EINVAL; p[i] = 1; return 0;
define i32 @einval(i64 %n, i64 %i) {
; CHECK-LABEL: define i32 @einval(
; CHECK:         %c = icmp uge i64 %i, %n
; CHECK-NEXT:    br i1 %c, label %[[E:.*]], label %ok
; CHECK:       [[E]]:
; CHECK-NEXT:    br label %ret
; CHECK:       ok:
; CHECK-NEXT:    %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
; CHECK:       ret:
; CHECK-NEXT:    %r = phi i32 [ 22, %[[E]] ], [ 0, %ok ]
; CHECK-NEXT:    ret i32 %r
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %c = icmp uge i64 %i, %n
  br i1 %c, label %ret, label %ok
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  br label %ret
ret:
  %r = phi i32 [ 22, %entry ], [ 0, %ok ]
  ret i32 %r
}

; for (i = 0; i < n; i++) p[i] = 0;  with p = malloc(n * 4): labeled; the
; loop test, its exit and the latch stay.
define void @loop(i64 %n) {
; CHECK-LABEL: define void @loop(
; CHECK:       h:
; CHECK-NEXT:    %i = phi i64 [ 0, %entry ], [ %inc, %body ]
; CHECK-NEXT:    %c = icmp ult i64 %i, %n
; CHECK-NEXT:    br i1 %c, label %body, label %exit
; CHECK:       body:
; CHECK-NEXT:    %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
; CHECK-NEXT:    store i32 0, ptr addrspace(200) %g
; CHECK-NEXT:    %inc = add nuw i64 %i, 1
; CHECK-NEXT:    br label %h
; CHECK:       exit:
; CHECK-NEXT:    ret void
entry:
  %sz = mul nuw i64 %n, 4
  %p = call ptr addrspace(200) @malloc(i64 %sz)
  br label %h
h:
  %i = phi i64 [ 0, %entry ], [ %inc, %body ]
  %c = icmp ult i64 %i, %n
  br i1 %c, label %body, label %exit
body:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  store i32 0, ptr addrspace(200) %g
  %inc = add nuw i64 %i, 1
  br label %h
exit:
  ret void
}

; A front-end check on %a and a C check on the same index. Without the
; recognizer the front-end check is kept (the C access %g2 is not covered);
; the inferred !mem.guard on %g2 must not make it look covered.
define i32 @mixed(i64 %j) {
; MIXED-LABEL: define i32 @mixed(
; MIXED:         %c = icmp ult i64 %j, 8
; MIXED-NEXT:    br i1 %c, label %ok, label %fail
; MIXED:       ok:
; MIXED-NEXT:    %g = getelementptr inbounds i32, ptr addrspace(200) %a, i64 %j
; MIXED-NOT:     bounds.set
; MIXED:         %c2 = icmp ult i64 %j, 8
; MIXED-NEXT:    br i1 %c2, label %ok2, label %fail2
; MIXED:       fail:
; MIXED-NEXT:    call addrspace(200) void @panic(i64 %j, i64 8){{$}}
; MIXED:       fail2:
; MIXED-NEXT:    call addrspace(200) void @abort(){{$}}
; Drop removes the front-end check (unchanged behavior) and keeps the C one.
; MIXED-DROP-LABEL: define i32 @mixed(
; MIXED-DROP-NOT:   icmp ult i64 %j, 8{{$}}
; MIXED-DROP:       %c2 = icmp ult i64 %j, 8
; MIXED-DROP-NEXT:  br i1 %c2, label %ok2, label %fail2
; MIXED-DROP:       fail2:
; MIXED-DROP-NEXT:  call addrspace(200) void @abort(){{$}}
entry:
  %a = alloca [8 x i32], align 4, addrspace(200)
  %c = icmp ult i64 %j, 8
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %a, i64 %j, !mem.guard !0
  %v = load i32, ptr addrspace(200) %g
  %c2 = icmp ult i64 %j, 8
  br i1 %c2, label %ok2, label %fail2
ok2:
  %g2 = getelementptr inbounds [8 x i32], ptr addrspace(200) %a, i64 0, i64 %j
  store i32 %v, ptr addrspace(200) %g2
  ret i32 %v
fail:
  call void @panic(i64 %j, i64 8) [ "mem.check"(ptr addrspace(200) %a, i64 8, i64 4, i64 1, i64 0) ]
  unreachable
fail2:
  call void @abort()
  unreachable
}
!0 = !{i64 1}

; [LLM-generated] The default policy removes a check only under panic=abort, where a trap is equivalent to the panic.
!llvm.module.flags = !{!9000}
!9000 = !{i32 4, !"cheri.panic", !"abort"}

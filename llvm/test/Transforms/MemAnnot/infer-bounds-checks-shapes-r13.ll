; [LLM-generated] Round 13 (-cheri-infer-shapes-r13): two loop shapes proven
; from the IR alone.
; first_sum: a p != end loop (rotated: p + 4 == end exits) over [b, end) with
;   end = gep inbounds nuw b, (n << 2) and n != 0 tested before the loop:
;   b <u end and end - b a multiple of 4, so p reaches end by whole steps.
;   Negative: no n != 0 test (n == 0 would run past end): not matched.
; move_tail: a p <u end loop whose start is s = gep q, cap.diff(end, q + 4),
;   i.e. end - 4 by address: end - s = 4, a whole step. Negative: q + 6
;   (end - s = 6, not a multiple of the 4-byte step): not matched.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-shapes-r13 -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=ON
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-shapes-r13 -cheri-infer-narrow < %s | opt -passes=verify -disable-output
; REQUIRES: asserts

; ON: first_sum: {{.*}}icmp eq ptr addrspace(200) %next, %end{{.*}} -> match unpaired fail=loop_exit shape=ptr_range,loop_ec,eq_latch,
; ON: first_sum_noguard: {{.*}}icmp eq ptr addrspace(200) %next, %end{{.*}} -> eq_no_match
; ON: move_tail: {{.*}}icmp ult ptr addrspace(200) %inext, %end{{.*}} -> match unpaired fail=loop_exit shape=ptr_range,loop_ec,
; ON: move_tail_odd: {{.*}}icmp ult ptr addrspace(200) %inext, %end{{.*}} -> ptr_no_match
; ON: matched=2

; OFF: first_sum: {{.*}} -> eq_no_match
; OFF: first_sum_noguard: {{.*}} -> eq_no_match
; OFF: move_tail: {{.*}}%inext, %end{{.*}} -> ptr_no_match
; OFF: move_tail_odd: {{.*}}%inext, %end{{.*}} -> ptr_no_match
; OFF: matched=0

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

define i32 @first_sum(ptr addrspace(200) %b, i64 %n) mustprogress {
entry:
  %z = icmp eq i64 %n, 0
  %off = shl nuw nsw i64 %n, 2
  %end = getelementptr inbounds nuw i8, ptr addrspace(200) %b, i64 %off
  br i1 %z, label %out, label %body
body:
  %t = phi i32 [ %a, %body ], [ 0, %entry ]
  %p = phi ptr addrspace(200) [ %next, %body ], [ %b, %entry ]
  %x = load i32, ptr addrspace(200) %p, align 4
  %a = add nsw i32 %x, %t
  %next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 4
  %c = icmp eq ptr addrspace(200) %next, %end
  br i1 %c, label %out, label %body
out:
  %r = phi i32 [ 0, %entry ], [ %a, %body ]
  ret i32 %r
}

define i32 @first_sum_noguard(ptr addrspace(200) %b, i64 %n) mustprogress {
entry:
  %off = shl nuw nsw i64 %n, 2
  %end = getelementptr inbounds nuw i8, ptr addrspace(200) %b, i64 %off
  br label %body
body:
  %t = phi i32 [ %a, %body ], [ 0, %entry ]
  %p = phi ptr addrspace(200) [ %next, %body ], [ %b, %entry ]
  %x = load i32, ptr addrspace(200) %p, align 4
  %a = add nsw i32 %x, %t
  %next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 4
  %c = icmp eq ptr addrspace(200) %next, %end
  br i1 %c, label %out, label %body
out:
  ret i32 %a
}

define i32 @move_tail(ptr addrspace(200) %q, ptr addrspace(200) %end) {
entry:
  %q4 = getelementptr inbounds nuw i8, ptr addrspace(200) %q, i64 4
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %end, ptr addrspace(200) %q4)
  %s = getelementptr inbounds i8, ptr addrspace(200) %q, i64 %d
  %c0 = icmp ult ptr addrspace(200) %s, %end
  br i1 %c0, label %body, label %out
body:
  %t = phi i32 [ %a, %body ], [ 0, %entry ]
  %i = phi ptr addrspace(200) [ %inext, %body ], [ %s, %entry ]
  %x = load i32, ptr addrspace(200) %i, align 4
  %a = add nsw i32 %x, %t
  %inext = getelementptr inbounds nuw i8, ptr addrspace(200) %i, i64 4
  %c = icmp ult ptr addrspace(200) %inext, %end
  br i1 %c, label %body, label %out
out:
  %r = phi i32 [ 0, %entry ], [ %a, %body ]
  ret i32 %r
}

define i32 @move_tail_odd(ptr addrspace(200) %q, ptr addrspace(200) %end) {
entry:
  %q6 = getelementptr inbounds nuw i8, ptr addrspace(200) %q, i64 6
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %end, ptr addrspace(200) %q6)
  %s = getelementptr inbounds i8, ptr addrspace(200) %q, i64 %d
  %c0 = icmp ult ptr addrspace(200) %s, %end
  br i1 %c0, label %body, label %out
body:
  %t = phi i32 [ %a, %body ], [ 0, %entry ]
  %i = phi ptr addrspace(200) [ %inext, %body ], [ %s, %entry ]
  %x = load i32, ptr addrspace(200) %i, align 4
  %a = add nsw i32 %x, %t
  %inext = getelementptr inbounds nuw i8, ptr addrspace(200) %i, i64 4
  %c = icmp ult ptr addrspace(200) %inext, %end
  br i1 %c, label %body, label %out
out:
  %r = phi i32 [ 0, %entry ], [ %a, %body ]
  ret i32 %r
}

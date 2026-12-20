; [LLM-generated] C bounds recognizer, round 7: rotated loops and the
; valid-range question for p != end loops.
; - A counted loop to n - 1 behind the rotated guard "n > 1": the exit count
;   -1 + zext(n - 1) widens without wrap because n - 1 >=s 1 on entry (shift).
;   With only "n > 0" (n = 1 runs the loop 2^64 times) it is refused.
; - p != end: X reaches E only when the end test is the loop's only exit and
;   every instruction transfers execution (sum). Round 8: that argument
;   rests on forward progress and inbounds poison (language rules), so it
;   is part of the range-order assumption too; off, sum is refused. With another exit
;   (a found element, a comparator), a start past E runs to that exit: the
;   valid-range assumption -cheri-infer-bounds-range-order (on by default,
;   counted order_assumed) is needed; off, these are refused (find, scan_pre),
;   unless the entry guards order start and end and the step divides the gap
;   (findg: b < e, step 1).
; - *++p after ++p != end (sort's unguarded scans, an assert on the bound):
;   past the test X + step <= E, so an access at X of size <= step is in
;   range (scan_pre); an 8-byte read with step 4 is refused (scan_pre_wide).
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=5 {{.*}} order_proved={{[1-9]}}{{[0-9]*}} order_assumed={{[1-9]}}
; OFF: matched=2 {{.*}} order_assumed=0 order_rej={{[1-9]}}
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

; CHECK-LABEL: define void @shift(
; CHECK: %infer.base = getelementptr i8, ptr addrspace(200) %statp, i64 600
; CHECK: "mem.check"(ptr addrspace(200) %infer.base, i64 %wtc, i64 4,
define void @shift(ptr addrspace(200) %statp) {
entry:
  %cntp = getelementptr inbounds nuw i8, ptr addrspace(200) %statp, i64 16
  %n = load i32, ptr addrspace(200) %cntp, align 4
  %sub = add nsw i32 %n, -1
  %socks = getelementptr inbounds nuw i8, ptr addrspace(200) %statp, i64 600
  %g = icmp sgt i32 %n, 1
  br i1 %g, label %pre, label %end
pre:
  %wtc = zext nneg i32 %sub to i64
  br label %body
body:
  %iv = phi i64 [ 0, %pre ], [ %ivn, %body ]
  %ivn = add nuw nsw i64 %iv, 1
  %a1 = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %socks, i64 %ivn
  %v = load i32, ptr addrspace(200) %a1, align 4
  %a0 = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %socks, i64 %iv
  store i32 %v, ptr addrspace(200) %a0, align 4
  %ec = icmp eq i64 %ivn, %wtc
  br i1 %ec, label %end, label %body
end:
  ret void
}

; CHECK-LABEL: define void @shift_weak(
; CHECK-NOT: mem.check
define void @shift_weak(ptr addrspace(200) %statp) {
entry:
  %cntp = getelementptr inbounds nuw i8, ptr addrspace(200) %statp, i64 16
  %n = load i32, ptr addrspace(200) %cntp, align 4
  %sub = add nsw i32 %n, -1
  %socks = getelementptr inbounds nuw i8, ptr addrspace(200) %statp, i64 600
  %g = icmp sgt i32 %n, 0
  br i1 %g, label %pre, label %end
pre:
  %wtc = zext nneg i32 %sub to i64
  br label %body
body:
  %iv = phi i64 [ 0, %pre ], [ %ivn, %body ]
  %ivn = add nuw nsw i64 %iv, 1
  %a1 = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %socks, i64 %ivn
  %v = load i32, ptr addrspace(200) %a1, align 4
  %a0 = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %socks, i64 %iv
  store i32 %v, ptr addrspace(200) %a0, align 4
  %ec = icmp eq i64 %ivn, %wtc
  br i1 %ec, label %end, label %body
end:
  ret void
}

; CHECK-LABEL: define i64 @sum(
; CHECK: mem.check
define i64 @sum(ptr addrspace(200) %b, ptr addrspace(200) %e) mustprogress {
entry:
  br label %head
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %pn, %head ]
  %s = phi i64 [ 0, %entry ], [ %s1, %head ]
  %v = load i32, ptr addrspace(200) %p, align 4
  %x = sext i32 %v to i64
  %s1 = add i64 %s, %x
  %pn = getelementptr inbounds i32, ptr addrspace(200) %p, i64 1
  %done = icmp eq ptr addrspace(200) %pn, %e
  br i1 %done, label %out, label %head
out:
  ret i64 %s1
}

; CHECK-LABEL: define i32 @find(
; CHECK: mem.check
define i32 @find(ptr addrspace(200) %b, ptr addrspace(200) %e) mustprogress {
entry:
  br label %head
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %pn, %next ]
  %v = load i32, ptr addrspace(200) %p, align 4
  %hit = icmp eq i32 %v, 7
  br i1 %hit, label %found, label %next
next:
  %pn = getelementptr inbounds i32, ptr addrspace(200) %p, i64 1
  %done = icmp eq ptr addrspace(200) %pn, %e
  br i1 %done, label %out, label %head
found:
  ret i32 1
out:
  ret i32 0
}

; CHECK-LABEL: define ptr addrspace(200) @scan_pre(
; CHECK: mem.check
define ptr addrspace(200) @scan_pre(ptr addrspace(200) %b, ptr addrspace(200) %e, i32 %k) mustprogress {
entry:
  br label %head
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %pn, %body ]
  %pn = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 4
  %at = icmp eq ptr addrspace(200) %pn, %e
  br i1 %at, label %trap, label %body
trap:
  call void @llvm.trap()
  unreachable
body:
  %v = load i32, ptr addrspace(200) %pn, align 4
  %lt = icmp slt i32 %v, %k
  br i1 %lt, label %head, label %out
out:
  ret ptr addrspace(200) %pn
}

; CHECK-LABEL: define ptr addrspace(200) @scan_pre_wide(
; CHECK-NOT: mem.check
define ptr addrspace(200) @scan_pre_wide(ptr addrspace(200) %b, ptr addrspace(200) %e, i32 %k) mustprogress {
entry:
  br label %head
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %pn, %body ]
  %pn = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 4
  %at = icmp eq ptr addrspace(200) %pn, %e
  br i1 %at, label %trap, label %body
trap:
  call void @llvm.trap()
  unreachable
body:
  %v8 = load i64, ptr addrspace(200) %pn, align 4
  %v = trunc i64 %v8 to i32
  %lt = icmp slt i32 %v, %k
  br i1 %lt, label %head, label %out
out:
  ret ptr addrspace(200) %pn
}

; Proved without the switch: the entry guard b < e and step 1 give b + 1 <= e
; reached by whole steps.
; CHECK-LABEL: define i32 @findg(
; CHECK: mem.check
define i32 @findg(ptr addrspace(200) %b, ptr addrspace(200) %e) mustprogress {
entry:
  %ok = icmp ult ptr addrspace(200) %b, %e
  br i1 %ok, label %head, label %out
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %pn, %next ]
  %v = load i8, ptr addrspace(200) %p, align 1
  %hit = icmp eq i8 %v, 7
  br i1 %hit, label %found, label %next
next:
  %pn = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %done = icmp eq ptr addrspace(200) %pn, %e
  br i1 %done, label %out, label %head
found:
  ret i32 1
out:
  ret i32 0
}

; CHECK-LABEL: declare void @llvm.trap()
declare void @llvm.trap()

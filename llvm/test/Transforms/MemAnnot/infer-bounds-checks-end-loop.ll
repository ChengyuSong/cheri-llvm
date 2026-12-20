; [LLM-generated] C bounds recognizer, round 6: iterator loops (p != end).
; The exit test X == E with X = {s + c,+,step} non-wrapping, E loop
; invariant, the access at X - c with size <= c, in a loop that must make
; progress: every access lies in [s, E). Limit E - s bytes, materialized as
; %infer.len = llvm.cheri.cap.diff(E, s). Strength unpaired (proved).
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-infer-elide-paired=false -cheri-contract-param-pairs=false -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-stats < %s | FileCheck %s --check-prefix=PP
; RUN: opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=2 {{.*}} end_loop=2
; OFF: matched=0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

; CHECK-LABEL: define i64 @sum_it(
; CHECK: %infer.len = call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
; CHECK: "mem.check"(ptr addrspace(200) %b, i64 %infer.len, i64 1, i64 {{[0-9]+}}, i64 721408)
define i64 @sum_it(ptr addrspace(200) %v) mustprogress {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %ep = getelementptr inbounds nuw i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %empty = icmp eq ptr addrspace(200) %b, %e
  br i1 %empty, label %done, label %loop
loop:
  %s = phi i64 [ %add, %loop ], [ 0, %entry ]
  %p = phi ptr addrspace(200) [ %p.next, %loop ], [ %b, %entry ]
  %x = load i64, ptr addrspace(200) %p
  %add = add i64 %x, %s
  %p.next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 8
  %c = icmp eq ptr addrspace(200) %p.next, %e
  br i1 %c, label %done, label %loop
done:
  %r = phi i64 [ 0, %entry ], [ %add, %loop ]
  ret i64 %r
}

; Refused: the end is reloaded every iteration (a char store may change it).
; CHECK-LABEL: define void @fill_reload(
; CHECK-NOT: mem.check
define void @fill_reload(ptr addrspace(200) %v, i8 %c0) mustprogress {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %ep = getelementptr inbounds nuw i8, ptr addrspace(200) %v, i64 16
  %e0 = load ptr addrspace(200), ptr addrspace(200) %ep
  %empty = icmp eq ptr addrspace(200) %b, %e0
  br i1 %empty, label %done, label %loop
loop:
  %p = phi ptr addrspace(200) [ %p.next, %loop ], [ %b, %entry ]
  store i8 %c0, ptr addrspace(200) %p
  %p.next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 1
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %c = icmp eq ptr addrspace(200) %p.next, %e
  br i1 %c, label %done, label %loop
done:
  ret void
}

; Refused: no forward-progress guarantee.
; CHECK-LABEL: define i64 @no_progress(
; CHECK-NOT: mem.check
define i64 @no_progress(ptr addrspace(200) %b, ptr addrspace(200) %e) {
entry:
  %empty = icmp eq ptr addrspace(200) %b, %e
  br i1 %empty, label %done, label %loop
loop:
  %s = phi i64 [ %add, %loop ], [ 0, %entry ]
  %p = phi ptr addrspace(200) [ %p.next, %loop ], [ %b, %entry ]
  %x = load i64, ptr addrspace(200) %p
  %add = add i64 %x, %s
  %p.next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 8
  %c = icmp eq ptr addrspace(200) %p.next, %e
  br i1 %c, label %done, label %loop
done:
  %r = phi i64 [ 0, %entry ], [ %add, %loop ]
  ret i64 %r
}

; Refused: the access (16 bytes at p) reaches past p.next = p + 8.
; CHECK-LABEL: define i128 @too_wide(
; CHECK-NOT: mem.check
; CHECK: ret i128
define i128 @too_wide(ptr addrspace(200) %b, ptr addrspace(200) %e) mustprogress {
entry:
  %empty = icmp eq ptr addrspace(200) %b, %e
  br i1 %empty, label %done, label %loop
loop:
  %s = phi i128 [ %add, %loop ], [ 0, %entry ]
  %p = phi ptr addrspace(200) [ %p.next, %loop ], [ %b, %entry ]
  %x = load i128, ptr addrspace(200) %p
  %add = add i128 %x, %s
  %p.next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 8
  %c = icmp eq ptr addrspace(200) %p.next, %e
  br i1 %c, label %done, label %loop
done:
  %r = phi i128 [ 0, %entry ], [ %add, %loop ]
  ret i128 %r
}

; Countdown: for (ps = p + n; ps != p;) use(*--ps). Accesses in [p, p + n).
; CHECK-LABEL: define i64 @find_last(
; CHECK: %infer.len = call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %start, ptr addrspace(200) %p)
; CHECK: "mem.check"(ptr addrspace(200) %p, i64 %infer.len, i64 1, i64 {{[0-9]+}}, i64 721408)
; RC-50: -cheri-contract-param-pairs is on by default: the countdown's pair (p, n) is proven
; and the check is upgraded from unpaired (strength 11) to used_param (5).
; PP-LABEL: define i64 @find_last(
; PP: "mem.check"(ptr addrspace(200) %p, i64 %infer.len, i64 1, i64 {{[0-9]+}}, i64 328192)
define i64 @find_last(ptr addrspace(200) %p, i64 %n) mustprogress {
entry:
  %start = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %n
  br label %head
head:
  %ps = phi ptr addrspace(200) [ %start, %entry ], [ %dec, %body ]
  %at = icmp eq ptr addrspace(200) %ps, %p
  br i1 %at, label %none, label %body
body:
  %dec = getelementptr inbounds i8, ptr addrspace(200) %ps, i64 -1
  %c = load i8, ptr addrspace(200) %dec
  %hit = icmp eq i8 %c, 32
  br i1 %hit, label %found, label %head
found:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %dec, ptr addrspace(200) %p)
  ret i64 %d
none:
  ret i64 -1
}

; Refused: reads *ps before the decrement (ps may be p + n, one past).
; CHECK-LABEL: define i64 @find_last_off_by_one(
; CHECK-NOT: mem.check
; CHECK: ret i64 -1
define i64 @find_last_off_by_one(ptr addrspace(200) %p, i64 %n) mustprogress {
entry:
  %start = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %n
  br label %head
head:
  %ps = phi ptr addrspace(200) [ %start, %entry ], [ %dec, %body ]
  %at = icmp eq ptr addrspace(200) %ps, %p
  br i1 %at, label %none, label %body
body:
  %c = load i8, ptr addrspace(200) %ps
  %dec = getelementptr inbounds i8, ptr addrspace(200) %ps, i64 -1
  %hit = icmp eq i8 %c, 32
  br i1 %hit, label %found, label %head
found:
  ret i64 0
none:
  ret i64 -1
}

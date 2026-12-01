; [LLM-generated] C bounds recognizer, round 7: !empty() before front()/back().
; - n != 0 before an access exactly at d, with (d, n) paired (here two
;   parameters, used_param): n >= 1, so [d, d + esz) is in [d, d + n * esz).
;   Proved. n must also act as d's length somewhere (an access based on d
;   whose offset or length mentions n: d[n - 1], memcpy(d, .., n)).
;   Refused when n is only tested (a flag, a divisor), when the pair is not
;   recognized (n unrelated) or the access is past element 0 (d[1]).
; - b != e for a begin/end pair (two fields of one object, or two
;   parameters) before *b (front) or e[-1] (back): needs the valid-range
;   assumption (-cheri-infer-bounds-range-order: b <= e, e - b a multiple of
;   the element size), then b + esz <= e. Limit e - b. Refused off, and for
;   two pointers that are not a pair.
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-non-empty=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=NONE
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=3 {{.*}} non_empty_int=1 non_empty_ptr=2
; OFF: matched=1 {{.*}} non_empty_int=1 non_empty_ptr=0
; NONE: matched=0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.trap()

; CHECK-LABEL: define void @clear(
; CHECK: "mem.check"(ptr addrspace(200) %d, i64 %n, i64 4,
define void @clear(ptr addrspace(200) %d, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %out, label %put
put:
  store i32 0, ptr addrspace(200) %d, align 4
  %nm1 = add i64 %n, -1
  %last = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %nm1
  store i32 0, ptr addrspace(200) %last, align 4
  br label %out
out:
  ret void
}

; Refused: n is never used as d's length (a flag or a divisor tested
; against 0, then an unrelated dereference of d).
; CHECK-LABEL: define void @flag(
; CHECK-NOT: mem.check
define void @flag(ptr addrspace(200) %d, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %out, label %put
put:
  store i32 0, ptr addrspace(200) %d, align 4
  br label %out
out:
  ret void
}

; Refused: n is not paired with d (a loaded count of another object).
; CHECK-LABEL: define void @clear_other(
; CHECK-NOT: mem.check
define void @clear_other(ptr addrspace(200) %d, ptr addrspace(200) %q) {
entry:
  %n = load i64, ptr addrspace(200) %q, align 8
  %z = icmp eq i64 %n, 0
  br i1 %z, label %out, label %put
put:
  store i32 0, ptr addrspace(200) %d, align 4
  br label %out
out:
  ret void
}

; Refused: d[1] needs n >= 2.
; CHECK-LABEL: define void @clear_second(
; CHECK-NOT: mem.check
define void @clear_second(ptr addrspace(200) %d, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %out, label %put
put:
  %d1 = getelementptr inbounds i32, ptr addrspace(200) %d, i64 1
  store i32 0, ptr addrspace(200) %d1, align 4
  br label %out
out:
  ret void
}

; CHECK-LABEL: define i32 @front(
; CHECK: %infer.len = call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
; CHECK: "mem.check"(ptr addrspace(200) %b, i64 %infer.len, i64 1,
define i32 @front(ptr addrspace(200) %v) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16
  %ep = getelementptr inbounds nuw i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16
  %em = icmp eq ptr addrspace(200) %b, %e
  br i1 %em, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %x = load i32, ptr addrspace(200) %b, align 4
  ret i32 %x
}

; CHECK-LABEL: define i32 @back(
; CHECK: "mem.check"(ptr addrspace(200) %b, i64 %infer.len{{[0-9]*}}, i64 1,
define i32 @back(ptr addrspace(200) %v) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16
  %ep = getelementptr inbounds nuw i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16
  %em = icmp eq ptr addrspace(200) %b, %e
  br i1 %em, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %last = getelementptr inbounds i8, ptr addrspace(200) %e, i64 -4
  %x = load i32, ptr addrspace(200) %last, align 4
  ret i32 %x
}

; Refused: p and q come from different objects (a list walk, not a range).
; CHECK-LABEL: define i32 @not_pair(
; CHECK-NOT: mem.check
define i32 @not_pair(ptr addrspace(200) %v, ptr addrspace(200) %w) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16
  %e = load ptr addrspace(200), ptr addrspace(200) %w, align 16
  %em = icmp eq ptr addrspace(200) %b, %e
  br i1 %em, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %x = load i32, ptr addrspace(200) %b, align 4
  ret i32 %x
}

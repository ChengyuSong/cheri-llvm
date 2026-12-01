; [LLM-generated] C bounds recognizer, round 8: defaults are proven-only.
; A bounds check exists to catch undefined behavior, so no rule may rely on
; the program obeying a language or library rule. Off by default:
; used-param, check-range, deref-param, loaded-pair, ptr-diff-fields,
; range-order (including the single-exit "start reaches end" argument) and
; the b != e front/back rule. The same checks are labeled unpaired (721408)
; when the fact "the guarded accesses lie in [base, base + limit * esz)"
; follows from the compare alone, and refused otherwise.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ASSUME
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=6 {{.*}} match_used_param=0 match_len_le_cap=0 match_check_range=0 match_ptr_diff=0 match_deref_param=0 match_loaded_pair=0 match_unpaired=6
; STATS-SAME: order_proved=0 order_assumed=0 order_rej=2
; ASSUME: matched=11 {{.*}} match_used_param=3 {{.*}} match_check_range=1 match_ptr_diff=1 match_deref_param=1 match_loaded_pair=2 match_unpaired=3
; ASSUME-SAME: order_assumed=3 order_rej=0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))
declare void @llvm.trap()

; (ptr p, i64 n) parameters: the fact is proved (inbounds index below n), the
; pairing is not claimed.
; CHECK-LABEL: define i32 @param_pair(
; CHECK: "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4, i64 {{[0-9]+}}, i64 721408)
define i32 @param_pair(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
bad:
  ret i32 -1
}

; Refused by default: without inbounds, i * 4 may wrap below a variable n
; (used_param used to label it on the claim that n counts p's elements).
; CHECK-LABEL: define i32 @param_pair_wrap(
; CHECK-NOT: mem.check
define i32 @param_pair_wrap(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
bad:
  ret i32 -1
}

; A constant limit on a field (check_range): unpaired; that the field has 7
; elements is the C type, not claimed.
; CHECK-LABEL: define i32 @field_const(
; CHECK: "mem.check"(ptr addrspace(200) %f, i64 7, i64 4, i64 {{[0-9]+}}, i64 721408)
define i32 @field_const(ptr addrspace(200) %s, i64 %i) {
entry:
  %f = getelementptr inbounds i8, ptr addrspace(200) %s, i64 8
  %c = icmp ult i64 %i, 7
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr i32, ptr addrspace(200) %f, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
bad:
  ret i32 -1
}

; dereferenceable(64) is the language rule for references: unpaired.
; CHECK-LABEL: define i32 @deref_ref(
; CHECK: "mem.check"(ptr addrspace(200) %a, i64 16, i64 4, i64 {{[0-9]+}}, i64 721408)
define i32 @deref_ref(ptr addrspace(200) dereferenceable(64) %a, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %a, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
bad:
  ret i32 -1
}

; data and size loaded from one object (span): unpaired.
; CHECK-LABEL: define i32 @span_at(
; CHECK: "mem.check"(ptr addrspace(200) %d, i64 %n, i64 4, i64 {{[0-9]+}}, i64 721408)
define i32 @span_at(ptr addrspace(200) %s, i64 %i) {
entry:
  %d = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %np = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %n = load i64, ptr addrspace(200) %np, align 8
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
bad:
  ret i32 -1
}

; Refused by default: s[i] after i <= size with a loaded size that may be
; the maximum (n + 1 wraps); only the string invariant size < capacity
; (loaded-pair) would make it a check.
; CHECK-LABEL: define i8 @str_term(
; CHECK-NOT: mem.check
define i8 @str_term(ptr addrspace(200) %s, i64 %i) {
entry:
  %d = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %np = getelementptr inbounds i8, ptr addrspace(200) %s, i64 16
  %n = load i64, ptr addrspace(200) %np, align 8
  %c = icmp ule i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %i
  %v = load i8, ptr addrspace(200) %g
  ret i8 %v
bad:
  ret i8 0
}

; i < (end - begin) / 4 with begin/end loaded fields: unpaired (the fields
; describing one buffer is the container invariant).
; CHECK-LABEL: define i32 @vec_at(
; CHECK: "mem.check"(ptr addrspace(200) %b, i64 %q, i64 4, i64 {{[0-9]+}}, i64 721408)
define i32 @vec_at(ptr addrspace(200) %v, i64 %i) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %q = ashr exact i64 %d, 2
  %c = icmp ult i64 %i, %q
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %g
  ret i32 %x
bad:
  ret i32 -1
}

; Refused by default: p != end with another exit; a start past end runs to
; that exit (the valid-range assumption).
; CHECK-LABEL: define i32 @find(
; CHECK-NOT: mem.check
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

; Refused by default: the single-exit argument (a start past end only ends
; in UB) rests on forward progress and inbounds poison.
; CHECK-LABEL: define i64 @sum(
; CHECK-NOT: mem.check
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

; Refused by default: front() after b != e (b <= e is the container
; invariant).
; CHECK-LABEL: define i32 @front(
; CHECK-NOT: mem.check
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

; n != 0 before d[0], n used as d's length (d[n - 1]): proved, unpaired.
; CHECK-LABEL: define void @clear(
; CHECK: "mem.check"(ptr addrspace(200) %d, i64 %n, i64 4, i64 {{[0-9]+}}, i64 721408)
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

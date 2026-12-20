; [LLM-generated] C bounds recognizer, round 4: pointer-difference pairs
; (strength ptr_diff 8 -> kind 524800) and dereferenceable parameters with a
; constant limit (strength deref_param 9 -> kind 590336).
; ptr_diff: i < (End - Begin) / esz guards Begin[i]. The fact only claims
; i < D and the compare proves it; End below Begin would make D huge, the
; claim still holds. End is paired with Begin by derivation (End = Begin plus
; non-negative no-wrap steps) or as two fields of one object (container
; begin/end; -cheri-infer-bounds-ptr-diff-fields, a naming convention the
; fact does not use).
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-ptr-diff-fields=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=NOFIELDS
; RUN: opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-ptr-diff=false -cheri-infer-bounds-deref-param=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; The narrowing trial never narrows below a proved access (len * esz may not wrap).
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-narrow < %s | FileCheck %s --check-prefix=NARROW

; STATS: matched=5 {{.*}} match_ptr_diff=3 match_deref_param=2
; STATS-SAME: ptr_diff_derived=1 ptr_diff_fields=2 ptr_diff_rej=3 deref_small=1
; NOFIELDS: matched=3 {{.*}} match_ptr_diff=1 match_deref_param=2
; OFF: matched=0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))
declare void @abort() noreturn

; std::vector<int>::operator[] under hardening: begin at +0, end at +8 of one object.
; CHECK-LABEL: define i32 @vec_index(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %b, i64 %d, i64 4, i64 {{[0-9]+}}, i64 524800) ]
; CHECK:         %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %b, i64 %i, !mem.guard
; NARROW-LABEL: define i32 @vec_index(
; NARROW:         icmp ugt i64 %d, %i
; Round 5: the byte length is the difference itself (no multiply, no saturation).
; NARROW-NOT:     umul.with.overflow
; NARROW:         @llvm.umin.i64(i64 %diff,
; NARROW:         @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b,
; NARROW:         call addrspace(200) void @abort()
define i32 @vec_index(ptr addrspace(200) %v, i64 %i) {
entry:
  %ep = getelementptr inbounds nuw i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = ashr exact i64 %diff, 2
  %c = icmp ugt i64 %d, %i
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; End derived from Begin (end = begin + n), ptrtoint difference, lshr: proved pairing.
; CHECK-LABEL: define void @derived(
; CHECK:         "mem.check"(ptr addrspace(200) %b, i64 %d, i64 4, i64 {{[0-9]+}}, i64 524800)
; CHECK:         %p = getelementptr inbounds i32, ptr addrspace(200) %b, i64 %i, !mem.guard
define void @derived(ptr addrspace(200) %b, i64 %n, i64 %i) {
entry:
  %e = getelementptr inbounds nuw i32, ptr addrspace(200) %b, i64 %n
  %ei = ptrtoint ptr addrspace(200) %e to i64
  %bi = ptrtoint ptr addrspace(200) %b to i64
  %diff = sub i64 %ei, %bi
  %d = lshr i64 %diff, 2
  %c = icmp ult i64 %i, %d
  br i1 %c, label %ok, label %out
ok:
  %p = getelementptr inbounds i32, ptr addrspace(200) %b, i64 %i
  store i32 0, ptr addrspace(200) %p
  br label %out
out:
  ret void
}

; Byte difference (string-like begin/end fields), esz 1.
; CHECK-LABEL: define i8 @bytes(
; CHECK:         "mem.check"(ptr addrspace(200) %b, i64 %diff, i64 1, i64 {{[0-9]+}}, i64 524800)
; CHECK:         !mem.guard
define i8 @bytes(ptr addrspace(200) %v, i64 %i) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %c = icmp ult i64 %i, %diff
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds i8, ptr addrspace(200) %b, i64 %i
  %x = load i8, ptr addrspace(200) %p
  ret i8 %x
}

; Refused: End loaded from a different object (%w, not %v).
; CHECK-LABEL: define i32 @end_other_object(
; CHECK-NOT:     mem.check
; CHECK-NOT:     !mem.guard
; CHECK:         ret i32
define i32 @end_other_object(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %i) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = ashr exact i64 %diff, 2
  %c = icmp ult i64 %i, %d
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; Refused: non-strict compare i <= D (index D is one past the range).
; CHECK-LABEL: define i32 @non_strict(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @non_strict(ptr addrspace(200) %v, i64 %i) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = ashr exact i64 %diff, 2
  %c = icmp ule i64 %i, %d
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; Refused: limit D + 1 (unsigned wrap at D = 2^64 - 1, and one past the range).
; CHECK-LABEL: define i32 @plus_one(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @plus_one(ptr addrspace(200) %v, i64 %i) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = ashr exact i64 %diff, 2
  %d1 = add i64 %d, 1
  %c = icmp ult i64 %i, %d1
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; Refused: element size mismatch (count of 4-byte elements, 8-byte access stride).
; CHECK-LABEL: define i64 @esz_mismatch(
; CHECK-NOT:     mem.check
; CHECK:         ret i64
define i64 @esz_mismatch(ptr addrspace(200) %v, i64 %i) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = ashr exact i64 %diff, 2
  %c = icmp ult i64 %i, %d
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [8 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i64, ptr addrspace(200) %p
  ret i64 %x
}

; Refused: the access (8 bytes) is wider than the 4-byte element.
; CHECK-LABEL: define i64 @wide_access(
; CHECK-NOT:     mem.check
; CHECK:         ret i64
define i64 @wide_access(ptr addrspace(200) %v, i64 %i) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = ashr exact i64 %diff, 2
  %c = icmp ult i64 %i, %d
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i64, ptr addrspace(200) %p
  ret i64 %x
}

; Refused: the difference subtracts another pointer than the access base.
; CHECK-LABEL: define i32 @other_begin(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @other_begin(ptr addrspace(200) %v, ptr addrspace(200) %q, i64 %i) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = ashr exact i64 %diff, 2
  %c = icmp ult i64 %i, %d
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) %q, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; std::array<int, 16>& a; a[i] / a.at(i): dereferenceable(64) at offset 0, 16 * 4 <= 64.
; CHECK-LABEL: define i32 @arr_index(
; CHECK:         "mem.check"(ptr addrspace(200) %a, i64 16, i64 4, i64 {{[0-9]+}}, i64 591360)
; CHECK:         %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %a, i64 %i, !mem.guard
define i32 @arr_index(ptr addrspace(200) dereferenceable(64) %a, i64 %i) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %a, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; Array-typed GEP form, unsigned int index: also deref_param.
; CHECK-LABEL: define void @arr_store(
; CHECK:         "mem.check"(ptr addrspace(200) %a, i32 16, i64 4, i64 {{[0-9]+}}, i64 591360)
; CHECK:         !mem.guard
define void @arr_store(ptr addrspace(200) dereferenceable(64) %a, i32 %i) {
entry:
  %c = icmp ult i32 %i, 16
  br i1 %c, label %ok, label %out
ok:
  %x = zext i32 %i to i64
  %p = getelementptr inbounds [16 x i32], ptr addrspace(200) %a, i64 0, i64 %x
  store i32 1, ptr addrspace(200) %p
  br label %out
out:
  ret void
}

; Refused: dereferenceable(60) is smaller than 16 * 4.
; CHECK-LABEL: define i32 @deref_small(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @deref_small(ptr addrspace(200) dereferenceable(60) %a, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) %a, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; Refused: no dereferenceable attribute.
; CHECK-LABEL: define i32 @no_deref(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @no_deref(ptr addrspace(200) %a, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) %a, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

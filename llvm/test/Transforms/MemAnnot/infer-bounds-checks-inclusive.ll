; [LLM-generated] C bounds recognizer, round 6: inclusive checks i <= n
; guarding p[i] are labeled with limit n + 1 (%infer.len = add nuw n, 1).
; Proved when n + 1 cannot wrap (n's range, or a signed i <=s n with i >= 0);
; for a loaded (data, size) pair (std::string operator[], i <= size) it is
; the stated assumption of -cheri-infer-bounds-inclusive: element n (the
; terminator) exists, so size < capacity and size + 1 does not wrap.
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-inclusive=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=3 {{.*}} incl_proved=2 incl_assumed=1
; OFF: matched=0

; CHECK-LABEL: define i8 @string_index(
; CHECK: %infer.len = add nuw i64 %n, 1
; CHECK: "mem.check"(ptr addrspace(200) %d, i64 %infer.len, i64 1, i64 {{[0-9]+}}, i64 655872)
; CHECK-LABEL: define i8 @narrow_limit(
; CHECK: %infer.len = add nuw i64 %n, 1
; CHECK: "mem.check"(ptr addrspace(200) %p, i64 %infer.len, i64 1, i64 {{[0-9]+}}, i64 721408)
; CHECK-LABEL: define i32 @signed_limit(
; CHECK: %infer.len = add nuw i32 %n, 1
; CHECK: "mem.check"(ptr addrspace(200) %p, i32 %infer.len, i64 4, i64 {{[0-9]+}}, i64 721408)
; Refused: n + 1 may wrap and n is not a loaded pair's size.
; CHECK-LABEL: define i8 @may_wrap(
; CHECK-NOT: mem.check
; Refused: the access is wider than an element.
; CHECK-LABEL: define i16 @wide(
; CHECK-NOT: mem.check
; CHECK: ret i16
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.trap() noreturn
@g = external addrspace(200) global i64

define i8 @string_index(ptr addrspace(200) %s, i64 %i) {
entry:
  %np = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %n = load i64, ptr addrspace(200) %np
  %c = icmp ugt i64 %i, %n
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %p = getelementptr inbounds nuw i8, ptr addrspace(200) %d, i64 %i
  %x = load i8, ptr addrspace(200) %p
  ret i8 %x
}

define i8 @narrow_limit(ptr addrspace(200) %p, i64 %i, ptr addrspace(200) %np) {
entry:
  %n8 = load i8, ptr addrspace(200) %np
  %n = zext i8 %n8 to i64
  %c = icmp ule i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  %x = load i8, ptr addrspace(200) %a
  ret i8 %x
}

define i32 @signed_limit(ptr addrspace(200) %p, i32 %i, i32 %n) {
entry:
  %nn = icmp sge i32 %i, 0
  %c = icmp sle i32 %i, %n
  %both = and i1 %nn, %c
  br i1 %both, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %ie = zext nneg i32 %i to i64
  %a = getelementptr inbounds [4 x i8], ptr addrspace(200) %p, i64 %ie
  %x = load i32, ptr addrspace(200) %a
  ret i32 %x
}

define i8 @may_wrap(ptr addrspace(200) %p, i64 %i) {
entry:
  %n = load i64, ptr addrspace(200) @g
  %c = icmp ule i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  %x = load i8, ptr addrspace(200) %a
  ret i8 %x
}

define i16 @wide(ptr addrspace(200) %p, i64 %i, ptr addrspace(200) %np) {
entry:
  %n8 = load i8, ptr addrspace(200) %np
  %n = zext i8 %n8 to i64
  %c = icmp ule i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %a = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  %x = load i16, ptr addrspace(200) %a
  ret i16 %x
}

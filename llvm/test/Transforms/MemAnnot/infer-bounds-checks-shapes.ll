; [LLM-generated] C bounds recognizer, round 3 shapes (cheri-infer-bounds-checks).
; Each positive case gets an inferred "mem.check" (CHKF_Inferred = 512,
; strength in bits 16..19: const_n 3 -> 197120, used_param 5 -> 328192,
; check_range 7 -> 459264) and !mem.guard on the guarded access; each
; negative case is only counted. The pass never changes a compare or a branch.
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
; Each new shape can be switched off.
; RUN: opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-range=false -cheri-infer-bounds-check-range=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF

; STATS: matched=8 {{.*}} match_const_n=2 {{.*}} match_used_param=5 {{.*}} match_check_range=1
; STATS-SAME: shape_signed_nn=1 shape_ptr_range=1 shape_call=2 shape_loop_ec=3 shape_coinduction=3 shape_countdown=1 shape_eq_latch=3 shape_check_range=1 scev_guard=1
; OFF: matched=0 {{.*}} shape_signed_nn=0 shape_ptr_range=0 shape_call=0 shape_loop_ec=0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @abort() noreturn
declare void @llvm.memcpy.p200.p200.i64(ptr addrspace(200), ptr addrspace(200), i64, i1)
declare i64 @strlcpy(ptr addrspace(200), ptr addrspace(200), i64)
declare i32 @use(i32)

@g = addrspace(200) global [16 x i8] zeroinitializer
@tab = addrspace(200) constant [4 x i32] [i32 1, i32 2, i32 3, i32 0]

; (a) int i; if (i < 16) g[i] = 1;  index widened with zext nneg
; CHECK-LABEL: define void @signed_zext_nneg(
; CHECK:         %c = icmp slt i32 %i, 16
; CHECK-NEXT:    br i1 %c, label %ok, label %{{.*}}
; CHECK:         call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) @g, i32 16, i64 1, i64 {{[0-9]+}}, i64 197120) ]
; CHECK:         %p = getelementptr inbounds [16 x i8], ptr addrspace(200) @g, i64 0, i64 %x, !mem.guard
define void @signed_zext_nneg(i32 %i) {
entry:
  %c = icmp slt i32 %i, 16
  br i1 %c, label %ok, label %out
ok:
  %x = zext nneg i32 %i to i64
  %p = getelementptr inbounds [16 x i8], ptr addrspace(200) @g, i64 0, i64 %x
  store i8 1, ptr addrspace(200) %p
  br label %out
out:
  ret void
}

; (a) negative: plain zext (i may be negative and the index is then huge, not proven)
; CHECK-LABEL: define void @signed_plain_zext(
; CHECK-NOT:     mem.check
; CHECK-NOT:     !mem.guard
; CHECK:         ret void
define void @signed_plain_zext(i32 %i) {
entry:
  %c = icmp slt i32 %i, 16
  br i1 %c, label %ok, label %out
ok:
  %x = zext i32 %i to i64
  %p = getelementptr inbounds [16 x i8], ptr addrspace(200) @g, i64 0, i64 %x
  store i8 1, ptr addrspace(200) %p
  br label %out
out:
  ret void
}

; (b) end = buf + len; q = buf + off; if (q + 4 <= end) *(int *)q = v;
; CHECK-LABEL: define i32 @ptr_range(
; CHECK:         store i32 %v, ptr addrspace(200) %q, align 4, !mem.guard
; CHECK:         "mem.check"(ptr addrspace(200) %buf, i64 %len, i64 1, i64 {{[0-9]+}}, i64 328192)
define i32 @ptr_range(ptr addrspace(200) %buf, i64 %len, i64 %off, i32 %v) {
entry:
  %end = getelementptr inbounds i8, ptr addrspace(200) %buf, i64 %len
  %q = getelementptr inbounds nuw i8, ptr addrspace(200) %buf, i64 %off
  %q4 = getelementptr inbounds nuw i8, ptr addrspace(200) %q, i64 4
  %c = icmp ugt ptr addrspace(200) %q4, %end
  br i1 %c, label %bad, label %ok
ok:
  store i32 %v, ptr addrspace(200) %q
  ret i32 0
bad:
  ret i32 -1
}

; (b) negative: the store is 8 bytes but only 4 were checked
; CHECK-LABEL: define i32 @ptr_range_short(
; CHECK-NOT:     mem.check
; CHECK-NOT:     !mem.guard
; CHECK:         ret i32 -1
define i32 @ptr_range_short(ptr addrspace(200) %buf, i64 %len, i64 %off, i64 %v) {
entry:
  %end = getelementptr inbounds i8, ptr addrspace(200) %buf, i64 %len
  %q = getelementptr inbounds nuw i8, ptr addrspace(200) %buf, i64 %off
  %q4 = getelementptr inbounds nuw i8, ptr addrspace(200) %q, i64 4
  %c = icmp ugt ptr addrspace(200) %q4, %end
  br i1 %c, label %bad, label %ok
ok:
  store i64 %v, ptr addrspace(200) %q
  ret i32 0
bad:
  ret i32 -1
}

; (c) for (i = 0; i != n; i++) *d++ = 0;  i counts, d advances in lockstep
; CHECK-LABEL: define void @coinduction(
; CHECK:         store i8 0, ptr addrspace(200) %d, align 1, !mem.guard
; CHECK:         "mem.check"(ptr addrspace(200) %dst, i64 %n, i64 1, i64 {{[0-9]+}}, i64 328192)
define void @coinduction(ptr addrspace(200) %dst, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %d = phi ptr addrspace(200) [ %dst, %entry ], [ %d1, %loop ]
  store i8 0, ptr addrspace(200) %d
  %d1 = getelementptr inbounds nuw i8, ptr addrspace(200) %d, i64 1
  %i1 = add nuw i64 %i, 1
  %e = icmp eq i64 %i1, %n
  br i1 %e, label %exit, label %loop
exit:
  ret void
}

; (d) if (len > size) return -1; memcpy(dst, src, len);
; CHECK-LABEL: define i32 @memcpy_len(
; CHECK:         call addrspace(200) void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %len, i1 false), !mem.guard
; CHECK:         "mem.check"(ptr addrspace(200) %dst, i64 %size, i64 1, i64 {{[0-9]+}}, i64 328192)
define i32 @memcpy_len(ptr addrspace(200) %dst, i64 %size, ptr addrspace(200) %src, i64 %len) {
entry:
  %c = icmp ugt i64 %len, %size
  br i1 %c, label %bad, label %ok
ok:
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %len, i1 false)
  ret i32 0
bad:
  ret i32 -1
}

; (d) if (len >= size) return -1; strlcpy(dst + 1, src, len); (writes [1, 1 + len) <= size)
; CHECK-LABEL: define i32 @strlcpy_len(
; CHECK:         %r = call addrspace(200) i64 @strlcpy(ptr addrspace(200) %d1, ptr addrspace(200) %src, i64 %len), !mem.guard
; CHECK:         "mem.check"(ptr addrspace(200) %dst, i64 %size, i64 1, i64 {{[0-9]+}}, i64 328192)
define i32 @strlcpy_len(ptr addrspace(200) %dst, i64 %size, ptr addrspace(200) %src, i64 %len) {
entry:
  %c = icmp uge i64 %len, %size
  br i1 %c, label %bad, label %ok
ok:
  %d1 = getelementptr inbounds nuw i8, ptr addrspace(200) %dst, i64 1
  %r = call i64 @strlcpy(ptr addrspace(200) %d1, ptr addrspace(200) %src, i64 %len)
  ret i32 0
bad:
  ret i32 -1
}

; (d) negative: dst + 2 with the same test may write one byte past size
; CHECK-LABEL: define i32 @strlcpy_len_off2(
; CHECK-NOT:     mem.check
; CHECK-NOT:     !mem.guard
; CHECK:         ret i32 -1
define i32 @strlcpy_len_off2(ptr addrspace(200) %dst, i64 %size, ptr addrspace(200) %src, i64 %len) {
entry:
  %c = icmp uge i64 %len, %size
  br i1 %c, label %bad, label %ok
ok:
  %d2 = getelementptr inbounds nuw i8, ptr addrspace(200) %dst, i64 2
  %r = call i64 @strlcpy(ptr addrspace(200) %d2, ptr addrspace(200) %src, i64 %len)
  ret i32 0
bad:
  ret i32 -1
}

; (e) strlcpy body: if (n != 0) while (--n != 0) { if ((*d++ = *s++) == 0) break; }
; CHECK-LABEL: define void @countdown(
; CHECK:         "mem.check"(ptr addrspace(200) %dst, i64 %dsize, i64 1, i64 {{[0-9]+}}, i64 328192)
; CHECK:         store i8 %ch, ptr addrspace(200) %d, align 1, !mem.guard
define void @countdown(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %dsize) {
entry:
  %z = icmp eq i64 %dsize, 0
  br i1 %z, label %done, label %pre
pre:
  %n0 = add i64 %dsize, -1
  %z1 = icmp eq i64 %n0, 0
  br i1 %z1, label %done, label %body
latch:
  %d1 = getelementptr inbounds nuw i8, ptr addrspace(200) %d, i64 1
  %n1 = add i64 %n, -1
  %e = icmp eq i64 %n1, 0
  br i1 %e, label %done, label %body
body:
  %n = phi i64 [ %n1, %latch ], [ %n0, %pre ]
  %d = phi ptr addrspace(200) [ %d1, %latch ], [ %dst, %pre ]
  %s = phi ptr addrspace(200) [ %s1, %latch ], [ %src, %pre ]
  %s1 = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 1
  %ch = load i8, ptr addrspace(200) %s
  store i8 %ch, ptr addrspace(200) %d
  %nul = icmp eq i8 %ch, 0
  br i1 %nul, label %done, label %latch
done:
  ret void
}

; (e) negative: the same do-while without the n != 0 entry test. With n == 0
; the first store is already out of [dst, dst + n): must not be labeled.
; CHECK-LABEL: define void @countdown_unguarded(
; CHECK-NOT:     mem.check
; CHECK-NOT:     !mem.guard
; CHECK:         ret void
define void @countdown_unguarded(ptr addrspace(200) %dst, i64 %n) {
entry:
  br label %body
body:
  %k = phi i64 [ %k1, %body ], [ %n, %entry ]
  %d = phi ptr addrspace(200) [ %d1, %body ], [ %dst, %entry ]
  store i8 0, ptr addrspace(200) %d
  %d1 = getelementptr inbounds nuw i8, ptr addrspace(200) %d, i64 1
  %k1 = add i64 %k, -1
  %e = icmp eq i64 %k1, 0
  br i1 %e, label %done, label %body
done:
  ret void
}

; (e) rotated for loop with an eq latch: for (i = 0; i < 16; i++) g[i] = 0
; CHECK-LABEL: define void @eq_latch_const(
; CHECK:         store i8 0, ptr addrspace(200) %p, align 1, !mem.guard
; CHECK:         "mem.check"(ptr addrspace(200) @g, i64 16, i64 1, i64 {{[0-9]+}}, i64 197120)
define void @eq_latch_const() {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %p = getelementptr inbounds nuw [16 x i8], ptr addrspace(200) @g, i64 0, i64 %i
  store i8 0, ptr addrspace(200) %p
  %i1 = add nuw nsw i64 %i, 1
  %e = icmp eq i64 %i1, 16
  br i1 %e, label %exit, label %loop
exit:
  ret void
}

; negative: exit on a data sentinel (tab[i] == 0), not on the induction
; CHECK-LABEL: define i32 @sentinel_exit(
; CHECK-NOT:     mem.check
; CHECK-NOT:     !mem.guard
; CHECK:         ret i32
define i32 @sentinel_exit() {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %s = phi i32 [ 0, %entry ], [ %s1, %loop ]
  %p = getelementptr inbounds nuw [4 x i32], ptr addrspace(200) @tab, i64 0, i64 %i
  %v = load i32, ptr addrspace(200) %p
  %s1 = add i32 %s, %v
  %i1 = add nuw nsw i64 %i, 1
  %e = icmp eq i32 %v, 0
  br i1 %e, label %exit, label %loop
exit:
  ret i32 %s1
}

; check_range: struct { char pad[496]; char wday[7][16]; } *t; if (w > 6) skip; use(t->wday[w][0])
; CHECK-LABEL: define i32 @check_range(
; CHECK:         %p = getelementptr inbounds [16 x i8], ptr addrspace(200) %f, i64 %x, !mem.guard
; CHECK:         "mem.check"(ptr addrspace(200) %f, i32 7, i64 16, i64 {{[0-9]+}}, i64 459264)
define i32 @check_range(ptr addrspace(200) %t, i32 %w) {
entry:
  %f = getelementptr inbounds i8, ptr addrspace(200) %t, i64 496
  %c = icmp ugt i32 %w, 6
  br i1 %c, label %skip, label %ok
ok:
  %x = zext nneg i32 %w to i64
  %p = getelementptr inbounds [16 x i8], ptr addrspace(200) %f, i64 %x
  %v = load i8, ptr addrspace(200) %p
  %v32 = zext i8 %v to i32
  %r = call i32 @use(i32 %v32)
  ret i32 %r
skip:
  ret i32 0
}

; Regression: a store indexed by one loop's recurrence and a compare on a
; sibling loop's recurrence met in one SCEV subtraction and asserted ("No
; dominance between recurrences used by one SCEV"). Reduced from
; __b64_ntop. Now refused (scev_guard) without a crash.
; CHECK-LABEL: define i32 @sibling_loops(
; CHECK-NOT:     mem.check
; CHECK:         ret i32 0
define i32 @sibling_loops(ptr addrspace(200) %a, i1 %b) {
entry:
  br i1 %b, label %l1, label %l2
l1:
  %d = phi i64 [ 0, %entry ], [ %d1, %l1 ]
  %d1 = add i64 %d, 1
  %c = icmp ugt i64 %d1, 0
  br i1 %c, label %out, label %l1
l2:
  %i = phi i64 [ %i1, %l2 ], [ 0, %entry ]
  %p = getelementptr i8, ptr addrspace(200) %a, i64 %i
  store i8 0, ptr addrspace(200) %p, align 1
  %i1 = add i64 %i, 1
  br label %l2
out:
  ret i32 0
}

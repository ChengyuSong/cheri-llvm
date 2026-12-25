; [LLM-generated] Round 3 trial -cheri-infer-narrow (default off): the late
; CHERI pass narrows the accesses an inferred C check proved to the proved
; (base, n * esz) range. The C compare, its branch and its error path stay.
; Allocation pairs narrow directly; other pairs are clamped to what the
; capability still covers (umin with length - offset; a base outside its own
; bounds keeps its capability). Lengths <= 4095 use bounds.set.exact.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | FileCheck %s
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering < %s | FileCheck %s --check-prefix=OFF
; RUN: rm -f %t.st && opt -disable-output -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow -cheri-bounds-stats-out=%t.st < %s && FileCheck %s --check-prefix=STATS < %t.st
; STATS: inferred_narrowed=3 inferred_exact=2 inferred_clamped=2 inferred_guards=3 inferred_skipped=2
; RC-110: without -cheri-infer-narrow the entry narrows of the inferred
; st=assumed parameter spans are still emitted; no inferred narrow is.
; OFF-NOT: cheri.inferred_narrow
; OFF-NOT: cheri.cap.address.set
; CHECK-NOT: mem.check
; CHECK-NOT: !mem.guard
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.memcpy.p200.p200.i64(ptr addrspace(200), ptr addrspace(200), i64, i1)
declare i64 @strlcpy(ptr addrspace(200), ptr addrspace(200), i64)
declare i32 @use(i32)

@g = addrspace(200) global [16 x i8] zeroinitializer

; A global of constant length: exact, no clamp.
; CHECK-LABEL: define void @const_n(
; CHECK:         %c = icmp slt i32 %i, 16
; CHECK-NEXT:    br i1 %c, label %ok,
; CHECK:       ok:
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) @g, i64 16), !cheri.inferred_narrow
; CHECK-NEXT:    %p = getelementptr inbounds [16 x i8], ptr addrspace(200) [[N]], i64 0, i64 %x
define void @const_n(i32 %i) {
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

; t->field[w] with w <= 6, 16-byte elements: 112 bytes, exact, clamped.
; CHECK-LABEL: define i32 @check_range(
; CHECK:         %c = icmp ugt i32 %w, 6
; CHECK-NEXT:    br i1 %c, label %skip, label %ok
; CHECK:         [[L:%.*]] = call addrspace(200) i64 @llvm.cheri.cap.length.get.i64(ptr addrspace(200) %f)
; CHECK-NEXT:    [[O:%.*]] = call addrspace(200) i64 @llvm.cheri.cap.offset.get.i64(ptr addrspace(200) %f)
; CHECK-NEXT:    [[IN:%.*]] = icmp ule i64 [[O]], [[L]]
; CHECK-NEXT:    [[R:%.*]] = sub i64 [[L]], [[O]]
; CHECK-NEXT:    [[B:%.*]] = call addrspace(200) i64 @llvm.umin.i64(i64 112, i64 [[R]])
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) %f, i64 [[B]])
; CHECK-NEXT:    [[S:%.*]] = select i1 [[IN]], ptr addrspace(200) [[N]], ptr addrspace(200) %f
; CHECK-NEXT:    %p = getelementptr inbounds [16 x i8], ptr addrspace(200) [[S]], i64 %x
; CHECK:       skip:
; CHECK-NEXT:    ret i32 0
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

; strlcpy body: dynamic dsize, inexact, placed before the rotated loop;
; the store gets the narrowed capability at its own address.
; RC-110: the inferred st=assumed spans len=a2 of %dst and %src are narrowed
; on entry to %dsize bytes, which subsumes the inferred narrow in the loop.
; CHECK-LABEL: define void @countdown(
; CHECK:       entry:
; CHECK-NEXT:    [[S:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %src, i64 %dsize), !cheri.entry_narrow
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %dst, i64 %dsize), !cheri.entry_narrow
; CHECK:       pre:
; CHECK-NOT:     cheri.inferred_narrow
; CHECK:       body:
; CHECK:         store i8 %ch, ptr addrspace(200) %d, align 1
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

; Only the destination comes from the checked base.
; RC-110: the inferred st=assumed spans len=a3 of %dst and %src are narrowed
; on entry to %len bytes; the memcpy uses the narrowed pointers directly.
; CHECK-LABEL: define i32 @memcpy_len(
; CHECK:         [[S:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %src, i64 %len), !cheri.entry_narrow
; CHECK-NEXT:    [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %dst, i64 %len), !cheri.entry_narrow
; CHECK:         call addrspace(200) void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) [[N]], ptr addrspace(200) [[S]], i64 %len, i1 false)
; CHECK:       bad:
; CHECK-NEXT:    ret i32 -1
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

; strlcpy(dst + 1, src, len): the destination is narrowed, the source
; (read to its NUL, not bounded by len) is not.
; CHECK-LABEL: define i32 @strlcpy_len(
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %dst, i64
; CHECK:         [[P:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.address.set.i64(
; CHECK-NEXT:    %r = call addrspace(200) i64 @strlcpy(ptr addrspace(200) [[P]], ptr addrspace(200) %src, i64 %len)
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

; [LLM-generated] Unit tests for bounds-expression spatial inference (BXInfer):
; (ptr, len), (ptr, end), in= membership with CHERI retargeting, external
; declaration forwarding & call-site discharge, and negative precision guards.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-label=false < %s | FileCheck %s

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))
declare i64 @llvm.umin.i64(i64, i64)
declare void @llvm.memcpy.p200.p200.i64(ptr addrspace(200), ptr addrspace(200), i64, i1)
declare void @llvm.memset.p200.i64(ptr addrspace(200), i8, i64, i1)
declare i64 @ext_step(ptr addrspace(200))

; External declaration carrying an inferred mem.span contract for cross-TU forwarding.
declare i32 @ext_cmp(ptr addrspace(200) "mem.span"="len=a2,unit=b,esz=1,acc=r,st=assumed,org=infer", ptr addrspace(200) "mem.span"="len=a2,unit=b,esz=1,acc=r,st=assumed,org=infer", i64)

; 1. Count-up pointer loop (0 -> n)
; CHECK-LABEL: define i64 @len_count_up(ptr addrspace(200) "mem.span"="len=a1,unit=b,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n)
define i64 @len_count_up(ptr addrspace(200) %p, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %loop
loop:
  %cur = phi ptr addrspace(200) [ %p, %entry ], [ %next, %loop ]
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %v = load i8, ptr addrspace(200) %cur
  %next = getelementptr i8, ptr addrspace(200) %cur, i64 1
  %inc = add i64 %i, 1
  %done = icmp eq i64 %inc, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 0
}

; 2. Count-down pointer loop (n -> 0)
; CHECK-LABEL: define void @len_count_down(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=4,acc=rw,st=assumed,org=infer" %p, i64 %n)
define void @len_count_down(ptr addrspace(200) %p, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %loop
loop:
  %cur = phi ptr addrspace(200) [ %p, %entry ], [ %next, %loop ]
  %rem = phi i64 [ %n, %entry ], [ %dec, %loop ]
  store i32 0, ptr addrspace(200) %cur
  %next = getelementptr i8, ptr addrspace(200) %cur, i64 4
  %dec = add i64 %rem, -1
  %done = icmp eq i64 %dec, 0
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; 3. Variable-step remaining-space loop (ptr += k; rem -= k)
; CHECK-LABEL: define void @len_rem_space(ptr addrspace(200) "mem.span"="len=a1,unit=b,esz=1,acc=rw,st=assumed,org=infer" %dst, i64 %len)
define void @len_rem_space(ptr addrspace(200) %dst, i64 %len) {
entry:
  %z = icmp eq i64 %len, 0
  br i1 %z, label %exit, label %loop
loop:
  %cur = phi ptr addrspace(200) [ %dst, %entry ], [ %next, %loop ]
  %rem = phi i64 [ %len, %entry ], [ %sub, %loop ]
  %k = call i64 @ext_step(ptr addrspace(200) %cur)
  %next = getelementptr i8, ptr addrspace(200) %cur, i64 %k
  %sub = sub i64 %rem, %k
  %done = icmp eq i64 %sub, 0
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; 4. Direct llvm.memcpy intrinsic length (scaled n * 4)
; CHECK-LABEL: define void @len_intrinsic_scaled(ptr addrspace(200) "mem.span"="len=a2,unit=n,esz=4,acc=w,st=assumed,org=infer" %dst, ptr addrspace(200) "mem.span"="len=a2,unit=n,esz=4,acc=r,st=assumed,org=infer" %src, i64 %n)
define void @len_intrinsic_scaled(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %n) {
entry:
  %bytes = shl i64 %n, 2
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) %dst, ptr addrspace(200) %src, i64 %bytes, i1 false)
  ret void
}

; 5. Rotated for (i = 0; i < n; i++) loop-latch
; CHECK-LABEL: define void @len_rotated_latch(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=16,acc=rw,st=assumed,org=infer" %arr, i64 %n)
define void @len_rotated_latch(ptr addrspace(200) %arr, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %latch ]
  %elem = getelementptr [16 x i8], ptr addrspace(200) %arr, i64 %i
  %fld = getelementptr i8, ptr addrspace(200) %elem, i64 8
  br label %latch
latch:
  store i64 1, ptr addrspace(200) %fld
  %inc = add i64 %i, 1
  %done = icmp eq i64 %inc, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; 6. Entry-guarded signed length (if (n < 2) return; if (idx < n) p[idx])
; CHECK-LABEL: define i32 @len_signed_guarded(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=4,acc=rw,st=assumed,org=infer" %p, i64 %n, i64 %idx)
define i32 @len_signed_guarded(ptr addrspace(200) %p, i64 %n, i64 %idx) {
entry:
  %small = icmp slt i64 %n, 2
  br i1 %small, label %ret0, label %chk
chk:
  %ok = icmp slt i64 %idx, %n
  br i1 %ok, label %load, label %ret0
load:
  %gep = getelementptr i32, ptr addrspace(200) %p, i64 %idx
  %v = load i32, ptr addrspace(200) %gep
  ret i32 %v
ret0:
  ret i32 0
}

; 7. Backward walk from gep(p, n) - 4 down to p (rfind-style)
; CHECK-LABEL: define i32 @len_backward_end(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=4,acc=r,st=assumed,org=infer" %p, i64 %n)
define i32 @len_backward_end(ptr addrspace(200) %p, i64 %n) {
entry:
  %end = getelementptr i32, ptr addrspace(200) %p, i64 %n
  %start = getelementptr i8, ptr addrspace(200) %end, i64 -4
  br label %loop
loop:
  %cur = phi ptr addrspace(200) [ %start, %entry ], [ %prev, %step ]
  %at_beg = icmp eq ptr addrspace(200) %cur, %p
  br i1 %at_beg, label %exit, label %step
step:
  %v = load i32, ptr addrspace(200) %cur
  %prev = getelementptr i8, ptr addrspace(200) %cur, i64 -4
  br label %loop
exit:
  ret i32 0
}

; 8. External declaration requirement forwarding
; CHECK-LABEL: define i32 @len_forward_decl(ptr addrspace(200) "mem.span"="len=a2,unit=b,esz=1,acc=r,st=assumed,org=infer" %a, ptr addrspace(200) "mem.span"="len=a2,unit=b,esz=1,acc=r,st=assumed,org=infer" %b, i64 %n)
define i32 @len_forward_decl(ptr addrspace(200) %a, ptr addrspace(200) %b, i64 %n) {
entry:
  %r = call i32 @ext_cmp(ptr addrspace(200) %a, ptr addrspace(200) %b, i64 %n)
  ret i32 %r
}

; 9. (ptr, end) forward equality walk
; CHECK-LABEL: define i64 @rng_forward_eq(ptr addrspace(200) "mem.span"="rng=a1,whole,esz=4,acc=rw,st=assumed,org=infer" %first, ptr addrspace(200) %last)
define i64 @rng_forward_eq(ptr addrspace(200) %first, ptr addrspace(200) %last) {
entry:
  %empty = icmp eq ptr addrspace(200) %first, %last
  br i1 %empty, label %exit, label %loop
loop:
  %cur = phi ptr addrspace(200) [ %first, %entry ], [ %next, %loop ]
  %v = load i32, ptr addrspace(200) %cur
  %next = getelementptr i8, ptr addrspace(200) %cur, i64 4
  %done = icmp eq ptr addrspace(200) %next, %last
  br i1 %done, label %exit, label %loop
exit:
  ret i64 0
}

; 10. (ptr, end) backward walk from last down to first
; CHECK-LABEL: define void @rng_backward_eq(ptr addrspace(200) "mem.span"="rng=a1,whole,esz=4,acc=rw,st=assumed,org=infer" %first, ptr addrspace(200) %last)
define void @rng_backward_eq(ptr addrspace(200) %first, ptr addrspace(200) %last) {
entry:
  %empty = icmp eq ptr addrspace(200) %last, %first
  br i1 %empty, label %exit, label %nonempty
nonempty:
  %f0 = load i32, ptr addrspace(200) %first
  br label %loop
loop:
  %cur = phi ptr addrspace(200) [ %last, %nonempty ], [ %prev, %loop ]
  %prev = getelementptr i8, ptr addrspace(200) %cur, i64 -4
  store i32 0, ptr addrspace(200) %prev
  %done = icmp eq ptr addrspace(200) %prev, %first
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; 11. (ptr, end) via cheri.cap.diff with exact shift (esz=4, whole)
; CHECK-LABEL: define i64 @rng_cap_diff(ptr addrspace(200) "mem.span"="rng=a1,whole,esz=4,acc=rw,st=assumed,org=infer" %first, ptr addrspace(200) %last)
define i64 @rng_cap_diff(ptr addrspace(200) %first, ptr addrspace(200) %last) {
entry:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %last, ptr addrspace(200) %first)
  %n = ashr exact i64 %d, 2
  %v = load i32, ptr addrspace(200) %first
  ret i64 %n
}

; 12. (ptr, end) loop-latch ult in same block as access
; CHECK-LABEL: define void @rng_latch_ult(ptr addrspace(200) "mem.span"="rng=a1,esz=1,acc=rw,st=assumed,org=infer" %first, ptr addrspace(200) %last)
define void @rng_latch_ult(ptr addrspace(200) %first, ptr addrspace(200) %last) {
entry:
  br label %loop
loop:
  %cur = phi ptr addrspace(200) [ %first, %entry ], [ %next, %loop ]
  store i8 1, ptr addrspace(200) %cur
  %next = getelementptr i8, ptr addrspace(200) %cur, i64 1
  %more = icmp ult ptr addrspace(200) %next, %last
  br i1 %more, label %loop, label %exit
exit:
  ret void
}

; 13. Negative: realloc-style umin(old, size) must NOT infer len=a1 on %ptr
; CHECK-LABEL: define void @neg_realloc_umin(ptr addrspace(200) %ptr, i64 %new_size, ptr addrspace(200) %dst, i64 %old_size)
define void @neg_realloc_umin(ptr addrspace(200) %ptr, i64 %new_size, ptr addrspace(200) %dst, i64 %old_size) {
entry:
  %cp = call i64 @llvm.umin.i64(i64 %old_size, i64 %new_size)
  call void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) %dst, ptr addrspace(200) %ptr, i64 %cp, i1 false)
  ret void
}

; 14. Negative: struct-field embedded array (constant non-zero offset on %s) must NOT infer len= on %s
; CHECK-LABEL: define void @neg_struct_field(ptr addrspace(200) %s, i64 %argc)
define void @neg_struct_field(ptr addrspace(200) %s, i64 %argc) {
entry:
  %arr = getelementptr i8, ptr addrspace(200) %s, i64 160
  %z = icmp eq i64 %argc, 0
  br i1 %z, label %exit, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %el = getelementptr i64, ptr addrspace(200) %arr, i64 %i
  store i64 0, ptr addrspace(200) %el
  %inc = add i64 %i, 1
  %done = icmp eq i64 %inc, %argc
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; 15. Negative: this == &other must NOT infer rng= on %this
; CHECK-LABEL: define i32 @neg_self_eq(ptr addrspace(200) %this, ptr addrspace(200) %other)
define i32 @neg_self_eq(ptr addrspace(200) %this, ptr addrspace(200) %other) {
entry:
  %same = icmp eq ptr addrspace(200) %this, %other
  br i1 %same, label %exit, label %body
body:
  %v = load i32, ptr addrspace(200) %this
  ret i32 %v
exit:
  ret i32 0
}

; 16. Negative/membership: CHERI-retargeted container-interior position must NOT get bogus len= from inferEndLimit;
;     instead it gets in=[a0+0,a0+16] membership!
; CHECK-LABEL: define void @neg_retargeted_pos(ptr addrspace(200) %vec, ptr addrspace(200) "mem.span"="in=f0.0..f0.16:incl,esz=1,acc=r,st=assumed,org=infer" %pos, i64 %n)
define void @neg_retargeted_pos(ptr addrspace(200) %vec, ptr addrspace(200) %pos, i64 %n) {
entry:
  %beg = load ptr addrspace(200), ptr addrspace(200) %vec
  %endp = getelementptr i8, ptr addrspace(200) %vec, i64 16
  %end = load ptr addrspace(200), ptr addrspace(200) %endp
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %pos, ptr addrspace(200) %beg)
  %rt = getelementptr i8, ptr addrspace(200) %beg, i64 %diff
  %shifted = getelementptr i8, ptr addrspace(200) %rt, i64 %n
  %cmp = icmp ult ptr addrspace(200) %rt, %shifted
  br i1 %cmp, label %w, label %done
w:
  store i8 0, ptr addrspace(200) %rt
  %in_chk = icmp ult ptr addrspace(200) %rt, %end
  br i1 %in_chk, label %done, label %done
done:
  ret void
}

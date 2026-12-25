; [LLM-generated] Round 5: the forms -cheri-infer-narrow uses for the clamped
; length umin(len * esz, cap length - offset); each is equal to, or wider
; than, umin(saturate(len * esz), rem), so never narrower than a proved access.
;  - len = X >> k / X / esz with esz = 2^k: umin(X, rem). Signed forms (ashr,
;    sdiv) only when every guard is an inbounds GEP of the base.
;  - esz = 2^k otherwise: len > rem >> k ? rem : len << k.
;  - other esz: saturating multiply (umul.with.overflow).
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | FileCheck %s
; RUN: rm -f %t.st && opt -disable-output -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow -cheri-bounds-stats-out=%t.st < %s && FileCheck %s --check-prefix=STATS < %t.st
; STATS: inferred_narrowed=5 {{.*}} inferred_diff_bytes=2 inferred_shift_clamp=2
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))
declare void @abort() noreturn

; (ptr, n) parameters, 4-byte elements: shift form.
; CHECK-LABEL: define i32 @param_pow2(
; RC-110: the inferred st=assumed span len=a1 of %p is narrowed on entry; the
; inferred narrow below reads the narrowed capability.
; CHECK:         call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 {{%.*}}), !cheri.entry_narrow
; CHECK:         %c = icmp ult i64 %i, %n
; CHECK-NEXT:    br i1 %c, label %ok, label %bad
; CHECK:         [[L:%.*]] = call addrspace(200) i64 @llvm.cheri.cap.length.get.i64(ptr addrspace(200) {{%.*}})
; CHECK-NEXT:    [[O:%.*]] = call addrspace(200) i64 @llvm.cheri.cap.offset.get.i64(ptr addrspace(200) {{%.*}})
; CHECK-NEXT:    [[IN:%.*]] = icmp ule i64 [[O]], [[L]]
; CHECK-NEXT:    [[R:%.*]] = sub i64 [[L]], [[O]]
; CHECK-NEXT:    [[RK:%.*]] = lshr i64 [[R]], 2
; CHECK-NEXT:    [[BIG:%.*]] = icmp ugt i64 %n, [[RK]]
; CHECK-NEXT:    [[NB:%.*]] = shl nuw i64 %n, 2
; CHECK-NEXT:    [[C:%.*]] = select i1 [[BIG]], i64 [[R]], i64 [[NB]]
; CHECK-NEXT:    call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) {{%.*}}, i64 [[C]])
; CHECK-NOT:     umul.with.overflow
define i32 @param_pow2(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %x = load i32, ptr addrspace(200) %g
  ret i32 %x
}

; 12-byte elements: the saturating multiply stays.
; CHECK-LABEL: define i32 @param_esz12(
; CHECK:         call addrspace(200) { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 12)
; CHECK:         select i1 {{%.*}}, i64 -1,
; CHECK:         @llvm.umin.i64(
define i32 @param_esz12(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %g = getelementptr inbounds [3 x i32], ptr addrspace(200) %p, i64 %i
  %x = load i32, ptr addrspace(200) %g
  ret i32 %x
}

; Begin/end difference, ashr, inbounds GEP: umin(diff, rem).
; CHECK-LABEL: define i32 @diff_ashr(
; CHECK-NOT:     umul.with.overflow
; CHECK:         @llvm.umin.i64(i64 %diff,
define i32 @diff_ashr(ptr addrspace(200) %v, i64 %i) {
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
  %g = getelementptr inbounds [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %g
  ret i32 %x
}

; lshr: no wrap at all, so a nuw-only (not inbounds) GEP is fine too.
; CHECK-LABEL: define i32 @diff_lshr_nuw(
; CHECK:         @llvm.umin.i64(i64 %diff,
define i32 @diff_lshr_nuw(ptr addrspace(200) %v, i64 %i) {
entry:
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep
  %b = load ptr addrspace(200), ptr addrspace(200) %v
  %diff = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %d = lshr i64 %diff, 2
  %c = icmp ult i64 %i, %d
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %g = getelementptr nuw [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %g
  ret i32 %x
}

; ashr with a nuw-only GEP: the difference may be negative and nothing bounds
; the offset by an object, so the shift form is used instead.
; CHECK-LABEL: define i32 @diff_ashr_nuw(
; CHECK:         lshr i64 {{%.*}}, 2
; CHECK:         shl nuw i64 %d, 2
; CHECK-NOT:     @llvm.umin.i64(i64 %diff,
; CHECK:         ret i32
define i32 @diff_ashr_nuw(ptr addrspace(200) %v, i64 %i) {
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
  %g = getelementptr nuw [4 x i8], ptr addrspace(200) %b, i64 %i
  %x = load i32, ptr addrspace(200) %g
  ret i32 %x
}

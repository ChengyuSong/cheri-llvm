; [LLM-generated] Audit fix: implied-by-width.
; Before labeling an index check, the access range is computed without the
; compare. If the index already lies in [0, limit) from its width or masking,
; the compare is not a bounds check: reported as implied_width, not matched,
; and not labeled.
; Positive: an i8 index into a 16-byte table needs `i < 16`; `i < n` into a
; parameter buffer needs the compare.
; Negative: `i & 15` already fits in 16; `i >> 4` and `i & 15` of an i8
; already fit (the true-edge-only form of linkaddr.c:150); an i8 index into
; a 256-byte object already fits under `i < 256`.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=2 {{.*}} implied_width=2
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@hexlist = internal unnamed_addr addrspace(200) constant [16 x i8] c"0123456789abcdef", align 1

; Needs the compare: i can be 16..255.
; CHECK-LABEL: define {{.*}}@needs_check(
; CHECK: "mem.check"(ptr addrspace(200) @hexlist, i8 16, i64 1,
define i8 @needs_check(i8 %i) {
entry:
  %c = icmp ult i8 %i, 16
  br i1 %c, label %ok, label %bad
ok:
  %ix = zext nneg i8 %i to i64
  %p = getelementptr inbounds nuw [16 x i8], ptr addrspace(200) @hexlist, i64 0, i64 %ix
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
bad:
  ret i8 0
}

; Needs the compare: n is not implied by the width of i.
; CHECK-LABEL: define {{.*}}@needs_n(
; CHECK: "mem.check"
define i8 @needs_n(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 %i
  %v = load i8, ptr addrspace(200) %g, align 1
  ret i8 %v
bad:
  ret i8 0
}

; i & 15 is already in [0, 16). Not a bounds check.
; CHECK-LABEL: define {{.*}}@mask_fits(
; CHECK-NOT: "mem.check"
define i8 @mask_fits(i8 %i) {
entry:
  %m = and i8 %i, 15
  %c = icmp ult i8 %m, 16
  br i1 %c, label %ok, label %bad
ok:
  %ix = zext nneg i8 %m to i64
  %p = getelementptr inbounds nuw [16 x i8], ptr addrspace(200) @hexlist, i64 0, i64 %ix
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
bad:
  ret i8 0
}

; Only the already-in-range accesses (i>>4 and i&15) sit on the true edge.
; CHECK-LABEL: define {{.*}}@shifted_fits(
; CHECK-NOT: "mem.check"
define i8 @shifted_fits(i8 %i) {
entry:
  %c = icmp ugt i8 %i, 15
  br i1 %c, label %two, label %one
two:
  %hi = lshr i8 %i, 4
  %hix = zext nneg i8 %hi to i64
  %ph = getelementptr inbounds nuw [16 x i8], ptr addrspace(200) @hexlist, i64 0, i64 %hix
  %vh = load i8, ptr addrspace(200) %ph, align 1
  %lo = and i8 %i, 15
  %lox = zext nneg i8 %lo to i64
  %pl = getelementptr inbounds nuw [16 x i8], ptr addrspace(200) @hexlist, i64 0, i64 %lox
  %vl = load i8, ptr addrspace(200) %pl, align 1
  %s = add i8 %vh, %vl
  ret i8 %s
one:
  ret i8 0
}

; An i8 index into a 256-byte object already fits under i < 256.
; CHECK-LABEL: define {{.*}}@i8_fits_256(
; CHECK-NOT: "mem.check"
define i8 @i8_fits_256(i8 %i) {
entry:
  %t = alloca [256 x i8], align 1, addrspace(200)
  %ix = zext i8 %i to i64
  %c = icmp ult i64 %ix, 256
  br i1 %c, label %ok, label %bad
ok:
  %p = getelementptr inbounds nuw [256 x i8], ptr addrspace(200) %t, i64 0, i64 %ix
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
bad:
  ret i8 0
}

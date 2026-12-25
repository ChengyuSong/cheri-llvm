; [LLM-generated] RC-46: -cheri-infer-elide-paired. An inferred check whose
; (base, limit) pair is sound (here constant arrays) and whose failure is only
; a trap is replaced in CheriBoundsLowering by the hardware check: the base of
; its first guarded access is narrowed exactly to [base, base + limit * esz)
; (csetboundsexact; an out-of-range index now faults at the access) and the
; compare and the trap block go:
; - get (llvm.trap, "i > 15"), put (abort(), a store);
; - sum: the check in a loop; the narrow is placed above the loop (no work per
;   iteration), the access in the loop goes through it.
; Kept (the compare stays, no narrow):
; - get_or: the failure returns -1 (program logic, not a trap);
; - get_side: a store comes before the access (it would happen before the
;   fault);
; - get_big: 5000 bytes are not exactly representable;
; - param: (p, n) is paired only by the used-parameter convention
;   (-cheri-infer-bounds-used-param), an assumption: origin none.
; RC-50: the flag is on by default (the default run equals =true). With
; -cheri-infer-elide-paired=false nothing changes (RC-58: the flag is the
; lowering's; the recognizer records the origin either way, and the lowering
; then elides nothing).
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-elide-paired -cheri-infer-bounds-used-param -cheri-bounds-stats-out=%t.st < %s | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.st
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-elide-paired -cheri-infer-bounds-used-param < %s | FileCheck %s --check-prefix=KIND
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-elide-paired=false < %s > %t.off.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param < %s > %t.def.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-elide-paired=true < %s > %t.on.ll
; RUN: cmp %t.def.ll %t.on.ll
; RUN: FileCheck %s --check-prefix=OFF < %t.off.ll

; STATS: elide_sound=6 elide_removed=3 elide_hoisted=1 elide_not_trap=1 elide_no_cmp=0 elide_no_guard=1 elide_inexact=1 elide_chained=0 inferred_alloc_exact=5 inferred_alloc_inexact=1

; Kind 0x30a00: CHK_Index | CHKF_Inferred | CHKO_Alloc << 10 | IS_ConstN << 16
; (RC-58: the origin, was RC-46's CHKF_PairSound bit 10, 0x30600); the
; convention pair 0x50200 (IS_UsedParam, origin none).
; KIND-LABEL: define i32 @get(
; KIND:         "mem.check"(ptr addrspace(200) @tab, i64 16, i64 4, i64 {{[0-9]+}}, i64 199168)
; KIND-LABEL: define i32 @param(
; KIND:         "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4, i64 {{[0-9]+}}, i64 328192)

; CHECK-LABEL: define i32 @get(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    [[N:%.*]] = call {{.*}}ptr addrspace(200) @llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) @tab, i64 64), !cheri.inferred_elide
; CHECK-NEXT:    br label %ok
; CHECK-NOT:   bad:
; CHECK:       ok:
; CHECK-NEXT:    %p = getelementptr [4 x i8], ptr addrspace(200) [[N]], i64 %i
; CHECK-NEXT:    %v = load i32, ptr addrspace(200) %p
; CHECK-LABEL: define void @put(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    [[N:%.*]] = call {{.*}}@llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) @tab, i64 64)
; CHECK-NEXT:    br label %ok
; CHECK-NOT:     @abort
; CHECK:         %p = getelementptr [4 x i8], ptr addrspace(200) [[N]], i64 %i
; CHECK-NEXT:    store i32 %x, ptr addrspace(200) %p
; CHECK-LABEL: define i32 @sum(
; CHECK-NEXT:  entry:
; RC-110: the inferred st=assumed span len=a1 (8-byte elements) of %idx is an
; entry claim, narrowed here.
; CHECK-NEXT:    [[L:%.*]] = mul i64 %n, 8
; CHECK-NEXT:    call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %idx, i64 [[L]]), !cheri.entry_narrow
; CHECK-NEXT:    %z = icmp eq i64 %n, 0
; CHECK-NEXT:    [[N:%.*]] = call {{.*}}@llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) @tab, i64 64)
; CHECK-NEXT:    br i1 %z, label %done, label %loop
; CHECK:       loop:
; CHECK:         %i = load i64
; CHECK-NEXT:    br label %ok
; CHECK:       ok:
; CHECK-NEXT:    %p = getelementptr [4 x i8], ptr addrspace(200) [[N]], i64 %i
; CHECK-NOT:     @llvm.trap
; CHECK-LABEL: define i32 @get_or(
; CHECK-NOT:     bounds.set
; CHECK:         %c = icmp ugt i64 %i, 15
; CHECK-NEXT:    br i1 %c, label %bad, label %ok
; CHECK:         getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
; CHECK-LABEL: define i32 @get_side(
; CHECK-NOT:     bounds.set
; CHECK:         %c = icmp ugt i64 %i, 15
; CHECK:         call {{.*}}void @llvm.trap()
; CHECK:         getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
; CHECK-LABEL: define i8 @get_big(
; CHECK-NOT:     bounds.set
; CHECK:         %c = icmp ult i64 %i, 5000
; CHECK:         call {{.*}}void @llvm.trap()
; CHECK-LABEL: define i32 @param(
; RC-110: the inferred st=assumed span len=a1 (4-byte elements) of %p is an
; entry claim, narrowed here; the kept software check follows.
; CHECK:         call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 {{%.*}}), !cheri.entry_narrow
; CHECK-NOT:     bounds.set
; CHECK:         %c = icmp ult i64 %i, %n
; CHECK:         call {{.*}}void @llvm.trap()
; RC-110: through the entry-narrowed %p.
; CHECK:         getelementptr inbounds i32, ptr addrspace(200) %{{.*}}, i64 %i

; RC-110: entry narrows of inferred st=assumed parameter spans remain.
; OFF-NOT: cheri.inferred_elide

target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@tab = internal addrspace(200) global [16 x i32] zeroinitializer, align 4
@big = internal addrspace(200) global [5000 x i8] zeroinitializer, align 1
@g = internal addrspace(200) global i32 0, align 4

declare void @abort() noreturn nounwind
declare void @llvm.trap() noreturn nounwind

; if (i >= 16) __builtin_trap(); return tab[i];
define i32 @get(i64 %i) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; abort() as the failure; a store through the guard
define void @put(i64 %i, i32 %x) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  store i32 %x, ptr addrspace(200) %p, align 4
  ret void
}

; for (k = 0; k < n; k++) { if (idx[k] >= 16) trap(); s += tab[idx[k]]; }
define i32 @sum(ptr addrspace(200) %idx, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %done, label %loop
loop:
  %k = phi i64 [ 0, %entry ], [ %k1, %ok ]
  %s = phi i32 [ 0, %entry ], [ %s1, %ok ]
  %ip = getelementptr inbounds i64, ptr addrspace(200) %idx, i64 %k
  %i = load i64, ptr addrspace(200) %ip, align 8
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  %s1 = add i32 %s, %v
  %k1 = add nuw i64 %k, 1
  %e = icmp eq i64 %k1, %n
  br i1 %e, label %done, label %loop
done:
  %r = phi i32 [ 0, %entry ], [ %s1, %ok ]
  ret i32 %r
}

; Negative: an error return is program logic, not a trap.
define i32 @get_or(i64 %i) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  ret i32 -1
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; Negative: a store before the access would happen before the fault.
define i32 @get_side(i64 %i) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  store i32 1, ptr addrspace(200) @g, align 4
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; Negative: 5000 bytes are not exactly representable (the narrow would round
; up and let an out-of-range index through).
define i8 @get_big(i64 %i) {
entry:
  %c = icmp ult i64 %i, 5000
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i8, ptr addrspace(200) @big, i64 %i
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

; Negative: (p, n) parameters are paired only by the used-parameter
; convention (-cheri-infer-bounds-used-param), an assumption.
define i32 @param(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %q = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %q, align 4
  ret i32 %v
}

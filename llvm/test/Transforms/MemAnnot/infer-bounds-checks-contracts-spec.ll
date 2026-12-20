; [LLM-generated] RC-44: spec annotations (-cheri-contract-spec). A constant
; string "cheri.spec v1\n..." in section llvm.metadata (kept by
; llvm.compiler.used, never emitted) names functions by demangled signature and
; IR arity ("..." matches any text) and gives (begin, end, esz) parameter pairs.
; A pair is assumed at entry and checked at every visible call site:
; - enc: external linkage: assumed, unchecked (callers not all visible);
; - encI: its only caller passes (a, a + 64): checked;
; - encB: its caller passes (a, end of b): the site is reported (FAIL direct)
;   and the pair stays assumed (unchecked);
; - nosuch matches no function; "enc(...) args=2" has the wrong arity (bad).
; With -cheri-contract-spec-unchecked=false only checked pairs are used (the
; same as inference here: encI's pair is inferred from its caller anyway).
; Without the flag the spec string is ignored.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-spec=false -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -cheri-contract-spec-unchecked=true -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ON
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=CHK
; RUN: opt -cheri-contract-spec-unchecked=true -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; OFF-NOT: cheri-contract-spec
; OFF: matched=6 {{.*}}match_unpaired=5 {{.*}}pair_upgrade=1
; OFF-NOT: spec_

; ON: cheri-contract-facts: {{.*}} spec_records=1 spec_fns=3 spec_pairs=3 spec_pairs_checked=1 spec_slots=0 spec_slots_checked=0 spec_sites=2 spec_site_fail=1 spec_site_fail_may=0 spec_site_arity_skip=0 spec_unseen_callers=1
; ON-SAME: spec_bad=1
; ON-DAG: cheri-contract-spec: pair _Z3encPhS_m(0, 1, esz=1): 0 visible call(s), 0 failing, callers not all visible (external linkage) -> unchecked
; ON-DAG: cheri-contract-spec: pair _Z4encIPhS_m(0, 1, esz=1): 1 visible call(s), 0 failing -> checked
; ON-DAG: cheri-contract-spec: pair _Z4encBPhS_m(0, 1, esz=1): 1 visible call(s), 1 failing -> unchecked
; ON-DAG: cheri-contract-spec:   FAIL direct call in main at main [entry]
; ON: matched=6 {{.*}}match_unpaired=3 {{.*}}pair_upgrade=3

; CHK: cheri-contract-facts: {{.*}} spec_pairs_checked=1
; CHK: matched=6 {{.*}}match_unpaired=5 {{.*}}pair_upgrade=1

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [254 x i8] c"cheri.spec v1\0Afn enc(unsigned char*, unsigned char*, unsigned long) args=3\0Apair 0 1 1\0Afn encI(...) args=3\0Apair 0 1 1\0Afn encB(unsigned char*, unsigned char*, unsigned long) args=3\0Apair 0 1 1\0Afn nosuch(int) args=1\0Apair 0 0 1\0Afn enc(...) args=2\0Apair 0 1 1\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

; enc: external (callers not all visible): assumed only
define i32 @_Z3encPhS_m(ptr addrspace(200) %to, ptr addrspace(200) %to_end, i64 %n) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %to, %entry ], [ %p1, %w ]
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 1
  br i1 %short, label %partial, label %w
w:
  store i8 1, ptr addrspace(200) %p, align 1
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

; encI: internal, its only caller passes (a, a + 64): checked
define internal i32 @_Z4encIPhS_m(ptr addrspace(200) %to, ptr addrspace(200) %to_end, i64 %n) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %to, %entry ], [ %p1, %w ]
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 1
  br i1 %short, label %partial, label %w
w:
  store i8 1, ptr addrspace(200) %p, align 1
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

; encB: internal, its caller passes the end of another object: failing site
define internal i32 @_Z4encBPhS_m(ptr addrspace(200) %to, ptr addrspace(200) %to_end, i64 %n) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %to, %entry ], [ %p1, %w ]
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 1
  br i1 %short, label %partial, label %w
w:
  store i8 1, ptr addrspace(200) %p, align 1
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

define i32 @main(i64 %n) {
entry:
  %a = alloca [64 x i8], align 1, addrspace(200)
  %ae = getelementptr inbounds i8, ptr addrspace(200) %a, i64 64
  %r = call i32 @_Z4encIPhS_m(ptr addrspace(200) %a, ptr addrspace(200) %ae, i64 %n)
  %b = alloca [64 x i8], align 1, addrspace(200)
  %be = getelementptr inbounds i8, ptr addrspace(200) %b, i64 64
  %r2 = call i32 @_Z4encBPhS_m(ptr addrspace(200) %a, ptr addrspace(200) %be, i64 %n)
  %x = add i32 %r, %r2
  ret i32 %x
}

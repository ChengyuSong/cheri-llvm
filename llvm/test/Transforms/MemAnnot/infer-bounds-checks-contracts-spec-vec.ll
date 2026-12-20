; [LLM-generated] RC-56: -cheri-contract-spec-vec (off by default) pairs a
; limit (end - begin) / esz with begin when begin and end are read in one
; state from one std::vector (the spec "vec" record: struct-path TBAA type
; _ZTSNSt3__115__vector_layoutI..., begin at 0, end at 16), directly or
; through phis of one block (vec_phi: a preheader read and a reload after a
; call on some iterations). Each such pair of loads gets a run-time pair check
; just after it (cheri.spec.pair.ok, a failure traps), so the pair is sound:
; strength ptr_diff with origin CHKO_Spec (527872 = 0x80e00; RC-58, was
; CHKF_PairSound, 0x80600); otherwise the
; check stays unpaired (721408 = 0xb0200).
; Negatives: another struct type (neg_tbaa), the unnamed member type
; holding the capacity (neg_anon), the capacity as the end (neg_cap), a store
; between the loads (neg_store), end from another object (neg_other), both
; loads in the loop on every iteration (neg_inloop: a check per use costs
; more than it pairs), crossed phis (neg_phi_cross). Off: the default,
; -cheri-contract-spec-checks=false, -cheri-contract-spec=false. The
; lowering cannot remove the paired checks (the last run: a dynamic length, the
; narrow may be inexact).
; RC-58: -cheri-spec-vec-verify-all (off) verifies every candidate:
; neg_inloop's pair is checked in the loop too and its check stays paired.
; RC-58: the recognizer labels every such pair (origin spec) and records the
; reading without it; the CHERI lowering (cheri-spec-lowering) verifies the
; pairs that pay and puts the others back (neg_inloop: labeled 527872 by the
; recognizer, 721408 after the lowering). ptr_diff_spec_vec counts the
; labels, spec_vec_paired the verified ones.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-spec-vec -cheri-infer-bounds-stats < %s 2> %t.err | FileCheck %s --check-prefixes=ON,ALL
; RUN: FileCheck %s --check-prefix=ONST < %t.err
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering < %s | FileCheck %s --check-prefixes=OFF,ALL
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-spec-vec -cheri-contract-spec-checks=false < %s | FileCheck %s --check-prefixes=OFF,ALL
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-spec-vec -cheri-contract-spec=false < %s | FileCheck %s --check-prefixes=OFF,ALL
; RUN: rm -f %t.st
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-spec-vec -cheri-bounds-stats-out=%t.st < %s
; RUN: FileCheck %s --check-prefix=LOW < %t.st
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-spec-vec < %s | FileCheck %s --check-prefix=FACT
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-spec-vec -cheri-spec-vec-verify-all -cheri-infer-bounds-stats < %s 2> %t.all.err | FileCheck %s --check-prefix=ALLV
; RUN: FileCheck %s --check-prefix=ALLVST < %t.all.err
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-spec-vec -cheri-infer-bounds-unpaired=false < %s | FileCheck %s --check-prefix=NOUNPF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-spec-vec -cheri-infer-bounds-unpaired=false < %s | FileCheck %s --check-prefix=NOUNP

; ONST: ptr_diff_spec_vec=4{{$}}
; ONST: cheri-spec-lowering: {{.*}} spec_rt_vec=4 {{.*}}spec_vec_cands=4 spec_vec_cands_verified=3 spec_vec_labeled=4 spec_vec_paired=3{{$}}

; FACT-LABEL: define i64 @neg_inloop(
; FACT:       br i1 %c, label %ok, label %trap, !cheri.spec.use ![[USE:[0-9]+]]
; FACT:       "mem.check"(ptr addrspace(200) %bp, i64 %sz, i64 8, i64 [[SITE:[0-9]+]], i64 527872)
; FACT:       !cheri.spec.vec = !{{{.*}}}
; FACT:       = !{i64 [[SITE]], i64 [[#CAND:]], i64 721408}
; FACT:       ![[USE]] = !{i64 [[#CAND]]}

; ALLVST: cheri-spec-lowering: {{.*}} spec_rt_vec=5 {{.*}}spec_vec_cands=4 spec_vec_cands_verified=4 spec_vec_labeled=4 spec_vec_paired=4{{$}}
; ALLV-LABEL: define i64 @neg_inloop(
; ALLV:       %ep = load
; ALLV-NEXT:  call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %bp)
; ALLV:       %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ALLV:       "mem.check"(ptr addrspace(200) %bp, i64 %sz, i64 8, i64 {{[0-9]+}}, i64 527872)
; ALLV-LABEL: define i64 @vec_phi(

; Without unpaired labels the reading without the candidate has no label
; (kind 0): the lowering drops neg_inloop's label and its guard.
; NOUNPF-LABEL: define i64 @neg_inloop(
; NOUNPF:       "mem.check"(ptr addrspace(200) %bp, i64 %sz, i64 8, i64 [[SITE:[0-9]+]], i64 527872)
; NOUNPF:       = !{i64 [[SITE]], i64 {{[0-9]+}}, i64 0}
; NOUNP-LABEL:  define i64 @neg_inloop(
; NOUNP-NOT:    mem.guard
; NOUNP-NOT:    mem.check
; NOUNP-LABEL:  define i64 @vec_phi(
; NOUNP:        i64 527872)
; LOW: elide_sound=3 elide_removed=0 {{.*}} elide_inexact=3

; ALL-LABEL: define i64 @vec_pre(
; ON:        %ep = load
; ON-NEXT:   call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %bp)
; ON:        %cheri.spec.pair.ok = or i1
; ON:        "mem.check"(ptr addrspace(200) %bp, i64 %sz, i64 8, i64 {{[0-9]+}}, i64 527872)
; OFF-NOT:   cheri.spec.pair.ok
; OFF:       "mem.check"(ptr addrspace(200) %bp, i64 %sz, i64 8, i64 {{[0-9]+}}, i64 721408)
; ALL-LABEL: define i64 @vec_member(
; ON:        %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:        i64 527872)
; OFF:       i64 721408)
; ALL-LABEL: define i64 @neg_tbaa(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)
; ALL-LABEL: define i64 @neg_anon(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)
; ALL-LABEL: define i64 @neg_cap(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)
; ALL-LABEL: define i64 @neg_store(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)
; ALL-LABEL: define i64 @neg_other(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)
; ALL-LABEL: define i64 @neg_inloop(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)
; ALL-LABEL: define i64 @vec_phi(
; ON:        %ep = load
; ON-NEXT:   call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %bp)
; ON:        "mem.check"(ptr addrspace(200) %b, i64 %sz, i64 8, i64 {{[0-9]+}}, i64 527872)
; ON:        call {{.*}}void @clobber()
; ON:        %re = load
; ON-NEXT:   call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %rb)
; ON:        %cheri.spec.pair.ok{{[0-9]*}} = or i1
; OFF-NOT:   cheri.spec.pair.ok
; OFF:       i64 721408)
; ALL-LABEL: define i64 @neg_phi_cross(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)

target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [76 x i8] c"cheri.spec v1\0Avec tbaa=_ZTSNSt3__115__vector_layoutI begin=0 end=16 cap=32\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

define i64 @vec_pre(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

define i64 @vec_member(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %bp = load ptr addrspace(200), ptr addrspace(200) %bp.a, align 16, !tbaa !12
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !13
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

define i64 @neg_tbaa(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !10
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !11
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

define i64 @neg_anon(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !14
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

define i64 @neg_cap(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !15
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

define i64 @neg_store(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  store i64 0, ptr addrspace(200) %w, align 8
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

define i64 @neg_other(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

define i64 @neg_inloop(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %bp, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}
define i64 @vec_phi(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %latch ]
  %s = phi i64 [ 0, %entry ], [ %s1, %latch ]
  %b = phi ptr addrspace(200) [ %bp, %entry ], [ %b2, %latch ]
  %e = phi ptr addrspace(200) [ %ep, %entry ], [ %e2, %latch ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %b, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %z = icmp eq i64 %x, 0
  br i1 %z, label %slow, label %latch
slow:
  call void @clobber()
  %rb = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %re.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %re = load ptr addrspace(200), ptr addrspace(200) %re.a, align 16, !tbaa !4
  br label %latch
latch:
  %b2 = phi ptr addrspace(200) [ %b, %ok ], [ %rb, %slow ]
  %e2 = phi ptr addrspace(200) [ %e, %ok ], [ %re, %slow ]
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

; the phis cross: (b, e) on one edge, (e, b) on the other
define i64 @neg_phi_cross(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %ok ]
  %s = phi i64 [ 0, %entry ], [ %s1, %ok ]
  %b = phi ptr addrspace(200) [ %bp, %entry ], [ %e, %ok ]
  %e = phi ptr addrspace(200) [ %ep, %entry ], [ %b, %ok ]
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
  %sz = ashr exact i64 %d, 3
  %c = icmp ult i64 %i, %sz
  br i1 %c, label %ok, label %trap
trap:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds i64, ptr addrspace(200) %b, i64 %i
  %x = load i64, ptr addrspace(200) %p, align 8
  %s1 = add i64 %s, %x
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))
declare void @llvm.trap()
declare void @clobber()

!0 = !{!"Simple C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"p1 long", !1, i64 0}
!3 = !{!5, !2, i64 0}
!4 = !{!5, !2, i64 16}
!5 = !{!"_ZTSNSt3__115__vector_layoutIlNS_9allocatorIlEEEE", !2, i64 0, !2, i64 16, !6, i64 32}
!6 = !{!"_ZTSNSt3__115__vector_layoutIlNS_9allocatorIlEEEUt_E", !2, i64 0}
!7 = !{!"_ZTS5Outer", !1, i64 0, !5, i64 16}
!8 = !{!"long", !1, i64 0}
!9 = !{!"_ZTS6NotVec", !2, i64 0, !2, i64 16}
!10 = !{!9, !2, i64 0}
!11 = !{!9, !2, i64 16}
!12 = !{!7, !2, i64 16}
!13 = !{!7, !2, i64 32}
!14 = !{!6, !2, i64 0}
!15 = !{!5, !2, i64 32}

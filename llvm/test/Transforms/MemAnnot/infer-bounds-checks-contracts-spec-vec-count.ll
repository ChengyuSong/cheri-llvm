; [LLM-generated] RC-57: -cheri-contract-spec-vec also pairs a limit that is a
; phi of element counts with a phi of bases of the same block, when each
; edge's (base, count) is again such a pair or an exact (end - base) / esz of
; one std::vector read in one state (the FFT butterfly after a reload past a
; call: PRE keeps the count, not the end, in a phi). This only labels the
; check (ptr_diff with origin CHKO_Spec, 527872 = 0x80e00) and adds the usual
; run-time pair checks at the vector reads; nothing is removed (the lowering
; still finds the narrow inexact for a dynamic length).
; Negatives: a count of 4-byte elements beside an 8-byte access
; (neg_cnt_esz), a count of another vector (neg_cnt_other); these stay
; unpaired (721408 = 0xb0200). Off: the default and -cheri-contract-spec=false.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-spec-vec -cheri-infer-bounds-stats < %s 2> %t.err | FileCheck %s --check-prefixes=ON,ALL
; RUN: FileCheck %s --check-prefix=ONST < %t.err
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering < %s | FileCheck %s --check-prefixes=OFF,ALL
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-spec-vec -cheri-contract-spec=false < %s | FileCheck %s --check-prefixes=OFF,ALL
; RUN: rm -f %t.st
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-spec-vec -cheri-bounds-stats-out=%t.st < %s
; RUN: FileCheck %s --check-prefix=LOW < %t.st

; ONST: ptr_diff_spec_vec=1{{$}}
; ONST: cheri-spec-lowering: {{.*}} spec_rt_vec=2
; LOW: elide_sound=1 elide_removed=0 {{.*}} elide_inexact=1

; ALL-LABEL: define i64 @cnt_phi(
; ON:        %cheri.spec.pair.ok{{[0-9]*}} = or i1
; ON:        "mem.check"(ptr addrspace(200) %b, i64 %sz, i64 8, i64 {{[0-9]+}}, i64 527872)
; ON:        call {{.*}}void @clobber()
; ON:        %cheri.spec.pair.ok{{[0-9]*}} = or i1
; OFF-NOT:   cheri.spec.pair.ok
; OFF:       i64 721408)
; ALL-LABEL: define i64 @neg_cnt_esz(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)
; ALL-LABEL: define i64 @neg_cnt_other(
; ALL-NOT:   cheri.spec.pair.ok
; ALL:       i64 721408)

target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [76 x i8] c"cheri.spec v1\0Avec tbaa=_ZTSNSt3__115__vector_layoutI begin=0 end=16 cap=32\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

define i64 @cnt_phi(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  %d0 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz0 = ashr exact i64 %d0, 3
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %latch ]
  %s = phi i64 [ 0, %entry ], [ %s1, %latch ]
  %b = phi ptr addrspace(200) [ %bp, %entry ], [ %b2, %latch ]
  %sz = phi i64 [ %sz0, %entry ], [ %sz.l, %latch ]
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
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %re, ptr addrspace(200) %rb)
  %sz2 = ashr exact i64 %d2, 3
  br label %latch
latch:
  %b2 = phi ptr addrspace(200) [ %b, %ok ], [ %rb, %slow ]
  %sz.l = phi i64 [ %sz, %ok ], [ %sz2, %slow ]
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}
define i64 @neg_cnt_esz(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  %d0 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz0 = ashr exact i64 %d0, 3
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %latch ]
  %s = phi i64 [ 0, %entry ], [ %s1, %latch ]
  %b = phi ptr addrspace(200) [ %bp, %entry ], [ %b2, %latch ]
  %sz = phi i64 [ %sz0, %entry ], [ %sz.l, %latch ]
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
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %re, ptr addrspace(200) %rb)
  %sz2 = ashr exact i64 %d2, 2
  br label %latch
latch:
  %b2 = phi ptr addrspace(200) [ %b, %ok ], [ %rb, %slow ]
  %sz.l = phi i64 [ %sz, %ok ], [ %sz2, %slow ]
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i64 %s1
}
define i64 @neg_cnt_other(ptr addrspace(200) %v, ptr addrspace(200) %w, i64 %n) {
entry:
  %bp = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !3
  %ep.a = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %ep = load ptr addrspace(200), ptr addrspace(200) %ep.a, align 16, !tbaa !4
  %d0 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ep, ptr addrspace(200) %bp)
  %sz0 = ashr exact i64 %d0, 3
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %latch ]
  %s = phi i64 [ 0, %entry ], [ %s1, %latch ]
  %b = phi ptr addrspace(200) [ %bp, %entry ], [ %b2, %latch ]
  %sz = phi i64 [ %sz0, %entry ], [ %sz.l, %latch ]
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
  %ro = load ptr addrspace(200), ptr addrspace(200) %w, align 16, !tbaa !3
  %re.a = getelementptr inbounds i8, ptr addrspace(200) %w, i64 16
  %re = load ptr addrspace(200), ptr addrspace(200) %re.a, align 16, !tbaa !4
  %d2 = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %re, ptr addrspace(200) %ro)
  %sz2 = ashr exact i64 %d2, 3
  br label %latch
latch:
  %b2 = phi ptr addrspace(200) [ %b, %ok ], [ %rb, %slow ]
  %sz.l = phi i64 [ %sz, %ok ], [ %sz2, %slow ]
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

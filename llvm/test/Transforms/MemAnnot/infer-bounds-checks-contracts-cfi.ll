; [LLM-generated] RC-34: enforced CFI target sets as facts for the contract
; devirtualisation (-cheri-contract-cfi). Same program as
; infer-bounds-checks-contracts-devirt.ll: the read of V's (b, e) pair in
; v_front comes after @extra makes an indirect call passing V. Here the callee
; pointer comes from outside code (@ext_get), so neither points-to resolves it:
; without CFI the call is open and the read is refused.
; Type id members: @vf_note and @vf_note2 write @cnt only; @vf_other (another
; type id) overwrites V.e.
; - icall: type.test on the callee, failure edge traps (clang
;   -fsanitize=cfi-icall -fsanitize-trap): targets {vf_note, vf_note2}, the
;   join of both summaries proves the pair.
; - vcall: type.test on the vptr, callee loaded from vptr + 16 (clang
;   cfi-vcall without whole-program vtables): slot of every member vtable.
; - ckload: llvm.type.checked.load whose i1 result guards the trap (clang
;   cfi-vcall with -fwhole-program-vtables).
; - assume: llvm.assume(type.test) only (whole-program vtables without CFI):
;   an assumption, not a fact: refused.
; - mixed: the guard is on one path only and does not dominate the call:
;   refused.
; - recover: the failure edge calls the diagnostic handler and continues
;   (no trap): refused.
; - lowered: lowertypetests -cheri-contract-cfi records the set as
;   !cheri.cfi.callees before lowering; the contract pass reads it back.
; - as0: the addrspace(0) forms give the same sets.
; - cap: a set larger than -cheri-contract-cfi-max-targets stays open.
; - big (RC-41): an 11-member set stays open under the default limit of 10;
;   with -cheri-contract-vcall-slots the default is no limit and it is used,
;   unless -cheri-contract-cfi-max-targets is given.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/fns.ll %t/icall.ll > %t/icall.all.ll
; RUN: cat %t/lib.ll %t/fns.ll %t/vcall.ll > %t/vcall.all.ll
; RUN: cat %t/lib.ll %t/fns.ll %t/ckload.ll > %t/ckload.all.ll
; RUN: cat %t/lib.ll %t/fns.ll %t/assume.ll > %t/assume.all.ll
; RUN: cat %t/lib.ll %t/fns.ll %t/mixed.ll > %t/mixed.all.ll
; RUN: cat %t/lib.ll %t/fns.ll %t/recover.ll > %t/recover.all.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/icall.all.ll 2>&1 | FileCheck %s --check-prefixes=POS,ICALL
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/icall.all.ll 2>&1 | FileCheck %s --check-prefixes=POS,DV
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/icall.all.ll 2>&1 | FileCheck %s --check-prefix=OFF
; RC-51: an unlowered type test is trusted only with -cheri-contract-cfi-unlowered
; (LowerTypeTests has not run: before an LTO link its members are incomplete).
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/icall.all.ll 2>&1 | FileCheck %s --check-prefix=UNL
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/vcall.all.ll 2>&1 | FileCheck %s --check-prefixes=POS,VCALL
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/vcall.all.ll 2>&1 | FileCheck %s --check-prefixes=POS,DV
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/ckload.all.ll 2>&1 | FileCheck %s --check-prefixes=POS,VCALL
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/ckload.all.ll 2>&1 | FileCheck %s --check-prefixes=POS,DV
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/assume.all.ll 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/mixed.all.ll 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/recover.all.ll 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-cfi-max-targets=1 -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/icall.all.ll 2>&1 | FileCheck %s --check-prefix=CAP
; RUN: cat %t/lib.ll %t/fns.ll %t/big.ll %t/icall.ll > %t/big.all.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/big.all.ll 2>&1 | FileCheck %s --check-prefix=CAP
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-vcall-slots -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/big.all.ll 2>&1 | FileCheck %s --check-prefix=BIG
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-vcall-slots -cheri-contract-cfi-max-targets=10 -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/big.all.ll 2>&1 | FileCheck %s --check-prefix=CAP
; RUN: opt -S -passes=lowertypetests -cheri-contract-cfi -cheri-contract-cfi-unlowered < %t/icall.all.ll > %t/icall.ltt.ll
; RUN: FileCheck %s --check-prefix=LTT < %t/icall.ltt.ll
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/icall.ltt.ll 2>&1 | FileCheck %s --check-prefixes=POS,DV
; RUN: opt -S -passes=lowertypetests < %t/icall.all.ll | FileCheck %s --check-prefix=LTTOFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-facts -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/as0.ll 2>&1 | FileCheck %s --check-prefix=AS0
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-infer-narrow < %t/vcall.all.ll | opt -passes=verify -disable-output

; POS: PROVED read end pair esz=4 at v_front [entry] (+16)
; POS: cheri-contract-trace: cfi {{.*}} in extra -> vf_note{{(\.cfi)?}} vf_note2{{(\.cfi)?}}{{$}}
; ICALL: icalls_cfi=1 icalls_cfi_used=1
; VCALL: icalls_cfi=1 icalls_cfi_used=1
; DV: icalls_resolved=1 icalls_open=0 icalls_cfi=1 icalls_cfi_used=1

; OFF: REFUSED read end pair esz=1 at v_front [entry] (+16): bodyless call may write the escaped object: indirect in extra
; OFF-NOT: PROVED read end pair
; OFF: icalls_resolved=0 icalls_open=1
; UNL: icalls_resolved=0 icalls_open=1 icalls_cfi=0 icalls_cfi_used=0

; NO-NOT: cheri-contract-trace: cfi
; NO: REFUSED read end pair esz=1 at v_front [entry] (+16): bodyless call may write the escaped object: indirect in extra
; NO-NOT: PROVED read end pair
; NO: icalls_resolved=0 icalls_open=1 icalls_cfi=0 icalls_cfi_used=0

; CAP-NOT: cheri-contract-trace: cfi
; CAP: REFUSED read end pair esz=1 at v_front [entry] (+16)
; CAP-NOT: PROVED read end pair
; CAP: icalls_cfi=0 icalls_cfi_used=0 icalls_cfi_capped=1

; BIG: PROVED read end pair esz=4 at v_front [entry] (+16)
; BIG: icalls_cfi=1 icalls_cfi_used=1 icalls_cfi_capped=0

; LTT-NOT: call {{.*}}@llvm.type.test
; LTT: call addrspace(200) void %f(ptr addrspace(200) null, ptr addrspace(200) %v), !cheri.cfi.callees ![[M:[0-9]+]]
; LTT: ![[M]] = !{ptr addrspace(200) @vf_note{{(\.cfi)?}}, ptr addrspace(200) @vf_note2{{(\.cfi)?}}}
; LTTOFF-NOT: cheri.cfi.callees

; AS0: cheri-contract-trace: cfi {{.*}} in a0_ckload -> a0_f a0_g
; AS0: cheri-contract-trace: cfi {{.*}} in a0_icall -> a0_f a0_g
; AS0: cheri-contract-trace: cfi {{.*}} in a0_vcall -> a0_f a0_g
; AS0-NOT: cheri-contract-trace: cfi {{.*}} in a0_assume
; AS0: icalls_cfi=3 icalls_cfi_used=3

;--- lib.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@gp = internal addrspace(200) global ptr addrspace(200) null, align 16
@cnt = internal addrspace(200) global i64 0, align 8

declare ptr addrspace(200) @malloc(i64) allocsize(0)
declare void @llvm.trap()
declare void @llvm.ubsantrap(i8)
declare void @llvm.assume(i1)
declare i1 @llvm.type.test.p200(ptr addrspace(200), metadata)
declare { ptr addrspace(200), i1 } @llvm.type.checked.load.p200.p200(ptr addrspace(200), i32, metadata)
declare void @__ubsan_handle_cfi_check_fail(ptr addrspace(200), ptr addrspace(200), i64)
declare void @ext_take(ptr addrspace(200))
declare ptr addrspace(200) @ext_get()

; struct V { int *b; int *e; int *cap; } (fields 0, 16, 32)
define internal void @v_init(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  %cp = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  store ptr addrspace(200) %e, ptr addrspace(200) %cp, align 16, !tbaa !13
  ret void
}

; An out-of-line call while V is torn (b new, e old); it writes other memory.
define internal void @note() {
  %c = load i64, ptr addrspace(200) @cnt, align 8
  %c1 = add i64 %c, 1
  store i64 %c1, ptr addrspace(200) @cnt, align 8
  ret void
}

; Transient inconsistency, restored before any read.
define internal void @v_reset(ptr addrspace(200) %v, i64 %n) {
  %bytes = shl nuw i64 %n, 2
  %d = call ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %d, ptr addrspace(200) %v, align 16, !tbaa !8
  call void @note()
  %e = getelementptr inbounds i32, ptr addrspace(200) %d, i64 %n
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) %e, ptr addrspace(200) %ep, align 16, !tbaa !9
  %cp = getelementptr inbounds i8, ptr addrspace(200) %v, i64 32
  store ptr addrspace(200) %e, ptr addrspace(200) %cp, align 16, !tbaa !13
  ret void
}

define internal i32 @v_front(ptr addrspace(200) %v) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !tbaa !8
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %ep, align 16, !tbaa !9
  %c = icmp eq ptr addrspace(200) %b, %e
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %x = load i32, ptr addrspace(200) %b, align 4, !tbaa !10
  ret i32 %x
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
entry:
  %v = alloca [48 x i8], align 16, addrspace(200)
  %n = zext i32 %argc to i64
  call void @setup(ptr addrspace(200) %v)
  call void @v_init(ptr addrspace(200) %v, i64 %n)
  call void @v_reset(ptr addrspace(200) %v, i64 %n)
  call void @extra(ptr addrspace(200) %v, i64 %n)
  %r = call i32 @v_front(ptr addrspace(200) %v)
  ret i32 %r
}

!0 = !{!"Simple C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!7 = !{!"V", !2, i64 0, !2, i64 16, !2, i64 32}
!8 = !{!7, !2, i64 0}
!9 = !{!7, !2, i64 16}
!13 = !{!7, !2, i64 32}
!11 = !{!"int", !1, i64 0}
!10 = !{!11, !11, i64 0}
;--- fns.ll
define internal void @setup(ptr addrspace(200) %v) {
  ret void
}
define internal void @vf_note(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  %c = load i64, ptr addrspace(200) @cnt, align 8
  %c1 = add i64 %c, 1
  store i64 %c1, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_note2(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 0, ptr addrspace(200) @cnt, align 8
  ret void
}
; another type id: overwrites V.e
define internal void @vf_other(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !21 {
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) null, ptr addrspace(200) %ep, align 16
  ret void
}
; vtables: offset-to-top, RTTI, then two slots (16 bytes each); address point 32
@vt1 = internal unnamed_addr addrspace(200) constant { [4 x ptr addrspace(200)] } { [4 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) null, ptr addrspace(200) @vf_other, ptr addrspace(200) @vf_note] }, align 16, !type !22
@vt2 = internal unnamed_addr addrspace(200) constant { [4 x ptr addrspace(200)] } { [4 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) null, ptr addrspace(200) @vf_other, ptr addrspace(200) @vf_note2] }, align 16, !type !22
@vt3 = internal unnamed_addr addrspace(200) constant { [4 x ptr addrspace(200)] } { [4 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) null, ptr addrspace(200) @vf_other, ptr addrspace(200) @vf_other] }, align 16, !type !23
!20 = !{i64 0, !"_ZTSFvPvS_E"}
!21 = !{i64 0, !"_ZTSFvPvE"}
!22 = !{i64 32, !"_ZTS1B"}
!23 = !{i64 32, !"_ZTS5Other"}
;--- big.ll
; [LLM-generated] RC-41: nine more members of the type id (11 in all)
define internal void @vf_b0(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 0, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b1(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b2(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b3(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 3, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b4(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 4, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b5(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 5, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b6(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 6, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b7(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 7, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @vf_b8(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  store i64 8, ptr addrspace(200) @cnt, align 8
  ret void
}

;--- icall.ll
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %f = call ptr addrspace(200) @ext_get()
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %f, metadata !"_ZTSFvPvS_E")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  call void %f(ptr addrspace(200) null, ptr addrspace(200) %v)
  ret void
}
;--- vcall.ll
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %o = call ptr addrspace(200) @ext_get()
  %vp = load ptr addrspace(200), ptr addrspace(200) %o, align 16
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %vp, metadata !"_ZTS1B")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  %s = getelementptr inbounds ptr addrspace(200), ptr addrspace(200) %vp, i64 1
  %f = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  call void %f(ptr addrspace(200) %o, ptr addrspace(200) %v)
  ret void
}
;--- ckload.ll
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %o = call ptr addrspace(200) @ext_get()
  %vp = load ptr addrspace(200), ptr addrspace(200) %o, align 16
  %cl = call { ptr addrspace(200), i1 } @llvm.type.checked.load.p200.p200(ptr addrspace(200) %vp, i32 16, metadata !"_ZTS1B")
  %ok = extractvalue { ptr addrspace(200), i1 } %cl, 1
  br i1 %ok, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  %f = extractvalue { ptr addrspace(200), i1 } %cl, 0
  call void %f(ptr addrspace(200) %o, ptr addrspace(200) %v)
  ret void
}
;--- assume.ll
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %o = call ptr addrspace(200) @ext_get()
  %vp = load ptr addrspace(200), ptr addrspace(200) %o, align 16
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %vp, metadata !"_ZTS1B")
  call void @llvm.assume(i1 %t)
  %s = getelementptr inbounds ptr addrspace(200), ptr addrspace(200) %vp, i64 1
  %f = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  call void %f(ptr addrspace(200) %o, ptr addrspace(200) %v)
  ret void
}
;--- mixed.ll
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %f = call ptr addrspace(200) @ext_get()
  %c = icmp eq i64 %n, 0
  br i1 %c, label %chk, label %join
chk:
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %f, metadata !"_ZTSFvPvS_E")
  br i1 %t, label %join, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
join:
  call void %f(ptr addrspace(200) null, ptr addrspace(200) %v)
  ret void
}
;--- recover.ll
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %f = call ptr addrspace(200) @ext_get()
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %f, metadata !"_ZTSFvPvS_E")
  br i1 %t, label %cont, label %fail
fail:
  call void @__ubsan_handle_cfi_check_fail(ptr addrspace(200) null, ptr addrspace(200) %f, i64 0)
  br label %cont
cont:
  call void %f(ptr addrspace(200) null, ptr addrspace(200) %v)
  ret void
}
;--- as0.ll
; addrspace(0) forms of the icall, vcall and checked-load guards, and the
; assume-only form (never used).
target datalayout = "e-m:e-p:64:64-i64:64-i128:128-n32:64-S128"
declare ptr @a0_get()
declare void @llvm.trap()
declare void @llvm.assume(i1)
declare i1 @llvm.type.test.p0(ptr, metadata)
declare { ptr, i1 } @llvm.type.checked.load.p0.p0(ptr, i32, metadata)
define internal void @a0_f(ptr %p) !type !0 {
  ret void
}
define internal void @a0_g(ptr %p) !type !0 {
  ret void
}
@a0_vt = internal constant [3 x ptr] [ptr null, ptr @a0_f, ptr @a0_g], !type !1
@a0_vt2 = internal constant [3 x ptr] [ptr null, ptr @a0_g, ptr @a0_f], !type !1
define void @a0_icall() {
entry:
  %f = call ptr @a0_get()
  %t = call i1 @llvm.type.test.p0(ptr %f, metadata !"_ZTSFvPvE")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.trap()
  unreachable
cont:
  call void %f(ptr null)
  ret void
}
define void @a0_vcall() {
entry:
  %o = call ptr @a0_get()
  %vp = load ptr, ptr %o
  %t = call i1 @llvm.type.test.p0(ptr %vp, metadata !"_ZTS1A")
  %nt = xor i1 %t, true
  br i1 %nt, label %trap, label %cont
trap:
  call void @llvm.trap()
  unreachable
cont:
  %f = load ptr, ptr %vp
  call void %f(ptr %o)
  ret void
}
define void @a0_ckload() {
entry:
  %o = call ptr @a0_get()
  %vp = load ptr, ptr %o
  %cl = call { ptr, i1 } @llvm.type.checked.load.p0.p0(ptr %vp, i32 0, metadata !"_ZTS1A")
  %ok = extractvalue { ptr, i1 } %cl, 1
  br i1 %ok, label %cont, label %trap
trap:
  call void @llvm.trap()
  unreachable
cont:
  %f = extractvalue { ptr, i1 } %cl, 0
  call void %f(ptr %o)
  ret void
}
define void @a0_assume() {
entry:
  %o = call ptr @a0_get()
  %vp = load ptr, ptr %o
  %t = call i1 @llvm.type.test.p0(ptr %vp, metadata !"_ZTS1A")
  call void @llvm.assume(i1 %t)
  %f = load ptr, ptr %vp
  call void %f(ptr %o)
  ret void
}
!0 = !{i64 0, !"_ZTSFvPvE"}
!1 = !{i64 8, !"_ZTS1A"}

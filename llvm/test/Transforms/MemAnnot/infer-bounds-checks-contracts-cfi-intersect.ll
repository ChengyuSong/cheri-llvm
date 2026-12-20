; [LLM-generated] RC-36 step 2: an enforced CFI set narrows the points-to
; answer for an indirect call and never replaces it (-cheri-contract-cfi).
; The targets used are the CFI members the points-to allows: those in the
; callee value's points-to set, and, if that set is unknown (outside code),
; the members outside code can name (escaped functions, declarations).
; Same program as infer-bounds-checks-contracts-cfi.ll: the read of V's
; (b, e) pair in v_front comes after @extra makes an indirect call passing V.
; Type id _ZTSFvPvS_E: @vf_note and @vf_note2 write @cnt only, @vf_wr
; overwrites V.e and its address escapes (@setup). @vf_other (another type
; id) overwrites V.e.
; - narrow: the callee is @vf_note or @vf_other; @vf_other is not a member
;   (it traps), so the call has the target @vf_note only: proved. Without
;   CFI: refused.
; - widen: the callee is @vf_note (loaded from @fp); the CFI set also holds
;   @vf_wr, which the points-to rules out: proved, as without CFI.
; - open: the callee comes from outside code; of the members only @vf_wr
;   can be named there: refused (sound), the target set is {vf_wr}.
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/fns.ll %t/narrow.ll > %t/narrow.all.ll
; RUN: cat %t/lib.ll %t/fns.ll %t/widen.ll > %t/widen.all.ll
; RUN: cat %t/lib.ll %t/fns.ll %t/open.ll > %t/open.all.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/narrow.all.ll 2>&1 | FileCheck %s --check-prefix=NOCFI
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/narrow.all.ll 2>&1 | FileCheck %s --check-prefixes=NARROW,NARROWP
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/narrow.all.ll 2>&1 | FileCheck %s --check-prefixes=NARROW,NARROWF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/widen.all.ll 2>&1 | FileCheck %s --check-prefix=WIDEN0
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/widen.all.ll 2>&1 | FileCheck %s --check-prefixes=WIDEN
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/widen.all.ll 2>&1 | FileCheck %s --check-prefixes=WIDEN
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/open.all.ll 2>&1 | FileCheck %s --check-prefixes=OPEN
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-cfi -cheri-contract-cfi-unlowered -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/open.all.ll 2>&1 | FileCheck %s --check-prefixes=OPEN,OPENF

; NOCFI: REFUSED read end pair esz=1 at v_front [entry] (+16)
; NOCFI-NOT: PROVED read end pair esz={{.*}} (+16)

; NARROW: PROVED read end pair esz=4 at v_front [entry] (+16)
; NARROW: cheri-contract-trace: cfi extra [cont] in extra -> vf_note vf_note2 vf_wr{{$}}
; NARROW: cheri-contract-trace: cfi-used extra [cont] in extra -> vf_note{{$}}
; NARROWP: icalls_cfi=1 icalls_cfi_used=0 icalls_cfi_capped=0 icalls_cfi_narrowed=1
; NARROWF: icalls_resolved=1 icalls_open=0 {{.*}}icalls_cfi=1 icalls_cfi_used=0 icalls_cfi_capped=0 icalls_cfi_narrowed=1

; WIDEN0: PROVED read end pair esz=4 at v_front [entry] (+16)
; WIDEN: PROVED read end pair esz=4 at v_front [entry] (+16)
; WIDEN: cheri-contract-trace: cfi-used extra [cont] in extra -> vf_note{{$}}
; WIDEN: icalls_cfi_used=0 icalls_cfi_capped=0 icalls_cfi_narrowed=0

; OPEN: REFUSED read end pair esz=1 at v_front [entry] (+16)
; OPEN-NOT: PROVED read end pair esz={{.*}} (+16)
; OPEN: cheri-contract-trace: cfi-used extra [cont] in extra -> vf_wr{{$}}
; OPENF: icalls_resolved=1 icalls_open=0
; OPEN: icalls_cfi=1 icalls_cfi_used=1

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
; @vf_wr's address escapes to outside code; @vf_note's and @vf_note2's do not.
define internal void @setup(ptr addrspace(200) %v) {
  call void @ext_take(ptr addrspace(200) @vf_wr)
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
; a member of the same type id that overwrites V.e
define internal void @vf_wr(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !20 {
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) null, ptr addrspace(200) %ep, align 16
  ret void
}
; another type id: overwrites V.e
define internal void @vf_other(ptr addrspace(200) %this, ptr addrspace(200) %v) !type !21 {
  %ep = getelementptr inbounds i8, ptr addrspace(200) %v, i64 16
  store ptr addrspace(200) null, ptr addrspace(200) %ep, align 16
  ret void
}
@fp = internal addrspace(200) global ptr addrspace(200) @vf_note, align 16
!20 = !{i64 0, !"_ZTSFvPvS_E"}
!21 = !{i64 0, !"_ZTSFvPvE"}
;--- narrow.ll
; points-to: {vf_note, vf_other}; vf_other is not a member and traps
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %c = icmp ugt i64 %n, 3
  %f = select i1 %c, ptr addrspace(200) @vf_note, ptr addrspace(200) @vf_other
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %f, metadata !"_ZTSFvPvS_E")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  call void %f(ptr addrspace(200) null, ptr addrspace(200) %v)
  ret void
}
;--- widen.ll
; points-to: {vf_note} (loaded from @fp); the CFI set also has vf_wr
define internal void @extra(ptr addrspace(200) %v, i64 %n) {
entry:
  %f = load ptr addrspace(200), ptr addrspace(200) @fp, align 16
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %f, metadata !"_ZTSFvPvS_E")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  call void %f(ptr addrspace(200) null, ptr addrspace(200) %v)
  ret void
}
;--- open.ll
; points-to: unknown (from outside code); of the members only vf_wr escaped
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

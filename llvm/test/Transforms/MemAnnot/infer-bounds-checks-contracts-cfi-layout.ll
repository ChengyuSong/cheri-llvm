; [LLM-generated] RC-36 step 3: LowerTypeTests layout for the contract
; pass's field-sensitive points-to (-cheri-contract-cfi, off by default).
; With the switch, LowerTypeTests records
; - !cheri.cfi.layout on a combined vtable global: (offset, size) of each
;   member global. The points-to splits the combined global back into one
;   object per member, so a vtable pointer into ten vtables is ten exact
;   locations instead of more than eight offsets of one object (which widens
;   to any offset: the slot load then returns every slot, RTTI included).
; - !cheri.cfi.jumptable on a jump table: entry size, then the function each
;   entry jumps to. A pointer to an entry is a pointer to that function.
; A jump table without the metadata (or an entry that is null) is an unknown
; callee in both points-to analyses: the jump table function itself is never
; a target (its body is inline asm).
; - vt: a vcall on one of ten objects with ten vtables (type id B).
;   With the layout: resolved to f0..f9. Without: open.
; - jt: an icall through @tab = {g0, g1} (type id fn), jump table entries
;   after LowerTypeTests. With the metadata: resolved to g0.cfi g1.cfi, no
;   outside call. Without: open, and the unification points-to treats it as
;   an outside call (outside_writes=1). With entry 1 null: the same, and the
;   enforced CFI set {g0.cfi, g1.cfi} is used for the open call.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: rm -rf %t && split-file %s %t
; RUN: opt -S -passes=lowertypetests -cheri-contract-cfi %t/vt.ll -o %t/vt.on.ll
; RUN: opt -S -passes=lowertypetests %t/vt.ll -o %t/vt.off.ll
; RUN: opt -S -passes=lowertypetests -cheri-contract-cfi %t/jt.ll -o %t/jt.on.ll
; RUN: opt -S -passes=lowertypetests %t/jt.ll -o %t/jt.off.ll
; RUN: sed '/^![0-9]* = !{i64 8, /s/ptr addrspace(200) @g1.cfi}/null}/' %t/jt.on.ll > %t/jt.part.ll
; RUN: FileCheck %s --check-prefix=LTTVT < %t/vt.on.ll
; RUN: FileCheck %s --check-prefix=LTTJT < %t/jt.on.ll
; RUN: FileCheck %s --check-prefix=LTTOFF < %t/vt.off.ll
; RUN: FileCheck %s --check-prefix=LTTOFF < %t/jt.off.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/vt.on.ll 2>&1 | FileCheck %s --check-prefixes=VT
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-cfi -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/vt.on.ll 2>&1 | FileCheck %s --check-prefixes=VT
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/vt.off.ll 2>&1 | FileCheck %s --check-prefixes=VTOFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/jt.on.ll 2>&1 | FileCheck %s --check-prefixes=JTP
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/jt.on.ll 2>&1 | FileCheck %s --check-prefixes=JT,JTP
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-cfi -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/jt.on.ll 2>&1 | FileCheck %s --check-prefixes=JT,JTP
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-devirt=false -cheri-contract-cfi=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/jt.off.ll 2>&1 | FileCheck %s --check-prefixes=JTOFFP
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/jt.off.ll 2>&1 | FileCheck %s --check-prefixes=JTOFF,JTOFFP
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-cfi=false -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/jt.part.ll 2>&1 | FileCheck %s --check-prefixes=JTOFF,JTOFFP
; RUN: opt -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-callee-entry=false -cheri-contract-vcall-slots=false -cheri-contract-escape-narrow=false -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-cfi -cheri-contract-facts-trace -cheri-infer-bounds-stats < %t/jt.part.ll 2>&1 | FileCheck %s --check-prefixes=JTPART

; LTTVT: @0 = private addrspace(200) constant {{.*}} !cheri.cfi.layout [[L:![0-9]+]]
; LTTVT: [[L]] = !{i64 0, i64 48, i64 64, i64 48, i64 128, i64 48, i64 192, i64 48, i64 256, i64 48, i64 320, i64 48, i64 384, i64 48, i64 448, i64 48, i64 512, i64 48, i64 576, i64 48}
; LTTJT: define private void @.cfi.jumptable() {{.*}} !cheri.cfi.jumptable [[J:![0-9]+]]
; LTTJT: [[J]] = !{i64 8, ptr addrspace(200) @g0.cfi, ptr addrspace(200) @g1.cfi}
; LTTOFF-NOT: cheri.cfi.layout
; LTTOFF-NOT: cheri.cfi.jumptable

; VT: cheri-contract-trace: cfi layout: 1 combined globals, 10 members, 0 jump tables, 0 entries
; VT: cheri-contract-trace: resolved vcall [cont] -> f0 f1 f2 f3 f4 f5 f6 f7 f8 f9{{$}}
; VT: icalls_resolved=1 icalls_open=0
; VTOFF-NOT: cfi layout:
; VTOFF: cheri-contract-trace: open icall {{.*}} at vcall [cont]
; VTOFF: icalls_resolved=0 icalls_open=1

; JT: cheri-contract-trace: cfi layout: 0 combined globals, 0 members, 1 jump tables, 2 entries
; JT: cheri-contract-trace: resolved icall [cont] -> g0.cfi g1.cfi{{$}}
; JTP: outside_writes=0
; JT: icalls_resolved=1 icalls_open=0

; JTOFF: cheri-contract-trace: open icall {{.*}} at icall [cont]
; JTOFF-NOT: resolved icall
; JTOFFP: outside_writes=1
; JTOFF: icalls_resolved=0 icalls_open=1

; JTPART: cheri-contract-trace: cfi-used icall [cont] in icall -> g0.cfi g1.cfi{{$}}
; JTPART: icalls_resolved=1 icalls_open=0 icalls_cfi=1 icalls_cfi_used=1

;--- vt.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@ti = internal addrspace(200) constant i64 7, align 8
@vt0 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f0, ptr addrspace(200) @f0] }, align 16, !type !0
@vt1 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f1, ptr addrspace(200) @f1] }, align 16, !type !0
@vt2 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f2, ptr addrspace(200) @f2] }, align 16, !type !0
@vt3 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f3, ptr addrspace(200) @f3] }, align 16, !type !0
@vt4 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f4, ptr addrspace(200) @f4] }, align 16, !type !0
@vt5 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f5, ptr addrspace(200) @f5] }, align 16, !type !0
@vt6 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f6, ptr addrspace(200) @f6] }, align 16, !type !0
@vt7 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f7, ptr addrspace(200) @f7] }, align 16, !type !0
@vt8 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f8, ptr addrspace(200) @f8] }, align 16, !type !0
@vt9 = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) @ti, ptr addrspace(200) @f9, ptr addrspace(200) @f9] }, align 16, !type !0
@o0 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt0, i64 16), align 16
@o1 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt1, i64 16), align 16
@o2 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt2, i64 16), align 16
@o3 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt3, i64 16), align 16
@o4 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt4, i64 16), align 16
@o5 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt5, i64 16), align 16
@o6 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt6, i64 16), align 16
@o7 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt7, i64 16), align 16
@o8 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt8, i64 16), align 16
@o9 = internal addrspace(200) global ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @vt9, i64 16), align 16
@objs = internal addrspace(200) global [10 x ptr addrspace(200)] [ptr addrspace(200) @o0, ptr addrspace(200) @o1, ptr addrspace(200) @o2, ptr addrspace(200) @o3, ptr addrspace(200) @o4, ptr addrspace(200) @o5, ptr addrspace(200) @o6, ptr addrspace(200) @o7, ptr addrspace(200) @o8, ptr addrspace(200) @o9], align 16
@cnt = internal addrspace(200) global i64 0, align 8

declare void @llvm.ubsantrap(i8)
declare i1 @llvm.type.test.p200(ptr addrspace(200), metadata)

define internal void @f0(ptr addrspace(200) %this) {
  store i64 0, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f1(ptr addrspace(200) %this) {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f2(ptr addrspace(200) %this) {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f3(ptr addrspace(200) %this) {
  store i64 3, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f4(ptr addrspace(200) %this) {
  store i64 4, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f5(ptr addrspace(200) %this) {
  store i64 5, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f6(ptr addrspace(200) %this) {
  store i64 6, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f7(ptr addrspace(200) %this) {
  store i64 7, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f8(ptr addrspace(200) %this) {
  store i64 8, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @f9(ptr addrspace(200) %this) {
  store i64 9, ptr addrspace(200) @cnt, align 8
  ret void
}

; the object is one of ten, each with its own vtable: the vtable pointer has
; ten offsets into the combined vtable global after LowerTypeTests
define internal void @vcall(i64 %i) {
entry:
  %pp = getelementptr inbounds [10 x ptr addrspace(200)], ptr addrspace(200) @objs, i64 0, i64 %i
  %o = load ptr addrspace(200), ptr addrspace(200) %pp, align 16
  %vp = load ptr addrspace(200), ptr addrspace(200) %o, align 16
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %vp, metadata !"B")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  %f = load ptr addrspace(200), ptr addrspace(200) %vp, align 16
  call void %f(ptr addrspace(200) %o)
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  %i = zext i32 %argc to i64
  call void @vcall(i64 %i)
  ret i32 0
}

!0 = !{i64 16, !"B"}
;--- jt.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@tab = internal addrspace(200) global [2 x ptr addrspace(200)] [ptr addrspace(200) @g0, ptr addrspace(200) @g1], align 16
@cnt = internal addrspace(200) global i64 0, align 8

declare void @llvm.ubsantrap(i8)
declare i1 @llvm.type.test.p200(ptr addrspace(200), metadata)

define internal void @g0(ptr addrspace(200) %p) !type !0 {
  store i64 0, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @g1(ptr addrspace(200) %p) !type !0 {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}

; an indirect call through a function pointer that becomes a jump table entry
define internal void @icall(i64 %i, ptr addrspace(200) %a) {
entry:
  %pp = getelementptr inbounds [2 x ptr addrspace(200)], ptr addrspace(200) @tab, i64 0, i64 %i
  %f = load ptr addrspace(200), ptr addrspace(200) %pp, align 16
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %f, metadata !"fn")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  call void %f(ptr addrspace(200) %a)
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  %i = zext i32 %argc to i64
  call void @icall(i64 %i, ptr addrspace(200) %argv)
  ret i32 0
}

!0 = !{i64 0, !"fn"}

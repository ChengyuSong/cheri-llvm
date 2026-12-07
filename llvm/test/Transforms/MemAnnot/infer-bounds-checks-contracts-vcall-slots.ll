; [LLM-generated] RC-40: -cheri-contract-vcall-slots narrows a virtual call
; whose callee value is open to the functions at address point + K of the
; vtables whose address points the module stores as vtable pointers (TBAA
; "vtable pointer"), with the call's arity. Here the object comes from outside,
; so its vtable pointer is unknown. The virtual call loads slot 0 (K = 0): it
; resolves to @A_f and @B_f, not to @C_g (two parameters, the call passes one)
; nor to the RTTI pointer at AP - 16. The load through a C-style table in @tbl
; (no vtable pointer tag) stays open. In the second module a vtable pointer
; store of an unknown value turns the narrowing off, and in the third @B_f is
; defined for outside callers (not an internalized whole program): off too.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-whole-program -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=ON
; RUN: sed -e 's/store ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @_ZTV1C, i64 32)/store ptr addrspace(200) %u2/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-whole-program -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=NOTCLOSED
; RUN: sed -e 's/define internal void @B_f/define void @B_f/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-whole-program -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=NOTWHOLE

; RC-51: the object comes from @ext_get, which the module declares: outside
; code that may make objects with vtables of its own. The closure needs
; -cheri-contract-whole-program (as above) or a module whose declarations are
; all C runtime symbols (here @ext_get renamed to libc's @__error) and whose
; module-level asm is only symbol plumbing (.weak, .equ, .symver). Names C
; reserves for its library (str*) count as C runtime; C++ runtime names do not.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-facts-trace -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=RT
; RUN: sed -e 's/@ext_get/@__error/g' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=ON
; RUN: sed -e 's/@ext_get/@strxget/g' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=ON
; RUN: sed -e 's/@ext_get/@__cxa_get_globals/g' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=RTCXX
; RUN: sed -e 's/@ext_get/@__error/g' -e 's/^target triple.*/&\nmodule asm ".weak __error"\nmodule asm ".equ _foo, __error"/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=ON
; RUN: sed -e 's/^target triple.*/&\nmodule asm "foo:"/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-whole-program -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=ASM
; RUN: sed -e 's/@ext_get/@__error/g' -e 's/^@tbl = internal addrspace(200) global ptr addrspace(200) null/@tbl = external addrspace(200) global ptr addrspace(200)/' %s | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt -cheri-contract-vcall-slots -cheri-contract-facts-trace -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=GV
; RT: cheri-contract-trace: vslots off: outside code may create objects with vtables not in the module: ext_get (declared)
; RT: icalls_resolved=0 icalls_open=2 {{.*}}icalls_vslots=0
; RTCXX: cheri-contract-trace: vslots off: outside code may create objects with vtables not in the module: __cxa_get_globals (declared)
; ASM: cheri-contract-trace: vslots off: module-level asm may define code outside the analysis: foo:
; GV: cheri-contract-trace: vslots off: outside data may hold objects with vtables not in the module: tbl (declared)
; OFF: icalls_resolved=0 icalls_open=2
; ON-DAG: cheri-contract-trace: vslots main [] in main -> 2 targets: A_f B_f{{$}}
; ON-DAG: cheri-contract-trace: open icall {{.*}} at main []
; ON: icalls_resolved=1 icalls_open=1 {{.*}}icalls_vslots=1 vslots_aps=3 vslots_ok=1
; NOTCLOSED: cheri-contract-trace: vslots off: vtable pointer store of a non-constant
; NOTCLOSED: icalls_resolved=0 icalls_open=2 {{.*}}icalls_vslots=0 vslots_aps=2 vslots_ok=0
; NOTWHOLE: cheri-contract-trace: vslots off: not a whole program: B_f is defined for outside callers
; NOTWHOLE: icalls_vslots=0 vslots_aps=0 vslots_ok=0

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@cnt = internal addrspace(200) global i64 0, align 8
@_ZTI1A = internal addrspace(200) constant [2 x ptr addrspace(200)] zeroinitializer, align 16
@_ZTV1A = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) @_ZTI1A, ptr addrspace(200) @A_f] }, align 16
@_ZTV1B = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) @_ZTI1A, ptr addrspace(200) @B_f] }, align 16
@_ZTV1C = internal addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) @_ZTI1A, ptr addrspace(200) @C_g] }, align 16
@tbl = internal addrspace(200) global ptr addrspace(200) null, align 16

declare ptr addrspace(200) @ext_get()

define internal void @A_f(ptr addrspace(200) %this) {
  store i64 1, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @B_f(ptr addrspace(200) %this) {
  store i64 2, ptr addrspace(200) @cnt, align 8
  ret void
}
define internal void @C_g(ptr addrspace(200) %this, i64 %x) {
  store i64 %x, ptr addrspace(200) @cnt, align 8
  ret void
}

define internal void @A_ctor(ptr addrspace(200) %this) {
  store ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @_ZTV1A, i64 32), ptr addrspace(200) %this, align 16, !tbaa !3
  ret void
}
define internal void @B_ctor(ptr addrspace(200) %this) {
  store ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @_ZTV1B, i64 32), ptr addrspace(200) %this, align 16, !tbaa !3
  ret void
}
define internal void @C_ctor(ptr addrspace(200) %this) {
  %u2 = call ptr addrspace(200) @ext_get()
  store ptr addrspace(200) getelementptr inbounds (i8, ptr addrspace(200) @_ZTV1C, i64 32), ptr addrspace(200) %this, align 16, !tbaa !3
  ret void
}

define i32 @main(i32 %argc, ptr addrspace(200) %argv) {
  %o = call ptr addrspace(200) @ext_get()
  call void @A_ctor(ptr addrspace(200) %o)
  call void @B_ctor(ptr addrspace(200) %o)
  call void @C_ctor(ptr addrspace(200) %o)
  ; virtual call: vtable pointer (tagged), slot 0
  %vt = load ptr addrspace(200), ptr addrspace(200) %o, align 16, !tbaa !3
  %fn = load ptr addrspace(200), ptr addrspace(200) %vt, align 16
  call void %fn(ptr addrspace(200) %o)
  ; a C-style table: same shape, no vtable pointer tag
  %t = load ptr addrspace(200), ptr addrspace(200) @tbl, align 16, !tbaa !5
  %fn2 = load ptr addrspace(200), ptr addrspace(200) %t, align 16
  call void %fn2(ptr addrspace(200) %o)
  ret i32 0
}

!0 = !{!"Simple C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"vtable pointer", !0, i64 0}
!3 = !{!2, !2, i64 0}
!4 = !{!"any pointer", !1, i64 0}
!5 = !{!4, !4, i64 0}

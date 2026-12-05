; [LLM-generated] RC-36 step 1: lowered CFI checks are not bounds checks.
; LowerTypeTests turns llvm.type.test into compares against the combined
; vtable / jump table: offset-in-range (icmp ule), a byte-array bit test
; (icmp ne) or a single-member compare (icmp eq). These look like bounds
; checks to the recognizer. Under -cheri-contract-cfi, LowerTypeTests marks
; every compare of a lowered type test with !cheri.cfi.guard, and the
; recognizer skips marked compares (stat cfi_guards). Without the switch
; nothing is marked and nothing changes.
; - vcall: type id "B" has members in @vt1, @vt2, @vt4 and far into @vt3:
;   byte-array kind (icmp ule + icmp ne).
; - icall: type id "S" has the single member @f3 (icmp eq).
; - lower_dom: a real check next to them, still matched.
; RUN: opt -S -passes=lowertypetests -cheri-contract-cfi < %s > %t.cfi.ll
; RUN: FileCheck %s --check-prefix=LTT < %t.cfi.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats -cheri-contract-cfi < %t.cfi.ll 2>&1 | FileCheck %s --check-prefix=ON
; RUN: opt -S -passes=lowertypetests < %s > %t.off.ll
; RUN: FileCheck %s --check-prefix=LTTOFF < %t.off.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %t.off.ll 2>&1 | FileCheck %s --check-prefix=OFF

; LTT-LABEL: define void @vcall(
; LTT: icmp ule i64 {{.*}}, !cheri.cfi.guard [[G:![0-9]+]]
; LTT: icmp ne i8 {{.*}}, !cheri.cfi.guard [[G]]
; LTT-LABEL: define void @icall(
; LTT: icmp eq i64 {{.*}}, !cheri.cfi.guard [[G]]
; LTT-LABEL: define i32 @lower_dom(
; LTT: icmp ugt ptr addrspace(200) %p, %q{{$}}
; LTT: [[G]] = !{}

; ON: cheri-infer-bounds-checks: {{.*}} matched=1 {{.*}} cfi_guards=3

; LTTOFF-NOT: cheri.cfi.guard
; OFF: cheri-infer-bounds-checks: {{.*}} matched=3 {{.*}} cfi_guards=0

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

declare void @llvm.ubsantrap(i8)
declare i1 @llvm.type.test.p200(ptr addrspace(200), metadata)

define void @f1(ptr addrspace(200) %t) !type !0 {
  ret void
}
define void @f2(ptr addrspace(200) %t) !type !0 {
  ret void
}
define void @f3(ptr addrspace(200) %t) !type !2 {
  ret void
}
@vt1 = addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) @f1, ptr addrspace(200) @f2] }, !type !1
@vt2 = addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) @f2, ptr addrspace(200) @f1] }, !type !1
@vt3 = addrspace(200) constant { [200 x ptr addrspace(200)] } zeroinitializer, !type !3, !type !4
@vt4 = addrspace(200) constant { [3 x ptr addrspace(200)] } { [3 x ptr addrspace(200)] [ptr addrspace(200) null, ptr addrspace(200) @f2, ptr addrspace(200) @f2] }, !type !1
@fp = addrspace(200) global [2 x ptr addrspace(200)] [ptr addrspace(200) @f1, ptr addrspace(200) @f3]

; vcall: the vtable pointer is tested, then a slot is loaded from it
define void @vcall(ptr addrspace(200) %o) {
entry:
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

; icall with a single member: icmp eq
define void @icall(ptr addrspace(200) %f) {
entry:
  %t = call i1 @llvm.type.test.p200(ptr addrspace(200) %f, metadata !"S")
  br i1 %t, label %cont, label %trap
trap:
  call void @llvm.ubsantrap(i8 2)
  unreachable
cont:
  call void %f(ptr addrspace(200) null)
  ret void
}

; a real bounds check next to the CFI ones: still a match
define i32 @lower_dom(ptr addrspace(200) align 4 %q, ptr addrspace(200) align 4 %p) {
entry:
  %gt = icmp ugt ptr addrspace(200) %p, %q
  br i1 %gt, label %ok, label %no
ok:
  %pm = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -4
  %v = load i32, ptr addrspace(200) %pm, align 4
  ret i32 %v
no:
  ret i32 0
}

!0 = !{i64 0, !"F"}
!1 = !{i64 16, !"B"}
!2 = !{i64 0, !"S"}
!3 = !{i64 16, !"C"}
!4 = !{i64 1600, !"B"}

; [LLM-generated] CHERI purecap: WholeProgramDevirt on addrspace(200) vtables.
; llvm.type.test.p200 + assume and llvm.type.checked.load.p200.p200 calls are
; devirtualized to the single implementation; the pessimistic checked-load
; lowering loads an addrspace(200) function pointer and tests the
; addrspace(200) vtable pointer; virtual constant propagation is not applied
; to capability vtables (its loads would fall outside the vtable bounds).
; RUN: opt -S -passes=wholeprogramdevirt -whole-program-visibility %s | FileCheck %s

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

@vt1 = addrspace(200) constant [1 x ptr addrspace(200)] [ptr addrspace(200) @vf1], !type !0
@vt2 = addrspace(200) constant [1 x ptr addrspace(200)] [ptr addrspace(200) @vf2], !type !1
@vt3 = addrspace(200) constant [1 x ptr addrspace(200)] [ptr addrspace(200) @vf3a], !type !2
@vt4 = addrspace(200) constant [1 x ptr addrspace(200)] [ptr addrspace(200) @vf3b], !type !2

define i32 @vf1(ptr addrspace(200) %this) addrspace(200) readnone { ret i32 1 }
define i32 @vf2(ptr addrspace(200) %this) addrspace(200) readnone { ret i32 2 }
define i32 @vf3a(ptr addrspace(200) %this) addrspace(200) readnone { ret i32 3 }
define i32 @vf3b(ptr addrspace(200) %this) addrspace(200) readnone { ret i32 4 }

; single implementation via llvm.type.test + assume
; CHECK-LABEL: define i32 @call_assume(
; CHECK: %r = call addrspace(200) i32 @vf1(ptr addrspace(200) %obj)
define i32 @call_assume(ptr addrspace(200) %obj) addrspace(200) {
  %vtable = load ptr addrspace(200), ptr addrspace(200) %obj
  %p = call i1 @llvm.type.test.p200(ptr addrspace(200) %vtable, metadata !"typeid1")
  call void @llvm.assume(i1 %p)
  %fptr = load ptr addrspace(200), ptr addrspace(200) %vtable
  %r = call addrspace(200) i32 %fptr(ptr addrspace(200) %obj)
  ret i32 %r
}

; single implementation via llvm.type.checked.load (CFI vcall form)
; CHECK-LABEL: define i32 @call_checked(
; CHECK: br i1 true, label %cont, label %trap
; CHECK: %r = call addrspace(200) i32 @vf2(ptr addrspace(200) %obj)
define i32 @call_checked(ptr addrspace(200) %obj) addrspace(200) {
  %vtable = load ptr addrspace(200), ptr addrspace(200) %obj
  %pair = call {ptr addrspace(200), i1} @llvm.type.checked.load.p200.p200(ptr addrspace(200) %vtable, i32 0, metadata !"typeid2")
  %fptr = extractvalue {ptr addrspace(200), i1} %pair, 0
  %ok = extractvalue {ptr addrspace(200), i1} %pair, 1
  br i1 %ok, label %cont, label %trap
cont:
  %r = call addrspace(200) i32 %fptr(ptr addrspace(200) %obj)
  ret i32 %r
trap:
  call void @llvm.trap()
  unreachable
}

; two implementations returning constants: virtual constant propagation must
; not be applied to capability vtables; the checked load stays a load.
; CHECK-LABEL: define i32 @call_vcp(
; CHECK-NEXT: %vtable = load ptr addrspace(200), ptr addrspace(200) %obj
; CHECK-NEXT: [[GEP:%.*]] = getelementptr i8, ptr addrspace(200) %vtable, i32 0
; CHECK-NEXT: [[FPTR:%.*]] = load ptr addrspace(200), ptr addrspace(200) [[GEP]]
; CHECK-NEXT: [[OK:%.*]] = call addrspace(200) i1 @llvm.type.test.p200(ptr addrspace(200) %vtable, metadata !"typeid3")
; CHECK-NEXT: br i1 [[OK]], label %cont, label %trap
; CHECK: %r = call addrspace(200) i32 [[FPTR]](ptr addrspace(200) %obj)
define i32 @call_vcp(ptr addrspace(200) %obj) addrspace(200) {
  %vtable = load ptr addrspace(200), ptr addrspace(200) %obj
  %pair = call {ptr addrspace(200), i1} @llvm.type.checked.load.p200.p200(ptr addrspace(200) %vtable, i32 0, metadata !"typeid3")
  %fptr = extractvalue {ptr addrspace(200), i1} %pair, 0
  %ok = extractvalue {ptr addrspace(200), i1} %pair, 1
  br i1 %ok, label %cont, label %trap
cont:
  %r = call addrspace(200) i32 %fptr(ptr addrspace(200) %obj)
  ret i32 %r
trap:
  call void @llvm.trap()
  unreachable
}

declare i1 @llvm.type.test.p200(ptr addrspace(200), metadata)
declare {ptr addrspace(200), i1} @llvm.type.checked.load.p200.p200(ptr addrspace(200), i32, metadata)
declare void @llvm.assume(i1)
declare void @llvm.trap()

!0 = !{i32 0, !"typeid1"}
!1 = !{i32 0, !"typeid2"}
!2 = !{i32 0, !"typeid3"}

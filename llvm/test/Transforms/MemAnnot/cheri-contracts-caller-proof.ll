; [LLM-generated] Item 3: cross-TU caller-proof promotion in cheri-link-contracts.
;  - hidden callee whose linked callers all statically prove len <= extent -> st=proved;
;  - hidden callee with a dynamic-length caller -> stays st=assumed;
;  - hidden callee with an out-of-bounds caller -> stays st=assumed;
;  - exported (default-visibility) callee -> stays st=assumed even if linked caller proves it;
;  - on CHERI, cheri-bounds-lowering still keeps the hardware narrow on a proved callee span.
;
; RUN: split-file %s %t
; RUN: opt -passes=cheri-emit-contracts -cheri-contracts-out=%t/caller.rec %t/caller.ll -o /dev/null
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%t/caller.rec %t/callee.ll | FileCheck %s
; RUN: opt -S -passes=cheri-link-contracts,cheri-bounds-lowering -cheri-contract-records=%t/caller.rec %t/callee.ll | FileCheck %s --check-prefix=LOWER

;--- caller.ll
target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

%struct.Buf = type { [8 x i8], [8 x i8] }

declare hidden void @hid_proved(ptr addrspace(200), i64) addrspace(200)
declare hidden void @hid_dyn(ptr addrspace(200), i64) addrspace(200)
declare hidden void @hid_lie(ptr addrspace(200), i64) addrspace(200)
declare void @exp_proved(ptr addrspace(200), i64) addrspace(200)

define void @call_all(i64 %dyn) addrspace(200) {
  %b = alloca %struct.Buf, align 1, addrspace(200)
  %a = getelementptr inbounds %struct.Buf, ptr addrspace(200) %b, i32 0, i32 0
  call void @hid_proved(ptr addrspace(200) %a, i64 8), !mem.call_field_extent !0
  call void @hid_dyn(ptr addrspace(200) %a, i64 %dyn), !mem.call_field_extent !0
  call void @hid_lie(ptr addrspace(200) %a, i64 12), !mem.call_field_extent !0
  call void @exp_proved(ptr addrspace(200) %a, i64 8), !mem.call_field_extent !0
  ret void
}

!0 = !{i32 0, i64 8}

;--- callee.ll
target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

; CHECK: define hidden void @hid_proved(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=proved,org=infer" %p, i64 %n)
; LOWER-LABEL: define hidden void @hid_proved(
; LOWER:         @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %n)
define hidden void @hid_proved(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n) addrspace(200) {
  store i8 1, ptr addrspace(200) %p, align 1
  ret void
}

; CHECK: define hidden void @hid_dyn(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n)
define hidden void @hid_dyn(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n) addrspace(200) {
  store i8 1, ptr addrspace(200) %p, align 1
  ret void
}

; CHECK: define hidden void @hid_lie(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n)
define hidden void @hid_lie(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n) addrspace(200) {
  store i8 1, ptr addrspace(200) %p, align 1
  ret void
}

; CHECK: define void @exp_proved(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n)
define void @exp_proved(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n) addrspace(200) {
  store i8 1, ptr addrspace(200) %p, align 1
  ret void
}

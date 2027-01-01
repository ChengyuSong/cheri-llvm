; [LLM-generated] Fix 2 cross-TU: cheri-emit-contracts exports !cheri.struct.fields
; and call-site mem.fields, and cheri-link-contracts imports them into another
; module as st=assumed,org=sum.
;
; RUN: split-file %s %t
; RUN: opt -passes=cheri-emit-contracts -cheri-contracts-out=%t/caller.rec %t/caller.ll -o /dev/null
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%t/caller.rec %t/callee.ll | FileCheck %s

;--- caller.ll
target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

@storage = internal addrspace(200) global [32 x i8] zeroinitializer, align 8, !mem.struct_type !0
declare void @ext_msg_set(ptr addrspace(200), i64, i8) addrspace(200)

define void @caller() addrspace(200) {
  call void @ext_msg_set(ptr addrspace(200) @storage, i64 2, i8 85)
  ret void
}

!cheri.struct.fields = !{!1}
!0 = !{!"struct.Msg"}
!1 = !{!"type:struct.Msg", !"tail=8,n=@0,esz=1,acc=rw,ornull,st=proved,org=infer"}

;--- callee.ll
target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

; CHECK: define void @ext_msg_set(ptr addrspace(200) "mem.fields"="tail=8,n=@0,esz=1,acc=rw,ornull,st=assumed,org=sum" %m, i64 %i, i8 %v)
define void @ext_msg_set(ptr addrspace(200) %m, i64 %i, i8 %v) addrspace(200) {
  %d = getelementptr inbounds i8, ptr addrspace(200) %m, i64 8
  %p = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %i
  store i8 %v, ptr addrspace(200) %p, align 1
  ret void
}

; CHECK: !cheri.struct.fields = !{[[SF:![0-9]+]]}
; CHECK: [[SF]] = !{!"type:struct.Msg", !"tail=8,n=@0,esz=1,acc=rw,ornull,st=assumed,org=sum"}

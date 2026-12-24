; [LLM-generated] ABI decayed-array parameter contract (abi_param -> st=proved,org=type)
; vs st=assumed parameter sidecar (protective llvm.mem.claim on entry ONLY, zero
; !mem.alloc_inbounds!).
;
; RUN: rm -f %t.contracts
; RUN: echo '"cheri-abi-contracts" "1" "abi-test"' > %t.contracts
; RUN: echo 'abi_param read32 0 n=c32,esz=1,acc=r,st=proved,org=type' >> %t.contracts
; RUN: echo '"def" "read_assumed" "arg0" "mem.span" "n=c32,esz=1,acc=r,st=assumed,org=src"' >> %t.contracts
; RUN: opt -S -passes='cheri-link-contracts,cheri-infer-alloc-const' \
; RUN:     -cheri-contract-records=%t.contracts -cheri-infer-alloc-const-stats %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

; Offset 31 is inside [0, 32) -> PROVED; offset 32 is out-of-bounds -> REJECTED!
; CHECK-LABEL: define i8 @read32(
; CHECK: %v1 = load i8, ptr addrspace(200) %p1, align 1, !mem.alloc_inbounds
; CHECK: %v2 = load i8, ptr addrspace(200) %p2, align 1{{$}}
define i8 @read32(ptr addrspace(200) %buf) {
entry:
  %p1 = getelementptr i8, ptr addrspace(200) %buf, i64 31
  %v1 = load i8, ptr addrspace(200) %p1, align 1
  %p2 = getelementptr i8, ptr addrspace(200) %buf, i64 32
  %v2 = load i8, ptr addrspace(200) %p2, align 1
  %r = add i8 %v1, %v2
  ret i8 %r
}

; st=assumed param emits protective llvm.mem.claim on entry and ZERO !mem.alloc_inbounds!
; CHECK-LABEL: define i8 @read_assumed(
; CHECK: %param.claim = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %buf, i64 32, i64 265)
; CHECK: %v = load i8, ptr addrspace(200) %p, align 1{{$}}
define i8 @read_assumed(ptr addrspace(200) %buf) {
entry:
  %p = getelementptr i8, ptr addrspace(200) %buf, i64 4
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

; STATS: cheri-infer-alloc-const:{{.*}}total_ls=3 proved_ls=1{{.*}}abi_param=1

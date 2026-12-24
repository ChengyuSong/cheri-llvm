; [LLM-generated] Purecap CHERI uintptr_t (ptr addrspace(200)) length field
; unwrapped through llvm.cheri.cap.address.get.i64 in both allocation-size
; inference and cheri-infer-bounds-checks.
; RUN: opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-closed-world %s | FileCheck %s
; RUN: opt -S -passes='cheri-infer-alloc-const,cheri-infer-bounds-checks' -cheri-infer-alloc-const-closed-world -cheri-infer-bounds-stats %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=IBC

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) addrspace(200)
declare i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200)) addrspace(200)
declare void @abort() addrspace(200)

define hidden ptr addrspace(200) @make_arr(ptr addrspace(200) %n) addrspace(200) {
entry:
  %s = call addrspace(200) ptr addrspace(200) @malloc(i64 32)
  %ok = icmp ne ptr addrspace(200) %s, null
  br i1 %ok, label %init, label %ret0
init:
  %n_i64 = call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %n)
  %bytes = mul nuw i64 %n_i64, 4
  %buf = call addrspace(200) ptr addrspace(200) @malloc(i64 %bytes)
  %ok2 = icmp ne ptr addrspace(200) %buf, null
  br i1 %ok2, label %fill, label %ret0
fill:
  store ptr addrspace(200) %buf, ptr addrspace(200) %s, align 16
  %lenp = getelementptr i8, ptr addrspace(200) %s, i64 16
  store ptr addrspace(200) %n, ptr addrspace(200) %lenp, align 16
  ret ptr addrspace(200) %s
ret0:
  ret ptr addrspace(200) null
}

define hidden i32 @read_arr(ptr addrspace(200) %n, i64 %idx) addrspace(200) {
entry:
  %s = call addrspace(200) ptr addrspace(200) @make_arr(ptr addrspace(200) %n)
  %data = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %lenp = getelementptr i8, ptr addrspace(200) %s, i64 16
  %len_cap = load ptr addrspace(200), ptr addrspace(200) %lenp, align 16
  %len = call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %len_cap)
  %cmp = icmp ult i64 %idx, %len
  br i1 %cmp, label %ok, label %fail
ok:
  %ep = getelementptr inbounds nuw i32, ptr addrspace(200) %data, i64 %idx
  %v = load i32, ptr addrspace(200) %ep, align 4
  ret i32 %v
fail:
  call addrspace(200) void @abort()
  unreachable
}

; CHECK: !cheri.struct.fields = !{
; CHECK-DAG: !{!"alloc:@make_arr#0", !"p=0,n=@16,esz=4,acc=rw,ornull,st=proved,org=infer"}
; IBC: match_field_pair=1

; [LLM-generated] Runtime element-size field (esz=@<Off>) inference & bounds-check
; consumption (mirroring ngx_array_t with purecap uintptr_t nalloc via
; llvm.cheri.cap.address.get.i64), plus negative test where size is grown
; without reallocating elts.
; RUN: opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-closed-world %s | FileCheck %s
; RUN: opt -S -passes='cheri-infer-alloc-const,cheri-infer-bounds-checks' -cheri-infer-alloc-const-closed-world -cheri-infer-bounds-stats %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=IBC

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) addrspace(200)
declare i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200)) addrspace(200)
declare void @abort() addrspace(200)

; Good dynamic array: { ptr elts (0), i64 size (16), ptr nalloc (32) }
define hidden ptr addrspace(200) @dyn_arr_create(ptr addrspace(200) %n, i64 %sz) addrspace(200) {
entry:
  %a = call addrspace(200) ptr addrspace(200) @malloc(i64 48)
  %ok = icmp ne ptr addrspace(200) %a, null
  br i1 %ok, label %init, label %ret0
init:
  %n_i64 = call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %n)
  %bytes = mul nuw i64 %n_i64, %sz
  %elts = call addrspace(200) ptr addrspace(200) @malloc(i64 %bytes)
  %ok2 = icmp ne ptr addrspace(200) %elts, null
  br i1 %ok2, label %fill, label %ret0
fill:
  store ptr addrspace(200) %elts, ptr addrspace(200) %a, align 16
  %szp = getelementptr i8, ptr addrspace(200) %a, i64 16
  store i64 %sz, ptr addrspace(200) %szp, align 8
  %np = getelementptr i8, ptr addrspace(200) %a, i64 32
  store ptr addrspace(200) %n, ptr addrspace(200) %np, align 16
  ret ptr addrspace(200) %a
ret0:
  ret ptr addrspace(200) null
}

define hidden i8 @dyn_arr_read(ptr addrspace(200) %n, i64 %sz, i64 %idx) addrspace(200) {
entry:
  %a = call addrspace(200) ptr addrspace(200) @dyn_arr_create(ptr addrspace(200) %n, i64 %sz)
  %elts = load ptr addrspace(200), ptr addrspace(200) %a, align 16
  %szp = getelementptr i8, ptr addrspace(200) %a, i64 16
  %esz = load i64, ptr addrspace(200) %szp, align 8
  %np = getelementptr i8, ptr addrspace(200) %a, i64 32
  %ncap = load ptr addrspace(200), ptr addrspace(200) %np, align 16
  %nval = call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %ncap)
  %cmp = icmp ult i64 %idx, %nval
  br i1 %cmp, label %ok, label %fail
ok:
  %off = mul nuw i64 %idx, %esz
  %ep = getelementptr inbounds nuw i8, ptr addrspace(200) %elts, i64 %off
  %v = load i8, ptr addrspace(200) %ep, align 1
  ret i8 %v
fail:
  call addrspace(200) void @abort()
  unreachable
}

; Negative test: grows size field without reallocating elts -> must NOT infer!
define hidden ptr addrspace(200) @bad_grow_esz(ptr addrspace(200) %n, i64 %sz) addrspace(200) {
entry:
  %a = call addrspace(200) ptr addrspace(200) @malloc(i64 48)
  %ok = icmp ne ptr addrspace(200) %a, null
  br i1 %ok, label %init, label %ret0
init:
  %n_i64 = call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %n)
  %bytes = mul nuw i64 %n_i64, %sz
  %elts = call addrspace(200) ptr addrspace(200) @malloc(i64 %bytes)
  %ok2 = icmp ne ptr addrspace(200) %elts, null
  br i1 %ok2, label %fill, label %ret0
fill:
  store ptr addrspace(200) %elts, ptr addrspace(200) %a, align 16
  %szp = getelementptr i8, ptr addrspace(200) %a, i64 16
  store i64 %sz, ptr addrspace(200) %szp, align 8
  %np = getelementptr i8, ptr addrspace(200) %a, i64 32
  store ptr addrspace(200) %n, ptr addrspace(200) %np, align 16
  %grown = add i64 %sz, 8
  store i64 %grown, ptr addrspace(200) %szp, align 8
  ret ptr addrspace(200) %a
ret0:
  ret ptr addrspace(200) null
}

; CHECK: !cheri.struct.fields = !{
; CHECK-DAG: !{!"alloc:@dyn_arr_create#0", !"{{.*}}p=0,n=@32,esz=@16,acc=rw,ornull,st=proved,org=infer{{.*}}"}
; CHECK-NOT: alloc:@bad_grow_esz
; IBC: match_field_pair=1

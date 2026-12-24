; [LLM-generated] Call-site keying: two distinct structs allocated through the
; same pool wrapper do not merge or clobber each other's field contracts, and
; both match as IS_FieldPair in cheri-infer-bounds-checks.
; RUN: opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-closed-world %s | FileCheck %s
; RUN: opt -S -passes='cheri-infer-alloc-const,cheri-infer-bounds-checks' -cheri-infer-alloc-const-closed-world -cheri-infer-bounds-stats %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=IBC

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) addrspace(200)
declare void @abort() addrspace(200)

define internal ptr addrspace(200) @pool_alloc(i64 %sz) addrspace(200) {
entry:
  %p = call addrspace(200) ptr addrspace(200) @malloc(i64 %sz)
  ret ptr addrspace(200) %p
}

; Struct A: { ptr data (0), i64 len (16) }
define hidden ptr addrspace(200) @make_a(i64 %n) addrspace(200) {
entry:
  %a = call addrspace(200) ptr addrspace(200) @pool_alloc(i64 32)
  %ok = icmp ne ptr addrspace(200) %a, null
  br i1 %ok, label %init, label %ret0
init:
  %bytes = mul nuw i64 %n, 4
  %buf = call addrspace(200) ptr addrspace(200) @pool_alloc(i64 %bytes)
  %ok2 = icmp ne ptr addrspace(200) %buf, null
  br i1 %ok2, label %fill, label %ret0
fill:
  store ptr addrspace(200) %buf, ptr addrspace(200) %a, align 16
  %lenp = getelementptr i8, ptr addrspace(200) %a, i64 16
  store i64 %n, ptr addrspace(200) %lenp, align 8
  ret ptr addrspace(200) %a
ret0:
  ret ptr addrspace(200) null
}

; Struct B: { ptr pos (0), ptr end (16) } — offset 16 is a pointer, NOT i64 len!
define hidden ptr addrspace(200) @make_b(i64 %sz) addrspace(200) {
entry:
  %b = call addrspace(200) ptr addrspace(200) @pool_alloc(i64 32)
  %ok = icmp ne ptr addrspace(200) %b, null
  br i1 %ok, label %init, label %ret0
init:
  %buf = call addrspace(200) ptr addrspace(200) @pool_alloc(i64 %sz)
  %ok2 = icmp ne ptr addrspace(200) %buf, null
  br i1 %ok2, label %fill, label %ret0
fill:
  %end = getelementptr i8, ptr addrspace(200) %buf, i64 %sz
  store ptr addrspace(200) %buf, ptr addrspace(200) %b, align 16
  %endp = getelementptr i8, ptr addrspace(200) %b, i64 16
  store ptr addrspace(200) %end, ptr addrspace(200) %endp, align 16
  ret ptr addrspace(200) %b
ret0:
  ret ptr addrspace(200) null
}

define hidden i32 @use_both(i64 %n, i64 %idx) addrspace(200) {
entry:
  %a = call addrspace(200) ptr addrspace(200) @make_a(i64 %n)
  %data = load ptr addrspace(200), ptr addrspace(200) %a, align 16
  %lenp = getelementptr i8, ptr addrspace(200) %a, i64 16
  %len = load i64, ptr addrspace(200) %lenp, align 8
  %cmp1 = icmp ult i64 %idx, %len
  br i1 %cmp1, label %ok1, label %fail
ok1:
  %ep = getelementptr inbounds nuw i32, ptr addrspace(200) %data, i64 %idx
  %v1 = load i32, ptr addrspace(200) %ep, align 4
  %b = call addrspace(200) ptr addrspace(200) @make_b(i64 %n)
  %pos = load ptr addrspace(200), ptr addrspace(200) %b, align 16
  %endp = getelementptr i8, ptr addrspace(200) %b, i64 16
  %end = load ptr addrspace(200), ptr addrspace(200) %endp, align 16
  %cmp2 = icmp ult ptr addrspace(200) %pos, %end
  br i1 %cmp2, label %ok2, label %fail
ok2:
  %v2 = load i8, ptr addrspace(200) %pos, align 1
  %z = zext i8 %v2 to i32
  %sum = add i32 %v1, %z
  ret i32 %sum
fail:
  call addrspace(200) void @abort()
  unreachable
}

; CHECK: !cheri.struct.fields = !{
; CHECK-DAG: !{!"alloc:@make_a#0", !"p=0,n=@16,esz=4,acc=rw,ornull,st=proved,org=infer"}
; CHECK-DAG: !{!"alloc:@make_b#0", !"p=0,e=@16,esz=1,acc=rw,ornull,st=proved,org=infer"}
; IBC: match_field_pair=2

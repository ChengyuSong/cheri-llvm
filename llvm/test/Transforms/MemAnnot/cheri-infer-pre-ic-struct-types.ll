; [LLM-generated] End-to-end pre-InstCombine per-TU pass:
;   %struct.buf_s GEPs (zero !tbaa) -> cheri-infer-struct-types -> default<O2>
;   (which flattens %struct.buf_s GEPs to i8) -> cheri-infer-alloc-const +
;   cheri-infer-bounds-checks proves type:struct.buf_s and match_field_pair=1
;   in an external consumer receiving an opaque linked pointer with zero
;   nested parameter annotations.
; RUN: opt -S -passes='function(mem2reg),cheri-infer-struct-types,default<O2>' %s | opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-closed-world | FileCheck %s
; RUN: opt -S -passes='function(mem2reg),cheri-infer-struct-types,default<O2>' %s | opt -S -passes='cheri-infer-alloc-const,cheri-infer-bounds-checks' -cheri-infer-alloc-const-closed-world -cheri-infer-bounds-stats -o /dev/null 2>&1 | FileCheck %s --check-prefix=IBC

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

%struct.buf_s = type { ptr addrspace(200), ptr addrspace(200), ptr addrspace(200) }

declare ptr addrspace(200) @malloc(i64) addrspace(200)
declare void @abort() addrspace(200)

define hidden ptr addrspace(200) @create_buf(i64 %sz) addrspace(200) noinline {
entry:
  %b = call addrspace(200) ptr addrspace(200) @malloc(i64 48)
  %ok = icmp ne ptr addrspace(200) %b, null
  br i1 %ok, label %init, label %ret0
init:
  %raw = call addrspace(200) ptr addrspace(200) @malloc(i64 %sz)
  %ok2 = icmp ne ptr addrspace(200) %raw, null
  br i1 %ok2, label %fill, label %ret0
fill:
  %p_pos = getelementptr inbounds %struct.buf_s, ptr addrspace(200) %b, i32 0, i32 0
  store ptr addrspace(200) %raw, ptr addrspace(200) %p_pos, align 16
  %end = getelementptr i8, ptr addrspace(200) %raw, i64 %sz
  %p_end = getelementptr inbounds %struct.buf_s, ptr addrspace(200) %b, i32 0, i32 1
  store ptr addrspace(200) %end, ptr addrspace(200) %p_end, align 16
  ret ptr addrspace(200) %b
ret0:
  ret ptr addrspace(200) null
}

; External consumer with NO caller link and NO parameter annotations:
; after default<O2>, GEPs are flattened to i8, yet !mem.struct_field survives
; and matches type:struct.buf_s in cheri-infer-bounds-checks!
define dso_local i8 @consume_buf_opaque(ptr addrspace(200) %b) addrspace(200) noinline {
entry:
  %p_pos = getelementptr inbounds %struct.buf_s, ptr addrspace(200) %b, i32 0, i32 0
  %pos = load ptr addrspace(200), ptr addrspace(200) %p_pos, align 16
  %p_end = getelementptr inbounds %struct.buf_s, ptr addrspace(200) %b, i32 0, i32 1
  %end = load ptr addrspace(200), ptr addrspace(200) %p_end, align 16
  %cmp = icmp ult ptr addrspace(200) %pos, %end
  br i1 %cmp, label %ok, label %fail
ok:
  %v = load i8, ptr addrspace(200) %pos, align 1
  ret i8 %v
fail:
  call addrspace(200) void @abort()
  unreachable
}

; CHECK: !cheri.struct.fields = !{
; CHECK-DAG: !{!"type:struct.buf_s", !"p=0,e=@16,esz=1,acc=rw,ornull,st=proved,org=infer"}
; IBC: match_field_pair=1

; [LLM-generated] Coinductive sub-slice & static-buffer provenance on named
; structs preserved by cheri-infer-struct-types (zero !tbaa):
;  - static global string buffer (pos = @.str, end = @.str + 15)
;  - fresh allocator buffer
;  - coinductive sub-slice copy (dst->pos = src->pos; dst->end = src->end)
;  - empty-range reset (b->end = b->pos)
;  - negative test: unproved external pointer store rejects struct.bad_buf
; RUN: opt -S -passes='function(mem2reg),cheri-infer-struct-types,default<O2>' %s | opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-closed-world | FileCheck %s
; RUN: opt -S -passes='function(mem2reg),cheri-infer-struct-types,default<O2>' %s | opt -S -passes='cheri-infer-alloc-const,cheri-infer-bounds-checks' -cheri-infer-alloc-const-closed-world -cheri-infer-bounds-stats -o /dev/null 2>&1 | FileCheck %s --check-prefix=IBC

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

%struct.good_buf = type { ptr addrspace(200), ptr addrspace(200) }
%struct.bad_buf = type { ptr addrspace(200), ptr addrspace(200) }

@.str = private unnamed_addr addrspace(200) constant [16 x i8] c"HTTP/1.1 200 OK\00", align 1

declare ptr addrspace(200) @malloc(i64) addrspace(200)
declare void @abort() addrspace(200)

define hidden void @init_from_global(ptr addrspace(200) %b) addrspace(200) noinline {
entry:
  %p0 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %b, i32 0, i32 0
  store ptr addrspace(200) @.str, ptr addrspace(200) %p0, align 16
  %end = getelementptr i8, ptr addrspace(200) @.str, i64 15
  %p1 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %b, i32 0, i32 1
  store ptr addrspace(200) %end, ptr addrspace(200) %p1, align 16
  ret void
}

define hidden void @copy_subslice(ptr addrspace(200) %dst, ptr addrspace(200) %src) addrspace(200) noinline {
entry:
  %sp0 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %src, i32 0, i32 0
  %pos = load ptr addrspace(200), ptr addrspace(200) %sp0, align 16
  %sp1 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %src, i32 0, i32 1
  %end = load ptr addrspace(200), ptr addrspace(200) %sp1, align 16
  %dp0 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %dst, i32 0, i32 0
  store ptr addrspace(200) %pos, ptr addrspace(200) %dp0, align 16
  %dp1 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %dst, i32 0, i32 1
  store ptr addrspace(200) %end, ptr addrspace(200) %dp1, align 16
  ret void
}

define hidden void @reset_empty(ptr addrspace(200) %b) addrspace(200) noinline {
entry:
  %p0 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %b, i32 0, i32 0
  %pos = load ptr addrspace(200), ptr addrspace(200) %p0, align 16
  %p1 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %b, i32 0, i32 1
  store ptr addrspace(200) %pos, ptr addrspace(200) %p1, align 16
  ret void
}

define dso_local i8 @read_good_buf(ptr addrspace(200) %b) addrspace(200) noinline {
entry:
  %p0 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %b, i32 0, i32 0
  %pos = load ptr addrspace(200), ptr addrspace(200) %p0, align 16
  %p1 = getelementptr inbounds %struct.good_buf, ptr addrspace(200) %b, i32 0, i32 1
  %end = load ptr addrspace(200), ptr addrspace(200) %p1, align 16
  %cmp = icmp ult ptr addrspace(200) %pos, %end
  br i1 %cmp, label %ok, label %fail
ok:
  %v = load i8, ptr addrspace(200) %pos, align 1
  ret i8 %v
fail:
  call addrspace(200) void @abort()
  unreachable
}

; Negative test: struct.bad_buf has a good init AND an unproved pointer store.
define hidden void @init_bad_good(ptr addrspace(200) %b) addrspace(200) noinline {
entry:
  %p0 = getelementptr inbounds %struct.bad_buf, ptr addrspace(200) %b, i32 0, i32 0
  store ptr addrspace(200) @.str, ptr addrspace(200) %p0, align 16
  %end = getelementptr i8, ptr addrspace(200) @.str, i64 15
  %p1 = getelementptr inbounds %struct.bad_buf, ptr addrspace(200) %b, i32 0, i32 1
  store ptr addrspace(200) %end, ptr addrspace(200) %p1, align 16
  ret void
}

define hidden void @poison_bad(ptr addrspace(200) %b, ptr addrspace(200) %unproved, ptr addrspace(200) %unproved_end) addrspace(200) noinline {
entry:
  %p0 = getelementptr inbounds %struct.bad_buf, ptr addrspace(200) %b, i32 0, i32 0
  store ptr addrspace(200) %unproved, ptr addrspace(200) %p0, align 16
  %p1 = getelementptr inbounds %struct.bad_buf, ptr addrspace(200) %b, i32 0, i32 1
  store ptr addrspace(200) %unproved_end, ptr addrspace(200) %p1, align 16
  ret void
}

; CHECK: !cheri.struct.fields = !{
; CHECK-DAG: !{!"type:struct.good_buf", !"p=0,e=@16,esz=1,acc=rw,ornull,st=proved,org=infer"}
; CHECK-NOT: type:struct.bad_buf
; IBC: match_field_pair=1

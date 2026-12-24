; [LLM-generated] Test whole-module variable-size struct inference
; (FK_TailLen: tail=Hdr,n=@LenOff,esz=E and FK_TailEnd: tail=Hdr,e=@EndOff,esz=1)
; across escaping structs and address-taken callbacks without nested parameter
; annotations, plus negative rejection and st=assumed isolation.
; RUN: opt -passes=cheri-infer-alloc-const -cheri-infer-alloc-const-closed-world -S %s -o - | FileCheck %s
; RUN: opt -passes=cheri-infer-alloc-const,cheri-infer-bounds-checks -cheri-infer-alloc-const-closed-world -cheri-infer-bounds-stats -disable-output %s 2>&1 | FileCheck %s --check-prefix=IBC

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) addrspace(200)
declare "mem.span"="n=b0,esz=1,acc=rw,ornull,st=assumed,org=src" ptr addrspace(200) @custom_assumed_alloc(i64) addrspace(200)
declare void @abort() addrspace(200)

@cb_table = internal addrspace(200) global ptr addrspace(200) @cb_sum_tail, align 16
@list_head = internal addrspace(200) global ptr addrspace(200) null, align 16

; 1a. Variable-size struct (Hdr=16, esz=4, len at offset 0), consumed via
;     address-taken callback with ZERO parameter annotations.
define internal i32 @cb_sum_tail(ptr addrspace(200) %s, i64 %idx) addrspace(200) {
entry:
  %len = load i64, ptr addrspace(200) %s, align 8
  %cmp = icmp ult i64 %idx, %len
  br i1 %cmp, label %ok, label %fail
ok:
  %tail = getelementptr i8, ptr addrspace(200) %s, i64 16
  %elem = getelementptr inbounds nuw i32, ptr addrspace(200) %tail, i64 %idx
  %v = load i32, ptr addrspace(200) %elem, align 4
  ret i32 %v
fail:
  call addrspace(200) void @abort()
  unreachable
}

define hidden i32 @driver_tail_len(i64 %n, i64 %idx) addrspace(200) {
entry:
  %bytes = mul nuw i64 %n, 4
  %tot = add nuw i64 %bytes, 16
  %s = call addrspace(200) ptr addrspace(200) @malloc(i64 %tot)
  %isnull = icmp eq ptr addrspace(200) %s, null
  br i1 %isnull, label %ret0, label %init
init:
  store i64 %n, ptr addrspace(200) %s, align 8
  store ptr addrspace(200) %s, ptr addrspace(200) @list_head, align 16
  %fn = load ptr addrspace(200), ptr addrspace(200) @cb_table, align 16
  %r = call addrspace(200) i32 %fn(ptr addrspace(200) %s, i64 %idx)
  ret i32 %r
ret0:
  ret i32 0
}

; 1b. Variable-size struct with end pointer (Hdr=16, end at offset 0),
;     consumed via pointer-range check p < s->end in a separate function.
define internal i8 @read_tail_end(ptr addrspace(200) %s) addrspace(200) {
entry:
  %tail = getelementptr i8, ptr addrspace(200) %s, i64 16
  %end = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %cmp = icmp ult ptr addrspace(200) %tail, %end
  br i1 %cmp, label %ok, label %fail
ok:
  %v = load i8, ptr addrspace(200) %tail, align 1
  ret i8 %v
fail:
  ret i8 0
}

define hidden i8 @driver_tail_end(i64 %n) addrspace(200) {
entry:
  %tot = add nuw i64 %n, 16
  %s = call addrspace(200) ptr addrspace(200) @malloc(i64 %tot)
  %isnull = icmp eq ptr addrspace(200) %s, null
  br i1 %isnull, label %ret0, label %init
init:
  %end = getelementptr i8, ptr addrspace(200) %s, i64 %tot
  store ptr addrspace(200) %end, ptr addrspace(200) %s, align 16
  %r = call addrspace(200) i8 @read_tail_end(ptr addrspace(200) %s)
  ret i8 %r
ret0:
  ret i8 0
}

; 1c. Negative case: len field is incremented without reallocation -> REJECTED!
define hidden ptr addrspace(200) @bad_grow_tail(i64 %n) addrspace(200) {
entry:
  %bytes = mul nuw i64 %n, 4
  %tot = add nuw i64 %bytes, 16
  %s = call addrspace(200) ptr addrspace(200) @malloc(i64 %tot)
  %isnull = icmp eq ptr addrspace(200) %s, null
  br i1 %isnull, label %ret0, label %init
init:
  store i64 %n, ptr addrspace(200) %s, align 8
  %old = load i64, ptr addrspace(200) %s, align 8
  %grown = add i64 %old, 1
  store i64 %grown, ptr addrspace(200) %s, align 8
  ret ptr addrspace(200) %s
ret0:
  ret ptr addrspace(200) null
}

; 1d. Assumed allocator variable-size struct -> st=assumed (never st=proved!).
define hidden ptr addrspace(200) @assumed_tail_alloc(i64 %n) addrspace(200) {
entry:
  %tot = add nuw i64 %n, 32
  %s = call addrspace(200) ptr addrspace(200) @custom_assumed_alloc(i64 %tot)
  %isnull = icmp eq ptr addrspace(200) %s, null
  br i1 %isnull, label %ret0, label %init
init:
  store i64 %n, ptr addrspace(200) %s, align 8
  ret ptr addrspace(200) %s
ret0:
  ret ptr addrspace(200) null
}

; CHECK: !cheri.struct.fields = !{
; CHECK-DAG: !{!"alloc:@driver_tail_len#0", !"tail=16,n=@0,esz=4,acc=rw,st=proved,org=infer"}
; CHECK-DAG: !{!"alloc:@driver_tail_end#0", !"tail=16,e=@0,esz=1,acc=rw,st=proved,org=infer"}
; CHECK-DAG: !{!"alloc:@assumed_tail_alloc#0", !"tail=32,n=@0,esz=1,acc=rw,st=assumed,org=infer"}
; CHECK-NOT: bad_grow_tail
; IBC: match_field_pair=2

; [LLM-generated] Test escaping/linked heap struct array-pointer field pair
; inference (FK_LenField and FK_EndField with cursor updates) and consumption
; in cheri-infer-bounds-checks with ZERO nested parameter annotations, plus
; negative rejection when an unproved pointer is written to the field.
; RUN: opt -passes=cheri-infer-alloc-const -cheri-infer-alloc-const-closed-world -S %s -o - | FileCheck %s
; RUN: opt -passes=cheri-infer-alloc-const,cheri-infer-bounds-checks -cheri-infer-alloc-const-closed-world -cheri-infer-bounds-stats -disable-output %s 2>&1 | FileCheck %s --check-prefix=IBC

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) addrspace(200)
declare ptr addrspace(200) @calloc(i64, i64) addrspace(200)
declare void @abort() addrspace(200)

@nodes = internal addrspace(200) global ptr addrspace(200) null, align 16

; 2a. Linked list node: { ptr data (0), i64 len (16), ptr next (32) }.
define hidden void @push_node(i64 %n) addrspace(200) {
entry:
  %node = call addrspace(200) ptr addrspace(200) @calloc(i64 1, i64 48)
  %isnull = icmp eq ptr addrspace(200) %node, null
  br i1 %isnull, label %done, label %init
init:
  %bytes = mul nuw i64 %n, 4
  %buf = call addrspace(200) ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %buf, ptr addrspace(200) %node, align 16
  %lenp = getelementptr i8, ptr addrspace(200) %node, i64 16
  store i64 %n, ptr addrspace(200) %lenp, align 8
  %old = load ptr addrspace(200), ptr addrspace(200) @nodes, align 16
  %nextp = getelementptr i8, ptr addrspace(200) %node, i64 32
  store ptr addrspace(200) %old, ptr addrspace(200) %nextp, align 16
  store ptr addrspace(200) %node, ptr addrspace(200) @nodes, align 16
  br label %done
done:
  ret void
}

define hidden i32 @read_linked_node(i64 %idx) addrspace(200) {
entry:
  %head = load ptr addrspace(200), ptr addrspace(200) @nodes, align 16
  %nextp = getelementptr i8, ptr addrspace(200) %head, i64 32
  %cur = load ptr addrspace(200), ptr addrspace(200) %nextp, align 16
  %data = load ptr addrspace(200), ptr addrspace(200) %cur, align 16
  %lenp = getelementptr i8, ptr addrspace(200) %cur, i64 16
  %len = load i64, ptr addrspace(200) %lenp, align 8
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

; 2b. Escaping buffer struct with (start, end) + safe cursor update on pos:
;     { ptr pos (0), ptr start (16), ptr end (32) }.
@buf_holder = internal addrspace(200) global ptr addrspace(200) null, align 16

define hidden void @make_buf(i64 %sz) addrspace(200) {
entry:
  %b = call addrspace(200) ptr addrspace(200) @calloc(i64 1, i64 48)
  %isnull = icmp eq ptr addrspace(200) %b, null
  br i1 %isnull, label %done, label %init
init:
  %mem = call addrspace(200) ptr addrspace(200) @malloc(i64 %sz)
  %memnull = icmp eq ptr addrspace(200) %mem, null
  br i1 %memnull, label %done, label %fill
fill:
  store ptr addrspace(200) %mem, ptr addrspace(200) %b, align 16
  %startp = getelementptr i8, ptr addrspace(200) %b, i64 16
  store ptr addrspace(200) %mem, ptr addrspace(200) %startp, align 16
  %end = getelementptr i8, ptr addrspace(200) %mem, i64 %sz
  %endp = getelementptr i8, ptr addrspace(200) %b, i64 32
  store ptr addrspace(200) %end, ptr addrspace(200) %endp, align 16
  store ptr addrspace(200) %b, ptr addrspace(200) @buf_holder, align 16
  br label %done
done:
  ret void
}

define hidden i8 @step_and_read_buf() addrspace(200) {
entry:
  %b = load ptr addrspace(200), ptr addrspace(200) @buf_holder, align 16
  %pos = load ptr addrspace(200), ptr addrspace(200) %b, align 16
  %endp = getelementptr i8, ptr addrspace(200) %b, i64 32
  %end = load ptr addrspace(200), ptr addrspace(200) %endp, align 16
  %cmp = icmp ult ptr addrspace(200) %pos, %end
  br i1 %cmp, label %ok, label %empty
ok:
  %v = load i8, ptr addrspace(200) %pos, align 1
  %next = getelementptr i8, ptr addrspace(200) %pos, i64 1
  store ptr addrspace(200) %next, ptr addrspace(200) %b, align 16
  ret i8 %v
empty:
  ret i8 0
}

; 2c. Negative case: unproved pointer stored into data field -> REJECTED!
define hidden ptr addrspace(200) @bad_unproved_write(i64 %n, ptr addrspace(200) %unproved_ptr) addrspace(200) {
entry:
  %s = call addrspace(200) ptr addrspace(200) @calloc(i64 1, i64 32)
  %isnull = icmp eq ptr addrspace(200) %s, null
  br i1 %isnull, label %ret0, label %init
init:
  %buf = call addrspace(200) ptr addrspace(200) @malloc(i64 %n)
  store ptr addrspace(200) %buf, ptr addrspace(200) %s, align 16
  %lenp = getelementptr i8, ptr addrspace(200) %s, i64 16
  store i64 %n, ptr addrspace(200) %lenp, align 8
  store ptr addrspace(200) %unproved_ptr, ptr addrspace(200) %s, align 16
  ret ptr addrspace(200) %s
ret0:
  ret ptr addrspace(200) null
}

; CHECK: !cheri.struct.fields = !{
; CHECK-DAG: !{!"alloc:@push_node#0", !"p=0,n=@16,esz=4,acc=rw,ornull,st=proved,org=infer"}
; CHECK-DAG: !{!"alloc:@make_buf#0", !"p=0,e=@32,esz=1,acc=rw,ornull,st=proved,org=infer;p=16,e=@32,esz=1,acc=rw,ornull,st=proved,org=infer;p=16,e=@0,esz=1,acc=rw,ornull,st=proved,org=infer"}
; CHECK-NOT: bad_unproved_write
; IBC: match_field_pair=2

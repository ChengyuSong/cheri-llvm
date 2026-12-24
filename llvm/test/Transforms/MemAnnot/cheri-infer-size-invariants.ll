; [LLM-generated] Size-field invariant inference (st=proved):
; - nelts <= nalloc on struct.MyArr -> proved (elts, nelts) pair.
; - start <= pos <= last <= end on struct.MyStream -> proved (start, last) and (pos, last) pairs.
; - cheri-infer-bounds-checks matches both via !mem.struct_field directly on loads,
;   even across an opaque p = p->next pointer chain with zero parameter annotations!
;
; RUN: opt -passes='cheri-infer-alloc-const,cheri-infer-bounds-checks' \
; RUN:     -cheri-infer-alloc-const-stats -cheri-infer-bounds-stats \
; RUN:     -S %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare noalias ptr addrspace(200) @malloc(i64)

; CHECK-DAG: !{!"type:struct.MyArr", !"{{.*}}p=0,n=@24,esz=4,acc=rw,ornull,st=proved{{.*}}p=0,n=@16,esz=4,acc=rw,ornull,st=proved{{.*}}"}
; CHECK-DAG: !{!"type:struct.MyStream", !"{{.*}}p=0,e=@48,esz=1,acc=rw,ornull,st=proved{{.*}}p=0,e=@32,esz=1,acc=rw,ornull,st=proved{{.*}}p=16,e=@32,esz=1,acc=rw,ornull,st=proved{{.*}}"}
; STATS: cheri-infer-alloc-const:{{.*}}size_inv_pairs={{[0-9]+}}
; STATS: cheri-infer-bounds-checks:{{.*}}match_field_pair=4

define ptr addrspace(200) @arr_create(i64 %cap) {
entry:
  %ok = icmp ule i64 %cap, 1000000
  br i1 %ok, label %alloc, label %fail
alloc:
  %s = call ptr addrspace(200) @malloc(i64 32)
  %bytes = mul nuw i64 %cap, 4
  %elts = call ptr addrspace(200) @malloc(i64 %bytes)
  store ptr addrspace(200) %elts, ptr addrspace(200) %s, align 16, !mem.struct_field !0
  %p.nelts = getelementptr i8, ptr addrspace(200) %s, i64 16
  store i64 0, ptr addrspace(200) %p.nelts, align 8, !mem.struct_field !1
  %p.nalloc = getelementptr i8, ptr addrspace(200) %s, i64 24
  store i64 %cap, ptr addrspace(200) %p.nalloc, align 8, !mem.struct_field !2
  ret ptr addrspace(200) %s
fail:
  ret ptr addrspace(200) null
}

define void @arr_push(ptr addrspace(200) %s, i32 %val) {
entry:
  %p.nelts = getelementptr i8, ptr addrspace(200) %s, i64 16
  %nelts = load i64, ptr addrspace(200) %p.nelts, align 8, !mem.struct_field !1
  %p.nalloc = getelementptr i8, ptr addrspace(200) %s, i64 24
  %nalloc = load i64, ptr addrspace(200) %p.nalloc, align 8, !mem.struct_field !2
  %cmp = icmp ult i64 %nelts, %nalloc
  br i1 %cmp, label %do_push, label %done
do_push:
  %elts = load ptr addrspace(200) , ptr addrspace(200) %s, align 16, !mem.struct_field !0
  %slot = getelementptr i32, ptr addrspace(200) %elts, i64 %nelts
  store i32 %val, ptr addrspace(200) %slot, align 4
  %next = add nuw i64 %nelts, 1
  store i64 %next, ptr addrspace(200) %p.nelts, align 8, !mem.struct_field !1
  br label %done
done:
  ret void
}

define i32 @arr_read_opaque_chain(ptr addrspace(200) %node, i64 %i) {
entry:
  %s = load ptr addrspace(200), ptr addrspace(200) %node, align 16
  %p.nelts = getelementptr i8, ptr addrspace(200) %s, i64 16
  %nelts = load i64, ptr addrspace(200) %p.nelts, align 8, !mem.struct_field !1
  %cmp = icmp ult i64 %i, %nelts
  br i1 %cmp, label %ok, label %done
ok:
  %elts = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !mem.struct_field !0
  %elem = getelementptr i32, ptr addrspace(200) %elts, i64 %i
  %v = load i32, ptr addrspace(200) %elem, align 4
  ret i32 %v
done:
  ret i32 0
}

define ptr addrspace(200) @stream_create(i64 %n) {
entry:
  %s = call ptr addrspace(200) @malloc(i64 64)
  %buf = call ptr addrspace(200) @malloc(i64 %n)
  %end = getelementptr i8, ptr addrspace(200) %buf, i64 %n
  store ptr addrspace(200) %buf, ptr addrspace(200) %s, align 16, !mem.struct_field !3
  %p.pos = getelementptr i8, ptr addrspace(200) %s, i64 16
  store ptr addrspace(200) %buf, ptr addrspace(200) %p.pos, align 16, !mem.struct_field !4
  %p.last = getelementptr i8, ptr addrspace(200) %s, i64 32
  store ptr addrspace(200) %buf, ptr addrspace(200) %p.last, align 16, !mem.struct_field !5
  %p.end = getelementptr i8, ptr addrspace(200) %s, i64 48
  store ptr addrspace(200) %end, ptr addrspace(200) %p.end, align 16, !mem.struct_field !6
  ret ptr addrspace(200) %s
}

define void @stream_append(ptr addrspace(200) %s, i8 %b) {
entry:
  %p.last = getelementptr i8, ptr addrspace(200) %s, i64 32
  %last = load ptr addrspace(200), ptr addrspace(200) %p.last, align 16, !mem.struct_field !5
  %p.end = getelementptr i8, ptr addrspace(200) %s, i64 48
  %end = load ptr addrspace(200), ptr addrspace(200) %p.end, align 16, !mem.struct_field !6
  %cmp = icmp ult ptr addrspace(200) %last, %end
  br i1 %cmp, label %do_app, label %done
do_app:
  store i8 %b, ptr addrspace(200) %last, align 1
  %next = getelementptr i8, ptr addrspace(200) %last, i64 1
  store ptr addrspace(200) %next, ptr addrspace(200) %p.last, align 16, !mem.struct_field !5
  br label %done
done:
  ret void
}

define i8 @stream_consume_opaque_chain(ptr addrspace(200) %node) {
entry:
  %s = load ptr addrspace(200), ptr addrspace(200) %node, align 16
  %p.pos = getelementptr i8, ptr addrspace(200) %s, i64 16
  %pos = load ptr addrspace(200), ptr addrspace(200) %p.pos, align 16, !mem.struct_field !4
  %p.last = getelementptr i8, ptr addrspace(200) %s, i64 32
  %last = load ptr addrspace(200), ptr addrspace(200) %p.last, align 16, !mem.struct_field !5
  %cmp = icmp ult ptr addrspace(200) %pos, %last
  br i1 %cmp, label %ok, label %done
ok:
  %v = load i8, ptr addrspace(200) %pos, align 1
  %next = getelementptr i8, ptr addrspace(200) %pos, i64 1
  store ptr addrspace(200) %next, ptr addrspace(200) %p.pos, align 16, !mem.struct_field !4
  ret i8 %v
done:
  ret i8 0
}

!0 = !{!"struct.MyArr", i64 0}
!1 = !{!"struct.MyArr", i64 16}
!2 = !{!"struct.MyArr", i64 24}
!3 = !{!"struct.MyStream", i64 0}
!4 = !{!"struct.MyStream", i64 16}
!5 = !{!"struct.MyStream", i64 32}
!6 = !{!"struct.MyStream", i64 48}

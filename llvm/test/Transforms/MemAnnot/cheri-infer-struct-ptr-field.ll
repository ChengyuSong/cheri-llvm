; [LLM-generated] Coinductive struct-pointer field (S, ptr_off) -> ConstBound
; and self-referential linked-list PHI propagation, plus negative test where
; one unproved store to (BadBox, 0) rejects the field.
;
; RUN: opt -S -passes='cheri-infer-alloc-const' -cheri-infer-alloc-const-stats %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

%struct.Node = type { ptr addrspace(200), i64 }
%struct.BadBox = type { ptr addrspace(200) }

declare noalias ptr addrspace(200) @malloc(i64)

define ptr addrspace(200) @make_node(ptr addrspace(200) %next) !mem.arg_struct_type !4 {
entry:
  %n = call ptr addrspace(200) @malloc(i64 32)
  store ptr addrspace(200) %next, ptr addrspace(200) %n, align 16, !mem.struct_field !0
  %pv = getelementptr i8, ptr addrspace(200) %n, i64 16
  store i64 42, ptr addrspace(200) %pv, align 8, !mem.struct_field !1
  ret ptr addrspace(200) %n
}

; Direct load of Node.next and access through the loaded pointer -> StructPtrField!
; CHECK-LABEL: define i64 @read_next_val(
; CHECK: %v = load i64, ptr addrspace(200) %pv, align 8, !mem.alloc_inbounds
define i64 @read_next_val(ptr addrspace(200) %head) !mem.arg_struct_type !4 {
entry:
  %q = load ptr addrspace(200), ptr addrspace(200) %head, align 16, !mem.struct_field !0
  %pv = getelementptr i8, ptr addrspace(200) %q, i64 16
  %v = load i64, ptr addrspace(200) %pv, align 8
  ret i64 %v
}

; Walk linked list p = phi [ head, %entry ], [ p->next, %loop ]: both p->next
; and p->val are proved via coinductive StructPtrField + PHI!
; CHECK-LABEL: define i64 @walk_list(
; CHECK: %next = load ptr addrspace(200), ptr addrspace(200) %p, align 16, !mem.struct_field !{{[0-9]+}}, !mem.alloc_inbounds
; CHECK: %v = load i64, ptr addrspace(200) %pv, align 8, !mem.alloc_inbounds
define i64 @walk_list(ptr addrspace(200) %head) !mem.arg_struct_type !4 {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %head, %entry ], [ %next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %sum, %loop ]
  %next = load ptr addrspace(200), ptr addrspace(200) %p, align 16, !mem.struct_field !0
  %pv = getelementptr i8, ptr addrspace(200) %p, i64 16
  %v = load i64, ptr addrspace(200) %pv, align 8
  %sum = add i64 %acc, %v
  %more = icmp ne ptr addrspace(200) %next, null
  br i1 %more, label %loop, label %done
done:
  ret i64 %sum
}

; NEGATIVE TEST: BadBox.p receives an unproved external pointer -> MUST NOT be proved!
define void @poison_bad(ptr addrspace(200) %b, ptr addrspace(200) %ext) {
entry:
  store ptr addrspace(200) %ext, ptr addrspace(200) %b, align 16, !mem.struct_field !2
  ret void
}

; CHECK-LABEL: define i64 @read_bad(
; CHECK: %v = load i64, ptr addrspace(200) %q, align 8{{$}}
define i64 @read_bad(ptr addrspace(200) %b) {
entry:
  %q = load ptr addrspace(200), ptr addrspace(200) %b, align 16, !mem.struct_field !2
  %v = load i64, ptr addrspace(200) %q, align 8
  ret i64 %v
}

!cheri.struct.sizes = !{!5}
!0 = !{!"struct.Node", i64 0}
!1 = !{!"struct.Node", i64 16}
!2 = !{!"struct.BadBox", i64 0}
!4 = !{i32 0, !"struct.Node"}
!5 = !{!"struct.Node", i64 32, i64 32, i1 false}

; STATS: cheri-infer-alloc-const:{{.*}}struct_ptr_field={{[1-9]}}

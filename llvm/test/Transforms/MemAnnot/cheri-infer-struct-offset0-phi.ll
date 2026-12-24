; [LLM-generated] Offset-0 struct field stamping, embedded offset-0 substruct
; resolution (Outer embedding Inner at offset 0), and PHI/Select struct-type
; propagation (zero !tbaa).
;
; RUN: opt -S -passes='cheri-infer-struct-types,default<O2>,cheri-infer-alloc-const' \
; RUN:     -cheri-infer-alloc-const-stats %s 2>%t.err | FileCheck %s

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

%struct.Inner = type { i32, i32 }
%struct.Outer = type { %struct.Inner, i64 }

; Outer embeds Inner at offset 0: accessing both Inner and Outer fields on %o
; MUST resolve to struct.Outer (no conflict!) and prove both offset-0 and offset-8!
; CHECK-LABEL: define i64 @read_embedded(
; CHECK: load i32, ptr addrspace(200) %o, align 4{{.*}}!mem.alloc_inbounds
; CHECK: load i64, ptr addrspace(200) {{.*}}, align 8{{.*}}!mem.alloc_inbounds
define i64 @read_embedded(ptr addrspace(200) %o) {
entry:
  %pi = getelementptr %struct.Inner, ptr addrspace(200) %o, i64 0, i32 1
  %x = load i32, ptr addrspace(200) %pi, align 4
  %v0 = load i32, ptr addrspace(200) %o, align 4
  %po = getelementptr %struct.Outer, ptr addrspace(200) %o, i64 0, i32 1
  %y = load i64, ptr addrspace(200) %po, align 8
  %s = add i32 %x, %v0
  %se = zext i32 %s to i64
  %r = add i64 %se, %y
  ret i64 %r
}

; Select/PHI of typed struct pointer preserves struct.Outer and proves offset-0 load!
; CHECK-LABEL: define i32 @read_select_phi(
; CHECK: load i32, ptr addrspace(200) {{.*}}, align 4{{.*}}!mem.alloc_inbounds
define i32 @read_select_phi(i1 %c, ptr addrspace(200) %a, ptr addrspace(200) %b) {
entry:
  %pa = getelementptr %struct.Outer, ptr addrspace(200) %a, i64 0, i32 1
  %da = load i64, ptr addrspace(200) %pa, align 8
  %pb = getelementptr %struct.Outer, ptr addrspace(200) %b, i64 0, i32 1
  %db = load i64, ptr addrspace(200) %pb, align 8
  %sel = select i1 %c, ptr addrspace(200) %a, ptr addrspace(200) %b
  %v0 = load i32, ptr addrspace(200) %sel, align 4
  %t = trunc i64 %da to i32
  %u = trunc i64 %db to i32
  %r1 = add i32 %v0, %t
  %r2 = add i32 %r1, %u
  ret i32 %r2
}

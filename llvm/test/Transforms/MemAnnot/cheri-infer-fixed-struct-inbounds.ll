; [LLM-generated] Part 1: cheri-infer-struct-types emits !cheri.struct.sizes
; (with FAM detection for trailing [0 x T] / [1 x T]) and cheri-infer-alloc-const
; materializes !mem.alloc_inbounds on fixed-size struct fields and FAM fixed
; headers while rejecting accesses at/past the FAM tail.
;
; RUN: opt -S -passes='cheri-infer-struct-types,default<O2>,cheri-infer-alloc-const' \
; RUN:     -cheri-infer-alloc-const-stats %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

%struct.Fixed = type { i64, i32, i32 }
%struct.FamC89 = type { i64, i32, [1 x i32] }

; CHECK-LABEL: define i32 @read_fixed(
; CHECK: load i32, ptr addrspace(200) {{.*}}, !mem.struct_field !{{[0-9]+}}, !mem.alloc_inbounds !{{[0-9]+}}
define i32 @read_fixed(ptr addrspace(200) %s) {
entry:
  %p = getelementptr %struct.Fixed, ptr addrspace(200) %s, i64 0, i32 1
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; CHECK-LABEL: define i64 @read_fam_header(
; CHECK: load i64, ptr addrspace(200) %s, {{.*}}!mem.alloc_inbounds !{{[0-9]+}}
define i64 @read_fam_header(ptr addrspace(200) %s) {
entry:
  %p = getelementptr %struct.FamC89, ptr addrspace(200) %s, i64 0, i32 0
  %v = load i64, ptr addrspace(200) %p, align 8
  ret i64 %v
}

; Access into FAM trailing [1 x i32] tail (offset 12 >= fixed_prefix 12) MUST NOT be proved!
; CHECK-LABEL: define i32 @read_fam_tail(
; CHECK: load i32, ptr addrspace(200)
; CHECK-NOT: !mem.alloc_inbounds
; CHECK: ret i32
define i32 @read_fam_tail(ptr addrspace(200) %s) {
entry:
  %p = getelementptr %struct.FamC89, ptr addrspace(200) %s, i64 0, i32 2, i64 0
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; CHECK: !cheri.struct.sizes = !{
; CHECK-DAG: !{!"struct.Fixed", i64 16, i64 16, i1 false}
; CHECK-DAG: !{!"struct.FamC89", i64 12, i64 16, i1 true}
; STATS: cheri-infer-alloc-const:{{.*}}total_ls=3 proved_ls=2

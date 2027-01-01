; [LLM-generated] Intra-function C array-field bounds recovered by
; cheri-infer-struct-types before InstCombine flattens typed struct GEPs.
; s.a[i] and a confined decayed field pointer p = s.a used as p[i] get an
; llvm.mem.claim !mem.field_bound for the field size. container_of-style
; negative offsets, calls, and trailing a[1]/a[0] arrays get none.
;
; RUN: opt -S -passes=cheri-infer-struct-types < %s | FileCheck %s

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

%struct.Rec = type { [4 x i8], [8 x i8] }
%struct.Fam = type { i32, [1 x i8] }
%struct.Fam0 = type { i32, [0 x i8] }

declare ptr addrspace(200) @back(ptr addrspace(200) noundef)

; CHECK-LABEL: define void @field_index(
; CHECK: %[[C:.*]] = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %a, i64 4, i64 256), !mem.field_bound
; CHECK: getelementptr [4 x i8], ptr addrspace(200) %[[C]], i64 0, i64 %i
define void @field_index(ptr addrspace(200) %s, i64 %i) addrspace(200) {
  %a = getelementptr inbounds nuw %struct.Rec, ptr addrspace(200) %s, i32 0, i32 0
  %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %a, i64 0, i64 %i
  store i8 1, ptr addrspace(200) %p, align 1
  ret void
}

; CHECK-LABEL: define void @field_ptr(
; CHECK: %[[D:.*]] = getelementptr inbounds [4 x i8], ptr addrspace(200) %a, i64 0, i64 0
; CHECK: %[[C:.*]] = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %[[D]], i64 4, i64 256), !mem.field_bound
; CHECK: getelementptr inbounds nuw i8, ptr addrspace(200) %[[C]], i64 %i
define void @field_ptr(ptr addrspace(200) %s, i64 %i) addrspace(200) {
  %a = getelementptr inbounds nuw %struct.Rec, ptr addrspace(200) %s, i32 0, i32 0
  %d = getelementptr inbounds [4 x i8], ptr addrspace(200) %a, i64 0, i64 0
  %p = getelementptr inbounds nuw i8, ptr addrspace(200) %d, i64 %i
  store i8 1, ptr addrspace(200) %p, align 1
  ret void
}

; container_of: negative offset from the decayed field pointer. Not narrowed.
; CHECK-LABEL: define ptr addrspace(200) @container_of_neg(
; CHECK-NOT: mem.claim
; CHECK: ret ptr
define ptr addrspace(200) @container_of_neg(ptr addrspace(200) %s) addrspace(200) {
  %a = getelementptr inbounds nuw %struct.Rec, ptr addrspace(200) %s, i32 0, i32 0
  %d = getelementptr inbounds [4 x i8], ptr addrspace(200) %a, i64 0, i64 0
  %q = getelementptr inbounds i8, ptr addrspace(200) %d, i64 -4
  ret ptr addrspace(200) %q
}

; Field pointer passed to a call without a confining ABI fact. Not narrowed.
; CHECK-LABEL: define void @field_ptr_call(
; CHECK-NOT: mem.claim
; CHECK: ret void
define void @field_ptr_call(ptr addrspace(200) %s) addrspace(200) {
  %a = getelementptr inbounds nuw %struct.Rec, ptr addrspace(200) %s, i32 0, i32 0
  %d = getelementptr inbounds [4 x i8], ptr addrspace(200) %a, i64 0, i64 0
  %r = call ptr addrspace(200) @back(ptr addrspace(200) %d)
  ret void
}

; Field pointer stored to memory. Not narrowed.
; CHECK-LABEL: define void @field_ptr_stored(
; CHECK-NOT: mem.claim
; CHECK: ret void
define void @field_ptr_stored(ptr addrspace(200) %s, ptr addrspace(200) %slot, i64 %i) addrspace(200) {
  %a = getelementptr inbounds nuw %struct.Rec, ptr addrspace(200) %s, i32 0, i32 0
  %d = getelementptr inbounds [4 x i8], ptr addrspace(200) %a, i64 0, i64 0
  store ptr addrspace(200) %d, ptr addrspace(200) %slot, align 16
  %p = getelementptr i8, ptr addrspace(200) %d, i64 %i
  store i8 1, ptr addrspace(200) %p, align 1
  ret void
}

; Trailing [1 x i8] used as a flexible array member: no N=1 claim.
; CHECK-LABEL: define i8 @fam1(
; CHECK-NOT: mem.claim
; CHECK: ret i8
define i8 @fam1(ptr addrspace(200) %f, i64 %i) addrspace(200) {
  %a = getelementptr inbounds nuw %struct.Fam, ptr addrspace(200) %f, i32 0, i32 1
  %p = getelementptr inbounds nuw [1 x i8], ptr addrspace(200) %a, i64 0, i64 %i
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

; Trailing [0 x i8] flexible array member: no claim.
; CHECK-LABEL: define i8 @fam0(
; CHECK-NOT: mem.claim
; CHECK: ret i8
define i8 @fam0(ptr addrspace(200) %f, i64 %i) addrspace(200) {
  %a = getelementptr inbounds nuw %struct.Fam0, ptr addrspace(200) %f, i32 0, i32 1
  %p = getelementptr inbounds nuw [0 x i8], ptr addrspace(200) %a, i64 0, i64 %i
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
}

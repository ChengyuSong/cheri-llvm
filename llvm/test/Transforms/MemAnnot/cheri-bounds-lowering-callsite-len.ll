; [LLM-generated] Call-site enforcement of a length passed with a pointer:
; when the callee's span pairs pointer argument 0 with a length argument, the
; caller narrows the argument to the tightest extent it knows (struct-field
; extent recorded pre-InstCombine in !mem.call_field_extent, else the rest of
; its stack/global allocation) and then to the length. A constant length that
; fits is not narrowed. Under panic=unwind a software compare is emitted too.
;
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-bounds-policy=default -cheri-bounds-panic=abort < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-bounds-policy=default -cheri-bounds-panic=unwind < %s | FileCheck %s --check-prefix=UNWIND
; RUN: opt -S -passes="function(mem2reg),cheri-infer-struct-types" < %s | FileCheck %s --check-prefix=STAMP

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

%struct.Rec = type { [4 x i8], [8 x i8] }

declare void @lib_fill(ptr addrspace(200) "mem.span"="len=a1,unit=n,esz=1,acc=rw,st=assumed,org=sum", i64) addrspace(200)

; Field 0 address with a dynamic length: narrow to 4, then to n.
; CHECK-LABEL: define void @field_dyn(
; CHECK:         [[F:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %d, i64 4)
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) [[F]], i64 %n)
; CHECK:         call {{.*}}void @lib_fill(ptr addrspace(200){{.*}} [[N]], i64 %n)
; UNWIND-LABEL: define void @field_dyn(
; UNWIND:        %cs.len.lie = icmp ugt i64 %n, 4
; UNWIND:        call {{.*}}void @llvm.trap()
define void @field_dyn(i64 %n) addrspace(200) {
  %r = alloca %struct.Rec, align 1, addrspace(200)
  %hdr = getelementptr inbounds %struct.Rec, ptr addrspace(200) %r, i32 0, i32 0
  %d = getelementptr inbounds [4 x i8], ptr addrspace(200) %hdr, i64 0, i64 0
  call void @lib_fill(ptr addrspace(200) %d, i64 %n), !mem.call_field_extent !0
  ret void
}

; Whole 16-byte array, dynamic length: narrow to the 16 allocation bytes, then n.
; CHECK-LABEL: define void @array_dyn(
; Whole-allocation extent claims are object-exact and fold away; the length
; narrow remains (the callee's own entry narrow enforces it as well).
; CHECK:         [[A:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %buf, i64 %n)
; CHECK:         call addrspace(200) void @lib_fill(ptr addrspace(200) [[A]], i64 %n)
define void @array_dyn(i64 %n) addrspace(200) {
  %buf = alloca [16 x i8], align 1, addrspace(200)
  call void @lib_fill(ptr addrspace(200) %buf, i64 %n)
  ret void
}

; Constant length within the field: statically fits, nothing inserted.
; CHECK-LABEL: define void @field_fits(
; CHECK-NOT:     bounds.set
; CHECK:         call {{.*}}void @lib_fill(
define void @field_fits() addrspace(200) {
  %r = alloca %struct.Rec, align 1, addrspace(200)
  %hdr = getelementptr inbounds %struct.Rec, ptr addrspace(200) %r, i32 0, i32 0
  call void @lib_fill(ptr addrspace(200) %hdr, i64 4), !mem.call_field_extent !0
  ret void
}

!0 = !{i32 0, i64 4}

; Pre-InstCombine stamping records field 0 (4 bytes) and field 1 (8 bytes).
; STAMP-LABEL: define void @stamp(
; STAMP: call addrspace(200) void @lib_fill(ptr addrspace(200) %d0, i64 %n), !mem.call_field_extent [[F0:![0-9]+]]
; STAMP: call addrspace(200) void @lib_fill(ptr addrspace(200) %d1, i64 %n), !mem.call_field_extent [[F1:![0-9]+]]
; STAMP: call addrspace(200) void @lib_fill(ptr addrspace(200) %r, i64 %n)
; STAMP-NOT: call addrspace(200) void @lib_fill(ptr addrspace(200) %r, i64 %n), !mem.call_field_extent
; STAMP:         [[F0]] = !{i32 0, i64 4}
; STAMP:         [[F1]] = !{i32 0, i64 8}
define void @stamp(i64 %n) addrspace(200) {
  %r = alloca %struct.Rec, align 1, addrspace(200)
  %h0 = getelementptr inbounds %struct.Rec, ptr addrspace(200) %r, i32 0, i32 0
  %d0 = getelementptr inbounds [4 x i8], ptr addrspace(200) %h0, i64 0, i64 0
  call void @lib_fill(ptr addrspace(200) %d0, i64 %n)
  %h1 = getelementptr inbounds %struct.Rec, ptr addrspace(200) %r, i32 0, i32 1
  %d1 = getelementptr inbounds [8 x i8], ptr addrspace(200) %h1, i64 0, i64 0
  call void @lib_fill(ptr addrspace(200) %d1, i64 %n)
  call void @lib_fill(ptr addrspace(200) %r, i64 %n)
  ret void
}

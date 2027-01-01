; [LLM-generated] Fix 2: materializeStructFieldClaims narrows flexible-array
; struct parameters (FK_TailLen) and loaded pointer fields (FK_LenField,
; FK_EndField) via llvm.mem.claim -> llvm.cheri.cap.bounds.set, runs before
; fixed-prefix span claims so FAM params are not truncated to their header,
; and is disabled under -cheri-claim-narrow=false.
;
; RUN: opt -S -passes=cheri-bounds-lowering < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-claim-narrow=false < %s | FileCheck %s --check-prefix=OFF --implicit-check-not='bounds.set'

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

; FK_LenField: loaded pointer at @0 paired with i64 length at @16 (esz=4).
; CHECK-LABEL: define void @write_len_field(
; CHECK:         [[P:%.*]] = load ptr addrspace(200), ptr addrspace(200) %b
; CHECK:         [[LP:%.*]] = getelementptr i8, ptr addrspace(200) %b, i64 16
; CHECK:         [[LEN:%.*]] = load i64, ptr addrspace(200) [[LP]]
; CHECK:         [[BYTES:%.*]] = mul i64 [[LEN]], 4
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) [[P]], i64 [[BYTES]])
; CHECK:         store i32 1, ptr addrspace(200) [[N]]
; OFF-LABEL: define void @write_len_field(
define void @write_len_field(ptr addrspace(200) %b) addrspace(200) {
  %p = load ptr addrspace(200), ptr addrspace(200) %b, align 16, !mem.struct_field !1
  store i32 1, ptr addrspace(200) %p, align 4
  ret void
}

; FK_EndField: loaded pointer at @0 paired with end pointer at @16.
; CHECK-LABEL: define void @write_end_field(
; CHECK:         [[P:%.*]] = load ptr addrspace(200), ptr addrspace(200) %s
; CHECK:         [[EP:%.*]] = getelementptr i8, ptr addrspace(200) %s, i64 16
; CHECK:         [[END:%.*]] = load ptr addrspace(200), ptr addrspace(200) [[EP]]
; CHECK:         [[DIFF:%.*]] = call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) [[END]], ptr addrspace(200) [[P]])
; CHECK:         [[ORD:%.*]] = icmp ult ptr addrspace(200) [[P]], [[END]]
; CHECK:         [[BYTES:%.*]] = select i1 [[ORD]], i64 [[DIFF]], i64 0
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) [[P]], i64 [[BYTES]])
; CHECK:         store i8 85, ptr addrspace(200) [[N]]
; OFF-LABEL: define void @write_end_field(
define void @write_end_field(ptr addrspace(200) %s) addrspace(200) {
  %p = load ptr addrspace(200), ptr addrspace(200) %s, align 16, !mem.struct_field !2
  store i8 85, ptr addrspace(200) %p, align 1
  ret void
}

; FK_TailLen: flexible-array struct parameter with header-only init prefix
; mem.span must be narrowed to 8 + len, NOT truncated to 8.
; CHECK-LABEL: define void @write_fam(
; CHECK:         [[LEN:%.*]] = load i64, ptr addrspace(200) %m
; CHECK:         [[TOT:%.*]] = add i64 8, [[LEN]]
; CHECK:         [[N:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %m, i64 [[TOT]])
; CHECK-NOT:     @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %m, i64 8)
; OFF-LABEL: define void @write_fam(
define void @write_fam(ptr addrspace(200) nonnull "mem.span"="n=c1,esz=8,acc=rw,nn,init=all,st=assumed,org=infer" %m) addrspace(200) !mem.arg_struct_type !3 {
  %d = getelementptr inbounds i8, ptr addrspace(200) %m, i64 8
  store i8 85, ptr addrspace(200) %d, align 1
  ret void
}

!cheri.struct.fields = !{!10, !11, !12}
!1 = !{!"struct.Buf", i64 0}
!2 = !{!"struct.Span", i64 0}
!3 = !{i64 0, !"struct.Msg"}
!10 = !{!"type:struct.Buf", !"p=0,n=@16,esz=4,acc=rw,ornull,st=assumed,org=infer"}
!11 = !{!"type:struct.Span", !"p=0,e=@16,esz=1,acc=rw,ornull,st=assumed,org=infer"}
!12 = !{!"type:struct.Msg", !"tail=8,n=@0,esz=1,acc=rw,ornull,st=assumed,org=infer"}

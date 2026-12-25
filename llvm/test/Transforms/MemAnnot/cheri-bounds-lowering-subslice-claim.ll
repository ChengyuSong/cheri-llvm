; [LLM-generated] A subslice claim (&buf[..4] of an 8-byte stack array) whose
; result is passed on to C. The claim's base is allocation-bounded, but the
; claimed 4 bytes are strictly smaller than the 8-byte allocation, so the
; claim must still narrow the capability to the slice. Dropping it left the
; C callee with the 8-byte bounds, and a read at index 6 did not trap under
; the proved ABI. The narrowed slice is also kept when it is stored and
; reloaded before the second call. A claim of the whole allocation says
; nothing beyond the allocation's bounds and is still discharged.
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-bounds-policy=narrow -cheri-invalidate-noreuse -cheri-bounds-stats-out=%t.stats < %s | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64 immarg)
declare i8 @c_read_at(ptr addrspace(200), i64, i64)

; CHECK-LABEL: define i8 @subslice_to_c(
; CHECK: [[S:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %buf, i64 4)
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} [[S]], i64 4, i64 3)
; CHECK: store ptr addrspace(200) [[S]], ptr addrspace(200) %slot
; CHECK: [[R:%.*]] = load ptr addrspace(200), ptr addrspace(200) %slot
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} [[R]], i64 %n, i64 6)
define i8 @subslice_to_c(i64 %n) {
  %slot = alloca [32 x i8], align 16, addrspace(200)
  %buf = alloca [8 x i8], align 1, addrspace(200)
  store i8 10, ptr addrspace(200) %buf, align 1
  %s = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %buf, i64 4, i64 261)
  %v3 = call i8 @c_read_at(ptr addrspace(200) %s, i64 4, i64 3)
  store ptr addrspace(200) %s, ptr addrspace(200) %slot, align 16
  %lenp = getelementptr inbounds i8, ptr addrspace(200) %slot, i64 16
  store i64 4, ptr addrspace(200) %lenp, align 16
  %r = load ptr addrspace(200), ptr addrspace(200) %slot, align 16
  %v6 = call i8 @c_read_at(ptr addrspace(200) %r, i64 %n, i64 6)
  %x = xor i8 %v3, %v6
  ret i8 %x
}

; CHECK-LABEL: define i8 @subslice_offset_to_c(
; CHECK: [[G:%.*]] = getelementptr inbounds i8, ptr addrspace(200) %buf, i64 2
; CHECK: [[S:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) [[G]], i64 4)
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} [[S]], i64 4, i64 5)
define i8 @subslice_offset_to_c() {
  %buf = alloca [8 x i8], align 1, addrspace(200)
  %g = getelementptr inbounds i8, ptr addrspace(200) %buf, i64 2
  %s = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %g, i64 4, i64 261)
  %v = call i8 @c_read_at(ptr addrspace(200) %s, i64 4, i64 5)
  ret i8 %v
}

; CHECK-LABEL: define i8 @whole_array_to_c(
; CHECK-NOT: bounds.set
; CHECK: call addrspace(200) i8 @c_read_at(
define i8 @whole_array_to_c() {
  %buf = alloca [8 x i8], align 1, addrspace(200)
  %s = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %buf, i64 8, i64 261)
  %v = call i8 @c_read_at(ptr addrspace(200) %s, i64 8, i64 6)
  ret i8 %v
}


; Parameter subslice: &a[..4] of an 8-byte array parameter that is
; mem.alloc_inbounds with span n=c8. The parameter is allocation-bounded,
; but 4 is smaller than its 8-byte bounds, so the claim narrows.
; CHECK-LABEL: define i8 @param_subslice_to_c(
; CHECK: [[S:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %a, i64 4)
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} [[S]], i64 4, i64 6)
define i8 @param_subslice_to_c(ptr addrspace(200) "mem.alloc_inbounds" "mem.span"="n=c8,esz=1,acc=r,nn,init=all,st=proved,org=type" %a) {
  %s = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %a, i64 4, i64 261)
  %v = call i8 @c_read_at(ptr addrspace(200) %s, i64 4, i64 6)
  ret i8 %v
}

; Exact-length claim on the same parameter covers its full bounds: discharged.
; CHECK-LABEL: define i8 @param_whole_to_c(
; CHECK-NOT: bounds.set
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} %a, i64 8, i64 6)
define i8 @param_whole_to_c(ptr addrspace(200) "mem.alloc_inbounds" "mem.span"="n=c8,esz=1,acc=r,nn,init=all,st=proved,org=type" %a) {
  %s = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %a, i64 8, i64 261)
  %v = call i8 @c_read_at(ptr addrspace(200) %s, i64 8, i64 6)
  ret i8 %v
}

; Slice parameter whose span is its length argument: &s[..4] claims 4 bytes,
; which is not proved equal to the length, so it narrows; a claim of the
; length itself covers the slice and is discharged.
; CHECK-LABEL: define i8 @slice_param_subslice_to_c(
; CHECK: [[S:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %s, i64 4)
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} [[S]], i64 4, i64 6)
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} %s, i64 %n, i64 0)
define i8 @slice_param_subslice_to_c(ptr addrspace(200) "mem.alloc_inbounds" "mem.span"="n=a1,esz=1,acc=r,nn,init=all,st=proved,org=type" %s, i64 %n) {
  %c = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %s, i64 4, i64 261)
  %v = call i8 @c_read_at(ptr addrspace(200) %c, i64 4, i64 6)
  %w = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %s, i64 %n, i64 261)
  %u = call i8 @c_read_at(ptr addrspace(200) %w, i64 %n, i64 0)
  %x = xor i8 %v, %u
  ret i8 %x
}

; Prior bounds.set: a pointer already bounded to 8 bytes, then claimed to 4.
; CHECK-LABEL: define i8 @bounds_set_subslice_to_c(
; CHECK: [[M:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 8)
; CHECK: [[S:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) [[M]], i64 4)
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} [[S]], i64 4, i64 6)
define i8 @bounds_set_subslice_to_c(ptr addrspace(200) %p) {
  %m = call ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 8)
  %s = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %m, i64 4, i64 261)
  %v = call i8 @c_read_at(ptr addrspace(200) %s, i64 4, i64 6)
  ret i8 %v
}

; Prior bounds.set with a repeated claim of the same 8 bytes: discharged.
; CHECK-LABEL: define i8 @bounds_set_same_to_c(
; CHECK: [[M:%.*]] = call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 8)
; CHECK-NOT: bounds.set
; CHECK: call addrspace(200) i8 @c_read_at(ptr addrspace(200){{.*}} [[M]], i64 8, i64 6)
define i8 @bounds_set_same_to_c(ptr addrspace(200) %p) {
  %m = call ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 8)
  %s = call ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %m, i64 8, i64 261)
  %v = call i8 @c_read_at(ptr addrspace(200) %s, i64 8, i64 6)
  ret i8 %v
}

; STATS: claims=9 claim_narrowed=5 claim_verified=0 claim_proof=4

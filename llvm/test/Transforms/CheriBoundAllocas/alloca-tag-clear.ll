; [LLM-generated] RC-72 (i0.1 E1): -cheri-alloca-tag-clear clears the tag of every granule of an alloca that may
; hold a capability at its birth (after lifetime.start, else in the entry block); a granule whose first access is a
; covering store is skipped; capability-free typed allocas are left alone; off by default.
; RUN: %riscv64_cheri_purecap_opt -passes=cheri-bound-allocas -cheri-alloca-tag-clear %s -o - -S | FileCheck %s
; RUN: %riscv64_cheri_purecap_opt -passes=cheri-bound-allocas -cheri-alloca-tag-clear -cheri-alloca-tag-clear-skip-covered=false %s -o - -S | FileCheck %s --check-prefix=ALL
; RUN: %riscv64_cheri_purecap_opt -passes=cheri-bound-allocas %s -o - -S | FileCheck %s --check-prefix=OFF
declare void @use(ptr addrspace(200))
declare void @llvm.lifetime.start.p200(ptr addrspace(200))
define void @buf() addrspace(200) {
  %b = alloca [80 x i8], align 16, addrspace(200)
  call void @llvm.lifetime.start.p200(ptr addrspace(200) %b)
  %g = getelementptr inbounds i8, ptr addrspace(200) %b, i64 16
  store ptr addrspace(200) null, ptr addrspace(200) %g, align 16
  call void @use(ptr addrspace(200) %b)
  ret void
}
define void @dbl() addrspace(200) {
  %d = alloca [8 x double], align 16, addrspace(200)
  call void @use(ptr addrspace(200) %d)
  ret void
}
define void @cap() addrspace(200) {
  %p = alloca ptr addrspace(200), align 16, addrspace(200)
  call void @use(ptr addrspace(200) %p)
  ret void
}
; CHECK-LABEL: define void @buf()
; CHECK: call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) %b)
; CHECK-NEXT: [[G0:%.*]] = getelementptr inbounds i8, ptr addrspace(200) %b, i64 0
; CHECK-NEXT: store i8 0, ptr addrspace(200) [[G0]], align 16
; CHECK-NOT: i64 16
; CHECK: getelementptr inbounds i8, ptr addrspace(200) %b, i64 32
; CHECK: getelementptr inbounds i8, ptr addrspace(200) %b, i64 64
; CHECK-NEXT: store i8 0
; CHECK-NEXT: %g = getelementptr inbounds i8, ptr addrspace(200) %b, i64 16
; ALL-LABEL: define void @buf()
; ALL: getelementptr inbounds i8, ptr addrspace(200) %b, i64 16
; ALL-NEXT: store i8 0
; CHECK-LABEL: define void @dbl()
; CHECK-NOT: store i8 0
; CHECK-LABEL: define void @cap()
; CHECK-NEXT: %p = alloca ptr addrspace(200), align 16, addrspace(200)
; CHECK-NEXT: [[P0:%.*]] = getelementptr inbounds i8, ptr addrspace(200) %p, i64 0
; CHECK-NEXT: store i8 0, ptr addrspace(200) [[P0]], align 16
; OFF-NOT: store i8 0

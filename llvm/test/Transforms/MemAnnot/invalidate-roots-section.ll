; [LLM-generated] ABI v0.3 2.8 / 2.14. The root set is the linker section
; "cheri_roots": each global in it is one { ptr addrspace(200) address,
; i64 length } descriptor (rustc emits one linkonce_odr comdat descriptor per
; C-visible writable capability static; a C TU can add its own). At each
; mem.free the late pass walks every 16-byte granule of every descriptor
; exactly as it walked the legacy @__cheri_croot table (invalidate-croot.ll):
; exact-equal against the freed cap, then a csc of null through the global.
; A module with only the new form writes no cheri-memsafety-legacy line.
;
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate=loan+free < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate=none < %s | FileCheck %s --check-prefix=NONE
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate=loan+free -cheri-invalidate-croot=false < %s | FileCheck %s --check-prefix=FLAGOFF
; RUN: rm -f %t.stats && opt -disable-output -passes=cheri-bounds-lowering -cheri-invalidate=loan+free -cheri-invalidate-stats-out=%t.stats < %s && FileCheck %s --check-prefix=STATS < %t.stats
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

$__cheri_root.FFI_SLOT = comdat any
$__cheri_root.PAIR = comdat any

@FFI_SLOT = addrspace(200) global ptr addrspace(200) null, align 16
@FFI_CB = addrspace(200) global ptr addrspace(200) null, align 16
@PAIR = addrspace(200) global [2 x ptr addrspace(200)] zeroinitializer, align 16
@__cheri_root.FFI_SLOT = linkonce_odr hidden addrspace(200) constant { ptr addrspace(200), i64 } { ptr addrspace(200) @FFI_SLOT, i64 16 }, section "cheri_roots", comdat, align 16
@__cheri_root.PAIR = linkonce_odr hidden addrspace(200) constant { ptr addrspace(200), i64 } { ptr addrspace(200) @PAIR, i64 32 }, section "cheri_roots", comdat, align 16

declare void @use(ptr addrspace(200))
declare void @free(ptr addrspace(200))

define void @roots(ptr addrspace(200) %buf) {
  store volatile ptr addrspace(200) %buf, ptr addrspace(200) @FFI_SLOT, align 16
  call void @use(ptr addrspace(200) @FFI_SLOT)
  call void @free(ptr addrspace(200) %buf) [ "mem.free"(ptr addrspace(200) %buf) ]
  ret void
}
; CHECK-LABEL: define void @roots(
; CHECK: call {{.*}}@use(ptr addrspace(200) @FFI_SLOT)
; CHECK: load ptr addrspace(200), ptr addrspace(200) @FFI_SLOT, align 16
; CHECK: @llvm.cheri.cap.equal.exact
; CHECK: store volatile ptr addrspace(200) null, ptr addrspace(200) @FFI_SLOT, align 16
; CHECK: load ptr addrspace(200), ptr addrspace(200) @PAIR, align 16
; CHECK: store volatile ptr addrspace(200) null, ptr addrspace(200) @PAIR, align 16
; CHECK: load ptr addrspace(200), ptr addrspace(200) getelementptr (i8, ptr addrspace(200) @PAIR, i64 16), align 16
; CHECK: store volatile ptr addrspace(200) null, ptr addrspace(200) getelementptr (i8, ptr addrspace(200) @PAIR, i64 16), align 16
; CHECK-NOT: store volatile ptr addrspace(200) null, ptr addrspace(200) @FFI_CB
; CHECK: call {{.*}}@free(ptr addrspace(200) %buf)
; CHECK: ret void
; FLAGOFF-LABEL: define void @roots(
; FLAGOFF-NOT: @llvm.cheri.cap.equal.exact
; FLAGOFF: ret void
; NONE-LABEL: define void @roots(
; NONE-NOT: @llvm.cheri.cap.equal.exact
; NONE: ret void

; STATS: croot_slots=3
; STATS-SAME: croot_walks=1
; STATS-NOT: cheri-memsafety-legacy

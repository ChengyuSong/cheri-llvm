; [LLM-generated] RC-78 v3: deep non-escape ("mem.deep") for pointers stored in
; local slots or local structs whose address is passed to a callee.
; A shallow k=borrow of the struct pointer does not say that the callee will
; not load a pointer field and keep or free it, so a pointer stored in a local
; struct is followed through a call only when the callee parameter is proved
; deep. The second RUN strips the front-end attributes and must give the same.
; REQUIRES: riscv-registered-target
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own -cheri-contract-facts-trace < %s 2>%t.err | FileCheck %s
; RUN: sed -E 's/captures\([^)]*\)//g; s/\<(readonly|writeonly|readnone|nocapture|noalias|nofree|allocptr)\>//g; s/allockind\("[a-z,]*"\)//g; s/"alloc-family"="[a-z_]*"//g' %s > %t.stripped.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own < %t.stripped.ll | FileCheck %s

@g = global ptr null

declare void @sink(ptr)
declare ptr @llvm.ptrmask.p0.i64(ptr, i64)

; deep: loads the pointer stored in the slot and only reads through it
define ptr @deep_reader(ptr captures(none) %slot) {
  %v = load ptr, ptr %slot
  %x = load i8, ptr %v
  ret ptr %slot
}

; shallow borrow only: loads the pointer stored in the struct and keeps it
; CHECK: define void @shallow_keeper(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %slot)
define void @shallow_keeper(ptr captures(none) %slot) {
  %v = load ptr, ptr %slot
  store ptr %v, ptr @g
  ret void
}

; shallow borrow only: loads the pointer stored in the struct and frees it
; CHECK: define void @shallow_freer(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %slot)
define void @shallow_freer(ptr captures(none) %slot) {
  %v = load ptr, ptr %slot
  call void @free(ptr %v)
  ret void
}
declare void @free(ptr)

; shallow borrow only: passes the loaded pointer to an unknown callee
; CHECK: define void @shallow_passes(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %slot)
define void @shallow_passes(ptr captures(none) %slot) {
  %v = load ptr, ptr %slot
  call void @sink(ptr %v)
  ret void
}

; shallow borrow only: returns the loaded pointer
; CHECK: define ptr @shallow_returns(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %slot)
define ptr @shallow_returns(ptr captures(none) %slot) {
  %v = load ptr, ptr %slot
  ret ptr %v
}

; shallow borrow only: stores the struct address itself for later loads
; CHECK: define void @shallow_keeps_struct(ptr{{.*}} %slot)
define void @shallow_keeps_struct(ptr captures(none) %slot) {
  store ptr %slot, ptr @g
  ret void
}

; shallow borrow only: saves the loaded pointer in another local slot whose
; address escapes to a global
; CHECK: define void @shallow_local_escape(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %slot)
define void @shallow_local_escape(ptr captures(none) %slot) {
  %t = alloca ptr
  %v = load ptr, ptr %slot
  store ptr %v, ptr %t
  store ptr %t, ptr @g
  ret void
}

; deep: keeps the loaded pointer only in its own local slot
define void @deep_local(ptr captures(none) %slot) {
  %t = alloca ptr
  %v = load ptr, ptr %slot
  store ptr %v, ptr %t
  %w = load ptr, ptr %t
  %x = load i8, ptr %w
  ret void
}

; caller: p stored in a local slot passed to the deep reader: borrow
; CHECK: define void @ok_deep(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %p)
define void @ok_deep(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  %r = call ptr @deep_reader(ptr %slot)
  ret void
}

; caller: p stored in a local struct field; the struct address is passed to
; the deep reader: borrow
; CHECK: define void @ok_deep_struct(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %p)
define void @ok_deep_struct(ptr %p) {
  %s = alloca { i32, ptr }
  %f = getelementptr { i32, ptr }, ptr %s, i32 0, i32 1
  store ptr %p, ptr %f
  %r = call ptr @deep_reader(ptr %s)
  ret void
}

; caller: the address of the local slot holding p is stored in another local
; struct (nested local structs), which is passed to the deep reader: borrow
; CHECK: define void @ok_deep_nested(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %p)
define void @ok_deep_nested(ptr %p) {
  %iov = alloca { ptr, i64 }
  %uio = alloca { ptr, i32 }
  store ptr %p, ptr %iov
  store ptr %iov, ptr %uio
  %r = call ptr @deep_reader(ptr %uio)
  ret void
}

; adversarial: the callee borrows the struct but keeps the pointer field
; CHECK: define void @n_keeper(ptr %p)
define void @n_keeper(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @shallow_keeper(ptr %slot)
  ret void
}

; adversarial: the callee borrows the struct but frees the pointer field
; CHECK: define void @n_freer(ptr %p)
define void @n_freer(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @shallow_freer(ptr %slot)
  ret void
}

; adversarial: the callee borrows the struct but passes the field on
; CHECK: define void @n_passes(ptr %p)
define void @n_passes(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @shallow_passes(ptr %slot)
  ret void
}

; adversarial: the callee borrows the struct but returns the field
; CHECK: define void @n_returns(ptr %p)
define void @n_returns(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  %r = call ptr @shallow_returns(ptr %slot)
  ret void
}

; adversarial: the callee borrows the struct but keeps the struct address
; CHECK: define void @n_keeps_struct(ptr %p)
define void @n_keeps_struct(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @shallow_keeps_struct(ptr %slot)
  ret void
}

; adversarial: the callee keeps the field in a local slot that escapes
; CHECK: define void @n_local_escape(ptr %p)
define void @n_local_escape(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @shallow_local_escape(ptr %slot)
  ret void
}

; adversarial: unknown declared callee receiving the slot address
; CHECK: define void @n_unknown(ptr %p)
define void @n_unknown(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @sink(ptr %slot)
  ret void
}

; deep summary imported on a declaration (as the cross-TU runner does)
declare void @imported_deep(ptr)
declare void @imported_borrow(ptr "mem.own"="k=borrow,st=proved,org=infer")
!cheri.mem.deep = !{!0}
!0 = !{!"imported_deep", i32 0}

; CHECK: define void @ok_imported_deep(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %p)
define void @ok_imported_deep(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @imported_deep(ptr %slot)
  ret void
}

; adversarial: an imported shallow borrow on the declaration is not deep
; CHECK: define void @n_imported_borrow(ptr %p)
define void @n_imported_borrow(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @imported_borrow(ptr %slot)
  ret void
}

; ptrmask returns a capability derived from its operand: followed
; CHECK: define i64 @ok_ptrmask(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %p, ptr{{.*}} %q)
define i64 @ok_ptrmask(ptr %p, ptr %q) {
  %m = call ptr @llvm.ptrmask.p0.i64(ptr %p, i64 -16)
  %d = ptrtoint ptr %m to i64
  ret i64 %d
}

; adversarial: the ptrmask result is stored in a global: capture
; CHECK: define void @n_ptrmask_escape(ptr %p)
define void @n_ptrmask_escape(ptr %p) {
  %m = call ptr @llvm.ptrmask.p0.i64(ptr %p, i64 -16)
  store ptr %m, ptr @g
  ret void
}


; CHECK-DAG: !{!"deep_reader", i32 0}
; CHECK-NOT: !{!"shallow_keeper", i32 0}
; CHECK-NOT: !{!"shallow_freer", i32 0}
; CHECK-NOT: !{!"shallow_passes", i32 0}
; CHECK-NOT: !{!"shallow_returns", i32 0}
; CHECK-NOT: !{!"shallow_keeps_struct", i32 0}
; CHECK-NOT: !{!"shallow_local_escape", i32 0}
; CHECK-DAG: !{!"deep_local", i32 0}

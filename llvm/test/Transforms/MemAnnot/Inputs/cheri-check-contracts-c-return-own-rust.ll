; [LLM-generated] Rust callers of C functions that return pointers.
target datalayout = "e-m:e-p:64:64-p200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown-elf"

declare ptr addrspace(200) @foo_new()
declare void @foo_free(ptr addrspace(200))
declare ptr addrspace(200) @cpp_new()
declare ptr addrspace(200) @maybe_new()
declare ptr addrspace(200) @view_of(ptr addrspace(200))
declare ptr addrspace(200) @__rust_alloc(i64, i64)
declare void @__rust_dealloc(ptr addrspace(200), i64, i64)
declare void @rust_take(ptr addrspace(200))
declare void @any_take(ptr addrspace(200))

; foo_new() then foo_free(p): owned from the proved C return, matching family.
define dso_local void @_RNvCs1_5cases8new_free() {
  %p = call "mem.own"="k=borrowed,st=assumed" ptr addrspace(200) @foo_new()
  call void @foo_free(ptr addrspace(200) "mem.own"="k=borrow,st=assumed" %p)
  ret void
}

; The owned C return stored in a slot and freed through the slot.
define dso_local void @_RNvCs1_5cases12new_free_slot() {
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  %p = call ptr addrspace(200) @foo_new()
  store ptr addrspace(200) %p, ptr addrspace(200) %s, align 16
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  call void @foo_free(ptr addrspace(200) %q)
  ret void
}

; A C++ allocation (fam=_Znwm) handed to a malloc-family consumer.
define dso_local void @_RNvCs1_5cases14family_mismatch() {
  %p = call "mem.own"="k=own,st=assumed,org=src" ptr addrspace(200) @cpp_new()
  call void @foo_free(ptr addrspace(200) %p)
  ret void
}

; A malloc-family C return released by Rust's own allocator.
define dso_local void @_RNvCs1_5cases15rust_dealloc_c() {
  %p = call "mem.own"="k=own,st=assumed,org=src" ptr addrspace(200) @foo_new()
  call void @__rust_dealloc(ptr addrspace(200) %p, i64 8, i64 1)
  ret void
}

; Rust claims ownership of a return that C proves borrowed.
define dso_local ptr addrspace(200) @_RNvCs1_5cases16claim_borrowed(ptr addrspace(200) %o) {
  %v = call "mem.own"="k=own,st=assumed,org=src" ptr addrspace(200) @view_of(ptr addrspace(200) %o)
  ret ptr addrspace(200) %v
}

; An assumed k=own return does not make the result owned.
define dso_local void @_RNvCs1_5cases12assumed_free() {
  %p = call "mem.own"="k=own,st=assumed,org=src" ptr addrspace(200) @maybe_new()
  call void @foo_free(ptr addrspace(200) %p)
  ret void
}

; A Rust allocation handed to a malloc-family C consumer.
define dso_local void @_RNvCs1_5cases20rust_alloc_mismatch() {
  %p = call ptr addrspace(200) @__rust_alloc(i64 8, i64 1)
  call void @foo_free(ptr addrspace(200) %p)
  ret void
}

; A proved retain names the Rust family of a parameter.
define dso_local void @_RNvCs1_5cases20rust_retain_mismatch(ptr addrspace(200) %p) {
  call void @foo_free(ptr addrspace(200) "mem.own"="k=retain,fam=__rust_alloc,st=proved,org=type" %p)
  ret void
}

; Matching Rust families.
define dso_local void @_RNvCs1_5cases20rust_alloc_matching() {
  %p = call ptr addrspace(200) @__rust_alloc(i64 8, i64 1)
  call void @rust_take(ptr addrspace(200) %p)
  ret void
}

; The consumer names a family, the pointer's family is unknown.
define dso_local void @_RNvCs1_5cases20unknown_family(ptr addrspace(200) %p) {
  call void @foo_free(ptr addrspace(200) "mem.own"="k=retain,st=proved,org=type" %p)
  ret void
}

; The consumer names no family: the transfer stays proved.
define dso_local void @_RNvCs1_5cases20consumer_no_family(ptr addrspace(200) %p) {
  call void @any_take(ptr addrspace(200) "mem.own"="k=retain,st=proved,org=type" %p)
  ret void
}

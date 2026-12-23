; [LLM-generated] Temporal role inference without front-end attributes, from IR only.
; The inference must not read captures(...), readonly, writeonly, noalias,
; allocptr / allockind or alloc-family. Every function here carries those
; attributes on purpose; the second RUN strips them and must give the same
; roles. Roles come from the IR uses, from proved mem.own summaries of
; callees (including summaries imported onto declarations, as the cross-TU
; runner does), and from library allocator / deallocator names.
; REQUIRES: riscv-registered-target
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own -cheri-contract-facts-trace < %s 2>%t.err | FileCheck %s
; RUN: sed -E 's/captures\([^)]*\)//g; s/\<(readonly|writeonly|readnone|nocapture|noalias|nofree|allocptr)\>//g; s/allockind\("[a-z,]*"\)//g; s/"alloc-family"="[a-z_]*"//g' %s > %t.stripped.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-temporal-own < %t.stripped.ll | FileCheck %s

@g = global ptr null

declare void @free(ptr allocptr captures(none)) allockind("free") "alloc-family"="malloc"
declare ptr @malloc(i64) allockind("alloc,uninitialized") "alloc-family"="malloc"
declare ptr @realloc(ptr allocptr, i64)
declare void @ext_unknown(ptr captures(none) readonly)
declare void @ext_keep(ptr)

; A callee whose parameter has a proved borrow summary on its declaration
; (imported by the cross-TU summary propagation).
declare void @sum_borrow(ptr "mem.own"="k=borrow,st=proved,org=infer")
; An assumed libc-spec borrow is not a proof.
declare void @spec_borrow(ptr captures(none) readonly "mem.own"="k=borrow,st=assumed,org=spec")
; A callee that consumes its argument.
declare void @sum_consume(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer")

; Attributes on the call site say the callee does not keep %p, but nothing
; proves it: no borrow.
; CHECK: define void @n_callsite_attrs(ptr{{.*}} %p)
define void @n_callsite_attrs(ptr captures(none) readonly %p) {
  call void @ext_unknown(ptr captures(none) readonly %p)
  ret void
}

; Same with a declaration that only has an assumed spec.
; CHECK: define void @n_spec_only(ptr %p)
define void @n_spec_only(ptr %p) {
  call void @spec_borrow(ptr %p)
  ret void
}

; Proved borrow summary of the callee: borrow.
; CHECK: define void @ok_summary(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define void @ok_summary(ptr %p) {
  call void @sum_borrow(ptr %p)
  ret void
}

; Capability inspection and lifetime markers keep nothing: borrow.
; CHECK: define i64 @ok_inspect(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %p)
define i64 @ok_inspect(ptr captures(none) %p) {
  %a = ptrtoint ptr %p to i64
  ret i64 %a
}

; Spill slot whose address does not escape: the loads are followed, borrow.
; CHECK: define i32 @ok_spill(ptr "mem.own"="k=borrow,st=proved,org=infer" %p)
define i32 @ok_spill(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  %q = load ptr, ptr %slot
  %v = load i32, ptr %q
  ret i32 %v
}

; Spill slot whose address is passed to an unknown call: captured.
; CHECK: define i32 @n_spill_escape(ptr %p)
define i32 @n_spill_escape(ptr %p) {
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @ext_keep(ptr %slot)
  %q = load ptr, ptr %slot
  %v = load i32, ptr %q
  ret i32 %v
}

; Stored into a global: captured.
; CHECK: define void @n_global(ptr{{.*}} %p)
define void @n_global(ptr captures(none) %p) {
  store ptr %p, ptr @g
  ret void
}

; Recursive / mutually recursive borrows: greatest fixpoint.
; CHECK: define void @rec_a(ptr "mem.own"="k=borrow,st=proved,org=infer" %p, i32 %n)
define void @rec_a(ptr %p, i32 %n) {
  %z = icmp eq i32 %n, 0
  br i1 %z, label %done, label %more
more:
  %m = sub i32 %n, 1
  call void @rec_b(ptr %p, i32 %m)
  br label %done
done:
  ret void
}
define void @rec_b(ptr %p, i32 %n) {
  %z = icmp eq i32 %n, 0
  br i1 %z, label %done, label %more
more:
  %m = sub i32 %n, 1
  call void @rec_a(ptr %p, i32 %m)
  br label %done
done:
  %v = load i8, ptr %p
  ret void
}
; CHECK: define void @rec_b(ptr "mem.own"="k=borrow,st=proved,org=infer" %p, i32 %n)

; Mutually recursive, but one of them stores the pointer globally: neither
; is a borrow.
define void @bad_a(ptr %p, i32 %n) {
  call void @bad_b(ptr %p, i32 %n)
  ret void
}
; CHECK: define void @bad_a(ptr %p, i32 %n)
define void @bad_b(ptr %p, i32 %n) {
  store ptr %p, ptr @g
  call void @bad_a(ptr %p, i32 %n)
  ret void
}
; CHECK: define void @bad_b(ptr %p, i32 %n)

; free by name, without relying on allocptr: consume.
; CHECK: define void @ok_free(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define void @ok_free(ptr %p) {
  call void @free(ptr %p)
  ret void
}

; consume summary of a callee: consume.
; CHECK: define void @ok_consume_summary(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p)
define void @ok_consume_summary(ptr %p) {
  call void @sum_consume(ptr %p)
  ret void
}

; realloc ends its argument (inout ownership), recognized by name.
; CHECK: define i64 @my_getline(ptr "mem.own"="k=borrow,st=proved,org=infer;k=own,fam=malloc,uniq,at=out@0,inout,when=ret:i64==0,st=proved,org=infer" %lp)
define i64 @my_getline(ptr %lp) {
entry:
  %old = load ptr, ptr %lp
  %z = icmp eq ptr %old, null
  br i1 %z, label %grow, label %have
grow:
  %c = call ptr @realloc(ptr %old, i64 64)
  %cz = icmp eq ptr %c, null
  br i1 %cz, label %ret, label %st
st:
  store ptr %c, ptr %lp
  br label %have
have:
  br label %ret
ret:
  %rv = phi i64 [ 0, %have ], [ -1, %grow ]
  ret i64 %rv
}

; Returned borrow through a proved-borrow callee summary.
; CHECK: define "mem.own"="k=borrowed,from=a0,st=proved,org=infer" ptr @ok_ret(ptr{{.*}} "mem.own"="k=borrow,st=proved,org=infer" %p)
define ptr @ok_ret(ptr returned %p) {
  ret ptr %p
}

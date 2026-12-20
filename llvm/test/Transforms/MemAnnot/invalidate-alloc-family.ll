; [LLM-generated] ABI v0.3 2.1 / 2.14: allocator families through the standard
; attributes.
; 1. An owned-block parameter is spelled "mem.own"="k=consume,fam=<family>,..."
;    (RC-63; was a parameter "alloc-family"="<family>"); the legacy
;    "mem.box_family" is still read (one release) and counted on the
;    cheri-memsafety-legacy stats line. The function-level "alloc-family" of
;    an allocator function is the standard attribute and stays.
; 2. Dealloc calls are recognised by allockind("free") on the callee or the
;    call site. Names are kept only for libc free and the Itanium operator
;    delete family (no attribute before inferattrs, e.g. at -O0); placement
;    delete frees nothing. The unmangled pre-ABI Rust shim names are legacy
;    (counted).
; Both feed the "cheri-may-free" tag (-cheri-invalidate-dead-csr=MayFree).
;
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate=loan+free < %s | FileCheck %s
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate=loan+free -cheri-invalidate-box-family-mayfree=false < %s | FileCheck %s --check-prefix=OFF
; RUN: rm -f %t.stats && opt -disable-output -passes=cheri-bounds-lowering -cheri-invalidate=loan+free -cheri-invalidate-stats-out=%t.stats < %s && FileCheck %s --check-prefix=STATS < %t.stats
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @use(ptr addrspace(200))
declare void @eat(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type")
declare void @eat_legacy(ptr addrspace(200) "mem.box_family"="__rust_alloc")
declare void @my_free(ptr addrspace(200) allocptr) allockind("free") "alloc-family"="pool"
declare void @plain(ptr addrspace(200))
declare void @_ZdlPv(ptr addrspace(200))
declare void @_ZdaPvm(ptr addrspace(200), i64)
declare void @_ZdlPvS_(ptr addrspace(200), ptr addrspace(200))
declare void @__rust_dealloc(ptr addrspace(200), i64, i64)

define void @moved_box(ptr addrspace(200) %b) {
  call void @eat(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type" %b)
  call void @use(ptr addrspace(200) null)
  ret void
}

define void @moved_box_legacy(ptr addrspace(200) %b) {
  call void @eat_legacy(ptr addrspace(200) "mem.box_family"="__rust_alloc" %b)
  call void @use(ptr addrspace(200) null)
  ret void
}

define void @frees(ptr addrspace(200) %p) {
  call void @my_free(ptr addrspace(200) %p)
  call void @plain(ptr addrspace(200) %p) allockind("free")
  call void @_ZdlPv(ptr addrspace(200) %p)
  call void @_ZdaPvm(ptr addrspace(200) %p, i64 16)
  call void @_ZdlPvS_(ptr addrspace(200) %p, ptr addrspace(200) %p)
  call void @plain(ptr addrspace(200) %p)
  call void @__rust_dealloc(ptr addrspace(200) %p, i64 16, i64 16)
  ret void
}

; CHECK-LABEL: define void @moved_box(
; CHECK: call {{.*}}@eat(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type" %b) #[[MF:[0-9]+]]
; CHECK-LABEL: define void @moved_box_legacy(
; CHECK: call {{.*}}@eat_legacy(ptr addrspace(200) "mem.box_family"="__rust_alloc" %b) #[[MF]]
; OFF-LABEL: define void @moved_box(
; OFF: call {{.*}}@eat(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type" %b){{$}}
; OFF-LABEL: define void @moved_box_legacy(
; OFF: call {{.*}}@eat_legacy(ptr addrspace(200) "mem.box_family"="__rust_alloc" %b){{$}}

; CHECK-LABEL: define void @frees(
; CHECK-NEXT: call addrspace(200) void @my_free(ptr addrspace(200) %p) #[[MF]]
; CHECK-NEXT: call addrspace(200) void @plain(ptr addrspace(200) %p) #[[MFK:[0-9]+]]
; CHECK-NEXT: call addrspace(200) void @_ZdlPv(ptr addrspace(200) %p) #[[MF]]
; CHECK-NEXT: call addrspace(200) void @_ZdaPvm(ptr addrspace(200) %p, i64 16) #[[MF]]
; CHECK-NEXT: call addrspace(200) void @_ZdlPvS_(ptr addrspace(200) %p, ptr addrspace(200) %p){{$}}
; CHECK-NEXT: call addrspace(200) void @plain(ptr addrspace(200) %p){{$}}
; CHECK-NEXT: call addrspace(200) void @__rust_dealloc(ptr addrspace(200) %p, i64 16, i64 16) #[[MF]]

; CHECK: attributes #[[MF]] = { "cheri-may-free" }
; CHECK: attributes #[[MFK]] = { allockind("free") "cheri-may-free" }

; STATS: cheri-memsafety-legacy: {{.*}} box_family={{[1-9][0-9]*}} dealloc_names={{[1-9][0-9]*}}

; [LLM-generated] RC-63 rename: the old memory-safety fact spellings are still
; read for one release, treated as their new equivalents, counted on the
; cheri-memsafety-legacy stats line, and warned about once per spelling under
; -mem-annot-warn-legacy.
;   "mem.range"="<len>:<esz>", "mem.cstr"  -> "mem.span"
;   "mem.claim"="N", "mem.untrusted"       -> "mem.span" (assumed, n=c<N>)
;   "mem.ffi_borrow", "mem.ffi_retain"     -> "mem.own" k=borrow / k=retain
;   "mem.box_family"=F, parameter
;   "alloc-family"=F                       -> "mem.own" k=consume,fam=F
;
; RUN: split-file %s %t
; Inliner: the old claim spellings give the same claims as the new spelling.
; RUN: opt -S -passes=inline < %t/inline.ll | FileCheck %s --check-prefix=INL
; RUN: opt -disable-output -passes=inline -mem-annot-warn-legacy < %t/inline.ll 2>&1 | FileCheck %s --check-prefix=INLWARN
; Late IR pass: the old temporal spellings act as before, and are counted.
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate=loan+free < %t/late.ll | FileCheck %s --check-prefix=LATE
; RUN: rm -f %t.stats && opt -disable-output -passes=cheri-bounds-lowering -cheri-invalidate=loan+free -cheri-invalidate-stats-out=%t.stats < %t/late.ll && FileCheck %s --check-prefix=STATS < %t.stats
; The census scan that reads "mem.range" / "mem.cstr" runs with a stats file.
; RUN: opt -disable-output -passes=cheri-bounds-lowering -cheri-invalidate=loan+free -cheri-invalidate-stats-out=%t.wstats -mem-annot-warn-legacy < %t/late.ll 2>&1 | FileCheck %s --check-prefix=WARN
; RUN: opt -disable-output -passes=cheri-bounds-lowering -cheri-invalidate=loan+free < %t/late.ll 2>&1 | FileCheck %s --check-prefix=QUIET --allow-empty

; INL-LABEL: define i32 @untrusted_caller(
; INL-NEXT: [[C:%.*]] = call ptr @llvm.mem.claim.p0(ptr %p, i64 16, i64 265)
; INL-NEXT: load i32, ptr [[C]]
; INL-LABEL: define i32 @claim_caller(
; INL-NEXT: [[C:%.*]] = call ptr @llvm.mem.claim.p0(ptr %p, i64 4, i64 265)
; INL-NEXT: load i32, ptr [[C]]
; INL-LABEL: define i32 @span_caller(
; INL-NEXT: [[C:%.*]] = call ptr @llvm.mem.claim.p0(ptr %p, i64 4, i64 265)
; INL-NEXT: load i32, ptr [[C]]

; INLWARN-DAG: warning: old memory-safety fact spelling read: mem.untrusted (accepted for one release; use "mem.span")
; INLWARN-DAG: warning: old memory-safety fact spelling read: mem.claim attribute (accepted for one release; use "mem.span")
; INLWARN-NOT: warning:

; LATE-LABEL: define void @borrow(
; LATE: [[N:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
; LATE: call {{.*}}@ffi_stash(ptr addrspace(200) {{.*}}[[N]]
; RC-64: an old "mem.ffi_retain" has no status, so it reads as an assumed
; retain and is narrowed like a borrow (an assumed fact only adds protection).
; LATE-LABEL: define void @retain(
; LATE: [[R:%.*]] = call {{.*}}@llvm.cheri.cap.perms.and.i64(ptr addrspace(200) %p, i64 -2)
; LATE: call {{.*}}@ffi_retain(ptr addrspace(200) "mem.ffi_retain" [[R]])
; LATE-LABEL: define void @moved_box_family(
; LATE: call {{.*}}@eat_bf(ptr addrspace(200) "mem.box_family"="__rust_alloc" %b) #[[MF:[0-9]+]]
; LATE-LABEL: define void @moved_alloc_family(
; LATE: call {{.*}}@eat_af(ptr addrspace(200) "alloc-family"="__rust_alloc" %b) #[[MF]]
; LATE-LABEL: define void @moved_own(
; LATE: call {{.*}}@eat_own(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type" %b) #[[MF]]
; LATE: attributes #[[MF]] = { "cheri-may-free" }

; Each old spelling read is counted once per read (the census scan reads the
; signature facts of every function and call site).
; STATS: cheri-memsafety-legacy: <stdin> box_family={{[1-9][0-9]*}} dealloc_names=0 croot_table=0 range={{[1-9][0-9]*}} cstr={{[1-9][0-9]*}} claim_attr=0 untrusted=0 contract_annot=0 ffi_borrow={{[1-9][0-9]*}} ffi_retain={{[1-9][0-9]*}} alloc_family_param={{[1-9][0-9]*}}

; WARN-DAG: warning: old memory-safety fact spelling read: mem.ffi_borrow (accepted for one release; use "mem.own")
; WARN-DAG: warning: old memory-safety fact spelling read: mem.ffi_retain (accepted for one release; use "mem.own")
; WARN-DAG: warning: old memory-safety fact spelling read: mem.box_family (accepted for one release; use "mem.own"="k=consume,fam=...")
; WARN-DAG: warning: old memory-safety fact spelling read: alloc-family on a parameter or return (accepted for one release; use "mem.own"="k=consume,fam=...")
; WARN-DAG: warning: old memory-safety fact spelling read: mem.range (accepted for one release; use "mem.span")
; WARN-DAG: warning: old memory-safety fact spelling read: mem.cstr (accepted for one release; use "mem.span")
; WARN-NOT: warning:
; QUIET-NOT: warning:

;--- inline.ll
define internal i32 @rd_untrusted(ptr "mem.untrusted" dereferenceable(16) %q) {
  %v = load i32, ptr %q
  ret i32 %v
}
define internal i32 @rd_claim(ptr "mem.claim"="4" %q) {
  %v = load i32, ptr %q
  ret i32 %v
}
define internal i32 @rd_span(ptr "mem.span"="n=c4,esz=1,acc=r,st=assumed,org=src" %q) {
  %v = load i32, ptr %q
  ret i32 %v
}
define i32 @untrusted_caller(ptr %p) {
  %v = call i32 @rd_untrusted(ptr %p)
  %w = call i32 @rd_untrusted(ptr %p)
  ret i32 %v
}
define i32 @claim_caller(ptr %p) {
  %v = call i32 @rd_claim(ptr %p)
  %w = call i32 @rd_claim(ptr %p)
  ret i32 %v
}
define i32 @span_caller(ptr %p) {
  %v = call i32 @rd_span(ptr %p)
  ret i32 %v
}

;--- late.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @use(ptr addrspace(200))
declare void @ffi_stash(ptr addrspace(200))
declare void @ffi_retain(ptr addrspace(200))
declare void @eat_bf(ptr addrspace(200) "mem.box_family"="__rust_alloc")
declare void @eat_af(ptr addrspace(200) "alloc-family"="__rust_alloc")
declare void @eat_own(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type")
declare i64 @sum(ptr addrspace(200) "mem.range"="1:8", i64)
declare i64 @len(ptr addrspace(200) "mem.cstr")

define void @borrow(ptr addrspace(200) %p) {
  call void @ffi_stash(ptr addrspace(200) "mem.ffi_borrow" %p)
  ret void
}

define void @retain(ptr addrspace(200) %p) {
  call void @ffi_retain(ptr addrspace(200) "mem.ffi_retain" %p)
  ret void
}

define void @moved_box_family(ptr addrspace(200) %b) {
  call void @eat_bf(ptr addrspace(200) "mem.box_family"="__rust_alloc" %b)
  call void @use(ptr addrspace(200) null)
  ret void
}

define void @moved_alloc_family(ptr addrspace(200) %b) {
  call void @eat_af(ptr addrspace(200) "alloc-family"="__rust_alloc" %b)
  call void @use(ptr addrspace(200) null)
  ret void
}

define void @moved_own(ptr addrspace(200) %b) {
  call void @eat_own(ptr addrspace(200) "mem.own"="k=consume,fam=__rust_alloc,st=proved,org=type" %b)
  call void @use(ptr addrspace(200) null)
  ret void
}

define i64 @spans(ptr addrspace(200) %p, i64 %n) {
  %a = call i64 @sum(ptr addrspace(200) "mem.range"="1:8" %p, i64 %n)
  %b = call i64 @len(ptr addrspace(200) "mem.cstr" %p)
  %c = add i64 %a, %b
  ret i64 %c
}

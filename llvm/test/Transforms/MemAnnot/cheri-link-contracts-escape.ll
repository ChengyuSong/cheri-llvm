; [LLM-generated] Cross-module import of "escape" contract facts: an external
; definition's "escape" entry (the callee may keep the pointer past the call)
; is copied by cheri-link-contracts into this module's contract record
; (!cheri.contracts.abi) as a "decl" entry of the declaration, keeping its
; status and origin, and without adding an entry that is already present.
; With -cheri-invalidate-noreuse, cheri-bounds-lowering then emits the
; cheri_note_escape note at the call that passes that argument.
;
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%S/Inputs/cheri-link-contracts-escape.txt < %s | FileCheck %s
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%S/Inputs/cheri-link-contracts-escape.txt < %s | opt -S -passes=cheri-link-contracts -cheri-contract-records=%S/Inputs/cheri-link-contracts-escape.txt | FileCheck %s --check-prefix=TWICE
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%S/Inputs/cheri-link-contracts-escape.txt < %s | opt -S -passes=cheri-bounds-lowering -cheri-invalidate-noreuse -cheri-invalidate-stats-out=%t.nr | FileCheck %s --check-prefix=NR
; RUN: FileCheck %s --check-prefix=NRSTAT < %t.nr
; RUN: opt -S -passes=cheri-link-contracts -cheri-contract-records=%S/Inputs/cheri-link-contracts-escape.txt < %s | opt -S -passes=cheri-bounds-lowering | FileCheck %s --check-prefix=NONR
; RUN: opt -S -passes=cheri-bounds-lowering -cheri-invalidate-noreuse < %s | FileCheck %s --check-prefix=NOLINK

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

declare void @c_keep_ext(ptr addrspace(200), ptr addrspace(200))
declare void @c_keep_known(ptr addrspace(200))
declare void @c_no_keep_ext(ptr addrspace(200))
declare void @c_keep_unused(ptr addrspace(200))

; NR-LABEL: define void @call_ext_escape(
; NR: call {{.*}}@cheri_note_escape(ptr addrspace(200) %q)
; NR: call {{.*}}@c_keep_ext(
; NONR-LABEL: define void @call_ext_escape(
; NONR-NOT: cheri_note_escape
; NOLINK-LABEL: define void @call_ext_escape(
; NOLINK-NOT: cheri_note_escape
; NOLINK: ret void
define void @call_ext_escape(ptr addrspace(200) %p, ptr addrspace(200) %q) addrspace(200) {
  call void @c_keep_ext(ptr addrspace(200) %p, ptr addrspace(200) %q)
  ret void
}

; The escape fact already recorded locally is not duplicated, and still notes.
; NR-LABEL: define void @call_known_escape(
; NR: call {{.*}}@cheri_note_escape(ptr addrspace(200) %p)
; NR: call {{.*}}@c_keep_known(
define void @call_known_escape(ptr addrspace(200) %p) addrspace(200) {
  call void @c_keep_known(ptr addrspace(200) %p)
  ret void
}

; No escape fact in the external record: no note.
; NR-LABEL: define void @call_no_escape(
; NR-NOT: cheri_note_escape
; NR: ret void
define void @call_no_escape(ptr addrspace(200) %p) addrspace(200) {
  call void @c_no_keep_ext(ptr addrspace(200) %p)
  ret void
}

; CHECK: !cheri.contracts.abi = !{!0, !1, !2, !3, !4}
; CHECK: !1 = !{!"decl", !"c_keep_known", !"arg0", !"escape", !"st=proved,org=infer"}
; CHECK: !2 = !{!"decl", !"c_no_keep_ext", !"arg0", !"mem.own", !"k=borrow,st=proved,org=infer"}
; CHECK: !3 = !{!"decl", !"c_keep_ext", !"arg0", !"escape", !"st=assumed,org=src"}
; CHECK: !4 = !{!"decl", !"c_keep_ext", !"arg1", !"escape", !"st=proved,org=infer"}
; CHECK-NOT: c_keep_unused

; Running the import twice adds nothing.
; TWICE: !cheri.contracts.abi = !{!0, !1, !2, !3, !4}
; TWICE: !4 = !{!"decl", !"c_keep_ext", !"arg1", !"escape", !"st=proved,org=infer"}
; TWICE-NOT: !5 =

; NRSTAT: cheri-noreuse: {{.*}} notes=3

!cheri.contracts.abi = !{!0, !1, !2}
!0 = !{!"cheri-abi-contracts", !"1", !"caller.ll"}
!1 = !{!"decl", !"c_keep_known", !"arg0", !"escape", !"st=proved,org=infer"}
!2 = !{!"decl", !"c_no_keep_ext", !"arg0", !"mem.own", !"k=borrow,st=proved,org=infer"}

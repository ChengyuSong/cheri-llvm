; [LLM-generated] Verify cheri-emit-elf-contracts emits !cheri.contracts.abi
; into a concatenable binary ELF section ".memabi.contracts" on both RV64
; purecap (addrspace 200) and x86-64 (addrspace 0), preserves idempotency, and
; emits nothing when a module has no contracts.
; REQUIRES: riscv-registered-target, x86-registered-target
;
; RUN: split-file %s %t
;
; 1. RV64 purecap IR emission + idempotency + real ELF object check:
; RUN: opt -S -passes=cheri-emit-contracts,cheri-emit-elf-contracts,cheri-emit-elf-contracts < %t/purecap.ll | FileCheck %s --check-prefix=IR-PURECAP
; RUN: opt -passes=cheri-emit-contracts,cheri-emit-elf-contracts < %t/purecap.ll | llc -mtriple=riscv64-unknown-freebsd -mattr=+xcheri,+xcheripurecap -target-abi l64pc128d -filetype=obj -o %t/purecap.o
; RUN: llvm-readobj --sections --section-data %t/purecap.o | FileCheck %s --check-prefix=ELF
;
; 2. x86-64 IR emission + real ELF object check:
; RUN: opt -S -passes=cheri-emit-contracts,cheri-emit-elf-contracts < %t/x86.ll | FileCheck %s --check-prefix=IR-X86
; RUN: opt -passes=cheri-emit-contracts,cheri-emit-elf-contracts < %t/x86.ll | llc -mtriple=x86_64-unknown-linux-gnu -filetype=obj -o %t/x86.o
; RUN: llvm-readobj --sections --section-data %t/x86.o | FileCheck %s --check-prefix=ELF
;
; 3. Module without !cheri.contracts.abi emits no section:
; RUN: opt -S -passes=cheri-emit-elf-contracts < %t/empty.ll | FileCheck %s --check-prefix=IR-EMPTY

; IR-PURECAP: @__memabi_contracts = private unnamed_addr addrspace(200) constant [{{[0-9]+}} x i8] c"MABI\01\00
; IR-PURECAP-SAME: section ".memabi.contracts", align 4
; IR-PURECAP-NOT: @__memabi_contracts.
; IR-PURECAP-NOT: "mem.span"
; IR-PURECAP-NOT: "mem.own"
; IR-PURECAP: @llvm.used = appending addrspace(200) global [1 x ptr] [ptr addrspacecast (ptr addrspace(200) @__memabi_contracts to ptr)], section "llvm.metadata"

; IR-X86: @__memabi_contracts = private unnamed_addr constant [{{[0-9]+}} x i8] c"MABI\01\00
; IR-X86-SAME: section ".memabi.contracts", align 4
; IR-X86: @llvm.used = appending global [1 x ptr] [ptr @__memabi_contracts], section "llvm.metadata"

; ELF: Name: .memabi.contracts
; ELF: AddressAlignment: 4
; ELF: SectionData (
; ELF-NEXT: 0000: 4D414249 01000500 01000000
; ELF: )

; IR-EMPTY-NOT: __memabi_contracts
; IR-EMPTY-NOT: .memabi.contracts

;--- purecap.ll
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

define i64 @read_slice(ptr addrspace(200) "mem.span"="n=a1,esz=1,acc=r,nn,init=all,st=proved,org=type" "mem.own"="k=borrow,st=proved,org=type" %p, i64 %n) addrspace(200) {
  %v = load i64, ptr addrspace(200) %p
  ret i64 %v
}

;--- x86.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

define i64 @read_slice(ptr "mem.span"="n=a1,esz=1,acc=r,nn,init=all,st=proved,org=type" "mem.own"="k=borrow,st=proved,org=type" %p, i64 %n) {
  %v = load i64, ptr %p
  ret i64 %v
}

;--- empty.ll
target triple = "x86_64-unknown-linux-gnu"

define i32 @plain_add(i32 %a, i32 %b) {
  %s = add i32 %a, %b
  ret i32 %s
}

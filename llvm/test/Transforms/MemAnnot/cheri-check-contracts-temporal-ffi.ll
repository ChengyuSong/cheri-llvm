; [LLM-generated] Hybrid Rust-C temporal checks: a borrow passed to a C
; consumer, a C consumer called again after the handle was consumed, a local
; pointer kept by C past the call, a borrowed C return freed by Rust, and an
; ownership transfer to a C consumer.
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-temporal-init-rust.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-temporal-init-c.txt -disable-output 2>&1 | FileCheck %s
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-temporal-init-rust-o2.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-temporal-init-c.txt -disable-output 2>&1 | FileCheck %s

; CHECK-DAG: VIOLATION  temporal Rust->C {{.*}}alpm_buggy -> alpm_free arg0  C consumes the pointer but Rust only borrows it
; CHECK-DAG: VIOLATION  temporal Rust->C {{.*}}hivex_buggy -> hivex_close arg0  the pointer was already consumed (double free or use after free)
; [LLM-generated] owned_transfer hands __rust_alloc memory to a malloc consumer.
; CHECK-DAG: VIOLATION  temporal Rust->C {{.*}}owned_transfer -> alpm_free arg0  allocator family __rust_alloc differs from the consumer's malloc
; CHECK-DAG: VIOLATION  temporal Rust->C {{.*}}zstd_stable_buggy -> zstd_set_stable_in arg0  C keeps the pointer past the call but it is a Rust local or borrow
; CHECK-DAG: VIOLATION  temporal C->Rust {{.*}}borrowed_ret_buggy  Rust frees a C return that borrows from its argument

; [LLM-generated] Hybrid Rust-C initialization checks: an uninitialized
; buffer passed to C that reads it, an initialized buffer passed to the same
; C reader, an out-parameter that C initializes on every return, and an
; out-parameter that C initializes only on success and that Rust reads with
; or without checking the result.
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-temporal-init-rust.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-temporal-init-c.txt -disable-output 2>&1 | FileCheck %s
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-temporal-init-rust-o2.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-temporal-init-c.txt -disable-output 2>&1 | FileCheck %s

; CHECK-DAG: VIOLATION  init Rust->C {{.*}}uninit_input_buggy -> c_read_input arg0  Rust passes an uninitialized buffer but C requires initialized bytes
; CHECK-DAG: PROVED  init Rust->C {{.*}}uninit_input_fixed -> c_read_input arg0  Rust passes an initialized buffer covering C's init requirement
; CHECK-DAG: PROVED  init C->Rust {{.*}}out_always_init reads arg0 of c_fill_out  C initializes the out-parameter on every return
; CHECK-DAG: VIOLATION  init C->Rust {{.*}}out_error_buggy reads arg0 of c_fill_out_on_success  C initializes the out-parameter only when ret:i32==0, and Rust reads it without that check
; CHECK-DAG: PROVED  init C->Rust {{.*}}out_error_fixed reads arg0 of c_fill_out_on_success  Rust reads the out-parameter only when ret:i32==0, where C initializes it

; [LLM-generated] A read-only input buffer passed on the Rust stack is not a
; stack-out write, even when its inferred span says acc=rw. A stack buffer
; that C writes is still checked as a stack-out write.
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-temporal-init-rust.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-temporal-init-c.txt -disable-output 2>&1 | FileCheck %s
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-temporal-init-rust-o2.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-temporal-init-c.txt -disable-output 2>&1 | FileCheck %s

; CHECK-NOT: VIOLATION  Rust->C {{.*}}zstd_stable_fixed -> zstd_set_copied_in arg0 (stack out)
; CHECK-DAG: PROVED  Rust->C {{.*}}out_always_init -> c_fill_out arg0 (stack out)  C writes 16 bytes into 16

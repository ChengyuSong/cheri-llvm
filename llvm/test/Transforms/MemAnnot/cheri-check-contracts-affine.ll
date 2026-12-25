; [LLM-generated] The checker matches affine aK+C spans: a caller providing
; a1+16 bytes covers a callee requiring a1+16, and a caller providing only a1
; is shorter than a callee requiring a1+16.
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-affine-rust.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-affine-c.txt -disable-output 2>&1 | FileCheck %s

; CHECK-DAG: PROVED  Rust->C _RNvCs_4rust8seal_big -> c_seal arg0  caller span a1+16 bytes >= callee span a1+16 bytes (both proved)
; CHECK-DAG: VIOLATION  Rust->C _RNvCs_4rust10seal_exact -> c_seal arg0  caller provides a1 bytes, callee requires a1+16 bytes

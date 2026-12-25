; [LLM-generated] RC-105: cheri-check-contracts classifies Rust<->C FFI sites
; as PROVED, VIOLATION or UNPROVED from the contract records.
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-ffi-rust.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-ffi-c.txt -disable-output 2>&1 | FileCheck %s

; CHECK-DAG: PROVED  Rust->C _RNvCs_4rust8ok_slice -> c_sum arg0  caller span a1 bytes >= callee span a1 bytes (both proved)
; CHECK-DAG: UNPROVED  Rust->C _RNvCs_4rust7assumed -> c_asum arg0  spans agree (a1 vs a1 bytes) but callee fact is assumed
; CHECK-DAG: VIOLATION  Rust->C _RNvCs_4rust5short -> c_key arg0 (stack out)  C writes 32 bytes into Rust object of 16 bytes
; CHECK-DAG: summary: proved 1, violation 2, unproved 1

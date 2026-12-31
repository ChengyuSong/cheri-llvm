; [LLM-generated] Ownership of pointers that C returns to Rust: a new/free
; pair is proved from the proved k=own C return, a family mismatch is a
; violation, Rust claiming ownership of a proved borrowed C return is a
; violation, and an assumed k=own return stays unproved.
; RUN: opt -passes=cheri-check-contracts %S/Inputs/cheri-check-contracts-c-return-own-rust.ll -cheri-contract-records=%S/Inputs/cheri-check-contracts-c-return-own-c.txt -disable-output 2>&1 | FileCheck %s

; CHECK-DAG: PROVED  temporal Rust->C _RNvCs1_5cases8new_free -> foo_free arg0  Rust transfers ownership to a C consumer (both proved) (owned from a proved k=own C return, fam=malloc)
; CHECK-DAG: PROVED  temporal Rust->C _RNvCs1_5cases12new_free_slot -> foo_free arg0  Rust transfers ownership to a C consumer (both proved) (owned from a proved k=own C return, fam=malloc)
; CHECK-DAG: UNPROVED  temporal C->Rust _RNvCs1_5cases8new_free -> foo_new return  C returns a fresh allocation (proved k=own, fam=malloc) but Rust does not claim ownership (possible leak)
; CHECK-DAG: VIOLATION  temporal Rust->C _RNvCs1_5cases14family_mismatch -> foo_free arg0  allocator family _Znwm differs from the consumer's malloc
; CHECK-DAG: VIOLATION  temporal C->Rust _RNvCs1_5cases15rust_dealloc_c  Rust frees a C return owned in fam=malloc with the Rust allocator (__rust_dealloc)
; CHECK-DAG: VIOLATION  temporal C->Rust _RNvCs1_5cases16claim_borrowed -> view_of return  Rust claims ownership of a C return that borrows from a0
; CHECK-DAG: UNPROVED  temporal Rust->C _RNvCs1_5cases12assumed_free -> foo_free arg0  C consumes the pointer; Rust ownership of it is not shown
; CHECK-DAG: UNPROVED  temporal C->Rust _RNvCs1_5cases12assumed_free -> maybe_new return  C returns an allocation but the k=own fact is not proved
; CHECK-DAG: VIOLATION  temporal Rust->C _RNvCs1_5cases20rust_alloc_mismatch -> foo_free arg0  allocator family __rust_alloc differs from the consumer's malloc
; CHECK-DAG: VIOLATION  temporal Rust->C _RNvCs1_5cases20rust_retain_mismatch -> foo_free arg0  allocator family __rust_alloc differs from the consumer's malloc
; CHECK-DAG: PROVED  temporal Rust->C _RNvCs1_5cases20rust_alloc_matching -> rust_take arg0  Rust transfers ownership to a C consumer (both proved)
; CHECK-DAG: UNPROVED  temporal Rust->C _RNvCs1_5cases20unknown_family -> foo_free arg0  Rust transfers ownership to a C consumer in fam=malloc; allocator family of the pointer is unknown
; CHECK-DAG: PROVED  temporal Rust->C _RNvCs1_5cases20consumer_no_family -> any_take arg0  Rust transfers ownership to a C consumer (both proved)
; CHECK-NOT: PROVED  temporal Rust->C _RNvCs1_5cases12assumed_free

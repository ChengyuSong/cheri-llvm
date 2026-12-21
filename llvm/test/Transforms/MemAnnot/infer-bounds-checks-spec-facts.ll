; [LLM-generated] RC-58: the layering of the spec annotations. The recognizer
; and the contract prover (cheri-infer-bounds-checks) only record facts:
; llvm.mem.fact ["mem.span"(B, E, esz, info, seq[, X, S])] before the
; instruction a run-time check belongs before (info: the kind 's' 0x73 a slot
; store, 'a' 0x61 a store that may write the slot, 'v' 0x76 a vector's
; begin/end, 'c' a string pair; 0x100 the prover proved the stored value's
; end; 0xc00 origin CHKO_Spec), !cheri.spec.span (entry checks, spec pairs and
; slots per function) and !cheri.spec.rt. They emit no CHERI code (no
; capability reads, no narrows, no traps). The CHERI lowering
; (cheri-spec-lowering; cheri-bounds-lowering runs it first) makes every
; decision on them: run-time checks, entry pair narrows
; (-cheri-contract-spec-narrow), slot store proofs
; (-cheri-contract-spec-slot-proofs). Its flags leave the facts alone, and
; lowering the printed facts equals running both passes at once.
; A spec vector pair (vec_pre) is a candidate (1): its 'v' fact carries it
; (info (1 << 32) | 0xc76), its use (the bounds check's branch) has
; !cheri.spec.use, and the check labeled by it is in !cheri.spec.vec with the
; kind without it (721408, unpaired); the lowering decides.
; RUN: opt -S -preserve-ll-uselistorder -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.facts.ll
; RUN: FileCheck %s --check-prefix=FACTS < %t.facts.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -preserve-ll-uselistorder < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll | cmp - %t.facts.ll
; RUN: opt -S -passes=cheri-spec-lowering < %t.facts.ll > %t.low.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -preserve-ll-uselistorder < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll | opt -S -passes=cheri-spec-lowering > %t.low2.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.one.ll
; RUN: cmp %t.low.ll %t.one.ll
; RUN: cmp %t.low2.ll %t.one.ll
; RUN: FileCheck %s --check-prefix=LOW < %t.low.ll
; RUN: opt -S -passes=cheri-spec-lowering -cheri-contract-spec-narrow=false < %t.facts.ll | FileCheck %s --check-prefix=NONARROW
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-contract-spec-vec < %S/infer-bounds-checks-contracts-spec-vec.ll | FileCheck %s --check-prefix=VEC

; FACTS-NOT:  llvm.cheri.cap.tag.get
; FACTS-NOT:  llvm.cheri.cap.bounds.set
; FACTS-NOT:  cheri.spec.trap
; FACTS:      "mem.span"(ptr addrspace(200) %add.ptr, ptr addrspace(200) %e, i64 2, i64 3443, i64 {{[0-9]+}})
; FACTS:      "mem.span"(ptr addrspace(200) %spec.select, ptr addrspace(200) %e, i64 2, i64 3187, i64 {{[0-9]+}})
; FACTS:      "mem.span"({{.*}}, i64 3169, i64 {{[0-9]+}}, ptr addrspace(200) %{{.*}}, ptr addrspace(200) %{{.*}})
; FACTS-NOT:  llvm.cheri.cap.tag.get
; FACTS-NOT:  llvm.cheri.cap.bounds.set
; FACTS:      !cheri.spec.rt = !{
; FACTS:      !cheri.spec.span = !{
; FACTS:      !{!"entry", ptr addrspace(200) @_Z4scanPKtS0_RS0_, i64 0, i64 1, i64 2, i64 0}
; FACTS:      !{!"pair", ptr addrspace(200) @{{.*}}, i64 0, i64 1, i64 {{[0-9]+}}}
; FACTS:      !{!"slot", ptr addrspace(200) @{{.*}}, i64 2, i64 1, i64 {{[0-9]+}}}

; LOW-NOT:    "mem.span"(
; LOW:        llvm.cheri.cap.bounds.set
; LOW:        cheri.spec.trap
; LOW-NOT:    !cheri.spec.rt
; LOW-NOT:    !cheri.spec.span

; NONARROW-NOT: llvm.cheri.cap.bounds.set
; NONARROW:     cheri.spec.pair.ok
; NONARROW-NOT: llvm.cheri.cap.bounds.set

; VEC-LABEL:  define i64 @vec_pre(
; VEC-NOT:    cheri.spec.pair.ok
; VEC:        %ep = load
; VEC-NEXT:   "mem.span"(ptr addrspace(200) %bp, ptr addrspace(200) %ep, i64 8, i64 4294970486, i64 {{[0-9]+}})
; VEC:        br i1 %c, label %ok, label %trap, !cheri.spec.use ![[USE:[0-9]+]]
; VEC:        "mem.check"(ptr addrspace(200) %bp, i64 %sz, i64 8, i64 [[SITE:[0-9]+]], i64 527872)
; VEC:        !cheri.spec.vec = !{
; VEC:        = !{i64 [[SITE]], i64 1, i64 721408}
; VEC:        ![[USE]] = !{i64 1}

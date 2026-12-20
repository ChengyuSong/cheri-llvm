; [LLM-generated] RC-50: llc with the recognizer and the whole-program facts
; runs the spec stack by default (spec, checked at run time, narrowing, slot
; proofs, elide-paired, param-pairs, modref): the same code as with every flag
; named, and different from the code with the stack opted out.
;
; RUN: llc -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt < %S/infer-bounds-spec-narrow.ll > %t.def.s
; RUN: llc -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs=true -cheri-contract-modref=true -cheri-contract-spec=true -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks=true -cheri-contract-spec-narrow=true -cheri-contract-spec-narrow-slots=true -cheri-contract-spec-slot-proofs=true -cheri-infer-elide-paired=true < %S/infer-bounds-spec-narrow.ll > %t.on.s
; RUN: cmp %t.def.s %t.on.s
; RUN: llc -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec=false -cheri-infer-elide-paired=false < %S/infer-bounds-spec-narrow.ll > %t.off.s
; RUN: not cmp -s %t.def.s %t.off.s
; RUN: FileCheck %s --check-prefix=DEF < %t.def.s
; RUN: FileCheck %s --check-prefix=OFF < %t.off.s
; The narrowed entry pair is a csetbounds of begin to end - begin; opted out
; (the module's records are ignored, as before RC-50), there is none.
; DEF: csetbounds
; OFF-NOT: csetbounds

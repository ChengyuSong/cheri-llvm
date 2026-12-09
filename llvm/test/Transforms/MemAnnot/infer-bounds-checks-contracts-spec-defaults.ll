; [LLM-generated] RC-50: the spec stack is on by default. With only
; -cheri-infer-bounds-checks's usual companions (-cheri-contract-facts,
; -cheri-contract-devirt) the run equals the run with the whole stack named:
; -cheri-contract-spec, -cheri-contract-spec-unchecked=false,
; -cheri-contract-spec-checks, -cheri-contract-spec-narrow,
; -cheri-contract-spec-narrow-slots, -cheri-contract-spec-slot-proofs,
; -cheri-infer-elide-paired, and -cheri-contract-param-pairs and
; -cheri-contract-modref (which the stack builds on). Each flag =false changes
; the output (it opts out of its part), and =false for all of them is the
; pre-RC-50 default (no spec: the module's records are ignored).
;
; The input is the slot-proofs test's module (pairs narrowed, slots proved,
; cut and kept).
;
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.def.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs=true -cheri-contract-modref=true -cheri-contract-spec=true -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks=true -cheri-contract-spec-narrow=true -cheri-contract-spec-narrow-slots=true -cheri-contract-spec-slot-proofs=true -cheri-infer-elide-paired=true < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.on.ll
; RUN: cmp %t.def.ll %t.on.ll
; RUN: FileCheck %s --check-prefix=DEF < %t.def.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-infer-bounds-stats < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll 2>&1 | FileCheck %s --check-prefix=STATS
; Each opt-out changes the output.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec=false < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.x1.ll
; RUN: not cmp -s %t.def.ll %t.x1.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec-checks=false < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.x2.ll
; RUN: not cmp -s %t.def.ll %t.x2.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec-narrow=false < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.x3.ll
; RUN: not cmp -s %t.def.ll %t.x3.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec-slot-proofs=false < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.x4.ll
; RUN: not cmp -s %t.def.ll %t.x4.ll
; RC-58: -cheri-infer-elide-paired is CheriBoundsLowering's (the recognizer
; records each pair's origin either way): its opt-out shows after the
; lowering, on the elide-paired test's module (this one elides nothing).
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt < %S/infer-bounds-checks-elide-paired.ll > %t.ep.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-infer-elide-paired=false < %S/infer-bounds-checks-elide-paired.ll > %t.x5.ll
; RUN: not cmp -s %t.ep.ll %t.x5.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs=false < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.x6.ll
; RUN: not cmp -s %t.def.ll %t.x6.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-modref=false < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.x7.ll
; RUN: not cmp -s %t.def.ll %t.x7.ll
; =false for the group is the old default: nothing of the stack runs.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec=false -cheri-infer-elide-paired=false -cheri-contract-param-pairs=false -cheri-contract-modref=false < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.old.ll
; RUN: FileCheck %s --check-prefix=OLD < %t.old.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec=false -cheri-infer-elide-paired=false -cheri-contract-param-pairs=false -cheri-contract-modref=false -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-contract-spec-unchecked=true < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll | cmp - %t.old.ll
; -cheri-contract-spec-unchecked is false by default; =true with the checks on
; is the same run (the checks decide), =true with -spec-checks=false assumes.
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec-unchecked=true < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll | cmp - %t.def.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-spec-checks=false -cheri-contract-spec-unchecked=true < %S/infer-bounds-checks-contracts-spec-slot-proofs.ll > %t.assume.ll
; RUN: not cmp -s %t.assume.ll %t.def.ll
; RUN: not grep -q "cheri[.]spec[.]" %t.assume.ll
; RUN: grep -q "cheri[.]spec[.]" %t.def.ll

; DEF: cheri.spec.
; STATS: spec_records={{[1-9]}}
; STATS: spec_rt_slot_proved={{[1-9]}}
; OLD-NOT: cheri.spec.

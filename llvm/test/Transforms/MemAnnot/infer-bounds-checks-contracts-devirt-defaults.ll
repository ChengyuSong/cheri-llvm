; [LLM-generated] RC-51: the devirt group (-cheri-contract-devirt, -cfi,
; -callee-entry, -vcall-slots, -escape-narrow) is on by default with
; -cheri-contract-facts; =false turns each off. The inputs are other tests'.
; - callee-entry.ll: both calls resolve with the defaults; callee-entry=false
;   leaves them open; devirt=false resolves nothing (no icall stats).
; - vcall-slots.ll (outside object source renamed to libc's __error): the
;   vtable slots close by default; vcall-slots=false does not try.
; - cfi-guards.ll: LowerTypeTests records the CFI sets when the contract
;   prover runs (-cheri-infer-bounds-checks -cheri-contract-facts), not in a
;   build without it, and not with -cheri-contract-cfi=false.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-infer-bounds-stats < %S/infer-bounds-checks-contracts-callee-entry.ll 2>&1 | FileCheck %s --check-prefix=CE
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-callee-entry=false -cheri-infer-bounds-stats < %S/infer-bounds-checks-contracts-callee-entry.ll 2>&1 | FileCheck %s --check-prefix=CEOFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-devirt=false -cheri-infer-bounds-stats < %S/infer-bounds-checks-contracts-callee-entry.ll 2>&1 | FileCheck %s --check-prefix=DVOFF
; RUN: sed 's/@ext_get/@__error/g' %S/infer-bounds-checks-contracts-vcall-slots.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=VS
; RUN: sed 's/@ext_get/@__error/g' %S/infer-bounds-checks-contracts-vcall-slots.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-vcall-slots=false -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=VSOFF
; RUN: opt -S -passes=lowertypetests -cheri-infer-bounds-checks -cheri-contract-facts < %S/infer-bounds-checks-cfi-guards.ll | FileCheck %s --check-prefix=LTT
; RUN: opt -S -passes=lowertypetests < %S/infer-bounds-checks-cfi-guards.ll | FileCheck %s --check-prefix=LTTOFF
; RUN: opt -S -passes=lowertypetests -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-cfi=false < %S/infer-bounds-checks-cfi-guards.ll | FileCheck %s --check-prefix=LTTOFF

; CE: icalls_resolved=2 icalls_open=0
; CEOFF: icalls_resolved=0 icalls_open=2
; DVOFF-NOT: icalls_resolved
; DVOFF-NOT: vslots_ok
; VS: icalls_vslots=1 {{.*}}vslots_ok=1
; VSOFF-NOT: vslots_ok
; LTT: cheri.cfi.callees
; LTTOFF-NOT: cheri.cfi

; [LLM-generated] RC-52: -cheri-contract-exact-bodies (on by default). The
; facts engine uses a callee's body as the code a call runs only when the
; definition is exact (LLVM's hasExactDefinition). A linkonce_odr, linkonce,
; weak, weak_odr or available_externally body may be replaced at link time by
; another copy, compiled from the same source but refined differently (LLVM's
; FunctionAttrs does not infer memory effects from such bodies either). So a
; call to it may run this body or code the module does not have: the effects
; are the union of the body's and the declaration's (as for a bodyless
; callee), and the callee's return and slot contracts are not used at it.
; Inputs are other tests'.
; - demand.ll, V escaped (published in @gp), @note called while V is torn:
;   exact (internal, or external linkage): proven; linkonce_odr and the other
;   replaceable linkages: refused (another copy of @note is outside code, which
;   may write the escaped V); =false: proven (the RC-51 behaviour). V not
;   escaped: proven (another copy cannot reach it).
; - param-pairs-loop.ll with its contracts as metadata, @put linkonce_odr: its
;   ret_end contract is not used at the calls (one pair fewer); =false: used.
; - modref-slot.ll likewise, @conv linkonce_odr: its slot_end contract is not
;   used after the call; =false: used.
; RUN: rm -rf %t && mkdir %t && split-file %S/infer-bounds-checks-contracts-demand.ll %t
; RUN: cat %t/lib.ll %t/escaped.ll %t/pos.ll > %t/esc.ll
; RUN: cat %t/lib.ll %t/local.ll %t/pos.ll > %t/loc.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace < %t/esc.ll 2>&1 | FileCheck %s --check-prefix=PROVED
; RUN: sed 's/^define internal void @note()/define void @note()/' %t/esc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=PROVED
; RUN: sed 's/^define internal void @note()/define linkonce_odr void @note()/' %t/esc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=REFUSED
; RUN: sed 's/^define internal void @note()/define weak void @note()/' %t/esc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=REFUSED
; RUN: sed 's/^define internal void @note()/define weak_odr void @note()/' %t/esc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=REFUSED
; RUN: sed 's/^define internal void @note()/define available_externally void @note()/' %t/esc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=REFUSED
; RUN: sed 's/^define internal void @note()/define linkonce_odr void @note()/' %t/esc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-exact-bodies=false -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=PROVED
; RUN: sed 's/^define internal void @note()/define linkonce_odr void @note()/' %t/loc.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-demand -cheri-contract-facts-trace 2>&1 | FileCheck %s --check-prefix=PROVED
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-param-pairs < %S/infer-bounds-checks-contracts-param-pairs-loop.ll > %t/pp.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %t/pp.ll 2>&1 | FileCheck %s --check-prefix=USED
; RUN: sed 's/^define internal ptr addrspace(200) @put(/define linkonce_odr ptr addrspace(200) @put(/' %t/pp.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=NOTUSED
; RUN: sed 's/^define internal ptr addrspace(200) @put(/define linkonce_odr ptr addrspace(200) @put(/' %t/pp.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-exact-bodies=false -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=USED
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-param-pairs -cheri-contract-modref < %S/infer-bounds-checks-contracts-modref-slot.ll > %t/ms.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %t/ms.ll 2>&1 | FileCheck %s --check-prefix=USED
; RUN: sed 's/^define internal void @conv(/define linkonce_odr void @conv(/' %t/ms.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=NOTUSED
; RUN: sed 's/^define internal void @conv(/define linkonce_odr void @conv(/' %t/ms.ll | opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-exact-bodies=false -cheri-infer-bounds-stats 2>&1 | FileCheck %s --check-prefix=USED

; PROVED: PROVED read end pair esz=1 at v_front [entry] (+16)
; REFUSED: REFUSED read end pair esz=1 at v_front [entry] (+16): bodyless call may write the escaped object: note in v_reset []
; REFUSED-NOT: PROVED read end pair
; USED: matched=4 {{.*}}match_unpaired=2 {{.*}}pair_upgrade=2
; NOTUSED: matched=4 {{.*}}match_unpaired=3 {{.*}}pair_upgrade=1

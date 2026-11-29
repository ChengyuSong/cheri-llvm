; [LLM-generated] ABI v0.3 2.10. The cheri.memsafety.* module flags and how a
; link of a Rust module and a C module merges them (llvm-link uses the same
; IRMover as LTO): abi and profile take the minimum, facts the union. A C
; module with profile R (when one exists) linked with a Rust module with
; profile F is profile F.
;
; RUN: split-file %s %t
; RUN: llvm-link -S %t/rust.ll %t/c.ll | FileCheck %s --check-prefixes=CHECK,RC
; RUN: llvm-link -S %t/c.ll %t/rust.ll | FileCheck %s --check-prefixes=CHECK,CR

;--- rust.ll
!llvm.module.flags = !{!0, !1, !2}
!0 = !{i32 8, !"cheri.memsafety.abi", i32 0}
!1 = !{i32 8, !"cheri.memsafety.profile", i32 1}
!2 = !{i32 6, !"cheri.memsafety.facts", !3}
!3 = !{!"free", !"move", !"loan", !"roots"}

;--- c.ll
!llvm.module.flags = !{!0, !1, !2}
!0 = !{i32 8, !"cheri.memsafety.abi", i32 0}
!1 = !{i32 8, !"cheri.memsafety.profile", i32 2}
!2 = !{i32 6, !"cheri.memsafety.facts", !3}
!3 = !{!"free", !"escape"}

; CHECK-DAG: !{i32 8, !"cheri.memsafety.abi", i32 0}
; CHECK-DAG: !{i32 8, !"cheri.memsafety.profile", i32 1}
; CHECK-DAG: !{i32 6, !"cheri.memsafety.facts", ![[F:[0-9]+]]}
; RC-DAG: ![[F]] = distinct !{!"free", !"move", !"loan", !"roots", !"escape"}
; CR-DAG: ![[F]] = distinct !{!"free", !"escape", !"move", !"loan", !"roots"}

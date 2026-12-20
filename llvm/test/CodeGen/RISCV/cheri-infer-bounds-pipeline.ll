; [LLM-generated] C bounds recognizer v1: with -cheri-infer-bounds-checks the
; recognizer runs immediately before the late CHERI pass in the codegen IR
; pipeline, and immediately before it at OptimizerLast with
; -cheri-bounds-lowering-in-opt (there it is a no-op without the option).
; Without the option the codegen pipeline is unchanged.
; RUN: llc -mtriple=riscv64 -O2 -debug-pass=Structure -cheri-infer-bounds-checks < %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=LLC
; RUN: llc -mtriple=riscv64 -O0 -debug-pass=Structure -cheri-infer-bounds-checks < %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=LLC
; RUN: llc -mtriple=riscv64 -O2 -debug-pass=Structure < %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -mtriple=riscv64 -passes='default<O2>' -cheri-bounds-lowering-in-opt -print-pipeline-passes -disable-output < %s | FileCheck %s --check-prefix=OPT

; LLC:      RISC-V CHERI C bounds-check recognizer
; LLC-NEXT: RISC-V CHERI bounds lowering (M5r)
; OFF-NOT:  RISC-V CHERI C bounds-check recognizer
; OFF:      RISC-V CHERI bounds lowering (M5r)
; OPT:      ,cheri-infer-bounds-checks,cheri-bounds-lowering,

define void @f() {
  ret void
}

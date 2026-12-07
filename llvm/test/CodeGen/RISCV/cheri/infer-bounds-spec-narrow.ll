; [LLM-generated] RC-47: an entry pair checked by -cheri-contract-spec-narrow
; on the purecap target: the software check (cgettag/cgetbase/cgetlen and
; about twenty compares) becomes "sub; andi; bnez" (the residual
; whole-element check, esz 2) and one csetbounds of begin to end - begin; the
; loop reads through the narrowed capability. Without the flag the RC-45
; check stays.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: llc -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow < %s | FileCheck %s
; RUN: llc -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks < %s | FileCheck %s --check-prefix=EC

; CHECK-LABEL: _Z5sum16PKtS0_:
; CHECK-NOT:     cgettag
; CHECK:         sub [[L:a[0-9]]], a1, a0
; CHECK-NEXT:    andi [[R:a[0-9]]], [[L]], 1
; CHECK-NEXT:    bnez [[R]], .LBB0_
; CHECK-NEXT:  # %bb.
; CHECK-NEXT:    csetbounds [[N:a[0-9]]], a0, [[L]]
; CHECK-NOT:     cgettag
; CHECK:         clhu {{a[0-9]}}, 0([[N]])
; CHECK:         unimp

; EC-LABEL: _Z5sum16PKtS0_:
; EC:            cgettag
; EC-NOT:        csetbounds
; EC:            unimp

target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [88 x i8] c"cheri.spec v1\0Afn sum16(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

define i32 @_Z5sum16PKtS0_(ptr addrspace(200) %b, ptr addrspace(200) %e) addrspace(200) {
entry:
  %cmp4 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp4, label %for.body, label %done

for.body:
  %p = phi ptr addrspace(200) [ %next, %for.body ], [ %b, %entry ]
  %s = phi i32 [ %add, %for.body ], [ 0, %entry ]
  %v = load i16, ptr addrspace(200) %p, align 2
  %conv = zext i16 %v to i32
  %add = add i32 %s, %conv
  %next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 2
  %cmp = icmp ult ptr addrspace(200) %next, %e
  br i1 %cmp, label %for.body, label %done

done:
  %r = phi i32 [ 0, %entry ], [ %add, %for.body ]
  ret i32 %r
}

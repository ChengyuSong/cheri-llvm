; [LLM-generated] RC-48: -cheri-contract-spec-narrow-slots on the purecap
; target. copy reads [b, e) and stores its cursor to the out-parameter slot
; nxt: the loop reads through the narrowed capability (csetbounds of b to
; e - b), the pair is checked at entry by that capability's tag (cgettag; an
; empty pair passes), and the slot gets the cursor rebuilt from the original
; b (csetaddr on b, or b itself when the cursor has b's address: a sealed b,
; which csetaddr untags even to the same address, so stays b, RC-50), so the
; caller gets the capability it got without the narrow. The entry check also
; passes a sealed b (cgetsealed, reached only when the tag verdict fails).
; Without -slots the slot store keeps the RC-45 software check.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: llc -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots < %s | FileCheck %s
; RUN: llc -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow < %s | FileCheck %s --check-prefix=NW

; CHECK-LABEL: _Z4copyPKhS0_RS0_:
; CHECK:         csetbounds [[N:a[0-9]]], [[B:a[0-9]]], {{a[0-9]}}
; CHECK-NEXT:    cgettag [[T:a[0-9]]], [[N]]
; CHECK-NOT:     cgetbase
; CHECK:         clbu {{a[0-9]}}, 0([[N]])
; CHECK:         beq [[N]], [[B]], [[SAME:.LBB[0-9_]+]]
; CHECK-NEXT:  # %bb.
; CHECK-NEXT:    csetaddr [[B]], [[B]], [[N]]
; CHECK-NEXT:  [[SAME]]:
; CHECK-NEXT:    csc [[B]], 0(a2)
; CHECK-NOT:     cgetbase
; CHECK:         cgetsealed
; CHECK:         unimp

; NW-LABEL: _Z4copyPKhS0_RS0_:
; NW-NOT:        csetbounds
; NW:            cgettag
; NW:            unimp

target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [119 x i8] c"cheri.spec v1\0Afn copy(unsigned char const*, unsigned char const*, unsigned char const*&) args=3\0Apair 0 1 1\0Aslot 2 1 1\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

define i32 @_Z4copyPKhS0_RS0_(ptr addrspace(200) %b, ptr addrspace(200) %e, ptr addrspace(200) %nxt) addrspace(200) {
entry:
  %cmp5 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp5, label %for.body, label %for.end

for.body:
  %s = phi i32 [ %add, %for.body ], [ 0, %entry ]
  %p = phi ptr addrspace(200) [ %next, %for.body ], [ %b, %entry ]
  %v = load i8, ptr addrspace(200) %p, align 1
  %conv = zext i8 %v to i32
  %add = add nuw nsw i32 %s, %conv
  %next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 1
  %cmp = icmp ult ptr addrspace(200) %next, %e
  br i1 %cmp, label %for.body, label %for.end

for.end:
  %pe = phi ptr addrspace(200) [ %b, %entry ], [ %next, %for.body ]
  %se = phi i32 [ 0, %entry ], [ %add, %for.body ]
  store ptr addrspace(200) %pe, ptr addrspace(200) %nxt, align 16
  ret i32 %se
}

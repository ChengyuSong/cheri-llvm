; [LLM-generated] RC-46: -cheri-infer-elide-paired on the purecap target. A
; trap-only C check of a constant table (if (i > 15) __builtin_trap();
; tab[i]) becomes one csetboundsexact of the 64-byte table: the compare and
; the unimp go, and an out-of-range index faults at the clw (the narrowed
; capability), in the loop too, where the narrow sits in the preheader and
; the loop does no per-iteration check. Without the flag the bgeu/unimp stay
; and there is no csetbounds.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: llc -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-infer-elide-paired < %s | FileCheck %s
; RUN: llc -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-infer-elide-paired=false < %s | FileCheck %s --check-prefix=OFF

; CHECK-LABEL: get:
; CHECK-NOT:     bgeu
; CHECK:         li [[L:a[0-9]]], 64
; CHECK-NEXT:    csetboundsexact [[T:a[0-9]]], [[T]], [[L]]
; CHECK-NEXT:    slli a0, a0, 2
; CHECK-NEXT:    cincoffset a0, [[T]], a0
; CHECK-NEXT:    clw a0, 0(a0)
; CHECK-NEXT:    cret
; CHECK-NOT:     unimp
; CHECK-LABEL: sum:
; CHECK:         csetboundsexact [[T:a[0-9]]], [[T]], {{a[0-9]}}
; CHECK-NEXT:  .LBB1_2:
; CHECK-NEXT:    # =>This Inner Loop Header
; CHECK-NEXT:    cld [[I:a[0-9]]], 0(a2)
; CHECK-NEXT:    slli [[I]], [[I]], 2
; CHECK-NEXT:    cincoffset [[I]], [[T]], [[I]]
; CHECK-NEXT:    clw
; CHECK-NOT:     bgeu
; CHECK-NOT:     unimp
; CHECK:       .Lfunc_end1:

; OFF-NOT:     csetbounds
; OFF-LABEL: get:
; OFF:         bgeu
; OFF:         unimp
; OFF-LABEL: sum:
; OFF:         bgeu
; OFF:         unimp

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@tab = internal addrspace(200) global [16 x i32] zeroinitializer, align 4

declare void @llvm.trap() noreturn nounwind

define i32 @get(i64 %i) addrspace(200) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

define i32 @sum(ptr addrspace(200) %idx, i64 %n) addrspace(200) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %done, label %loop
loop:
  %k = phi i64 [ 0, %entry ], [ %k1, %ok ]
  %s = phi i32 [ 0, %entry ], [ %s1, %ok ]
  %ip = getelementptr inbounds i64, ptr addrspace(200) %idx, i64 %k
  %i = load i64, ptr addrspace(200) %ip, align 8
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  %s1 = add i32 %s, %v
  %k1 = add nuw i64 %k, 1
  %e = icmp eq i64 %k1, %n
  br i1 %e, label %done, label %loop
done:
  %r = phi i32 [ 0, %entry ], [ %s1, %ok ]
  ret i32 %r
}

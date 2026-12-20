; [LLM-generated] RC-56: -cheri-infer-elide-chain (on by default) widens
; -cheri-infer-elide-paired (RC-46) in two sound ways:
; - chain2: the first guarded access of a check may sit after further blocks
;   that do nothing observable and end in another trap-only check (hardened
;   operator[] twice, then both accesses): if the removed check would fail,
;   the program still traps, at the next check or at the access, before
;   anything observable;
; - member: the access may go through a constant member GEP of the element
;   (complex<double>'s imaginary part at 8) when every load or store through
;   it stays inside the element; the member GEP loses its no-wrap flags too.
; Kept: neg_member_out (a load at 12 of 8 bytes leaves a 16-byte element),
; neg_chain_store (a store between the checks would happen before the
; fault), neg_chain_ret (the second test returns: program logic, not a
; trap). With =false only chain2's second check goes (RC-46 behaviour).
; RUN: rm -f %t.st %t.st0
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-bounds-stats-out=%t.st < %s | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.st
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-elide-chain=false -cheri-bounds-stats-out=%t.st0 < %s | FileCheck %s --check-prefix=OFF
; RUN: FileCheck %s --check-prefix=STATS0 < %t.st0

; STATS: elide_removed=3 {{.*}} elide_no_guard=2 elide_inexact=0 elide_chained=1
; STATS0: elide_removed=1 {{.*}} elide_no_guard=4 elide_inexact=0 elide_chained=0

; CHECK-LABEL: define i32 @chain2(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    [[N:%.*]] = call {{.*}}@llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) @tab, i64 64), !cheri.inferred_elide
; CHECK-NOT:     @llvm.trap
; CHECK:       ok2:
; CHECK-NEXT:    %p = getelementptr [4 x i8], ptr addrspace(200) [[N]], i64 %i
; CHECK-NEXT:    %q = getelementptr [4 x i8], ptr addrspace(200) [[N]], i64 %k
; CHECK-LABEL: define double @member(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    [[N:%.*]] = call {{.*}}@llvm.cheri.cap.bounds.set.exact.i64(ptr addrspace(200) @ctab, i64 64), !cheri.inferred_elide
; CHECK-NOT:     @llvm.trap
; CHECK:         %q = getelementptr [16 x i8], ptr addrspace(200) [[N]], i64 %k
; CHECK-NEXT:    %re = load double, ptr addrspace(200) %q
; CHECK-NEXT:    %im.p = getelementptr i8, ptr addrspace(200) %q, i64 8
; CHECK-LABEL: define double @neg_member_out(
; CHECK-NOT:     bounds.set
; CHECK:         call {{.*}}void @llvm.trap()
; CHECK-LABEL: define i32 @neg_chain_store(
; CHECK-NOT:     bounds.set
; CHECK:         %c = icmp ugt i64 %i, 15
; CHECK-NEXT:    br i1 %c, label %bad, label %ok
; CHECK-LABEL: define i32 @neg_chain_ret(
; CHECK-NOT:     bounds.set
; CHECK:         %c = icmp ugt i64 %i, 15
; CHECK-NEXT:    br i1 %c, label %bad, label %ok

; OFF-LABEL: define i32 @chain2(
; OFF:         %c = icmp ugt i64 %i, 15
; OFF-NEXT:    br i1 %c, label %bad, label %ok
; OFF:         call {{.*}}void @llvm.trap()
; OFF:       ok2:
; OFF-NEXT:    %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
; OFF-NEXT:    %q = getelementptr [4 x i8], ptr addrspace(200) %{{[0-9]+}}, i64 %k
; OFF-LABEL: define double @member(
; OFF-NOT:     bounds.set
; OFF:         call {{.*}}void @llvm.trap()

target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@tab = internal addrspace(200) global [16 x i32] zeroinitializer, align 16
@ctab = internal addrspace(200) global [4 x { double, double }] zeroinitializer, align 16
@g = internal addrspace(200) global i32 0, align 4

declare void @llvm.trap() noreturn nounwind

; return tab[i] + tab[k], both checked first (hardened operator[] twice,
; then the accesses)
define i32 @chain2(i64 %i, i64 %k) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %c2 = icmp ugt i64 %k, 15
  br i1 %c2, label %bad2, label %ok2
bad2:
  call void @llvm.trap()
  unreachable
ok2:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %q = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %k
  %v = load i32, ptr addrspace(200) %p, align 4
  %w = load i32, ptr addrspace(200) %q, align 4
  %r = add i32 %v, %w
  ret i32 %r
}

; ctab[k].re + ctab[k].im
define double @member(i64 %k) {
entry:
  %c = icmp ugt i64 %k, 3
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %q = getelementptr inbounds [16 x i8], ptr addrspace(200) @ctab, i64 %k
  %re = load double, ptr addrspace(200) %q, align 8
  %im.p = getelementptr inbounds i8, ptr addrspace(200) %q, i64 8
  %im = load double, ptr addrspace(200) %im.p, align 8
  %r = fadd double %re, %im
  ret double %r
}

; a member load that leaves the element (12 + 8 > 16)
define double @neg_member_out(i64 %k) {
entry:
  %c = icmp ugt i64 %k, 3
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %q = getelementptr inbounds [16 x i8], ptr addrspace(200) @ctab, i64 %k
  %x.p = getelementptr inbounds i8, ptr addrspace(200) %q, i64 12
  %x = load double, ptr addrspace(200) %x.p, align 4
  ret double %x
}

; a store between the two checks (it would happen before the fault)
define i32 @neg_chain_store(i64 %i, i64 %k) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  store i32 1, ptr addrspace(200) @g, align 4
  %c2 = icmp ugt i64 %k, 15
  br i1 %c2, label %bad2, label %ok2
bad2:
  call void @llvm.trap()
  unreachable
ok2:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

; the second test returns instead of trapping (program logic)
define i32 @neg_chain_ret(i64 %i, i64 %k) {
entry:
  %c = icmp ugt i64 %i, 15
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %c2 = icmp ugt i64 %k, 15
  br i1 %c2, label %ret, label %ok2
ret:
  ret i32 -1
ok2:
  %p = getelementptr inbounds [4 x i8], ptr addrspace(200) @tab, i64 %i
  %v = load i32, ptr addrspace(200) %p, align 4
  ret i32 %v
}

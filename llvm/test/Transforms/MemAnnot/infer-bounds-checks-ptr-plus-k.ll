; [LLM-generated] C bounds recognizer, round 7: p + k <= E with E unrelated
; to p (ip6opt "if (opt + 2 > lim) return; len = opt[1]"). The access at
; p + c ends at or below p + k (+1 if strict); p + k is an inbounds/nuw gep
; of p with k >= 0, so p <= p + k <= E and the accesses lie in [p, E).
; Limit E - p (unpaired, a capability difference). Refused when the access
; reaches past p + k.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=1 {{.*}} ptr_plus_k=1
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

; CHECK-LABEL: define i32 @optlen(
; CHECK: %infer.len = call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %lim, ptr addrspace(200) %opt)
; CHECK: "mem.check"(ptr addrspace(200) %opt, i64 %infer.len, i64 1,
define i32 @optlen(ptr addrspace(200) %opt, ptr addrspace(200) %lim) {
entry:
  %p2 = getelementptr inbounds nuw i8, ptr addrspace(200) %opt, i64 2
  %short = icmp ugt ptr addrspace(200) %p2, %lim
  br i1 %short, label %bad, label %ok
bad:
  ret i32 0
ok:
  %p1 = getelementptr inbounds nuw i8, ptr addrspace(200) %opt, i64 1
  %l = load i8, ptr addrspace(200) %p1, align 1
  %x = zext i8 %l to i32
  ret i32 %x
}

; Refused: opt + 1 <= lim says nothing about opt[1].
; CHECK-LABEL: define i32 @optlen_short(
; CHECK-NOT: mem.check
define i32 @optlen_short(ptr addrspace(200) %opt, ptr addrspace(200) %lim) {
entry:
  %p1 = getelementptr inbounds nuw i8, ptr addrspace(200) %opt, i64 1
  %short = icmp ugt ptr addrspace(200) %p1, %lim
  br i1 %short, label %bad, label %ok
bad:
  ret i32 0
ok:
  %l = load i8, ptr addrspace(200) %p1, align 1
  %x = zext i8 %l to i32
  ret i32 %x
}

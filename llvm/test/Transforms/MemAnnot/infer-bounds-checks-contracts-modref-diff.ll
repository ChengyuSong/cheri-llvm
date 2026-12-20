; [LLM-generated] RC-42 mod/ref: -cheri-contract-modref, pointer-difference
; guards and in-block slot reloads (the libc++ utf16_to_utf8 two-byte step:
; if (to_end - to_nxt < 2) return partial; *to_nxt++ = b0; *to_nxt++ = b1).
; - @enc2: to_end - p >= 2 (cap.diff, signed compare) gives p + 1 < to_end
;   and p + 2 <= to_end; the reload q of the slot is forwarded to p + 1 (the
;   byte store through p in between cannot write the slot: points-to), so
;   both slot stores keep a pair with to_end: slot contract (s = 2, q = 1)
;   and the check is paired;
; - @enc2bad: the guard is to_end - p >= 1 only: q + 1 = p + 2 may be past
;   to_end: no slot contract, the check stays unpaired.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref < %s | FileCheck %s --check-prefix=MD
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=STATS
; RUN: opt -cheri-contract-param-pairs=false -cheri-contract-modref=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; MD-DAG: define internal i32 @enc2({{.*}} !cheri.contracts ![[C1:[0-9]+]]
; MD-DAG: ![[C1]] = !{{{.*}}, ![[S:[0-9]+]]}
; MD-DAG: ![[S]] = !{!"slot_end", i32 2, i32 1, i64 1}
; MD-DAG: define internal i32 @enc2bad({{.*}} !cheri.contracts ![[C2:[0-9]+]]
; MD-DAG: ![[C2]] = !{![[E1:[0-9]+]], ![[E2:[0-9]+]], ![[E4:[0-9]+]], ![[E8:[0-9]+]], ![[E16:[0-9]+]]}
; MD-DAG: ![[E1]] = !{!"end", i32 0, i32 1, i64 1}

; STATS: cand_slot_end=20 slot_end=1
; STATS: matched=2 {{.*}}match_unpaired=1 {{.*}}pair_upgrade=1
; OFF: matched=2 {{.*}}match_unpaired=2 {{.*}}pair_upgrade=0

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

; utf16_to_utf8's two-byte step: to_end - to_nxt >= 2, then two bytes, the
; second through the reloaded slot (the byte store in between cannot write
; the slot: points-to)
define internal i32 @enc2(ptr addrspace(200) %to, ptr addrspace(200) %to_end, ptr addrspace(200) %to_nxt, i64 %n) {
entry:
  store ptr addrspace(200) %to, ptr addrspace(200) %to_nxt, align 16
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %p = load ptr addrspace(200), ptr addrspace(200) %to_nxt, align 16
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 2
  br i1 %short, label %partial, label %w
w:
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  store ptr addrspace(200) %p1, ptr addrspace(200) %to_nxt, align 16
  store i8 -64, ptr addrspace(200) %p, align 1
  %q = load ptr addrspace(200), ptr addrspace(200) %to_nxt, align 16
  %q1 = getelementptr inbounds i8, ptr addrspace(200) %q, i64 1
  store ptr addrspace(200) %q1, ptr addrspace(200) %to_nxt, align 16
  store i8 -128, ptr addrspace(200) %q, align 1
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

; the same with a one-byte guard: the second byte may be past to_end
define internal i32 @enc2bad(ptr addrspace(200) %to, ptr addrspace(200) %to_end, ptr addrspace(200) %to_nxt, i64 %n) {
entry:
  store ptr addrspace(200) %to, ptr addrspace(200) %to_nxt, align 16
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %p = load ptr addrspace(200), ptr addrspace(200) %to_nxt, align 16
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 1
  br i1 %short, label %partial, label %w
w:
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  store ptr addrspace(200) %p1, ptr addrspace(200) %to_nxt, align 16
  store i8 -64, ptr addrspace(200) %p, align 1
  %q = load ptr addrspace(200), ptr addrspace(200) %to_nxt, align 16
  %q1 = getelementptr inbounds i8, ptr addrspace(200) %q, i64 1
  store ptr addrspace(200) %q1, ptr addrspace(200) %to_nxt, align 16
  store i8 -128, ptr addrspace(200) %q, align 1
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

define i32 @main(i64 %n) {
entry:
  %a = alloca [64 x i8], align 1, addrspace(200)
  %e = getelementptr inbounds i8, ptr addrspace(200) %a, i64 64
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  %r = call i32 @enc2(ptr addrspace(200) %a, ptr addrspace(200) %e, ptr addrspace(200) %s, i64 %n)
  %b = alloca [64 x i8], align 1, addrspace(200)
  %be = getelementptr inbounds i8, ptr addrspace(200) %b, i64 64
  %s2 = alloca ptr addrspace(200), align 16, addrspace(200)
  %r2 = call i32 @enc2bad(ptr addrspace(200) %b, ptr addrspace(200) %be, ptr addrspace(200) %s2, i64 %n)
  %x = add i32 %r, %r2
  ret i32 %x
}

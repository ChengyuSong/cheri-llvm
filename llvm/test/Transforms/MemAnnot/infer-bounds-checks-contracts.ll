; [LLM-generated] Round 10: whole-program caller contracts (CheriContractFacts).
; An internal function whose every use is a direct call gets a contract when
; every call site passes a pair proven from the IR there:
; - count (p, n, esz): [p, p + n * esz) inside p's object (an array and its
;   length, a malloc(40) and 10 elements, or the caller's own proven pair:
;   @mid passes its parameters on to @get);
; - nonneg (k): k >= 0 at every call (a constant, an and with 7);
; - end (b, e, esz): b <= e, e - b a multiple of esz, [b, e) in b's object.
; The recognizer then labels i < n on p[i] used_param, k <s 8 on p[k]
; (non-negative k) and b != e before *b (front) for exactly these functions.
; Negative (each blocks): external linkage (@ext_get), address taken
; (@taken), one caller with an unproven pair (@bad_pair), one caller with an
; unproven signed value (@bad_nn), an end past the object (@bad_front).
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-param-pairs=false -cheri-contract-modref=false -S -passes=cheri-contract-facts < %s | FileCheck %s --check-prefix=MD
; RUN: opt -cheri-contract-param-pairs=false -cheri-contract-modref=false -S -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; MD-DAG: define internal i32 @get({{.*}} !cheri.contracts ![[GET:[0-9]+]]
; MD-DAG: define internal i32 @mid({{.*}} !cheri.contracts ![[GET]]
; MD-DAG: define internal i32 @at({{.*}} !cheri.contracts ![[AT:[0-9]+]]
; MD-DAG: define internal i32 @front({{.*}} !cheri.contracts ![[FR:[0-9]+]]
; MD-DAG: define i32 @ext_get(ptr addrspace(200) %p, i64 %n, i64 %i) addrspace(200) {
; MD-DAG: define internal i32 @taken(ptr addrspace(200) %p, i64 %n, i64 %i) addrspace(200) {
; MD-DAG: define internal i32 @bad_pair(ptr addrspace(200) %p, i64 %n, i64 %i) addrspace(200) {
; MD-DAG: define internal i32 @bad_nn(ptr addrspace(200) %p, i32 %k) addrspace(200) {
; MD-DAG: define internal i32 @bad_front(ptr addrspace(200) %b, ptr addrspace(200) %e) addrspace(200) {
; MD-DAG: ![[GET]] = !{{{.*}}![[C4:[0-9]+]]{{.*}}![[NN:[0-9]+]]}
; MD-DAG: ![[AT]] = !{{{.*}}![[C4]]{{.*}}![[NN]]}
; MD-DAG: ![[C4]] = !{!"count", i32 0, i32 1, i64 4}
; MD-DAG: ![[NN]] = !{!"nonneg", i32 1}
; MD-DAG: ![[FR]] = !{!{{[0-9]+}}, !{{[0-9]+}}, ![[E4:[0-9]+]],
; MD-DAG: ![[E4]] = !{!"end", i32 0, i32 1, i64 4}

; CHECK-LABEL: define internal i32 @get(
; CHECK: "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4,
; CHECK-LABEL: define internal i32 @at(
; CHECK: "mem.check"(ptr addrspace(200) %p, i32 8, i64 4,
; CHECK-LABEL: define internal i32 @front(
; CHECK: "mem.check"(ptr addrspace(200) %b,
; CHECK-LABEL: define i32 @ext_get(
; CHECK-NOT: mem.check
; CHECK-LABEL: define internal i32 @taken(
; CHECK-NOT: mem.check
; CHECK-LABEL: define internal i32 @bad_pair(
; CHECK-NOT: mem.check
; CHECK-LABEL: define internal i32 @bad_nn(
; CHECK-NOT: mem.check
; CHECK-LABEL: define internal i32 @bad_front(
; CHECK-NOT: mem.check
; CHECK-LABEL: define i32 @api2(

; STATS: matched=3 {{.*}}match_used_param=1
; OFF: matched=1

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) allocsize(0)
declare void @llvm.trap()

; count contract: every caller passes an array and its length.
define internal i32 @get(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ule i64 %n, %i
  br i1 %c, label %bad, label %ok
bad:
  ret i32 -1
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
}

; pass-through: mid's own pair is proven at its callers.
define internal i32 @mid(ptr addrspace(200) %p, i64 %n) {
  %v = call i32 @get(ptr addrspace(200) %p, i64 %n, i64 3)
  ret i32 %v
}

; nonneg contract: k is a constant or a zext at every call.
define internal i32 @at(ptr addrspace(200) %p, i32 %k) {
entry:
  %c = icmp slt i32 %k, 8
  br i1 %c, label %ok, label %bad
ok:
  %x = sext i32 %k to i64
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %x
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 0
}

; end contract: b != e before *b (front) needs b <= e and a whole element.
define internal i32 @front(ptr addrspace(200) %b, ptr addrspace(200) %e) {
entry:
  %c = icmp eq ptr addrspace(200) %b, %e
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %v = load i32, ptr addrspace(200) %b, align 4
  ret i32 %v
}

define i32 @api(i64 %m, i32 %j8) {
entry:
  %a = alloca [16 x i32], align 4, addrspace(200)
  %r1 = call i32 @get(ptr addrspace(200) %a, i64 16, i64 %m)
  %h = call ptr addrspace(200) @malloc(i64 40)
  %r2 = call i32 @mid(ptr addrspace(200) %h, i64 10)
  %r3 = call i32 @at(ptr addrspace(200) %a, i32 5)
  %z = and i32 %j8, 7
  %r4 = call i32 @at(ptr addrspace(200) %a, i32 %z)
  %end = getelementptr inbounds i32, ptr addrspace(200) %a, i64 16
  %r5 = call i32 @front(ptr addrspace(200) %a, ptr addrspace(200) %end)
  %s1 = add i32 %r1, %r2
  %s2 = add i32 %s1, %r3
  %s3 = add i32 %s2, %r4
  %s4 = add i32 %s3, %r5
  ret i32 %s4
}

; Negative: external linkage (unseen callers).
define i32 @ext_get(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ule i64 %n, %i
  br i1 %c, label %bad, label %ok
bad:
  ret i32 -1
ok:
  %g = getelementptr i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
}

; Negative: address taken (an indirect caller may pass anything).
@fp = global ptr addrspace(200) @taken
define internal i32 @taken(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ule i64 %n, %i
  br i1 %c, label %bad, label %ok
bad:
  ret i32 -1
ok:
  %g = getelementptr i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
}

; Negative: one caller passes a pair nothing proves.
define internal i32 @bad_pair(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ule i64 %n, %i
  br i1 %c, label %bad, label %ok
bad:
  ret i32 -1
ok:
  %g = getelementptr i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
}

; Negative: one caller passes a signed value nothing proves >= 0.
define internal i32 @bad_nn(ptr addrspace(200) %p, i32 %k) {
entry:
  %c = icmp slt i32 %k, 8
  br i1 %c, label %ok, label %bad
ok:
  %x = sext i32 %k to i64
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %x
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 0
}

; Negative: the end lies past the object (20 elements of a 16-element array).
define internal i32 @bad_front(ptr addrspace(200) %b, ptr addrspace(200) %e) {
entry:
  %c = icmp eq ptr addrspace(200) %b, %e
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %v = load i32, ptr addrspace(200) %b, align 4
  ret i32 %v
}

define i32 @api2(ptr addrspace(200) %q, i64 %m, i32 %s) {
  %a = alloca [16 x i32], align 4, addrspace(200)
  %r1 = call i32 @taken(ptr addrspace(200) %a, i64 16, i64 %m)
  %r2 = call i32 @bad_pair(ptr addrspace(200) %a, i64 16, i64 %m)
  %r3 = call i32 @bad_pair(ptr addrspace(200) %q, i64 %m, i64 %m)
  %r4 = call i32 @bad_nn(ptr addrspace(200) %a, i32 %s)
  %end = getelementptr inbounds i32, ptr addrspace(200) %a, i64 20
  %r5 = call i32 @bad_front(ptr addrspace(200) %a, ptr addrspace(200) %end)
  %s1 = add i32 %r1, %r2
  %s2 = add i32 %s1, %r3
  %s3 = add i32 %s2, %r4
  %s4 = add i32 %s3, %r5
  ret i32 %s4
}

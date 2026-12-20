; [LLM-generated] RC-42: -cheri-contract-param-pairs (off by default).
; (1) extent contracts (F, p, K): F's callers are all known and every call
; passes p with [p, p + K) in p's object (an array, a global, or the caller's
; own extent contract: @fwd passes its parameter on to @fixed). K comes from
; a constant compared with the index of a gep on p (i < 16 on p[i]: 64
; bytes). The recognizer then pairs i < 16 on p[i] (len_le_cap).
; (2) phi pairs at the call: @get's p is a phi of an array and the array
; + 4 elements with the common count 12; @front's end is a phi of two ends
; in the base's array (its end contract, so its check, exists only then).
; (3) the b != e before *b check in @front, proven by its end contract, is
; upgraded from unpaired to used_param.
; Negative (each blocks): a caller passing a smaller array (@bad_fixed), an
; escaped address (@taken_fixed), external linkage (@ext_fixed).
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-param-pairs < %s | FileCheck %s --check-prefix=MD
; RUN: opt -cheri-contract-param-pairs=false -cheri-contract-modref=false -S -passes=cheri-contract-facts < %s | FileCheck %s --check-prefix=MDOFF
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-param-pairs -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=STATS
; RUN: opt -cheri-contract-param-pairs=false -cheri-contract-modref=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-param-pairs -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; MD-DAG: define internal i32 @fixed({{.*}} !cheri.contracts ![[FX:[0-9]+]]
; MD-DAG: define internal i32 @fwd({{.*}} !cheri.contracts ![[FX]]
; MD-DAG: define internal i32 @get({{.*}} !cheri.contracts ![[GT:[0-9]+]]
; MD-DAG: define internal i32 @front({{.*}} !cheri.contracts ![[FR:[0-9]+]]
; MD-DAG: define internal i32 @bad_fixed(ptr addrspace(200) %p, i64 %i) addrspace(200) {
; MD-DAG: define internal i32 @taken_fixed(ptr addrspace(200) %p, i64 %i) addrspace(200) {
; MD-DAG: define i32 @ext_fixed(ptr addrspace(200) %p, i64 %i) addrspace(200) {
; MD-DAG: ![[FX]] = !{{{.*}}![[X64:[0-9]+]]{{.*}}}
; MD-DAG: ![[X64]] = !{!"extent", i32 0, i64 64}
; MD-DAG: ![[GT]] = !{!{{[0-9]+}}, !{{[0-9]+}}, ![[C4:[0-9]+]], !{{[0-9]+}}}
; MD-DAG: ![[C4]] = !{!"count", i32 0, i32 1, i64 4}
; MD-DAG: ![[FR]] = !{!{{[0-9]+}}, !{{[0-9]+}}, ![[E4:[0-9]+]],
; MD-DAG: ![[E4]] = !{!"end", i32 0, i32 1, i64 4}

; MDOFF: define internal i32 @fixed(ptr addrspace(200) %p, i64 %i) addrspace(200) {
; MDOFF: define internal i32 @front(ptr addrspace(200) %b, ptr addrspace(200) %e) addrspace(200) {
; MDOFF-NOT: !{!"extent"
; MDOFF-NOT: !{!"count", i32 0, i32 1, i64 4}

; STATS: matched=7 {{.*}}match_used_param=2 {{.*}}match_len_le_cap=2 {{.*}}match_unpaired=3 {{.*}}pair_upgrade=1
; OFF: matched=6 {{.*}}match_used_param=0 {{.*}}match_len_le_cap=0 {{.*}}match_unpaired=6
; OFF-NOT: pair_upgrade

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.trap()
declare void @use(ptr addrspace(200))

@g32 = internal addrspace(200) global [32 x i32] zeroinitializer, align 4

; extent contract: [p, p + 64) at every call.
define internal i32 @fixed(ptr addrspace(200) %p, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 -1
}

; pass-through: fwd's own extent contract proves fixed's at this call.
define internal i32 @fwd(ptr addrspace(200) %p, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  %w = call i32 @fixed(ptr addrspace(200) %p, i64 %i)
  %s = add i32 %v, %w
  ret i32 %s
bad:
  ret i32 -1
}

; count contract through a phi of two bases with the common count 12.
define internal i32 @get(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 -1
}

; end contract through a phi of two ends; b != e before *b is upgraded.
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

; Negative: one caller passes an 8-element array.
define internal i32 @bad_fixed(ptr addrspace(200) %p, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 -1
}

; Negative: the address escapes (unknown callers).
define internal i32 @taken_fixed(ptr addrspace(200) %p, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 -1
}

; Negative: external linkage.
define i32 @ext_fixed(ptr addrspace(200) %p, i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g, align 4
  ret i32 %v
bad:
  ret i32 -1
}

define i32 @main(i64 %m, i1 %k) {
entry:
  %a = alloca [16 x i32], align 4, addrspace(200)
  %b = alloca [16 x i32], align 4, addrspace(200)
  %small = alloca [8 x i32], align 4, addrspace(200)
  %r1 = call i32 @fixed(ptr addrspace(200) %a, i64 %m)
  %r2 = call i32 @fixed(ptr addrspace(200) @g32, i64 %m)
  %r3 = call i32 @fwd(ptr addrspace(200) %b, i64 %m)
  %r4 = call i32 @bad_fixed(ptr addrspace(200) %a, i64 %m)
  %r5 = call i32 @bad_fixed(ptr addrspace(200) %small, i64 %m)
  call void @use(ptr addrspace(200) @taken_fixed)
  %r6 = call i32 @taken_fixed(ptr addrspace(200) %a, i64 %m)
  br i1 %k, label %l, label %r
l:
  %e1 = getelementptr inbounds i32, ptr addrspace(200) %a, i64 16
  br label %j
r:
  %e2 = getelementptr inbounds i32, ptr addrspace(200) %a, i64 8
  %a4 = getelementptr inbounds i32, ptr addrspace(200) %a, i64 4
  br label %j
j:
  %p = phi ptr addrspace(200) [ %a, %l ], [ %a4, %r ]
  %e = phi ptr addrspace(200) [ %e1, %l ], [ %e2, %r ]
  %r7 = call i32 @get(ptr addrspace(200) %p, i64 12, i64 %m)
  %r8 = call i32 @front(ptr addrspace(200) %a, ptr addrspace(200) %e)
  %s1 = add i32 %r1, %r2
  %s2 = add i32 %s1, %r3
  %s3 = add i32 %s2, %r4
  %s4 = add i32 %s3, %r5
  %s5 = add i32 %s4, %r6
  %s6 = add i32 %s5, %r7
  %s7 = add i32 %s6, %r8
  ret i32 %s7
}

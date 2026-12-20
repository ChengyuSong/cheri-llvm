; [LLM-generated] C bounds recognizer v1 (cheri-infer-bounds-checks): which C
; compares get an inferred "mem.check" (CHKF_Inferred = 512, strength in bits
; 16..19: alloc_bytes 1, elem_count 2, const_n 3, field_pair 4, used_param 5,
; len_le_cap 6) and !mem.guard, and which are only counted. The pass never
; changes a compare or a branch.
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; [LLM-generated] Audit fix: one rotated-loop check is path_fact, not matched.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-label=false -cheri-infer-bounds-stats < %s 2>%t.stats2 | FileCheck %s --check-prefix=CENSUS
; RUN: FileCheck %s --check-prefix=CENSUS-STATS < %t.stats2
; RC-58: the exactness census of the constant alloc-strength pairs is the
; CHERI lowering's (the recognizer counts alloc_const only).
; RUN: rm -f %t.low && opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-bounds-stats-out=%t.low < %s && FileCheck %s --check-prefix=LOWSTATS < %t.low
; RUN: rm -f %t.out && opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-stats-out=%t.out < %s && FileCheck %s --check-prefix=STATS < %t.out

; STATS: cheri-infer-bounds-checks: <stdin> candidates=34 rustc_checks=1 rej_no_access=2 rej_not_guarded=0 rej_not_on_base=1 rej_limit_unbound=3 rej_signed_no_nonneg=2 rej_overflow=3 matched=22 match_alloc_bytes=11 match_elem_count=4 match_const_n=3 match_field_pair=1 match_used_param=1 match_len_le_cap=2 match_check_range=0 match_ptr_diff=0 match_deref_param=0 match_loaded_pair=0 match_unpaired=0 fail_abort=16 fail_return=4 fail_skip=1 fail_loop_exit=1 labeled_call=16 labeled_fact=7 split_edges=6 no_carrier=0 census_only=0 alloc_const=4 alloc_dynamic=16 mul_visible=5 mul_may_wrap=1 {{.*}} path_fact=1
; CENSUS-NOT: i64 4611686018427387{{[0-9]+}}
; CENSUS-NOT: call {{.*}}@llvm.mem.fact()
; CENSUS-STATS: matched=22 {{.*}} labeled_call=0 labeled_fact=0 split_edges=0 no_carrier=0 census_only=22 {{.*}} path_fact=1
; LOWSTATS: cheri-bounds-lowering: {{.*}} inferred_alloc_exact=4 inferred_alloc_inexact=0{{$}}

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare ptr addrspace(200) @malloc(i64) allockind("alloc,uninitialized") allocsize(0) memory(inaccessiblemem: readwrite)
declare ptr addrspace(200) @my_alloc(i64) allocsize(0)
declare ptr addrspace(200) @ext_get(i64)
declare void @abort() noreturn
declare void @panic(i64, i64) noreturn cold
declare void @llvm.mem.fact()

@g = addrspace(200) global [16 x i8] zeroinitializer

; p = malloc(n); if (i >= n) abort(); p[i] = 1
; CHECK-LABEL: define void @alloc_bytes(
; CHECK:         %c = icmp ult i64 %i, %n
; CHECK-NEXT:    br i1 %c, label %ok, label %fail
; CHECK:         %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i, !mem.guard ![[S0:[0-9]+]]
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 1, i64 4611686018427387904, i64 68096) ]
define void @alloc_bytes(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; p = malloc(n * 4) (nuw); i < n; ((int *)p)[i]
; CHECK-LABEL: define i32 @elem_count(
; CHECK:         %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i, !mem.guard
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4, i64 {{[0-9]+}}, i64 133632) ]
define i32 @elem_count(i64 %n, i64 %i) {
entry:
  %sz = mul nuw i64 %n, 4
  %p = call ptr addrspace(200) @malloc(i64 %sz)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
fail:
  call void @abort()
  unreachable
}

; clang's n * sizeof(int): shl without nuw may wrap: not proven
; CHECK-LABEL: define i32 @elem_count_wrap(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define i32 @elem_count_wrap(i64 %n, i64 %i) {
entry:
  %sz = shl i64 %n, 2
  %p = call ptr addrspace(200) @malloc(i64 %sz)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
fail:
  call void @abort()
  unreachable
}

; malloc(40) after constant folding; i < 10; int GEP
; CHECK-LABEL: define i32 @const_folded(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 10, i64 4, i64 {{[0-9]+}}, i64 68096) ]
define i32 @const_folded(i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 40)
  %c = icmp ult i64 %i, 10
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
fail:
  call void @abort()
  unreachable
}

; CHECK-LABEL: define i32 @alloca_arr(
; CHECK:         %g = getelementptr inbounds [10 x i32], ptr addrspace(200) %a, i64 0, i64 %i, !mem.guard
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %a, i64 10, i64 4, i64 {{[0-9]+}}, i64 199168) ]
define i32 @alloca_arr(i64 %i) {
entry:
  %a = alloca [10 x i32], align 4, addrspace(200)
  %c = icmp ult i64 %i, 10
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds [10 x i32], ptr addrspace(200) %a, i64 0, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
fail:
  call void @abort()
  unreachable
}

; CHECK-LABEL: define i8 @global_arr(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) @g, i64 16, i64 1, i64 {{[0-9]+}}, i64 199168) ]
define i8 @global_arr(i64 %i) {
entry:
  %c = icmp ult i64 %i, 16
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) @g, i64 %i
  %v = load i8, ptr addrspace(200) %g
  ret i8 %v
fail:
  call void @abort()
  unreachable
}

; CHECK-LABEL: define void @allocsize_callee(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 1, i64 {{[0-9]+}}, i64 68096) ]
define void @allocsize_callee(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @my_alloc(i64 %n)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; q = p + k (nuw); i < n - k; q[i]
; CHECK-LABEL: define void @gep_remaining(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %q, i64 %rem, i64 1, i64 {{[0-9]+}}, i64 68096) ]
define void @gep_remaining(i64 %n, i64 %k, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %q = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 %k
  %rem = sub i64 %n, %k
  %c = icmp ult i64 %i, %rem
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %q, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; k = a + b may wrap: q = p + k has no remaining size
; CHECK-LABEL: define void @gep_wrap(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define void @gep_wrap(i64 %n, i64 %a, i64 %b, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %k = add i64 %a, %b
  %q = getelementptr i8, ptr addrspace(200) %p, i64 %k
  %rem = sub i64 %n, %k
  %c = icmp ult i64 %i, %rem
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %q, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; p = c ? malloc(n) : malloc(m); i < n: sizes disagree
; CHECK-LABEL: define void @phi_disagree(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define void @phi_disagree(i1 %b, i64 %n, i64 %m, i64 %i) {
entry:
  br i1 %b, label %l, label %r
l:
  %pa = call ptr addrspace(200) @malloc(i64 %n)
  br label %j
r:
  %pb = call ptr addrspace(200) @malloc(i64 %m)
  br label %j
j:
  %p = phi ptr addrspace(200) [ %pa, %l ], [ %pb, %r ]
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; the size is PHIed with the pointer: matches
; CHECK-LABEL: define void @phi_sizes(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %len, i64 1, i64 {{[0-9]+}}, i64 68096) ]
define void @phi_sizes(i1 %b, i64 %n, i64 %m, i64 %i) {
entry:
  br i1 %b, label %l, label %r
l:
  %pa = call ptr addrspace(200) @malloc(i64 %n)
  br label %j
r:
  %pb = call ptr addrspace(200) @malloc(i64 %m)
  br label %j
j:
  %p = phi ptr addrspace(200) [ %pa, %l ], [ %pb, %r ]
  %len = phi i64 [ %n, %l ], [ %m, %r ]
  %c = icmp ult i64 %i, %len
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; (char *p, size_t n): a used pair
; CHECK-LABEL: define void @used_param(
; CHECK-NOT:     mem.alloc_inbounds
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 1, i64 {{[0-9]+}}, i64 328192) ]
define void @used_param(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; i < m where p = malloc(n)
; CHECK-LABEL: define void @unrelated(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define void @unrelated(i64 %n, i64 %m, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %c = icmp ult i64 %i, %m
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; pointer from an unseen callee: no pair
; CHECK-LABEL: define void @external(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define void @external(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @ext_get(i64 %n)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; for (i = 0; i < n; i++) p[i] = 0;  (header test)
; CHECK-LABEL: define void @loop_header(
; CHECK:       h:
; CHECK:         %c = icmp ult i64 %i, %n
; CHECK-NEXT:    br i1 %c, label %body, label %exit
; CHECK:         %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i, !mem.guard
; CHECK:       exit:
; CHECK-NEXT:    call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4, i64 {{[0-9]+}}, i64 133632) ]
; CHECK-NEXT:    ret void
define void @loop_header(i64 %n) {
entry:
  %sz = mul nuw i64 %n, 4
  %p = call ptr addrspace(200) @malloc(i64 %sz)
  br label %h
h:
  %i = phi i64 [ 0, %entry ], [ %inc, %body ]
  %c = icmp ult i64 %i, %n
  br i1 %c, label %body, label %exit
body:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  store i32 0, ptr addrspace(200) %g
  %inc = add nuw i64 %i, 1
  br label %h
exit:
  ret void
}

; rotated form: the latch edge does not dominate p[i] (the preheader also
; enters the body). [LLM-generated] Round 9: on the back edge the index phi is
; the tested %inc, so the latch test is labeled; p[i] is not tagged as guarded
; (the fact holds on that path only).
; CHECK-LABEL: define void @loop_rotated(
; CHECK-NOT:     mem.guard
; CHECK:         "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4,
; CHECK:         ret void
define void @loop_rotated(i64 %n) {
entry:
  %sz = mul nuw i64 %n, 4
  %p = call ptr addrspace(200) @malloc(i64 %sz)
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %body
body:
  %i = phi i64 [ 0, %entry ], [ %inc, %body ]
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  store i32 0, ptr addrspace(200) %g
  %inc = add nuw i64 %i, 1
  %c = icmp ult i64 %inc, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; if (i >= n) return EINVAL; p[i] = 1; return 0;
; CHECK-LABEL: define i32 @einval(
; CHECK:         %c = icmp uge i64 %i, %n
; CHECK-NEXT:    br i1 %c, label %entry.ret_crit_edge, label %ok
; CHECK:       entry.ret_crit_edge:
; CHECK-NEXT:    call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 1, i64 {{[0-9]+}}, i64 68096) ]
; CHECK-NEXT:    br label %ret
; CHECK:       ret:
; CHECK-NEXT:    %r = phi i32 [ 22, %entry.ret_crit_edge ], [ 0, %ok ]
define i32 @einval(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %c = icmp uge i64 %i, %n
  br i1 %c, label %ret, label %ok
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  br label %ret
ret:
  %r = phi i32 [ 22, %entry ], [ 0, %ok ]
  ret i32 %r
}

; if (i < n) p[i] = 1;
; CHECK-LABEL: define void @skip(
; CHECK:       entry.join_crit_edge:
; CHECK-NEXT:    call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 1, i64 {{[0-9]+}}, i64 68096) ]
define void @skip(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %join
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  br label %join
join:
  ret void
}

%struct.buf = type { ptr addrspace(200), i64 }

; s->data = malloc(s->len); ... if (i < s->len) s->data[i] = 1;
; CHECK-LABEL: define void @field_pair(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %d, i64 %len1, i64 1, i64 {{[0-9]+}}, i64 262656) ]
define void @field_pair(ptr addrspace(200) %s, i64 %i) {
entry:
  %lenp = getelementptr inbounds %struct.buf, ptr addrspace(200) %s, i64 0, i32 1
  %len0 = load i64, ptr addrspace(200) %lenp
  %m = call ptr addrspace(200) @malloc(i64 %len0)
  store ptr addrspace(200) %m, ptr addrspace(200) %s
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %len1 = load i64, ptr addrspace(200) %lenp
  %c = icmp ult i64 %i, %len1
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; a store to s->len between kills the pair
; CHECK-LABEL: define void @field_pair_killed(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define void @field_pair_killed(ptr addrspace(200) %s, i64 %i, i64 %x) {
entry:
  %lenp = getelementptr inbounds %struct.buf, ptr addrspace(200) %s, i64 0, i32 1
  %len0 = load i64, ptr addrspace(200) %lenp
  %m = call ptr addrspace(200) @malloc(i64 %len0)
  store ptr addrspace(200) %m, ptr addrspace(200) %s
  store i64 %x, ptr addrspace(200) %lenp
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %len1 = load i64, ptr addrspace(200) %lenp
  %c = icmp ult i64 %i, %len1
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %d, i64 %i
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; p = malloc(cap); if (len > cap) return; if (i >= len) abort(); p[i]
; CHECK-LABEL: define void @len_le_cap(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %len, i64 1, i64 {{[0-9]+}}, i64 394752) ]
define void @len_le_cap(i64 %cap, i64 %len, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %cap)
  %big = icmp ugt i64 %len, %cap
  br i1 %big, label %out, label %chk
chk:
  %c = icmp ult i64 %i, %len
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  br label %out
out:
  ret void
fail:
  call void @abort()
  unreachable
}

; signed i < n without i >= 0
; CHECK-LABEL: define void @signed_neg(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define void @signed_neg(i32 %n, i32 %i) {
entry:
  %nz = zext i32 %n to i64
  %p = call ptr addrspace(200) @malloc(i64 %nz)
  %c = icmp slt i32 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %ix = sext i32 %i to i64
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %ix
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; signed with a dominating i >= 0
; CHECK-LABEL: define void @signed_ok(
; CHECK:       fail:
; CHECK-NEXT:    call addrspace(200) void @abort(){{$}}
; CHECK:       fail2:
; CHECK-NEXT:    call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i32 %n, i64 1, i64 {{[0-9]+}}, i64 68096) ]
define void @signed_ok(i32 %n, i32 %i) {
entry:
  %nz = zext i32 %n to i64
  %p = call ptr addrspace(200) @malloc(i64 %nz)
  %neg = icmp slt i32 %i, 0
  br i1 %neg, label %fail, label %chk
chk:
  %c = icmp slt i32 %i, %n
  br i1 %c, label %ok, label %fail2
ok:
  %ix = sext i32 %i to i64
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %ix
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
fail2:
  call void @abort()
  unreachable
}

; i + 1 < n with nuw, p[i + 1]; and without nuw
; CHECK-LABEL: define void @plus_one(
; CHECK:         %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i1, !mem.guard ![[P1:[0-9]+]]
; CHECK-NEXT:    store
; CHECK-NEXT:    %g0 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i, !mem.guard ![[P1]]
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 1, i64 {{[0-9]+}}, i64 68096) ]
define void @plus_one(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %i1 = add nuw i64 %i, 1
  %c = icmp ult i64 %i1, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i1
  store i8 1, ptr addrspace(200) %g
  %g0 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g0
  ret void
fail:
  call void @abort()
  unreachable
}
; CHECK-LABEL: define void @plus_one_wrap(
; CHECK-NOT:     mem.guard
; CHECK:         call addrspace(200) void @abort(){{$}}
define void @plus_one_wrap(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %i1 = add i64 %i, 1
  %c = icmp ult i64 %i1, %n
  br i1 %c, label %ok, label %fail
ok:
  %g0 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g0
  ret void
fail:
  call void @abort()
  unreachable
}

; already a rustc check: unchanged
; CHECK-LABEL: define i32 @rustc(
; CHECK:         %g = getelementptr inbounds i32, ptr addrspace(200) %a, i64 %i, !mem.guard ![[R:[0-9]+]]
; CHECK:         call addrspace(200) void @panic(i64 %i, i64 8) [ "mem.check"(ptr addrspace(200) %a, i64 8, i64 4, i64 1, i64 0) ]
define i32 @rustc(ptr addrspace(200) %a, i64 %i) {
entry:
  %c = icmp ult i64 %i, 8
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %a, i64 %i, !mem.guard !0
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
fail:
  call void @panic(i64 %i, i64 8) [ "mem.check"(ptr addrspace(200) %a, i64 8, i64 4, i64 1, i64 0) ]
  unreachable
}
!0 = !{i64 1}

; gep(p, i) < gep(p, n): pointer form, i known >= 0
; CHECK-LABEL: define void @ptr_form(
; CHECK:         %c = icmp ult ptr addrspace(200) %q, %e
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4, i64 {{[0-9]+}}, i64 133632) ]
define void @ptr_form(i64 %n, i32 %i32) {
entry:
  %sz = mul nuw i64 %n, 4
  %p = call ptr addrspace(200) @malloc(i64 %sz)
  %i = zext i32 %i32 to i64
  %q = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %e = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %n
  %c = icmp ult ptr addrspace(200) %q, %e
  br i1 %c, label %ok, label %fail
ok:
  store i32 1, ptr addrspace(200) %q
  ret void
fail:
  call void @abort()
  unreachable
}

; the hoisted GEP is also used by an access on the fail-free path before
; the check: the check is labeled, the shared GEP gets no !mem.guard
; CHECK-LABEL: define void @sibling(
; CHECK:         %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i{{$}}
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 1, i64 {{[0-9]+}}, i64 68096) ]
define void @sibling(i64 %n, i64 %i, i1 %b) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %n)
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  br i1 %b, label %pre, label %chk
pre:
  store i8 2, ptr addrspace(200) %g
  ret void
chk:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  store i8 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

declare ptr addrspace(200) @calloc(i64, i64) allockind("alloc,zeroed") allocsize(0, 1)

; calloc(n, 4) is allocsize(0, 1): the constant operand is the element size
; CHECK-LABEL: define void @calloc_count(
; CHECK:         call addrspace(200) void @abort() [ "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4, i64 {{[0-9]+}}, i64 133632) ]
define void @calloc_count(i64 %n, i64 %i) {
entry:
  %p = call ptr addrspace(200) @calloc(i64 %n, i64 4)
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %fail
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  store i32 1, ptr addrspace(200) %g
  ret void
fail:
  call void @abort()
  unreachable
}

; if (i > 9) return EINVAL; a[i] (i32 index): in range is i <= 9, i.e. i < 10
; CHECK-LABEL: define i32 @ugt_const(
; CHECK:         %c = icmp ugt i32 %i, 9
; CHECK:         call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %a, i32 10, i64 4, i64 {{[0-9]+}}, i64 199168) ]
define i32 @ugt_const(i32 %i) {
entry:
  %a = alloca [10 x i32], align 4, addrspace(200)
  %c = icmp ugt i32 %i, 9
  br i1 %c, label %ret, label %ok
ok:
  %ix = zext nneg i32 %i to i64
  %g = getelementptr inbounds [10 x i32], ptr addrspace(200) %a, i64 0, i64 %ix
  store i32 1, ptr addrspace(200) %g
  br label %ret
ret:
  %r = phi i32 [ 22, %entry ], [ 0, %ok ]
  ret i32 %r
}

; if (i < 0 || i >= n) return EINVAL; p[i]  (clang -O2: one branch on `and`)
; CHECK-LABEL: define i32 @and_signed(
; CHECK:         %both = and i1 %nn, %c
; CHECK-NEXT:    br i1 %both, label %ok, label %[[E:.*]]
; CHECK:       [[E]]:
; CHECK-NEXT:    call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %p, i32 %n, i64 1, i64 {{[0-9]+}}, i64 68096) ]
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @and_signed(i32 %n, i32 %i) {
entry:
  %nz = sext i32 %n to i64
  %p = call ptr addrspace(200) @malloc(i64 %nz)
  %nn = icmp sgt i32 %i, -1
  %c = icmp slt i32 %i, %n
  %both = and i1 %nn, %c
  br i1 %both, label %ok, label %ret
ok:
  %ix = zext nneg i32 %i to i64
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %ix
  store i8 1, ptr addrspace(200) %g
  br label %ret
ret:
  %r = phi i32 [ 0, %ok ], [ 22, %entry ]
  ret i32 %r
}

; if (len > cap || i >= len) return EINVAL; p[i]  with p = malloc(cap)
; CHECK-LABEL: define i32 @and_len_le_cap(
; CHECK:         call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %p, i64 %len, i64 1, i64 {{[0-9]+}}, i64 394752) ]
define i32 @and_len_le_cap(i64 %cap, i64 %len, i64 %i) {
entry:
  %p = call ptr addrspace(200) @malloc(i64 %cap)
  %le = icmp ule i64 %len, %cap
  %c = icmp ult i64 %i, %len
  %both = and i1 %le, %c
  br i1 %both, label %ok, label %ret
ok:
  %g = getelementptr inbounds i8, ptr addrspace(200) %p, i64 %i
  store i8 1, ptr addrspace(200) %g
  br label %ret
ret:
  %r = phi i32 [ 0, %ok ], [ 22, %entry ]
  ret i32 %r
}

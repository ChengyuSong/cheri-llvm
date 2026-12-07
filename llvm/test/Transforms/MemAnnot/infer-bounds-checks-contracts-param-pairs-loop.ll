; [LLM-generated] RC-42: -cheri-contract-param-pairs, loop-carried bases
; (the strftime _fmt / _add shape). @fmt(pt, ptlim) writes through a loop
; phi p (from pt, and from @put's results) under p < ptlim; @put returns pt
; or pt + 1 under pt < ptlim. With the switch:
; - @put gets a return contract ret_end (q = ptlim): its result r and ptlim
;   are an end pair at every return (pt + 1 after pt < ptlim, under its own
;   end contract);
; - @fmt and @put get end contracts (pt, ptlim): at @put's call the phi p1
;   is p + 1 after p < ptlim (an and of two compares) or p, and p is a loop
;   phi of pt and @put's result (assumed for its earlier values);
; - the p < ptlim check before *p in @fmt is upgraded from unpaired.
; Negative: @put2 returns pt + 3 after pt < ptlim only (no ret_end: 3 is
; no candidate element size); its result feeds @fmt2's loop phi, so neither
; @fmt2 nor @put2 (called with that phi) gets an end contract and both
; checks stay unpaired.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-param-pairs < %s | FileCheck %s --check-prefix=MD
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-param-pairs -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=STATS
; RUN: opt -cheri-contract-param-pairs=false -cheri-contract-modref=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-param-pairs -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; MD-DAG: define internal ptr addrspace(200) @put({{.*}} !cheri.contracts ![[PU:[0-9]+]]
; MD-DAG: ![[PU]] = !{![[E1:[0-9]+]], ![[NN:[0-9]+]], ![[R1:[0-9]+]]}
; MD-DAG: ![[E1]] = !{!"end", i32 0, i32 1, i64 1}
; MD-DAG: ![[R1]] = !{!"ret_end", i32 1, i64 1}
; MD-DAG: define internal ptr addrspace(200) @fmt({{.*}} !cheri.contracts ![[FM:[0-9]+]]
; MD-DAG: ![[FM]] = !{{{.*}}, ![[E1]], {{.*}}, ![[R1]]}
; MD-DAG: define internal ptr addrspace(200) @put2({{.*}} !cheri.contracts ![[P2:[0-9]+]]
; MD-DAG: ![[P2]] = !{![[NN]]}

; STATS: matched=4 {{.*}}match_used_param=2 {{.*}}match_unpaired=2 {{.*}}pair_upgrade=2
; OFF: matched=4 {{.*}}match_unpaired=4
; OFF-NOT: pair_upgrade

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

define internal ptr addrspace(200) @put(ptr addrspace(200) %pt, ptr addrspace(200) %ptlim, i8 %c) {
entry:
  %ok = icmp ult ptr addrspace(200) %pt, %ptlim
  br i1 %ok, label %w, label %done
w:
  store i8 %c, ptr addrspace(200) %pt, align 1
  %n = getelementptr inbounds i8, ptr addrspace(200) %pt, i64 1
  br label %done
done:
  %r = phi ptr addrspace(200) [ %n, %w ], [ %pt, %entry ]
  ret ptr addrspace(200) %r
}

define internal ptr addrspace(200) @fmt(ptr addrspace(200) %pt, ptr addrspace(200) %ptlim, i64 %k, i1 %f) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %pt, %entry ], [ %p2, %latch ]
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  %c = icmp ult ptr addrspace(200) %p, %ptlim
  %go = select i1 %f, i1 %c, i1 false
  br i1 %go, label %w, label %skip
w:
  store i8 65, ptr addrspace(200) %p, align 1
  %q = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  br label %latch
skip:
  br label %latch
latch:
  %p1 = phi ptr addrspace(200) [ %q, %w ], [ %p, %skip ]
  %p2 = call ptr addrspace(200) @put(ptr addrspace(200) %p1, ptr addrspace(200) %ptlim, i8 66)
  %i.next = add i64 %i, 1
  %more = icmp ult i64 %i.next, %k
  br i1 %more, label %loop, label %exit
exit:
  ret ptr addrspace(200) %p2
}

define internal ptr addrspace(200) @put2(ptr addrspace(200) %pt, ptr addrspace(200) %ptlim, i8 %c) {
entry:
  %ok = icmp ult ptr addrspace(200) %pt, %ptlim
  br i1 %ok, label %w, label %done
w:
  store i8 %c, ptr addrspace(200) %pt, align 1
  %n = getelementptr inbounds i8, ptr addrspace(200) %pt, i64 3
  br label %done
done:
  %r = phi ptr addrspace(200) [ %n, %w ], [ %pt, %entry ]
  ret ptr addrspace(200) %r
}

define internal ptr addrspace(200) @fmt2(ptr addrspace(200) %pt, ptr addrspace(200) %ptlim, i64 %k) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %pt, %entry ], [ %p2, %latch ]
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  %c = icmp ult ptr addrspace(200) %p, %ptlim
  br i1 %c, label %w, label %latch
w:
  store i8 65, ptr addrspace(200) %p, align 1
  br label %latch
latch:
  %p2 = call ptr addrspace(200) @put2(ptr addrspace(200) %p, ptr addrspace(200) %ptlim, i8 66)
  %i.next = add i64 %i, 1
  %more = icmp ult i64 %i.next, %k
  br i1 %more, label %loop, label %exit
exit:
  ret ptr addrspace(200) %p2
}

define i64 @main(i64 %k, i1 %f) {
entry:
  %a = alloca [100 x i8], align 1, addrspace(200)
  %e = getelementptr inbounds i8, ptr addrspace(200) %a, i64 100
  %r = call ptr addrspace(200) @fmt(ptr addrspace(200) %a, ptr addrspace(200) %e, i64 %k, i1 %f)
  %b = alloca [100 x i8], align 1, addrspace(200)
  %e2 = getelementptr inbounds i8, ptr addrspace(200) %b, i64 100
  %r2 = call ptr addrspace(200) @fmt2(ptr addrspace(200) %b, ptr addrspace(200) %e2, i64 %k)
  %x = ptrtoint ptr addrspace(200) %r to i64
  %y = ptrtoint ptr addrspace(200) %r2 to i64
  %s = add i64 %x, %y
  ret i64 %s
}

; [LLM-generated] Audit fix: path-only matches.
; A compare whose every access is proved only on one incoming phi edge is
; reported as path_fact (labeled, not tagged as guarded, not counted in
; matched). A rotated lower-bound loop is labeled only when every incoming
; value of the pointer phi has its own test.
; Positive: p > q then load p-4 (the test dominates the access); a rotated
; decrement loop with an entry test on every incoming (path_fact).
; Negative: the same rotated loop without an entry test (sort.h:519 class).
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=1 {{.*}} lower_ptr=2 {{.*}} path_fact=1
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i1 @more()

; The test dominates the access: still a match.
; CHECK-LABEL: define {{.*}}@lower_dom(
; CHECK: "mem.check"
define i32 @lower_dom(ptr addrspace(200) align 4 %q, ptr addrspace(200) align 4 %p) {
entry:
  %gt = icmp ugt ptr addrspace(200) %p, %q
  br i1 %gt, label %ok, label %no
ok:
  %pm = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -4
  %v = load i32, ptr addrspace(200) %pm, align 4
  ret i32 %v
no:
  ret i32 0
}

; Rotated do { p = p-4; *p } while (p > q), but the entry also tests p0 > q.
; Each incoming has its own test: labeled as path_fact, not a match, no guard.
; CHECK-LABEL: define {{.*}}@lower_rot_all(
; CHECK: "mem.check"
; CHECK-NOT: !mem.guard
define i32 @lower_rot_all(ptr addrspace(200) align 4 %q, ptr addrspace(200) align 4 %p0) {
entry:
  %g0 = icmp ugt ptr addrspace(200) %p0, %q
  br i1 %g0, label %body, label %out
body:
  %p = phi ptr addrspace(200) [ %p0, %entry ], [ %pn, %body ]
  %pm = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -4
  %v = load i32, ptr addrspace(200) %pm, align 4
  %pn = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -4
  %gt = icmp ugt ptr addrspace(200) %pn, %q
  br i1 %gt, label %body, label %out
out:
  %r = phi i32 [ 0, %entry ], [ %v, %body ]
  ret i32 %r
}

; Same loop, no entry test: first iteration is untested. Not labeled.
; CHECK-LABEL: define {{.*}}@lower_rot_first(
; CHECK-NOT: "mem.check"
define i32 @lower_rot_first(ptr addrspace(200) align 4 %q, ptr addrspace(200) align 4 %p0) {
entry:
  br label %body
body:
  %p = phi ptr addrspace(200) [ %p0, %entry ], [ %pn, %body ]
  %pm = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -4
  %v = load i32, ptr addrspace(200) %pm, align 4
  %pn = getelementptr inbounds i8, ptr addrspace(200) %p, i64 -4
  %gt = icmp ugt ptr addrspace(200) %pn, %q
  br i1 %gt, label %body, label %out
out:
  ret i32 %v
}

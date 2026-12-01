; [LLM-generated] C bounds recognizer, round 6: checks against an end
; pointer that is not derived from the base (a parameter or loaded end).
; - K <= end - p (a needed length, codecvt "frm_end - frm_nxt < 3"): the
;   accesses at p + c with c + size <= K lie in [p, end); limit end - p.
; - p < end in a loop (end a parameter): the access at p ends at or below end
;   when its size fits the common known alignment of p and end (or is 1);
;   limit end - root, %infer.len = llvm.cheri.cap.diff(end, root).
; Both are proved (strength unpaired, or ptr_diff when end derives from p).
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=2 {{.*}} k_diff=2 ptr_lt=1
; OFF: matched=0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

; CHECK-LABEL: define i32 @need3(
; CHECK: "mem.check"(ptr addrspace(200) %p, i64 %d, i64 1, i64 {{[0-9]+}}, i64 721408)
define i32 @need3(ptr addrspace(200) %p, ptr addrspace(200) %e) {
entry:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 3
  br i1 %short, label %partial, label %ok
partial:
  ret i32 -1
ok:
  %a0 = load i8, ptr addrspace(200) %p
  %p2 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 2
  %a2 = load i8, ptr addrspace(200) %p2
  %x0 = zext i8 %a0 to i32
  %x2 = zext i8 %a2 to i32
  %r = add i32 %x0, %x2
  ret i32 %r
}

; Refused: p[3] is past the 3 bytes the test asks for.
; CHECK-LABEL: define i8 @need3_reads4(
; CHECK-NOT: mem.check
define i8 @need3_reads4(ptr addrspace(200) %p, ptr addrspace(200) %e) {
entry:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 3
  br i1 %short, label %partial, label %ok
partial:
  ret i8 0
ok:
  %p3 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 3
  %a3 = load i8, ptr addrspace(200) %p3
  ret i8 %a3
}

; CHECK-LABEL: define i32 @scan(
; CHECK: %infer.len = call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
; CHECK: "mem.check"(ptr addrspace(200) %b, i64 %infer.len, i64 1, i64 {{[0-9]+}}, i64 721408)
define i32 @scan(ptr addrspace(200) %b, ptr addrspace(200) %e) {
entry:
  br label %head
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %p.next, %body ]
  %s = phi i32 [ 0, %entry ], [ %s.next, %body ]
  %more = icmp ult ptr addrspace(200) %p, %e
  br i1 %more, label %body, label %done
body:
  %c = load i8, ptr addrspace(200) %p
  %cx = zext i8 %c to i32
  %s.next = add i32 %s, %cx
  %p.next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 1
  br label %head
done:
  ret i32 %s
}

; Refused: 4-byte reads, end alignment unknown (p < end leaves 1..3 bytes).
; CHECK-LABEL: define i32 @scan_wide(
; CHECK-NOT: mem.check
; CHECK: ret i32
define i32 @scan_wide(ptr addrspace(200) %b, ptr addrspace(200) %e) {
entry:
  br label %head
head:
  %p = phi ptr addrspace(200) [ %b, %entry ], [ %p.next, %body ]
  %s = phi i32 [ 0, %entry ], [ %s.next, %body ]
  %more = icmp ult ptr addrspace(200) %p, %e
  br i1 %more, label %body, label %done
body:
  %c = load i32, ptr addrspace(200) %p, align 4
  %s.next = add i32 %s, %c
  %p.next = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 4
  br label %head
done:
  ret i32 %s
}

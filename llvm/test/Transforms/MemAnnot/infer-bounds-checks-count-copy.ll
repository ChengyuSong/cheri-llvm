; [LLM-generated] C bounds recognizer, round 7: element-count and
; rest-of-buffer copies.
; - A length cap.diff(gep nuw p, n; p) is read as n * esz without unsigned
;   wrap (diff_len). After n <= N (unsigned) the copy [b, b + n * esz) ends
;   at or below b + N * esz: limit N elements of esz (count_copy, copy_n).
;   Refused for a signed n not proved non-negative, and for a gep without
;   nuw (the product may wrap).
; - string::copy: after pos <= size the access at s + pos of length
;   umin(size - pos, n) (or size - pos) ends at or below s + size: limit
;   size (rest_copy). Refused for size - pos + 1.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=2 {{.*}} count_copy={{[1-9]}} rest_copy={{[1-9]}}
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))
declare void @llvm.memmove.p200.p200.i64(ptr addrspace(200), ptr addrspace(200), i64, i1)
declare i64 @llvm.umin.i64(i64, i64)

; CHECK-LABEL: define void @copy_n(
; CHECK: "mem.check"(ptr addrspace(200) %b, i64 32, i64 4,
define void @copy_n(ptr addrspace(200) %p, i64 %n, ptr addrspace(200) align 4 dereferenceable(128) %b) {
entry:
  %big = icmp ugt i64 %n, 32
  br i1 %big, label %out, label %copy
copy:
  %e = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %p, i64 %n
  %len = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %p)
  call void @llvm.memmove.p200.p200.i64(ptr addrspace(200) align 4 %b, ptr addrspace(200) align 4 %p, i64 %len, i1 false)
  br label %out
out:
  ret void
}

; Refused: n signed (may be negative: a huge length).
; CHECK-LABEL: define void @copy_n_signed(
; CHECK-NOT: mem.check
define void @copy_n_signed(ptr addrspace(200) %p, i64 %n, ptr addrspace(200) %b) {
entry:
  %big = icmp sgt i64 %n, 32
  br i1 %big, label %out, label %copy
copy:
  %e = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %p, i64 %n
  %len = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %p)
  call void @llvm.memmove.p200.p200.i64(ptr addrspace(200) align 4 %b, ptr addrspace(200) align 4 %p, i64 %len, i1 false)
  br label %out
out:
  ret void
}

; Refused: without nuw the product n * 4 may wrap.
; CHECK-LABEL: define void @copy_n_wrap(
; CHECK-NOT: mem.check
define void @copy_n_wrap(ptr addrspace(200) %p, i64 %n, ptr addrspace(200) %b) {
entry:
  %big = icmp ugt i64 %n, 32
  br i1 %big, label %out, label %copy
copy:
  %e = getelementptr [4 x i8], ptr addrspace(200) %p, i64 %n
  %len = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %p)
  call void @llvm.memmove.p200.p200.i64(ptr addrspace(200) align 4 %b, ptr addrspace(200) align 4 %p, i64 %len, i1 false)
  br label %out
out:
  ret void
}

; CHECK-LABEL: define void @copy_out(
; CHECK: "mem.check"(ptr addrspace(200) %s, i64 %size, i64 1,
define void @copy_out(ptr addrspace(200) %s, i64 %size, ptr addrspace(200) %d, i64 %n, i64 %pos) {
entry:
  %bad = icmp ugt i64 %pos, %size
  br i1 %bad, label %out, label %copy
copy:
  %rest = sub nuw i64 %size, %pos
  %len = call i64 @llvm.umin.i64(i64 %rest, i64 %n)
  %src = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 %pos
  call void @llvm.memmove.p200.p200.i64(ptr addrspace(200) %d, ptr addrspace(200) %src, i64 %len, i1 false)
  br label %out
out:
  ret void
}

; Refused: one byte past the rest.
; CHECK-LABEL: define void @copy_out_plus1(
; CHECK-NOT: mem.check
define void @copy_out_plus1(ptr addrspace(200) %s, i64 %size, ptr addrspace(200) %d, i64 %pos) {
entry:
  %bad = icmp ugt i64 %pos, %size
  br i1 %bad, label %out, label %copy
copy:
  %rest = sub nuw i64 %size, %pos
  %len = add i64 %rest, 1
  %src = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 %pos
  call void @llvm.memmove.p200.p200.i64(ptr addrspace(200) %d, ptr addrspace(200) %src, i64 %len, i1 false)
  br label %out
out:
  ret void
}

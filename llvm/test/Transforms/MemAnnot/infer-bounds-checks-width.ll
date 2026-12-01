; [LLM-generated] C bounds recognizer, round 7: access width.
; - Every v1 strength needs the access to fit in element idx (constant
;   trailing offset + access size <= element size); a wider access at
;   p + i * esz is not covered by base + n * esz and is refused (width_rej).
; - A byte offset compared with a constant (inet_network "pp >= parts + 4"
;   as idx <= 15) that is a multiple of 2^tz (SCEV trailing zeros) reaches at
;   most the largest multiple of 2^tz below the bound, so an access of size
;   <= 2^tz stays below it (aligned_off). Limit the constant bound in bytes.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; STATS: matched=3 {{.*}} aligned_off=2
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

; CHECK-LABEL: define i32 @fits(
; CHECK: "mem.check"(ptr addrspace(200) %p, i64 %n, i64 4,
define i32 @fits(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i32, ptr addrspace(200) %g
  ret i32 %v
bad:
  ret i32 -1
}

; Refused: an 8-byte load at element i of 4-byte elements reaches into i + 1.
; CHECK-LABEL: define i64 @wide(
; CHECK-NOT: mem.check
define i64 @wide(ptr addrspace(200) %p, i64 %n, i64 %i) {
entry:
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
ok:
  %g = getelementptr inbounds i32, ptr addrspace(200) %p, i64 %i
  %v = load i64, ptr addrspace(200) %g
  ret i64 %v
bad:
  ret i64 -1
}

; Byte offset stepping by 4 below 16: the i32 store ends at or below 16.
; CHECK-LABEL: define void @parts4(
; CHECK: "mem.check"(ptr addrspace(200) %parts, i64 16, i64 1,
define void @parts4(ptr addrspace(200) %s) {
entry:
  %parts = alloca [4 x i32], align 4, addrspace(200)
  br label %head
head:
  %idx = phi i64 [ 0, %entry ], [ %nx, %store ]
  %ch = load i8, ptr addrspace(200) %s
  %done = icmp eq i8 %ch, 0
  br i1 %done, label %exit, label %chk
chk:
  %full = icmp ugt i64 %idx, 15
  br i1 %full, label %exit, label %store
store:
  %g = getelementptr inbounds i8, ptr addrspace(200) %parts, i64 %idx
  store i32 1, ptr addrspace(200) %g, align 4
  %nx = add nuw nsw i64 %idx, 4
  br label %head
exit:
  call void @use(ptr addrspace(200) %parts)
  ret void
}

; Refused: idx = 2 * x can be 14 below 16 and the i32 store reaches byte 18.
; (In a loop the exit count still bounds such a store, to a looser limit.)
; CHECK-LABEL: define void @parts2(
; CHECK-NOT: mem.check
define void @parts2(i64 %x) {
entry:
  %parts = alloca [4 x i32], align 4, addrspace(200)
  %idx = shl nuw nsw i64 %x, 1
  %full = icmp ugt i64 %idx, 15
  br i1 %full, label %exit, label %store
store:
  %g = getelementptr inbounds i8, ptr addrspace(200) %parts, i64 %idx
  store i32 1, ptr addrspace(200) %g, align 2
  br label %exit
exit:
  call void @use(ptr addrspace(200) %parts)
  ret void
}

; Same with idx = 4 * x: proved, limit 16.
; CHECK-LABEL: define void @parts4s(
; CHECK: "mem.check"(ptr addrspace(200) %parts, i64 16, i64 1,
define void @parts4s(i64 %x) {
entry:
  %parts = alloca [4 x i32], align 4, addrspace(200)
  %idx = shl nuw nsw i64 %x, 2
  %full = icmp ugt i64 %idx, 15
  br i1 %full, label %exit, label %store
store:
  %g = getelementptr inbounds i8, ptr addrspace(200) %parts, i64 %idx
  store i32 1, ptr addrspace(200) %g, align 4
  br label %exit
exit:
  call void @use(ptr addrspace(200) %parts)
  ret void
}

declare void @use(ptr addrspace(200))

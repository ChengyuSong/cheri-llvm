; [LLM-generated] RC-64: !mem.status (the status word of the !mem.last_use /
; !mem.loan facts on the same carrier) moves with those facts when generic
; passes merge carriers (before RC-64, -O2 dropped it).
;
; RUN: opt -S -passes=early-cse < %s | FileCheck %s --check-prefix=CSE
; RUN: opt -S -O2 < %s | FileCheck %s --check-prefix=O2

; CSE-LABEL: define i32 @cse_same(
; CSE: load i32, ptr %p, align 4, !mem.last_use {{![0-9]+}}, !mem.status [[ST:![0-9]+]]
; CSE-NOT: load
; CSE: ret i32
define i32 @cse_same(ptr %p) {
  %a = load i32, ptr %p, align 4, !mem.last_use !0, !mem.status !10
  %b = load i32, ptr %p, align 4, !mem.last_use !0, !mem.status !10
  %s = add i32 %a, %b
  ret i32 %s
}

; -O2 keeps the status next to the last-use ids.
; O2-LABEL: define {{.*}}i32 @o2_keep(
; O2: load i32, ptr %p, align 4, !mem.last_use {{![0-9]+}}, !mem.status [[O2ST:![0-9]+]]
; O2: [[O2ST]] = !{i64 16781312}
define i32 @o2_keep(ptr %p) {
  %a = load i32, ptr %p, align 4, !mem.last_use !0, !mem.status !10
  %b = load i32, ptr %p, align 4, !mem.last_use !0, !mem.status !10
  %s = add i32 %a, %b
  ret i32 %s
}

; CSE: [[ST]] = !{i64 16781312}
!0 = !{i64 1}
!1 = !{i64 2}
!10 = !{i64 16781312}

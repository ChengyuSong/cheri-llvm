; [LLM-generated] RC-63 rename: every read of an old memory-safety fact
; spelling also bumps the mem-annot statistic (here: the inliner's
; "mem.untrusted" and "mem.claim" claim sources, one read per call site).
; REQUIRES: asserts
; RUN: opt -disable-output -passes=inline -stats < %s 2>&1 | FileCheck %s

; CHECK: 3 mem-annot - Old memory-safety fact spellings read (one-release compatibility)

define internal i32 @rd_untrusted(ptr "mem.untrusted" dereferenceable(16) %q) {
  %v = load i32, ptr %q
  ret i32 %v
}
define internal i32 @rd_claim(ptr "mem.claim"="4" %q) {
  %v = load i32, ptr %q
  ret i32 %v
}
define i32 @caller(ptr %p) {
  %v = call i32 @rd_untrusted(ptr %p)
  %w = call i32 @rd_claim(ptr %p)
  %x = call i32 @rd_claim(ptr %p)
  %s = add i32 %v, %w
  %t = add i32 %s, %x
  ret i32 %t
}

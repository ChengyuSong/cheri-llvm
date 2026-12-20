; [LLM-generated] RC-44: slot specs (-cheri-contract-spec): "slot s e esz":
; every value the function stores to *arg s is in [begin, arg e] (an end pair
; with e). Assumed at entry of the callers' reads; checked in the body:
; - dec: external (its pair is assumed, unchecked); the body stores the loop
;   cursor, paired with end under the assumed pair: the slot is checked and
;   main's reload of the out-param is paired with the end it passed;
; - decbad stores end + 1: the body check fails (reported, still assumed).
; With -cheri-contract-spec-unchecked=false dec's pair is not assumed (its
; callers are not all visible): neither the slot nor the checks are used.
; REQUIRES: asserts
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-spec=false -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -cheri-contract-spec-unchecked=true -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=ON
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=CHK

; OFF-DAG: cheri-infer: _Z3decPKhS0_PS0_: {{.*}} -> match unpaired
; OFF-DAG: cheri-infer: main: {{.*}} -> match unpaired
; ON: spec_slots=2 spec_slots_checked=1
; ON-DAG: cheri-contract-spec: pair _Z3decPKhS0_PS0_(0, 1, esz=1): 1 visible call(s), 0 failing, callers not all visible (external linkage) -> unchecked
; ON-DAG: cheri-contract-spec: slot _Z3decPKhS0_PS0_(2, 1, esz=1): body checked -> checked
; ON-DAG: cheri-contract-spec: slot _Z6decbadPKhS0_PS0_(2, 1, esz=1): body not shown -> unchecked
; ON-DAG: cheri-infer: _Z3decPKhS0_PS0_: {{.*}} -> match used_param
; ON-DAG: cheri-infer: main: {{.*}} -> match used_param
; CHK: spec_slots=2 spec_slots_checked=0
; CHK-DAG: cheri-contract-spec: slot _Z3decPKhS0_PS0_(2, 1, esz=1): body not shown -> unchecked
; CHK-DAG: cheri-infer: _Z3decPKhS0_PS0_: {{.*}} -> match unpaired
; CHK-DAG: cheri-infer: main: {{.*}} -> match unpaired

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [151 x i8] c"cheri.spec v1\0Afn dec(unsigned char const*, unsigned char const*, unsigned char const**) args=3\0Apair 0 1 1\0Aslot 2 1 1\0Afn decbad(...) args=3\0Aslot 2 1 1\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

; dec: skip to the first zero byte before end; *nxt = the cursor
define i32 @_Z3decPKhS0_PS0_(ptr addrspace(200) %frm, ptr addrspace(200) %end, ptr addrspace(200) %nxt) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %frm, %entry ], [ %p1, %next ]
  %more = icmp ult ptr addrspace(200) %p, %end
  br i1 %more, label %body, label %done
body:
  %c = load i8, ptr addrspace(200) %p, align 1
  %z = icmp eq i8 %c, 0
  br i1 %z, label %done, label %next
next:
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  br label %loop
done:
  store ptr addrspace(200) %p, ptr addrspace(200) %nxt, align 16
  ret i32 0
}

; decbad: *nxt = end + 1: the slot spec fails in the body
define i32 @_Z6decbadPKhS0_PS0_(ptr addrspace(200) %frm, ptr addrspace(200) %end, ptr addrspace(200) %nxt) {
entry:
  %e1 = getelementptr i8, ptr addrspace(200) %end, i64 1
  store ptr addrspace(200) %e1, ptr addrspace(200) %nxt, align 16
  ret i32 0
}

; the caller reads the out-param and checks the rest before reading it
define i32 @main() {
entry:
  %a = alloca [64 x i8], align 1, addrspace(200)
  %ae = getelementptr inbounds i8, ptr addrspace(200) %a, i64 64
  %s = alloca ptr addrspace(200), align 16, addrspace(200)
  %r = call i32 @_Z3decPKhS0_PS0_(ptr addrspace(200) %a, ptr addrspace(200) %ae, ptr addrspace(200) %s)
  %q = load ptr addrspace(200), ptr addrspace(200) %s, align 16
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %ae, ptr addrspace(200) %q)
  %short = icmp slt i64 %d, 2
  br i1 %short, label %out, label %two
two:
  %q1 = getelementptr inbounds i8, ptr addrspace(200) %q, i64 1
  %c1 = load i8, ptr addrspace(200) %q1, align 1
  %x = zext i8 %c1 to i32
  ret i32 %x
out:
  ret i32 0
}

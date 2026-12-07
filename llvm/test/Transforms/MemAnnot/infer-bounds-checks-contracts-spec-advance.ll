; [LLM-generated] RC-44: two end-pair advance rules, used with
; -cheri-contract-spec (the UTF-8 converters in libc++'s locale.cpp):
; - @advvar: the cursor advances by p += k, k = phi(1, 2) (one GEP with a
;   variable, known non-negative index); p + k <= end on the back edge and
;   (p, end) a pair: (p + k, end) is a pair;
; - @bom: a byte-order mark skip, p = phi(frm, frm + select(bom, 3, 0))
;   (inbounds, so no wrap): p < frm_end where it is used, each incoming an
;   advance of frm: (p, frm_end) is a pair;
; - @bomwrap: the same without inbounds: the advance may wrap: not used.
; Each function's (begin, end) pair comes from @main; the spec record is
; empty: the rules apply when a spec is loaded. Without -cheri-contract-spec
; the checks in @advvar and @bom stay unpaired.
; REQUIRES: asserts
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-spec-unchecked=true -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -cheri-contract-spec=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -cheri-contract-spec-unchecked=true -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=ON

; OFF-DAG: cheri-infer: advvar: {{.*}} -> match unpaired
; OFF-DAG: cheri-infer: bom: {{.*}} -> match unpaired
; OFF-DAG: cheri-infer: bomwrap: {{.*}} -> match unpaired
; ON-DAG: cheri-infer: advvar: {{.*}} -> match used_param
; ON-DAG: cheri-infer: bom: {{.*}} -> match used_param
; ON-DAG: cheri-infer: bomwrap: {{.*}} -> match unpaired

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [15 x i8] c"cheri.spec v1\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

; p += k, k = phi(1, 2): one GEP with a variable index
define internal i32 @advvar(ptr addrspace(200) %frm, ptr addrspace(200) %end) {
entry:
  %ne = icmp ult ptr addrspace(200) %frm, %end
  br i1 %ne, label %body, label %done
body:
  %p = phi ptr addrspace(200) [ %frm, %entry ], [ %pn, %latch ]
  %s = phi i32 [ 0, %entry ], [ %s2, %latch ]
  %c = load i8, ptr addrspace(200) %p, align 1
  %one = icmp sgt i8 %c, -1
  br i1 %one, label %latch, label %multi
multi:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 2
  br i1 %short, label %partial, label %two
two:
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %c1 = load i8, ptr addrspace(200) %p1, align 1
  br label %latch
latch:
  %k = phi i64 [ 1, %body ], [ 2, %two ]
  %v = phi i8 [ %c, %body ], [ %c1, %two ]
  %vz = zext i8 %v to i32
  %s2 = add i32 %s, %vz
  %pn = getelementptr inbounds nuw i8, ptr addrspace(200) %p, i64 %k
  %more = icmp ult ptr addrspace(200) %pn, %end
  br i1 %more, label %body, label %done
partial:
  ret i32 -1
done:
  %r = phi i32 [ 0, %entry ], [ %s2, %latch ]
  ret i32 %r
}

; a byte-order mark skip (inbounds)
define internal i8 @bom(ptr addrspace(200) %frm, ptr addrspace(200) %frm_end, i1 %bom) {
entry:
  %k = select i1 %bom, i64 3, i64 0
  %skip = getelementptr inbounds i8, ptr addrspace(200) %frm, i64 %k
  br i1 %bom, label %skipped, label %join
skipped:
  br label %join
join:
  %p = phi ptr addrspace(200) [ %frm, %entry ], [ %skip, %skipped ]
  %ne = icmp ult ptr addrspace(200) %p, %frm_end
  br i1 %ne, label %body, label %out
body:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %frm_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 2
  br i1 %short, label %out, label %two
two:
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %c1 = load i8, ptr addrspace(200) %p1, align 1
  ret i8 %c1
out:
  ret i8 0
}

; the same without inbounds
define internal i8 @bomwrap(ptr addrspace(200) %frm, ptr addrspace(200) %frm_end, i1 %bom) {
entry:
  %k = select i1 %bom, i64 3, i64 0
  %skip = getelementptr i8, ptr addrspace(200) %frm, i64 %k
  br i1 %bom, label %skipped, label %join
skipped:
  br label %join
join:
  %p = phi ptr addrspace(200) [ %frm, %entry ], [ %skip, %skipped ]
  %ne = icmp ult ptr addrspace(200) %p, %frm_end
  br i1 %ne, label %body, label %out
body:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %frm_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 2
  br i1 %short, label %out, label %two
two:
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %c1 = load i8, ptr addrspace(200) %p1, align 1
  ret i8 %c1
out:
  ret i8 0
}

define i32 @main(i1 %b) {
entry:
  %a = alloca [64 x i8], align 1, addrspace(200)
  %ae = getelementptr inbounds i8, ptr addrspace(200) %a, i64 64
  %r = call i32 @advvar(ptr addrspace(200) %a, ptr addrspace(200) %ae)
  %r2 = call i8 @bom(ptr addrspace(200) %a, ptr addrspace(200) %ae, i1 %b)
  %r3 = call i8 @bomwrap(ptr addrspace(200) %a, ptr addrspace(200) %ae, i1 %b)
  %x2 = zext i8 %r2 to i32
  %x3 = zext i8 %r3 to i32
  %x = add i32 %r, %x2
  %y = add i32 %x, %x3
  ret i32 %y
}

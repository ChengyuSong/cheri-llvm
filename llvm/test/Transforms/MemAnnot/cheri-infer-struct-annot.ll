; [LLM-generated] Sidecar struct-field annotations via cheri-link-contracts:
; - Sidecar attempts st=proved on MyBuf, MUST be forced to st=assumed!
; - cheri-infer-alloc-const emits protective llvm.mem.claim on struct field loads.
; - cheri-bounds-lowering narrows both capabilities (claim_narrowed=2) and NEVER
;   elides any bounds check (elide_sound=0).
;
; RUN: rm -f %t.contracts
; RUN: echo '"cheri-abi-contracts" "1" "sidecar"' > %t.contracts
; RUN: echo 'struct struct.MyBuf p=0,e=@16,esz=1,acc=rw,ornull,st=proved,org=src' >> %t.contracts
; RUN: echo 'struct struct.MyStr p=16,n=@0,esz=1,acc=rw,ornull,st=assumed,org=src' >> %t.contracts
; RUN: opt -passes='cheri-link-contracts,cheri-infer-alloc-const,cheri-infer-bounds-checks,cheri-bounds-lowering' \
; RUN:     -cheri-contract-records=%t.contracts -cheri-infer-alloc-const-stats \
; RUN:     -cheri-infer-bounds-stats -cheri-bounds-stats-out=%t.bl \
; RUN:     -S %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd"

; CHECK-NOT: st=proved
; CHECK: !cheri.struct.fields = !{[[M0:![0-9]+]], [[M1:![0-9]+]]}
; CHECK-DAG: [[M0]] = !{!"type:struct.MyBuf", !"p=0,e=@16,esz=1,acc=rw,ornull,st=assumed,org=src"}
; CHECK-DAG: [[M1]] = !{!"type:struct.MyStr", !"p=16,n=@0,esz=1,acc=rw,ornull,st=assumed,org=src"}

; STATS: cheri-infer-alloc-const:{{.*}}annot_struct_types=2 tighten_struct_field=2
; STATS: cheri-infer-bounds-checks:{{.*}}match_field_pair=0
; RUN: FileCheck %s --check-prefix=BL < %t.bl
; BL: removed=0{{.*}}claims=2 claim_narrowed=2

define i8 @read_buf(ptr addrspace(200) %b) {
entry:
  %p = load ptr addrspace(200), ptr addrspace(200) %b, align 16, !mem.struct_field !0
  %e.gep = getelementptr i8, ptr addrspace(200) %b, i64 16
  %e = load ptr addrspace(200), ptr addrspace(200) %e.gep, align 16, !mem.struct_field !1
  %cmp = icmp ult ptr addrspace(200) %p, %e
  br i1 %cmp, label %ok, label %done
ok:
  %v = load i8, ptr addrspace(200) %p, align 1
  ret i8 %v
done:
  ret i8 0
}

define i8 @read_str(ptr addrspace(200) %s, i64 %i) {
entry:
  %n = load i64, ptr addrspace(200) %s, align 8, !mem.struct_field !2
  %p.gep = getelementptr i8, ptr addrspace(200) %s, i64 16
  %p = load ptr addrspace(200), ptr addrspace(200) %p.gep, align 16, !mem.struct_field !3
  %cmp = icmp ult i64 %i, %n
  br i1 %cmp, label %ok, label %done
ok:
  %q = getelementptr i8, ptr addrspace(200) %p, i64 %i
  %v = load i8, ptr addrspace(200) %q, align 1
  ret i8 %v
done:
  ret i8 0
}

!0 = !{!"struct.MyBuf", i64 0}
!1 = !{!"struct.MyBuf", i64 16}
!2 = !{!"struct.MyStr", i64 0}
!3 = !{!"struct.MyStr", i64 16}

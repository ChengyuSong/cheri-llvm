; [LLM-generated] Test manual st=assumed allocator sidecar annotations
; imported via cheri-link-contracts, strictly isolated st=assumed transitive
; propagation (never st=proved, never !mem.alloc_inbounds), and IR-level
; llvm.mem.claim tightening + cheri-bounds-lowering for both manual st=assumed
; allocators and inferred pool/bump-pointer allocators.
;
; RUN: split-file %s %t
; RUN: opt -passes=cheri-link-contracts,cheri-infer-alloc-const -cheri-contract-records=%t/annot.contracts -cheri-infer-alloc-const-stats -S %t/input.ll -o %t/mid.ll 2>%t/stats.txt
; RUN: FileCheck --check-prefix=MID %s < %t/mid.ll
; RUN: FileCheck --check-prefix=STATS %s < %t/stats.txt
; RUN: opt -passes=cheri-bounds-lowering -S %t/mid.ll -o %t/lowered.ll
; RUN: FileCheck --check-prefix=LOWER %s < %t/lowered.ll

;--- annot.contracts
# Manual root allocator annotations (st=assumed)
"cheri-abi-contracts" "1" "test-annotations"
"def" "cb_alloc" "ret" "mem.span" "n=b0,esz=1,acc=rw,ornull,st=assumed,org=src"
"def" "ext_slab_alloc" "ret" "mem.span" "n=b1,esz=1,acc=rw,ornull,st=assumed,org=src"

;--- input.ll
target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

declare ptr addrspace(200) @ext_slab_alloc(ptr addrspace(200), i64)

; 1. Internal defined indirect/callback allocator annotated via sidecar .contracts.
; Must receive st=assumed,org=src and emit llvm.mem.claim on its non-null ret.
; MID-LABEL: define internal "mem.span"="n=b0,esz=1,acc=rw,ornull,st=assumed,org=src" ptr addrspace(200) @cb_alloc(i64 %n, ptr addrspace(200) %fn)
; MID: %[[C1:.*]] = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %n, i64 776)
; MID: ret ptr addrspace(200) %[[C1]]
; LOWER-LABEL: define internal "mem.span"="n=b0,esz=1,acc=rw,ornull,st=assumed,org=src" ptr addrspace(200) @cb_alloc(i64 %n, ptr addrspace(200) %fn)
; LOWER: call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 %n), !cheri.contract_narrow
define internal ptr addrspace(200) @cb_alloc(i64 %n, ptr addrspace(200) %fn) addrspace(200) {
entry:
  %p = call addrspace(200) ptr addrspace(200) %fn(i64 %n)
  ret ptr addrspace(200) %p
}

; 2. Transitive constructor calling @cb_alloc: must propagate as st=assumed
; (NEVER st=proved), and stores to the returned pointer must NEVER get
; !mem.alloc_inbounds.
; MID-LABEL: define "mem.span"="n=c64,esz=1,acc=rw,ornull,st=assumed,org=infer" ptr addrspace(200) @make_obj(ptr addrspace(200) %fn)
; MID: store i32 42, ptr addrspace(200) %p, align 4{{$}}
define ptr addrspace(200) @make_obj(ptr addrspace(200) %fn) addrspace(200) {
entry:
  %p = call addrspace(200) ptr addrspace(200) @cb_alloc(i64 64, ptr addrspace(200) %fn)
  %isnull = icmp eq ptr addrspace(200) %p, null
  br i1 %isnull, label %ret_null, label %init
init:
  store i32 42, ptr addrspace(200) %p, align 4
  ret ptr addrspace(200) %p
ret_null:
  ret ptr addrspace(200) null
}

; 3. Caller of external declared assumed allocator @ext_slab_alloc: must tighten
; at the call site and NEVER tag the store with !mem.alloc_inbounds.
; MID-LABEL: define void @use_ext_slab(ptr addrspace(200) %pool)
; MID: %p = call addrspace(200) ptr addrspace(200) @ext_slab_alloc(ptr addrspace(200) %pool, i64 32)
; MID: %[[C2:.*]] = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %p, i64 32, i64 776)
; MID: store i32 7, ptr addrspace(200) %[[C2]], align 4{{$}}
; LOWER-LABEL: define void @use_ext_slab(ptr addrspace(200) %pool)
; LOWER: call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p, i64 32), !cheri.contract_narrow
define void @use_ext_slab(ptr addrspace(200) %pool) addrspace(200) {
entry:
  %p = call addrspace(200) ptr addrspace(200) @ext_slab_alloc(ptr addrspace(200) %pool, i64 32)
  store i32 7, ptr addrspace(200) %p, align 4
  ret void
}

; 4. Inferred generic bump-pointer pool allocator (st=proved) must still emit
; llvm.mem.claim tightening on its sub-allocation return.
; MID-LABEL: define "mem.span"="n=b1,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr addrspace(200) @bump_alloc(ptr addrspace(200) %pool, i64 %sz)
; MID: %[[C3:.*]] = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) %cur, i64 %sz, i64 776)
; MID: ret ptr addrspace(200) %[[C3]]
; LOWER-LABEL: define "mem.span"="n=b1,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr addrspace(200) @bump_alloc(ptr addrspace(200) %pool, i64 %sz)
; LOWER: call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %cur, i64 %sz), !cheri.contract_narrow
define ptr addrspace(200) @bump_alloc(ptr addrspace(200) %pool, i64 %sz) addrspace(200) {
entry:
  %cur = load ptr addrspace(200), ptr addrspace(200) %pool, align 16
  %endp = getelementptr inbounds i8, ptr addrspace(200) %pool, i64 16
  %end = load ptr addrspace(200), ptr addrspace(200) %endp, align 16
  %cur_i = ptrtoint ptr addrspace(200) %cur to i64
  %end_i = ptrtoint ptr addrspace(200) %end to i64
  %rem = sub i64 %end_i, %cur_i
  %ok = icmp uge i64 %rem, %sz
  br i1 %ok, label %fast, label %fail
fast:
  %next = getelementptr i8, ptr addrspace(200) %cur, i64 %sz
  store ptr addrspace(200) %next, ptr addrspace(200) %pool, align 16
  ret ptr addrspace(200) %cur
fail:
  ret ptr addrspace(200) null
}

; STATS: cheri-infer-alloc-const:
; STATS-SAME: pool_allocs=1
; STATS-SAME: proved_ls=0
; STATS-SAME: assumed_roots=2
; STATS-SAME: assumed_trans=1
; STATS-SAME: tighten_pool_ret=1
; STATS-SAME: tighten_assumed_ret=1
; STATS-SAME: tighten_decl_call=1

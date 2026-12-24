; [LLM-generated] Test generic bump-pointer / pool allocator inference
; (fast path + inlined block slow path + non-inlined block helper + wrapper +
; negative unguarded test). No hardcoded names, no clang attributes.
; RUN: opt -passes=cheri-infer-alloc-const -S %s -o - | FileCheck %s

declare ptr @malloc(i64)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)

; Pool layout:
;   off 0:  ptr last (cursor)
;   off 8:  ptr end  (= pool + size)
;   off 16: i64 max  (<= size - 128)
;   off 24..127: header fields (creator writes up to byte 128)
define ptr @make_arena(i64 %size) {
entry:
  %p = call ptr @malloc(i64 %size)
  %is_null = icmp eq ptr %p, null
  br i1 %is_null, label %fail, label %init

init:
  %hdr = getelementptr i8, ptr %p, i64 128
  store ptr %hdr, ptr %p, align 8
  %end = getelementptr i8, ptr %p, i64 %size
  %end_slot = getelementptr i8, ptr %p, i64 8
  store ptr %end, ptr %end_slot, align 8
  %sub = add i64 %size, -128
  %cmp_cap = icmp ult i64 %sub, 4095
  %max_val = select i1 %cmp_cap, i64 %sub, i64 4095
  %max_slot = getelementptr i8, ptr %p, i64 16
  store i64 %max_val, ptr %max_slot, align 8
  ; Write covering [120, 128) proves non-trapping size >= 128
  %tail = getelementptr i8, ptr %p, i64 120
  store i64 0, ptr %tail, align 8
  ret ptr %p

fail:
  ret ptr null
}

; CHECK: define "mem.span"="n=b1,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @arena_alloc(
define ptr @arena_alloc(ptr %pool, i64 %size) {
entry:
  %max_slot = getelementptr i8, ptr %pool, i64 16
  %max = load i64, ptr %max_slot, align 8
  %too_big = icmp ugt i64 %size, %max
  br i1 %too_big, label %large, label %small

small:
  %cur = load ptr, ptr %pool, align 8
  %cur_i = ptrtoint ptr %cur to i64
  %cur_a1 = add i64 %cur_i, 7
  %cur_a2 = and i64 %cur_a1, -8
  %aligned = inttoptr i64 %cur_a2 to ptr
  %end_slot = getelementptr i8, ptr %pool, i64 8
  %end = load ptr, ptr %end_slot, align 8
  %end_i = ptrtoint ptr %end to i64
  %aln_i = ptrtoint ptr %aligned to i64
  %rem = sub i64 %end_i, %aln_i
  %no_room = icmp ult i64 %rem, %size
  br i1 %no_room, label %slow, label %fast

fast:
  %next = getelementptr i8, ptr %aligned, i64 %size
  store ptr %next, ptr %pool, align 8
  br label %done

slow:
  %end2 = load ptr, ptr %end_slot, align 8
  %e2_i = ptrtoint ptr %end2 to i64
  %p_i = ptrtoint ptr %pool to i64
  %psize = sub i64 %e2_i, %p_i
  %blk = call ptr @malloc(i64 %psize)
  %bnull = icmp eq ptr %blk, null
  br i1 %bnull, label %done, label %slow_init

slow_init:
  %m0 = getelementptr i8, ptr %blk, i64 32
  %m_next = getelementptr i8, ptr %m0, i64 %size
  store ptr %m_next, ptr %blk, align 8
  br label %done

large:
  %lg = call ptr @malloc(i64 %size)
  br label %done

done:
  %res = phi ptr [ %aligned, %fast ], [ %m0, %slow_init ], [ null, %slow ], [ %lg, %large ]
  ret ptr %res
}

; Non-inlined slow block helper called under size <= pool->max
define internal ptr @arena_alloc_block_helper(ptr %pool, i64 %size) {
entry:
  %end_slot = getelementptr i8, ptr %pool, i64 8
  %end = load ptr, ptr %end_slot, align 8
  %e_i = ptrtoint ptr %end to i64
  %p_i = ptrtoint ptr %pool to i64
  %psize = sub i64 %e_i, %p_i
  %blk = call ptr @malloc(i64 %psize)
  %bnull = icmp eq ptr %blk, null
  br i1 %bnull, label %fail, label %init

init:
  %m0 = getelementptr i8, ptr %blk, i64 32
  %m_next = getelementptr i8, ptr %m0, i64 %size
  store ptr %m_next, ptr %blk, align 8
  ret ptr %m0

fail:
  ret ptr null
}

; CHECK: define "mem.span"="n=b1,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @arena_alloc_split(
define ptr @arena_alloc_split(ptr %pool, i64 %size) {
entry:
  %max_slot = getelementptr i8, ptr %pool, i64 16
  %max = load i64, ptr %max_slot, align 8
  %too_big = icmp ugt i64 %size, %max
  br i1 %too_big, label %large, label %small

small:
  %cur = load ptr, ptr %pool, align 8
  %end_slot = getelementptr i8, ptr %pool, i64 8
  %end = load ptr, ptr %end_slot, align 8
  %end_i = ptrtoint ptr %end to i64
  %cur_i = ptrtoint ptr %cur to i64
  %rem = sub i64 %end_i, %cur_i
  %no_room = icmp ult i64 %rem, %size
  br i1 %no_room, label %slow, label %fast

fast:
  %next = getelementptr i8, ptr %cur, i64 %size
  store ptr %next, ptr %pool, align 8
  br label %done

slow:
  %blk = call ptr @arena_alloc_block_helper(ptr %pool, i64 %size)
  br label %done

large:
  %lg = call ptr @malloc(i64 %size)
  br label %done

done:
  %res = phi ptr [ %cur, %fast ], [ %blk, %slow ], [ %lg, %large ]
  ret ptr %res
}

; Wrapper calling @arena_alloc is automatically inferred too.
; CHECK: define "mem.span"="n=b1,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @arena_calloc(
define ptr @arena_calloc(ptr %pool, i64 %size) {
entry:
  %p = call ptr @arena_alloc(ptr %pool, i64 %size)
  %n = icmp eq ptr %p, null
  br i1 %n, label %done, label %zero

zero:
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 %size, i1 false)
  br label %done

done:
  ret ptr %p
}

; Negative test: slow path has NO size <= pool->max guard -> must NOT infer!
; CHECK: define ptr @arena_alloc_unguarded(
define ptr @arena_alloc_unguarded(ptr %pool, i64 %size) {
entry:
  %end_slot = getelementptr i8, ptr %pool, i64 8
  %end = load ptr, ptr %end_slot, align 8
  %e_i = ptrtoint ptr %end to i64
  %p_i = ptrtoint ptr %pool to i64
  %psize = sub i64 %e_i, %p_i
  %blk = call ptr @malloc(i64 %psize)
  %bnull = icmp eq ptr %blk, null
  br i1 %bnull, label %fail, label %init

init:
  %m0 = getelementptr i8, ptr %blk, i64 32
  %m_next = getelementptr i8, ptr %m0, i64 %size
  store ptr %m_next, ptr %blk, align 8
  ret ptr %m0

fail:
  ret ptr null
}

; Caller proves constant-offset access on pool sub-allocation and rejects OOB.
define i32 @use_arena(ptr %pool) {
entry:
  %p = call ptr @arena_calloc(ptr %pool, i64 32)
  %ok_ptr = getelementptr i8, ptr %p, i64 28
  ; CHECK: %v1 = load i32, ptr %ok_ptr, align 4, !mem.alloc_inbounds !0
  %v1 = load i32, ptr %ok_ptr, align 4
  %oob_ptr = getelementptr i8, ptr %p, i64 30
  ; CHECK: %v2 = load i32, ptr %oob_ptr, align 4{{$}}
  %v2 = load i32, ptr %oob_ptr, align 4
  %sum = add i32 %v1, %v2
  ret i32 %sum
}

; [LLM-generated] Test bottom-up custom allocator inference, ABI span propagation,
; and standalone constant-size/constant-offset spatial safety proving.
; RUN: opt -passes=cheri-infer-alloc-const -cheri-infer-alloc-const-stats -S %s -o - 2>%t.stats | FileCheck %s
; RUN: FileCheck --check-prefix=STATS %s < %t.stats

declare ptr @malloc(i64)
declare ptr @calloc(i64, i64)
declare ptr @memalign(i64, i64)
declare i32 @posix_memalign(ptr, i64, i64)

@G = global [16 x i8] zeroinitializer

; 1. Direct malloc wrapper -> inferred n=b0
; CHECK: define "mem.span"="n=b0,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @wrap_malloc(i64 %n)
define ptr @wrap_malloc(i64 %n) {
entry:
  %p = call ptr @malloc(i64 %n)
  ret ptr %p
}

; 2. Transitive wrapper with null check & PHI -> inferred n=b0
; CHECK: define "mem.span"="n=b0,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @wrap_malloc2(i64 %n)
define ptr @wrap_malloc2(i64 %n) {
entry:
  %cmp = icmp eq i64 %n, 0
  br i1 %cmp, label %ret_null, label %do_alloc
do_alloc:
  %p = call ptr @wrap_malloc(i64 %n)
  br label %merge
ret_null:
  br label %merge
merge:
  %r = phi ptr [ %p, %do_alloc ], [ null, %ret_null ]
  ret ptr %r
}

; 3. Header-prepended allocator: malloc(n + 16), return p + 16 -> inferred n=b0
; CHECK: define "mem.span"="n=b0,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @wrap_header(i64 %n)
define ptr @wrap_header(i64 %n) {
entry:
  %sz = add nuw i64 %n, 16
  %p = call ptr @malloc(i64 %sz)
  %q = getelementptr i8, ptr %p, i64 16
  ret ptr %q
}

; 4. posix_memalign out-param wrapper -> inferred n=b1
; CHECK: define "mem.span"="n=b1,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @wrap_posix_memalign(i64 %align, i64 %sz)
define ptr @wrap_posix_memalign(i64 %align, i64 %sz) {
entry:
  %slot = alloca ptr, align 8
  %rc = call i32 @posix_memalign(ptr %slot, i64 %align, i64 %sz)
  %ok = icmp eq i32 %rc, 0
  br i1 %ok, label %good, label %bad
good:
  %p = load ptr, ptr %slot, align 8
  br label %done
bad:
  br label %done
done:
  %r = phi ptr [ %p, %good ], [ null, %bad ]
  ret ptr %r
}

; 5. calloc wrapper -> inferred len=a0*a1,unit=b
; CHECK: define "mem.span"="len=a0*a1,unit=b,esz=1,acc=rw,ornull,st=proved,org=alloc" ptr @wrap_calloc(i64 %n, i64 %esz)
define ptr @wrap_calloc(i64 %n, i64 %esz) {
entry:
  %p = call ptr @calloc(i64 %n, i64 %esz)
  ret ptr %p
}

; 6. Internal helper whose callers all pass >= 32 bytes -> inferred param c32
define internal i32 @helper_read(ptr %p) {
entry:
  ; CHECK-LABEL: define internal i32 @helper_read(ptr "mem.span"="n=c32,esz=1,acc=rw,st=proved,org=caller" %p)
  ; CHECK: %v1 = load i32, ptr %q1, align 4, !mem.alloc_inbounds !0
  %q1 = getelementptr i8, ptr %p, i64 28
  %v1 = load i32, ptr %q1, align 4
  ; Out-of-bounds (offset 30 + 4 = 34 > 32) must NOT be tagged!
  ; CHECK: %v2 = load i32, ptr %q2, align 4{{$}}
  %q2 = getelementptr i8, ptr %p, i64 30
  %v2 = load i32, ptr %q2, align 4
  %s = add i32 %v1, %v2
  ret i32 %s
}

define i32 @caller_all_sources() {
entry:
  ; Alloca: 16 bytes -> offset 12, size 4 is safe
  ; CHECK-LABEL: define i32 @caller_all_sources()
  %a = alloca [16 x i8], align 4
  %ap = getelementptr i8, ptr %a, i64 12
  ; CHECK: store i32 1, ptr %ap, align 4, !mem.alloc_inbounds !0
  store i32 1, ptr %ap, align 4

  ; Global: 16 bytes -> offset 8, size 4 is safe
  %gp = getelementptr i8, ptr @G, i64 8
  ; CHECK: %gv = load i32, ptr %gp, align 4, !mem.alloc_inbounds !0
  %gv = load i32, ptr %gp, align 4

  ; Inferred custom allocator: wrap_malloc2(32) -> offset 24, size 8 is safe
  %h1 = call ptr @wrap_malloc2(i64 32)
  %hp1 = getelementptr i8, ptr %h1, i64 24
  ; CHECK: store i64 7, ptr %hp1, align 8, !mem.alloc_inbounds !0
  store i64 7, ptr %hp1, align 8

  ; Inferred calloc wrapper: wrap_calloc(8, 4) = 32 bytes -> safe at offset 0
  %h2 = call ptr @wrap_calloc(i64 8, i64 4)
  ; CHECK: store i32 2, ptr %h2, align 4, !mem.alloc_inbounds !0
  store i32 2, ptr %h2, align 4

  ; Call internal helper with both 32-byte allocations
  %r1 = call i32 @helper_read(ptr %h1)
  %r2 = call i32 @helper_read(ptr %h2)
  %sum = add i32 %gv, %r1
  %sum2 = add i32 %sum, %r2
  ret i32 %sum2
}

; STATS: cheri-infer-alloc-const:
; STATS-SAME: alloc_funcs=5
; STATS-SAME: param_contracts=1
; STATS-SAME: proved_ls=6

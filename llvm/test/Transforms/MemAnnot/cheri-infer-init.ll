; [LLM-generated] RC-85: IR-level C/C++ initialization inference (cheri-infer-init).
; RUN: opt -S -passes=cheri-infer-init -cheri-infer-init-stats < %s 2>%t.err | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.err

target datalayout = "e-m:e-p:64:64-i64:64-n32:64-S128"

declare ptr @malloc(i64)
declare ptr @calloc(i64, i64)
declare ptr @_Znwm(i64)
declare void @llvm.memset.p0.i64(ptr writeonly, i8, i64, i1 immarg)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly, ptr noalias readonly, i64, i1 immarg)

; External declarations with imported org=sum facts.
declare void @ext_fill(ptr "mem.inits"="r=0:12,st=proved,org=sum")
declare i64 @ext_use_init(ptr "mem.span"="n=c1,esz=8,acc=r,nn,init=all,st=assumed,org=sum")

; 1. Straight-line struct out-param with padding gap (0:4 and 8:16).
; CHECK-LABEL: define void @fill_padded(ptr "mem.inits"="r=0:4+8:16,st=proved,org=infer" %p)
define void @fill_padded(ptr %p) {
  store i32 1, ptr %p
  %q = getelementptr inbounds i8, ptr %p, i64 8
  store i64 2, ptr %q
  ret void
}

; 2. Conditional branch: only 0:4 is written on BOTH paths; 8:16 is single-branch only.
; CHECK-LABEL: define void @fill_branch(ptr "mem.inits"="r=0:4,st=proved,org=infer" %p, i1 %c)
define void @fill_branch(ptr %p, i1 %c) {
entry:
  br i1 %c, label %then, label %else
then:
  store i32 1, ptr %p
  %q = getelementptr inbounds i8, ptr %p, i64 8
  store i64 2, ptr %q
  br label %done
else:
  store i32 3, ptr %p
  br label %done
done:
  ret void
}

; 3a. memset out-param init.
; CHECK-LABEL: define void @fill_memset(ptr "mem.inits"="r=0:24,st=proved,org=infer" %p)
define void @fill_memset(ptr %p) {
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 24, i1 false)
  ret void
}

; 3b. calloc return init.
; CHECK-LABEL: define "mem.inits"="r=0:32,st=proved,org=infer" ptr @make_calloc()
define ptr @make_calloc() {
  %p = call ptr @calloc(i64 4, i64 8)
  ret ptr %p
}

; 3c. malloc + stores return init.
; CHECK-LABEL: define "mem.inits"="r=0:12,st=proved,org=infer" ptr @make_malloc()
define ptr @make_malloc() {
  %p = call ptr @malloc(i64 16)
  store i64 7, ptr %p
  %q = getelementptr inbounds i8, ptr %p, i64 8
  store i32 8, ptr %q
  ret ptr %p
}

; 4a. Read-before-write (contiguous from 0 -> init=all, acc=r, nn).
; CHECK-LABEL: define i64 @read_prefix(ptr "mem.span"="n=c1,esz=8,acc=r,nn,init=all,st=assumed,org=infer" %p)
define i64 @read_prefix(ptr %p) {
  %v = load i64, ptr %p
  ret i64 %v
}

; 4b. Read-before-write at non-zero offset (gapped -> init=8:12, esz=12).
; CHECK-LABEL: define i32 @read_second_field(ptr "mem.span"="n=c1,esz=12,acc=r,nn,init=8:12,st=assumed,org=infer" %p)
define i32 @read_second_field(ptr %p) {
  %q = getelementptr inbounds i8, ptr %p, i64 8
  %v = load i32, ptr %q
  ret i32 %v
}

; 4c. Read-modify-write -> acc=rw, init=all, AND mem.inits.
; CHECK-LABEL: define void @inc_in_place(ptr "mem.inits"="r=0:8,st=proved,org=infer" "mem.span"="n=c1,esz=8,acc=rw,nn,init=all,st=assumed,org=infer" %p)
define void @inc_in_place(ptr %p) {
  %v = load i64, ptr %p
  %n = add i64 %v, 1
  store i64 %n, ptr %p
  ret void
}

; 4d. Write-before-read out-param -> NO init= requirement, only mem.inits.
; CHECK-LABEL: define i64 @write_then_read(ptr "mem.inits"="r=0:8,st=proved,org=infer" %p)
define i64 @write_then_read(ptr %p) {
  store i64 42, ptr %p
  %v = load i64, ptr %p
  ret i64 %v
}

; 4e. Conditional read (null-checked) -> init=all, NO nn.
; CHECK-LABEL: define i64 @read_if_nonnull(ptr "mem.span"="n=c1,esz=8,acc=r,init=all,st=assumed,org=infer" %p)
define i64 @read_if_nonnull(ptr %p) {
entry:
  %ok = icmp ne ptr %p, null
  br i1 %ok, label %do, label %ret0
do:
  %v = load i64, ptr %p
  ret i64 %v
ret0:
  ret i64 0
}

; 5a. Preserve existing rustc org=type span (even without init= for MaybeUninit).
; CHECK-LABEL: define i64 @keep_rustc_span(ptr "mem.span"="n=c1,esz=16,acc=r,nn,st=proved,org=type" %p)
define i64 @keep_rustc_span(ptr "mem.span"="n=c1,esz=16,acc=r,nn,st=proved,org=type" %p) {
  %v = load i64, ptr %p
  ret i64 %v
}

; 5b. Preserve existing rustc org=type mem.inits.
; CHECK-LABEL: define void @keep_rustc_inits(ptr "mem.inits"="r=0:4,st=proved,org=type" %p)
define void @keep_rustc_inits(ptr "mem.inits"="r=0:4,st=proved,org=type" %p) {
  store i64 1, ptr %p
  ret void
}

; 6. Cross-module org=sum propagation: ext_fill proves 0:12, so ext_use_init
;    (needing 0:8) is satisfied -> no init= required on %p, and mem.inits 0:12
;    is proved on %p.
; CHECK-LABEL: define i64 @fill_then_use_sum(ptr "mem.inits"="r=0:12,st=proved,org=infer" %p)
define i64 @fill_then_use_sum(ptr %p) {
  call void @ext_fill(ptr %p)
  %v = call i64 @ext_use_init(ptr %p)
  ret i64 %v
}

; 6b. Calling ext_use_init without prior fill propagates the init= requirement.
; CHECK-LABEL: define i64 @forward_use_sum(ptr "mem.span"="n=c1,esz=8,acc=r,nn,init=all,st=assumed,org=infer" %p)
define i64 @forward_use_sum(ptr %p) {
  %v = call i64 @ext_use_init(ptr %p)
  ret i64 %v
}

; 7. Symbolic memset out-param init (r=0:a1*1).
; CHECK-LABEL: define void @fill_sym_memset(ptr "mem.inits"="r=0:a1*1,st=proved,org=infer" %p, i64 %n)
define void @fill_sym_memset(ptr %p, i64 %n) {
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 %n, i1 false)
  ret void
}

; 8. Simple counted loop init (r=0:a1*4).
; CHECK-LABEL: define void @fill_loop_i32(ptr "mem.inits"="r=0:a1*4,st=proved,org=infer" %p, i64 %n)
define void @fill_loop_i32(ptr %p, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %q = getelementptr inbounds i32, ptr %p, i64 %i
  store i32 0, ptr %q
  %next = add nuw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; 9. Conditional-on-success out-param init (when=ret:i32==0).
; CHECK-LABEL: define i32 @fill_on_ok(ptr "mem.inits"="r=0:8,when=ret:i32==0,st=proved,org=infer" %out, i1 %fail)
define i32 @fill_on_ok(ptr %out, i1 %fail) {
entry:
  br i1 %fail, label %err, label %ok
err:
  br label %done
ok:
  store i64 42, ptr %out
  br label %done
done:
  %r = phi i32 [ -1, %err ], [ 0, %ok ]
  ret i32 %r
}

; 10. NULL-checked malloc return init (when=ret:i64!=0).
; CHECK-LABEL: define "mem.inits"="r=0:8,when=ret:i64!=0,st=proved,org=infer" ptr @make_malloc_checked()
define ptr @make_malloc_checked() {
entry:
  %p = call ptr @malloc(i64 8)
  %is_null = icmp eq ptr %p, null
  br i1 %is_null, label %done, label %init
init:
  store i64 99, ptr %p
  br label %done
done:
  %r = phi ptr [ null, %entry ], [ %p, %init ]
  ret ptr %r
}

; 11. C++ operator new (_Znwm) return init (unconditional).
; CHECK-LABEL: define "mem.inits"="r=0:16,st=proved,org=infer" ptr @make_cpp_new()
define ptr @make_cpp_new() {
  %p = call ptr @_Znwm(i64 16)
  store i64 1, ptr %p
  %q = getelementptr inbounds i8, ptr %p, i64 8
  store i64 2, ptr %q
  ret ptr %p
}

; 12. memcpy from initialized local alloca.
; CHECK-LABEL: define void @fill_from_alloca(ptr "mem.inits"="r=0:8,st=proved,org=infer" %dst)
define void @fill_from_alloca(ptr %dst) {
  %tmp = alloca i64
  store i64 123, ptr %tmp
  call void @llvm.memcpy.p0.p0.i64(ptr %dst, ptr %tmp, i64 8, i1 false)
  ret void
}

; 13a. Augment inferred spatial SpanRel (len=a1) with init=all when read before write.
; CHECK-LABEL: define i8 @aug_len_span_read(ptr "mem.span"="len=a1,unit=b,esz=1,acc=rw,init=all,st=assumed,org=infer" %p, i64 %n)
define i8 @aug_len_span_read(ptr "mem.span"="len=a1,unit=b,esz=1,acc=rw,st=assumed,org=infer" %p, i64 %n) {
  %v = load i8, ptr %p
  ret i8 %v
}

; 13b. Do NOT add init=all to an inferred write-only (acc=w) SpanRel.
; CHECK-LABEL: define void @keep_len_span_writeonly(ptr "mem.inits"="r=0:1,st=proved,org=infer" "mem.span"="len=a1,unit=b,esz=1,acc=w,st=assumed,org=infer" %p, i64 %n)
define void @keep_len_span_writeonly(ptr "mem.span"="len=a1,unit=b,esz=1,acc=w,st=assumed,org=infer" %p, i64 %n) {
  store i8 0, ptr %p
  ret void
}

; STATS: cheri-infer-init: param-inits=11 ret-inits=4 param-span-init=6

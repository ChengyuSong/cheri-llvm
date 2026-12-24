; [LLM-generated] Test opaque-pointer-safe struct-field contract inference
; (constant-size pointer fields + (ptr, len) and (ptr, end) field pairs),
; caller->parameter "mem.fields" propagation, standalone !mem.alloc_inbounds
; proving on loaded field pointers, and downstream cheri-infer-bounds-checks
; match_field_pair consumption.
; RUN: opt -passes=cheri-infer-alloc-const -S %s -o - | FileCheck %s
; RUN: opt -passes=cheri-infer-alloc-const,cheri-infer-bounds-checks -cheri-infer-bounds-stats -disable-output %s 2>&1 | FileCheck %s --check-prefix=IBC

declare ptr @malloc(i64)
declare void @abort()

; 1. Constant-size pointer field on a local struct propagated to callee.
; CHECK: define internal i32 @read_const_field(ptr "mem.fields"="p=0,n=c64,esz=1,acc=rw,st=proved,org=caller" "mem.span"="n=c16,esz=1,acc=rw,st=proved,org=caller" %s)
define internal i32 @read_const_field(ptr %s) {
entry:
  %buf = load ptr, ptr %s, align 8
  %p1 = getelementptr i8, ptr %buf, i64 60
  ; CHECK: %v1 = load i32, ptr %p1, align 4, !mem.alloc_inbounds !{{[0-9]+}}
  %v1 = load i32, ptr %p1, align 4
  %p2 = getelementptr i8, ptr %buf, i64 62
  ; CHECK: %v2 = load i32, ptr %p2, align 4{{$}}
  %v2 = load i32, ptr %p2, align 4
  %r = add i32 %v1, %v2
  ret i32 %r
}

define i32 @caller_const_field() {
entry:
  %s = alloca [16 x i8], align 8
  %b = call ptr @malloc(i64 64)
  store ptr %b, ptr %s, align 8
  %r = call i32 @read_const_field(ptr %s)
  ret i32 %r
}

; 2. (ptr, len) field pair inferred from caller and consumed by
;    cheri-infer-bounds-checks in callee (which only reads s->data and s->len).
; CHECK: define internal i32 @read_vec(ptr "mem.fields"="p=0,n=@8,esz=4,acc=rw,st=proved,org=caller" "mem.span"="n=c16,esz=1,acc=rw,st=proved,org=caller" %s, i64 %i)
; IBC: cheri-infer-bounds-checks: {{.*}} matched=1 {{.*}} match_field_pair=1
define internal i32 @read_vec(ptr %s, i64 %i) {
entry:
  %data = load ptr, ptr %s, align 8
  %len_slot = getelementptr i8, ptr %s, i64 8
  %len = load i64, ptr %len_slot, align 8
  %ok = icmp ult i64 %i, %len
  br i1 %ok, label %in, label %oob

in:
  %ep = getelementptr i32, ptr %data, i64 %i
  %v = load i32, ptr %ep, align 4
  ret i32 %v

oob:
  call void @abort()
  unreachable
}

define i32 @caller_vec(i64 %n, i64 %i) {
entry:
  %s = alloca [16 x i8], align 8
  %bytes = mul nuw i64 %n, 4
  %d = call ptr @malloc(i64 %bytes)
  store ptr %d, ptr %s, align 8
  %len_slot = getelementptr i8, ptr %s, i64 8
  store i64 %n, ptr %len_slot, align 8
  %r = call i32 @read_vec(ptr %s, i64 %i)
  ret i32 %r
}

; 3. (ptr, end) field pair inferred from caller and propagated to callee.
; CHECK: define internal ptr @read_span_end(ptr "mem.fields"="p=0,e=@8,esz=1,acc=rw,st=proved,org=caller" "mem.span"="n=c16,esz=1,acc=rw,st=proved,org=caller" %s)
define internal ptr @read_span_end(ptr %s) {
entry:
  %p = load ptr, ptr %s, align 8
  ret ptr %p
}

define ptr @caller_end(i64 %sz) {
entry:
  %s = alloca [16 x i8], align 8
  %d = call ptr @malloc(i64 %sz)
  %e = getelementptr i8, ptr %d, i64 %sz
  store ptr %d, ptr %s, align 8
  %e_slot = getelementptr i8, ptr %s, i64 8
  store ptr %e, ptr %e_slot, align 8
  %r = call ptr @read_span_end(ptr %s)
  ret ptr %r
}

; 4. Negative test: unproved pointer stored into field -> NO mem.fields!
; CHECK: define internal i32 @read_unproved(ptr "mem.span"="n=c16,esz=1,acc=rw,st=proved,org=caller" %s)
define internal i32 @read_unproved(ptr %s) {
entry:
  %p = load ptr, ptr %s, align 8
  ; CHECK: %v = load i32, ptr %p, align 4{{$}}
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @caller_unproved(ptr %unknown) {
entry:
  %s = alloca [16 x i8], align 8
  store ptr %unknown, ptr %s, align 8
  %r = call i32 @read_unproved(ptr %s)
  ret i32 %r
}

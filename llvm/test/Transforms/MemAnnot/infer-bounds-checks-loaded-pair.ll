; [LLM-generated] C bounds recognizer, round 5: loaded (data, size) pairs of
; one object (strength loaded_pair 10 -> kind 655872): span, string_view,
; string with its SSO select. The fact i < n is proved by the compare; that n
; counts data's elements is the class invariant, assumed and switchable
; (-cheri-infer-bounds-loaded-pair).
; [LLM-generated] Round 8: the RUN lines turn on the assumption switches
; (off by default since round 8) to keep testing them as experiments;
; infer-bounds-checks-proven-only.ll covers the defaults.
; RUN: opt -S -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-inclusive=false -cheri-infer-bounds-stats < %s 2>%t.stats | FileCheck %s
; RUN: FileCheck %s --check-prefix=STATS < %t.stats
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-inclusive=false -cheri-infer-bounds-loaded-pair=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-inclusive=false -cheri-infer-narrow < %s | FileCheck %s --check-prefix=NARROW
; Without the in-range carrier these four have no place for the marker.
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-infer-bounds-used-param -cheri-infer-bounds-check-range -cheri-infer-bounds-deref-param -cheri-infer-bounds-loaded-pair -cheri-infer-bounds-ptr-diff-fields -cheri-infer-bounds-range-order -cheri-infer-bounds-unpaired=false -cheri-infer-bounds-inclusive=false -cheri-infer-bounds-ok-carrier=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=NOOK
; NOOK: matched=4 {{.*}} labeled_call=0 labeled_fact=0 {{.*}} no_carrier=4

; STATS: matched=4 {{.*}} match_loaded_pair=4
; STATS-SAME: loaded_select=1 loaded_written=1 labeled_ok=4
; OFF: matched=0
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare void @llvm.trap() noreturn
declare void @abort() noreturn

; std::span<int>: data at +0, size at +16.
; CHECK-LABEL: define i32 @span_index(
; The data pointer is loaded after the check: the marker is an llvm.mem.fact
; at the first guard of the in-range region; the trap path is untouched.
; CHECK:       bad:
; CHECK-NEXT:    call addrspace(200) void @llvm.trap(){{$}}
; CHECK:         %d = load ptr addrspace(200), ptr addrspace(200) %s
; CHECK-NEXT:    call addrspace(200) void @llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %d, i64 %n, i64 4, i64 {{[0-9]+}}, i64 655872) ]
; CHECK:         %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %d, i64 %i, !mem.guard
; NARROW-LABEL: define i32 @span_index(
; NARROW:         %c = icmp ult i64 %i, %n
; NARROW:         lshr i64 {{%.*}}, 2
; NARROW:         shl nuw i64 %n, 2
; NARROW:         @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %d,
; NARROW:         call addrspace(200) void @llvm.trap()
define i32 @span_index(ptr addrspace(200) %s, i64 %i) {
entry:
  %np = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %n = load i64, ptr addrspace(200) %np
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %d, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; std::string::at: long (heap pointer at +16, size at +8) or short (inline
; buffer at +1, size in the first byte >> 1), one condition for both selects.
; CHECK-LABEL: define i8 @sso_at(
; CHECK:         "mem.check"(ptr addrspace(200) %data, i64 %size, i64 1, i64 {{[0-9]+}}, i64 655872)
; CHECK:         %p = getelementptr inbounds nuw i8, ptr addrspace(200) %data, i64 %i, !mem.guard
define i8 @sso_at(ptr addrspace(200) %s, i64 %i) {
entry:
  %b0 = load i8, ptr addrspace(200) %s
  %long = trunc i8 %b0 to i1
  %lsp = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 8
  %lsize = load i64, ptr addrspace(200) %lsp
  %sh = lshr i8 %b0, 1
  %ssize = zext nneg i8 %sh to i64
  %size = select i1 %long, i64 %lsize, i64 %ssize
  %c = icmp ult i64 %i, %size
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %ldp = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %ldata = load ptr addrspace(200), ptr addrspace(200) %ldp
  %sdata = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 1
  %data = select i1 %long, ptr addrspace(200) %ldata, ptr addrspace(200) %sdata
  %p = getelementptr inbounds nuw i8, ptr addrspace(200) %data, i64 %i
  %x = load i8, ptr addrspace(200) %p
  ret i8 %x
}

; struct { int n; char buf[]; }: in-object buffer with a loaded count.
; CHECK-LABEL: define void @inobj(
; CHECK:         "mem.check"(ptr addrspace(200) %buf, i32 %n, i64 1, i64 {{[0-9]+}}, i64 655872)
define void @inobj(ptr addrspace(200) %s, i32 %i) {
entry:
  %n = load i32, ptr addrspace(200) %s
  %c = icmp ult i32 %i, %n
  br i1 %c, label %ok, label %out
ok:
  %buf = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 4
  %x = zext i32 %i to i64
  %p = getelementptr inbounds i8, ptr addrspace(200) %buf, i64 %x
  store i8 0, ptr addrspace(200) %p
  br label %out
out:
  ret void
}

; string_view::operator[] (i8).
; CHECK-LABEL: define i8 @sv_index(
; CHECK:         "mem.check"(ptr addrspace(200) %d, i64 %n, i64 1, i64 {{[0-9]+}}, i64 655872)
define i8 @sv_index(ptr addrspace(200) %s, i64 %i) {
entry:
  %np = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %n = load i64, ptr addrspace(200) %np
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %p = getelementptr inbounds nuw i8, ptr addrspace(200) %d, i64 %i
  %x = load i8, ptr addrspace(200) %p
  ret i8 %x
}

; Refused: the size comes from another object.
; CHECK-LABEL: define i32 @size_other_object(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @size_other_object(ptr addrspace(200) %s, ptr addrspace(200) %t, i64 %i) {
entry:
  %np = getelementptr inbounds nuw i8, ptr addrspace(200) %t, i64 16
  %n = load i64, ptr addrspace(200) %np
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %d, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; Refused: string::operator[] allows i == size (i <= n); n + 1 may wrap.
; CHECK-LABEL: define i8 @non_strict(
; CHECK-NOT:     mem.check
; CHECK:         ret i8
define i8 @non_strict(ptr addrspace(200) %s, i64 %i) {
entry:
  %np = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %n = load i64, ptr addrspace(200) %np
  %c = icmp ugt i64 %i, %n
  br i1 %c, label %bad, label %ok
bad:
  call void @llvm.trap()
  unreachable
ok:
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %p = getelementptr inbounds nuw i8, ptr addrspace(200) %d, i64 %i
  %x = load i8, ptr addrspace(200) %p
  ret i8 %x
}

; Refused: data select and size select on different conditions.
; CHECK-LABEL: define i8 @sso_mixed(
; CHECK-NOT:     mem.check
; CHECK:         ret i8
define i8 @sso_mixed(ptr addrspace(200) %s, i1 %other, i64 %i) {
entry:
  %b0 = load i8, ptr addrspace(200) %s
  %long = trunc i8 %b0 to i1
  %lsp = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 8
  %lsize = load i64, ptr addrspace(200) %lsp
  %sh = lshr i8 %b0, 1
  %ssize = zext nneg i8 %sh to i64
  %size = select i1 %other, i64 %lsize, i64 %ssize
  %c = icmp ult i64 %i, %size
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %ldp = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %ldata = load ptr addrspace(200), ptr addrspace(200) %ldp
  %sdata = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 1
  %data = select i1 %long, ptr addrspace(200) %ldata, ptr addrspace(200) %sdata
  %p = getelementptr inbounds nuw i8, ptr addrspace(200) %data, i64 %i
  %x = load i8, ptr addrspace(200) %p
  ret i8 %x
}

; Refused: a select data pointer with a plain (long-only) size.
; CHECK-LABEL: define i8 @sso_one_arm(
; CHECK-NOT:     mem.check
; CHECK:         ret i8
define i8 @sso_one_arm(ptr addrspace(200) %s, i64 %i) {
entry:
  %b0 = load i8, ptr addrspace(200) %s
  %long = trunc i8 %b0 to i1
  %lsp = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 8
  %lsize = load i64, ptr addrspace(200) %lsp
  %c = icmp ult i64 %i, %lsize
  br i1 %c, label %ok, label %bad
bad:
  call void @abort()
  unreachable
ok:
  %ldp = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %ldata = load ptr addrspace(200), ptr addrspace(200) %ldp
  %sdata = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 1
  %data = select i1 %long, ptr addrspace(200) %ldata, ptr addrspace(200) %sdata
  %p = getelementptr inbounds nuw i8, ptr addrspace(200) %data, i64 %i
  %x = load i8, ptr addrspace(200) %p
  ret i8 %x
}

; Refused: a volatile size load.
; CHECK-LABEL: define i32 @volatile_size(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @volatile_size(ptr addrspace(200) %s, i64 %i) {
entry:
  %np = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  %n = load volatile i64, ptr addrspace(200) %np
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %d, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; Refused: this function writes the size field itself (left to field_pair).
; CHECK-LABEL: define i32 @size_written(
; CHECK-NOT:     mem.check
; CHECK:         ret i32
define i32 @size_written(ptr addrspace(200) %s, i64 %i, i64 %x0) {
entry:
  %np = getelementptr inbounds nuw i8, ptr addrspace(200) %s, i64 16
  store i64 %x0, ptr addrspace(200) %np
  %n = load i64, ptr addrspace(200) %np
  %c = icmp ult i64 %i, %n
  br i1 %c, label %ok, label %bad
bad:
  call void @llvm.trap()
  unreachable
ok:
  %d = load ptr addrspace(200), ptr addrspace(200) %s
  %p = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) %d, i64 %i
  %x = load i32, ptr addrspace(200) %p
  ret i32 %x
}

; [LLM-generated] RC-64: source SAFETY claims at call sites (rustc writes an
; assumed "mem.span" plus "mem.claim.src" on the argument). cheri-safety-claims
; proves a claim only from the caller's PROVED facts (parameter span or
; dereferenceable, own stack/global object, proved return fact); an assumed
; fact never proves one. An unproven claim stays assumed, is reported, and its
; argument goes through llvm.mem.claim(Param|Untrusted), which the late CHERI
; lowering narrows.
; RUN: opt -passes=cheri-safety-claims -S %s 2>%t.warn | FileCheck %s
; RUN: FileCheck --check-prefix=WARN %s < %t.warn
; RUN: opt -passes=cheri-safety-claims -cheri-safety-claims-show-lib -disable-output %s 2>&1 | FileCheck --check-prefix=SHOWLIB %s
; RUN: opt -passes=cheri-safety-claims -cheri-invalidate-stats-out=%t.stats -cheri-safety-claims-quiet -disable-output %s
; RUN: FileCheck --check-prefix=STATS %s < %t.stats
; RUN: not opt -passes=cheri-safety-claims -cheri-safety-claims=error -disable-output %s 2>&1 | FileCheck --check-prefix=ERR %s
; RUN: opt -passes=cheri-safety-claims,cheri-bounds-lowering -S %s 2>/dev/null | FileCheck --check-prefix=LOW %s
target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

declare i64 @sum_raw(ptr addrspace(200), i64) addrspace(200)
declare void @c_reg(ptr addrspace(200)) addrspace(200)
declare i64 @c_strlen(ptr addrspace(200)) addrspace(200)
declare noundef "mem.span"="n=c4,esz=8,acc=r,nn,al=8,st=proved,org=type" ptr addrspace(200) @mk() addrspace(200)

@g = addrspace(200) global [2 x i64] zeroinitializer, align 8

; A Rust &[u64] passed on as (ptr, len): the caller's proved span covers it.
; CHECK-LABEL: @from_slice(
; CHECK: call {{.*}}@sum_raw(ptr addrspace(200) "mem.claim.proof"="param" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=proved,org=src" %p, i64 %n)
define i64 @from_slice(ptr addrspace(200) noundef nonnull align 8 "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=proved,org=type" %p, i64 noundef %n) addrspace(200) {
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %p, i64 %n)
  ret i64 %r
}

; A raw pointer with no proved fact: unproven, claimed for the late lowering.
; CHECK-LABEL: @raw(
; CHECK: %[[B:.*]] = mul i64 %n, 8
; CHECK: %[[C:.*]] = call {{.*}}@llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %[[B]], i64 265)
; CHECK: call {{.*}}@sum_raw(ptr addrspace(200) "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" %[[C]], i64 %n)
; LOW-LABEL: @raw(
; LOW: call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %p,
define i64 @raw(ptr addrspace(200) %p, i64 %n) addrspace(200) {
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %p, i64 %n)
  ret i64 %r
}

; The caller's own claim is assumed: it does not prove the callee's (no
; circular proofs).
; CHECK-LABEL: @chained(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define i64 @chained(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" %p, i64 %n) addrspace(200) {
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %p, i64 %n)
  ret i64 %r
}

; Own stack and global objects: a constant count that fits is proved, one that
; does not is not.
; CHECK-LABEL: @stack(
; CHECK: call {{.*}}@sum_raw(ptr addrspace(200) "mem.claim.proof"="alloc" {{.*}}st=proved{{.*}} %a, i64 4)
; CHECK: call {{.*}}@sum_raw(ptr addrspace(200) "mem.claim.proof"="alloc" {{.*}}st=proved{{.*}} @g, i64 2)
; CHECK: %[[C2:.*]] = call {{.*}}@llvm.mem.claim.p200(ptr addrspace(200) %a, i64 40, i64 265)
; CHECK: call {{.*}}@sum_raw({{.*}}st=assumed{{.*}} %[[C2]], i64 5)
define i64 @stack() addrspace(200) {
  %a = alloca [4 x i64], align 8, addrspace(200)
  %r1 = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %a, i64 4)
  %r2 = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" @g, i64 2)
  %r3 = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %a, i64 5)
  %s = add i64 %r1, %r2
  %t = add i64 %s, %r3
  ret i64 %t
}

; A Rust &u32 (dereferenceable, proved by the type) and a proved return fact.
; CHECK-LABEL: @refs(
; CHECK: call {{.*}}@c_reg(ptr addrspace(200) "mem.claim.proof"="param" {{.*}}st=proved{{.*}} %x)
; CHECK: call {{.*}}@sum_raw(ptr addrspace(200) "mem.claim.proof"="ret" {{.*}}st=proved{{.*}} %m, i64 3)
define i64 @refs(ptr addrspace(200) noundef nonnull align 4 dereferenceable(4) %x) addrspace(200) {
  call void @c_reg(ptr addrspace(200) "mem.span"="n=c1,esz=4,acc=r,nn,al=4,st=assumed,org=src" "mem.claim.src"="valid_ref(x) of c_reg at lib.rs:2:1" %x)
  %m = call ptr addrspace(200) @mk()
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %m, i64 3)
  ret i64 %r
}

; A C string claim on a raw pointer: no extent to narrow to; its first byte is
; checked against the capability (Param|Untrusted|CheckOnly = 2313), and the
; late lowering traps on failure without changing the pointer.
; CHECK-LABEL: @cstr(
; CHECK: %[[S:.*]] = call {{.*}}@llvm.mem.claim.p200(ptr addrspace(200) %s, i64 1, i64 2313)
; CHECK: call {{.*}}@c_strlen({{.*}} %[[S]])
; LOW-LABEL: @cstr(
; LOW: call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %s)
; LOW: call {{.*}}@llvm.trap()
; LOW-NOT: @llvm.cheri.cap.bounds.set
; LOW: call {{.*}}@c_strlen({{.*}} %s)
define i64 @cstr(ptr addrspace(200) %s) addrspace(200) {
  %r = call i64 @c_strlen(ptr addrspace(200) "mem.span"="n=z,esz=1,acc=r,nn,st=assumed,org=src" "mem.claim.src"="valid_cstr(s) of c_strlen at lib.rs:3:1" %s)
  ret i64 %r
}

; A callee that returns a pointer derived from the argument (ptr::add): the
; claim is checked, not narrowed, so the result keeps the object's bounds. The
; call is inside the standard library's own code ("mem.claim.lib"): counted
; and enforced, reported only with -cheri-safety-claims-show-lib.
; CHECK-LABEL: @retptr(
; CHECK: %[[R:.*]] = call {{.*}}@llvm.mem.claim.p200(ptr addrspace(200) %p, i64 %{{.*}}, i64 2313)
; LOW-LABEL: @retptr(
; LOW: call {{.*}}@llvm.trap()
; LOW-NOT: @llvm.cheri.cap.bounds.set
; LOW: call {{.*}}@padd(ptr addrspace(200) {{.*}}%p, i64 %n)
declare ptr addrspace(200) @padd(ptr addrspace(200), i64) addrspace(200)
define ptr addrspace(200) @retptr(ptr addrspace(200) %p, i64 %n) addrspace(200) {
  %r = call ptr addrspace(200) @padd(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(self, count) of add at ptr.rs:1:1" "mem.claim.lib" %p, i64 %n)
  ret ptr addrspace(200) %r
}

; A debug build spills the caller's &[u64] into stack slots and reloads it at
; the call: a slot with exactly one store (entry block, before the load) passes
; the parameter's proved span through. A slot written twice does not.
; CHECK-LABEL: @o0_slice(
; CHECK: call {{.*}}@sum_raw(ptr addrspace(200) "mem.claim.proof"="param" {{.*}}st=proved{{.*}} %p1, i64 %n1)
define i64 @o0_slice(ptr addrspace(200) noundef nonnull align 8 "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=proved,org=type" %p, i64 noundef %n) addrspace(200) {
  %slot = alloca { ptr addrspace(200), i64 }, align 16, addrspace(200)
  store ptr addrspace(200) %p, ptr addrspace(200) %slot, align 16
  %lp = getelementptr inbounds i8, ptr addrspace(200) %slot, i64 16
  store i64 %n, ptr addrspace(200) %lp, align 8
  br label %b
b:
  %p1 = load ptr addrspace(200), ptr addrspace(200) %slot, align 16
  %n1 = load i64, ptr addrspace(200) %lp, align 8
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %p1, i64 %n1)
  ret i64 %r
}

; CHECK-LABEL: @o0_two_stores(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p1,
define i64 @o0_two_stores(ptr addrspace(200) noundef nonnull align 8 "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=proved,org=type" %p, i64 noundef %n, ptr addrspace(200) %q) addrspace(200) {
  %slot = alloca ptr addrspace(200), align 16, addrspace(200)
  store ptr addrspace(200) %p, ptr addrspace(200) %slot, align 16
  store ptr addrspace(200) %q, ptr addrspace(200) %slot, align 16
  %p1 = load ptr addrspace(200), ptr addrspace(200) %slot, align 16
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %p1, i64 %n)
  ret i64 %r
}

; Mangled callers are shown demangled; a legacy Rust symbol loses its hash.
; CHECK-LABEL: @_ZN5crate4user8from_raw17h0123456789abcdefE(
; CHECK: @llvm.mem.claim.p200(ptr addrspace(200) %p,
define i64 @_ZN5crate4user8from_raw17h0123456789abcdefE(ptr addrspace(200) %p, i64 %n) addrspace(200) {
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %p, i64 %n)
  ret i64 %r
}

; CHECK-LABEL: @_Z7cpp_rawPvl(
define i64 @_Z7cpp_rawPvl(ptr addrspace(200) %p, i64 %n) addrspace(200) {
  %r = call i64 @sum_raw(ptr addrspace(200) "mem.span"="n=a1,esz=8,acc=r,nn,al=8,st=assumed,org=src" "mem.claim.src"="valid_slice(p, n) of sum_raw at lib.rs:1:1" %p, i64 %n)
  ret i64 %r
}

; WARN: warning: SAFETY claim valid_slice(p, n) of sum_raw at lib.rs:1:1 is not proved at the call in 'raw'; enforced by a bounds narrow
; WARN: warning: SAFETY claim valid_slice(p, n) of sum_raw at lib.rs:1:1 is not proved at the call in 'chained'; enforced by a bounds narrow
; WARN: warning: SAFETY claim valid_slice(p, n) of sum_raw at lib.rs:1:1 is not proved at the call in 'stack'; enforced by a bounds narrow
; WARN: warning: SAFETY claim valid_cstr(s) of c_strlen at lib.rs:3:1 is not proved at the call in 'cstr'; enforced by a bounds check
; WARN-NOT: 'retptr'
; WARN: warning: SAFETY claim valid_slice(p, n) of sum_raw at lib.rs:1:1 is not proved at the call in 'o0_two_stores'; enforced by a bounds narrow
; WARN: warning: SAFETY claim valid_slice(p, n) of sum_raw at lib.rs:1:1 is not proved at the call in 'crate::user::from_raw'; enforced by a bounds narrow
; WARN: warning: SAFETY claim valid_slice(p, n) of sum_raw at lib.rs:1:1 is not proved at the call in 'cpp_raw(void*, long)'; enforced by a bounds narrow
; SHOWLIB: warning: SAFETY claim valid_slice(self, count) of add at ptr.rs:1:1 is not proved at the call in 'retptr'; enforced by a bounds check
; STATS: cheri-safety-claims: {{.*}} claims=14 proved=6 unproven=8 proved_param=3 proved_alloc=2 proved_ret=1 narrowed=6 checked=2 unenforced=0 unproven_lib=1
; ERR: error: SAFETY claim valid_slice(p, n) of sum_raw

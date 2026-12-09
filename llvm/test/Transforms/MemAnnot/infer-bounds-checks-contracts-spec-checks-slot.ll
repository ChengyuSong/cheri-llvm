; [LLM-generated] RC-45: slot specs under -cheri-contract-spec-checks. Every
; write that may change the slot is a store proven end-paired with e, a store
; checked at run time before it, or a write shadowed by a later store to the
; slot on every path to a return or a load of the slot; otherwise the slot is
; dropped (neither assumed nor used):
; - dec: the stored cursor is proven (under dec's entry-checked pair): no
;   store check; main's reload of the out-param is paired;
; - decbad stores end + 1: checked before the store (traps at run time);
; - dec2: two slots of one type, each store may write the other slot: a
;   check against the other slot's end when the two addresses are equal;
; - decdrop: a call may write *nxt after the store and before the return:
;   dropped (reported);
; - decshadow: the call's write is shadowed by the store after it.
; REQUIRES: asserts
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=EC
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %s 2>&1 | FileCheck %s --check-prefix=CHK
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks < %s | FileCheck %s --check-prefix=IR

; EC: spec_slots=5 spec_slots_checked=1
; EC-SAME: spec_pairs_rt=5 spec_slots_rt=4 spec_slot_stores_rt=3 spec_dropped=1
; EC-DAG: cheri-contract-spec: slot _Z3decPKhS0_PS0_(2, 1, esz=1): body checked -> checked
; EC-DAG: cheri-contract-spec: slot _Z6decbadPKhS0_PS0_(2, 1, esz=1): body not shown -> checked at run time (1 store check(s))
; EC-DAG: cheri-contract-spec: slot _Z4dec2PKhS0_PS0_PhS2_PS2_(2, 1, esz=1): body not shown -> checked at run time (1 store check(s))
; EC-DAG: cheri-contract-spec: slot _Z4dec2PKhS0_PS0_PhS2_PS2_(5, 4, esz=1): body not shown -> checked at run time (1 store check(s))
; EC-DAG: cheri-contract-spec: slot _Z9decshadowPKhS0_PS0_(2, 1, esz=1): body not shown -> checked at run time (0 store check(s))
; EC-DAG: cheri-contract-spec: dropped (no run-time check) slot _Z7decdropPKhS0_PS0_: another write may change it: _Z7decdropPKhS0_PS0_ [entry] (call ext), then a return
; EC-DAG: cheri-infer: _Z3decPKhS0_PS0_: {{.*}} -> match used_param
; EC-DAG: cheri-infer: main: {{.*}} -> match used_param
; EC: spec_rt_entry_fns=4 spec_rt_entry_pairs=5 spec_rt_store=3 spec_rt_sso=0

; CHK: spec_slots=6 spec_slots_checked=0
; CHK-DAG: cheri-infer: _Z3decPKhS0_PS0_: {{.*}} -> match unpaired
; CHK-DAG: cheri-infer: main: {{.*}} -> match unpaired

; IR-LABEL: define i32 @_Z6decbadPKhS0_PS0_(
; IR:         %e1 = getelementptr i8, ptr addrspace(200) %end, i64 1
; IR-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %e1)
; IR:         call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %end)
; IR:         br i1 {{.*}}, label %cheri.spec.trap, label %[[ST:.*]], !prof
; IR:       cheri.spec.trap:
; IR-NEXT:    call {{.*}}void @llvm.trap()
; IR-NEXT:    unreachable
; IR:       [[ST]]:
; IR-NEXT:    store ptr addrspace(200) %e1, ptr addrspace(200) %nxt
; IR-LABEL: define i32 @_Z4dec2PKhS0_PS0_PhS2_PS2_(
; IR:         [[AN:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %nxt)
; IR-NEXT:    [[AT:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %tonxt)
; IR-NEXT:    [[NE:%.*]] = icmp ne i64 [[AN]], [[AT]]
; IR-NEXT:    %cheri.spec.slot.ok{{.*}} = or i1 [[NE]], %cheri.spec.pair.ok
; IR:         store ptr addrspace(200) %frm, ptr addrspace(200) %nxt
; IR-LABEL: define i32 @_Z7decdropPKhS0_PS0_(
; IR-NOT:     cheri.spec.slot
; IR:         store ptr addrspace(200) %frm, ptr addrspace(200) %nxt
; IR-LABEL: define i32 @_Z9decshadowPKhS0_PS0_(
; IR:         call {{.*}}void @ext(
; IR-NEXT:    store ptr addrspace(200) %frm, ptr addrspace(200) %nxt

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [307 x i8] c"cheri.spec v1\0Afn dec(unsigned char const*, unsigned char const*, unsigned char const**) args=3\0Apair 0 1 1\0Aslot 2 1 1\0Afn decbad(...) args=3\0Aslot 2 1 1\0Afn dec2(...) args=6\0Apair 0 1 1\0Apair 3 4 1\0Aslot 2 1 1\0Aslot 5 4 1\0Afn decdrop(...) args=3\0Apair 0 1 1\0Aslot 2 1 1\0Afn decshadow(...) args=3\0Apair 0 1 1\0Aslot 2 1 1\0A\00", section "llvm.metadata"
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

; dec2: two slots of one type; each store may write the other slot (the
; pointers may alias): checked where the addresses are equal
define i32 @_Z4dec2PKhS0_PS0_PhS2_PS2_(ptr addrspace(200) %frm, ptr addrspace(200) %end, ptr addrspace(200) %nxt, ptr addrspace(200) %to, ptr addrspace(200) %toend, ptr addrspace(200) %tonxt) {
entry:
  store ptr addrspace(200) %frm, ptr addrspace(200) %nxt, align 16
  store ptr addrspace(200) %to, ptr addrspace(200) %tonxt, align 16
  ret i32 0
}

declare void @ext(ptr addrspace(200))

; decdrop: a call that may write *nxt after the store, then a return: no
; run-time check enforces the slot (dropped)
define i32 @_Z7decdropPKhS0_PS0_(ptr addrspace(200) %frm, ptr addrspace(200) %end, ptr addrspace(200) %nxt) {
entry:
  store ptr addrspace(200) %frm, ptr addrspace(200) %nxt, align 16
  call void @ext(ptr addrspace(200) %frm)
  ret i32 0
}

; decshadow: the call's write is shadowed by the store after it
define i32 @_Z9decshadowPKhS0_PS0_(ptr addrspace(200) %frm, ptr addrspace(200) %end, ptr addrspace(200) %nxt) {
entry:
  call void @ext(ptr addrspace(200) %frm)
  store ptr addrspace(200) %frm, ptr addrspace(200) %nxt, align 16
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

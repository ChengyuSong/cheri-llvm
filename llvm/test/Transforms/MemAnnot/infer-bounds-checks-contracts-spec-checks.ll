; [LLM-generated] RC-45: -cheri-contract-spec-checks checks at run time each
; spec pair the prover does not check at every caller, so the pair is used as
; checked (-cheri-contract-spec-unchecked=false counts only checked pairs):
; - enc: external (callers not all visible): an entry check of (to, to_end):
;   to tagged, base(to) <= to <= to_end <= top(to) (top = base + length:
;   CGetTop traps in QEMU-CHERI), (to_end - to) a multiple of the element
;   size 2, or an empty range; else llvm.trap in a cold block (debug
;   location: the function's scope line);
; - encI: its only caller passes (a, a + 64): checked statically, no check;
; - encB: its callers pass the end of another object and (null, null + 16):
;   an entry check; inlined into main, the null pair folds to a trap.
; Checked-only, the two unchecked pairs are not used (1 pair upgrade); with
; the checks they are (3, as assumed). Without -cheri-contract-spec the flag
; changes nothing.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=CHK
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=EC
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks < %s | FileCheck %s --check-prefix=IR
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering,inline,instcombine,simplifycfg -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks < %s | FileCheck %s --check-prefix=NEG
; RUN: opt -cheri-contract-spec=false -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref < %s > %t.base.ll
; RUN: opt -cheri-contract-spec=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec-checks < %s > %t.off.ll
; RUN: cmp %t.base.ll %t.off.ll
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; CHK: cheri-contract-facts: {{.*}} spec_pairs=3 spec_pairs_checked=1
; CHK-NOT: spec_pairs_rt
; CHK: matched=6 {{.*}}match_unpaired=5 {{.*}}pair_upgrade=1
; CHK-NOT: spec_rt_

; EC: cheri-contract-facts: {{.*}} spec_pairs=3 spec_pairs_checked=1
; EC-SAME: spec_pairs_rt=2 spec_slots_rt=0 spec_slot_stores_rt=0 spec_dropped=0
; EC-DAG: cheri-contract-spec: pair _Z3encPtS_m(0, 1, esz=2): 0 visible call(s), 0 failing, callers not all visible (external linkage) -> checked at run time (entry check)
; EC-DAG: cheri-contract-spec: pair _Z4encIPhS_m(0, 1, esz=1): 1 visible call(s), 0 failing -> checked
; EC-DAG: cheri-contract-spec: pair _Z4encBPhS_m(0, 1, esz=1): 2 visible call(s), 2 failing -> checked at run time (entry check)
; EC: matched=6 {{.*}}match_unpaired=3 {{.*}}pair_upgrade=3
; RC-58: the run-time check counts are the CHERI lowering's (its own line)
; EC: cheri-spec-lowering: {{.*}} spec_rt_entry_fns=2 spec_rt_entry_pairs=2 spec_rt_store=0 spec_rt_sso=0

; IR-LABEL: define i32 @_Z3encPtS_m(
; IR-NEXT:  entry:
; IR-NEXT:    %tmp = alloca i64
; IR-NEXT:    [[TAG:%.*]] = call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %to)
; IR-NEXT:    [[BASE:%.*]] = call {{.*}}i64 @llvm.cheri.cap.base.get.i64(ptr addrspace(200) %to)
; IR-NEXT:    [[A:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %to)
; IR-NEXT:    [[LEN:%.*]] = call {{.*}}i64 @llvm.cheri.cap.length.get.i64(ptr addrspace(200) %to)
; IR-NEXT:    [[TOP:%.*]] = add i64 [[BASE]], [[LEN]]
; IR-NEXT:    [[C1:%.*]] = icmp ule i64 [[BASE]], [[A]]
; IR-NEXT:    [[C2:%.*]] = icmp ule i64 [[A]], [[TOP]]
; IR-NEXT:    [[C12:%.*]] = and i1 [[C1]], [[C2]]
; IR-NEXT:    [[CAP:%.*]] = and i1 [[TAG]], [[C12]]
; IR-NEXT:    [[E:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %to_end)
; IR-NEXT:    [[C3:%.*]] = icmp ule i64 [[A]], [[E]]
; IR-NEXT:    [[C4:%.*]] = icmp ule i64 [[E]], [[TOP]]
; IR-NEXT:    [[IN:%.*]] = and i1 [[C3]], [[C4]]
; IR-NEXT:    [[D:%.*]] = sub i64 [[E]], [[A]]
; IR-NEXT:    [[R:%.*]] = and i64 [[D]], 1
; IR-NEXT:    [[W:%.*]] = icmp eq i64 [[R]], 0
; IR-NEXT:    [[INW:%.*]] = and i1 [[IN]], [[W]]
; IR-NEXT:    [[OK0:%.*]] = and i1 [[CAP]], [[INW]]
; IR-NEXT:    [[EMPTY:%.*]] = icmp eq i64 [[A]], [[E]]
; IR-NEXT:    [[OK:%.*]] = or i1 [[EMPTY]], [[OK0]]
; IR-NEXT:    [[BAD:%.*]] = xor i1 [[OK]], true
; IR-NEXT:    br i1 [[BAD]], label %cheri.spec.trap, label %[[CONT:.*]], !prof [[PROF:![0-9]+]]
; IR:       cheri.spec.trap:
; IR-NEXT:    call {{.*}}void @llvm.trap() #[[NR:[0-9]+]], !dbg [[LOC:![0-9]+]]
; IR-NEXT:    unreachable
; IR:       [[CONT]]:
; IR-NEXT:    br label %loop
; IR-LABEL: define internal i32 @_Z4encIPhS_m(
; IR-NEXT:  entry:
; IR-NEXT:    br label %loop
; IR-LABEL: define internal i32 @_Z4encBPhS_m(
; IR-NEXT:  entry:
; IR-NEXT:    call {{.*}}@llvm.cheri.cap.tag.get(ptr addrspace(200) %to)
; IR:         br i1 {{.*}}, label %cheri.spec.trap, label
; IR:       attributes #[[NR]] = { {{.*}}noreturn
; IR:       [[PROF]] = !{!"branch_weights", {{.*}}i32 1, i32 1048575}
; IR:       [[LOC]] = !DILocation(line: 11, scope:

; NEG-LABEL: define i32 @main(
; NEG:       _Z4encBPhS_m.exit{{.*}}:
; NEG-NEXT:    call {{.*}}void @llvm.trap()
; NEG-NEXT:    unreachable
; NEG-NEXT:  }

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [193 x i8] c"cheri.spec v1\0Afn enc(unsigned short*, unsigned short*, unsigned long) args=3\0Apair 0 1 2\0Afn encI(...) args=3\0Apair 0 1 1\0Afn encB(unsigned char*, unsigned char*, unsigned long) args=3\0Apair 0 1 1\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200))

; enc: external (callers not all visible): an entry check (esz 2: whole
; elements)
define i32 @_Z3encPtS_m(ptr addrspace(200) %to, ptr addrspace(200) %to_end, i64 %n) !dbg !5 {
entry:
  %tmp = alloca i64, align 8, addrspace(200)
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %to, %entry ], [ %p1, %w ]
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 2
  br i1 %short, label %partial, label %w
w:
  store i16 1, ptr addrspace(200) %p, align 2
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 2
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

; encI: internal, its only caller passes (a, a + 64): checked
define internal i32 @_Z4encIPhS_m(ptr addrspace(200) %to, ptr addrspace(200) %to_end, i64 %n) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %to, %entry ], [ %p1, %w ]
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 1
  br i1 %short, label %partial, label %w
w:
  store i8 1, ptr addrspace(200) %p, align 1
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

; encB: internal, its caller passes the end of another object: failing site
define internal i32 @_Z4encBPhS_m(ptr addrspace(200) %to, ptr addrspace(200) %to_end, i64 %n) {
entry:
  br label %loop
loop:
  %p = phi ptr addrspace(200) [ %to, %entry ], [ %p1, %w ]
  %i = phi i64 [ 0, %entry ], [ %i1, %w ]
  %more = icmp ult i64 %i, %n
  br i1 %more, label %chk, label %done
chk:
  %d = call i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %p)
  %short = icmp slt i64 %d, 1
  br i1 %short, label %partial, label %w
w:
  store i8 1, ptr addrspace(200) %p, align 1
  %p1 = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  %i1 = add i64 %i, 1
  br label %loop
partial:
  ret i32 1
done:
  ret i32 0
}

define i32 @main(i64 %n) {
entry:
  %a = alloca [64 x i8], align 1, addrspace(200)
  %ae = getelementptr inbounds i8, ptr addrspace(200) %a, i64 64
  %r = call i32 @_Z4encIPhS_m(ptr addrspace(200) %a, ptr addrspace(200) %ae, i64 %n)
  %b = alloca [64 x i8], align 1, addrspace(200)
  %be = getelementptr inbounds i8, ptr addrspace(200) %b, i64 64
  %r2 = call i32 @_Z4encBPhS_m(ptr addrspace(200) %a, ptr addrspace(200) %be, i64 %n)
  %r3 = call i32 @_Z4encBPhS_m(ptr addrspace(200) null, ptr addrspace(200) getelementptr (i8, ptr addrspace(200) null, i64 16), i64 %n)
  %x0 = add i32 %r, %r2
  %x = add i32 %x0, %r3
  ret i32 %x
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3}
!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, producer: "t", isOptimized: true, runtimeVersion: 0, emissionKind: LineTablesOnly)
!1 = !DIFile(filename: "conv.cpp", directory: "/t")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !DISubroutineType(types: !{})
!5 = distinct !DISubprogram(name: "enc", scope: !1, file: !1, line: 10, scopeLine: 11, type: !4, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)

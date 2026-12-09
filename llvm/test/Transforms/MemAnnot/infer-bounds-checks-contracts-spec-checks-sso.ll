; [LLM-generated] RC-45: the libc++ string invariant (spec "sso" records, see
; infer-bounds-checks-contracts-spec-sso.ll) under -cheri-contract-spec-checks:
; - bad.ll: a setter store is not checked, so str_at's (data, size) pair is
;   checked where it is used: after the data select (in the in-range block;
;   the select itself may be speculated above the use) and above the
;   recognizer's "mem.check" marker (kept with its access), data tagged, base <=
;   data <= top, size <= top - data, or size 0; else llvm.trap. The index
;   check is then paired. With -cheri-contract-spec-sso-checks=false the
;   pair is not used (as checked-only without checks);
; - good.ll: every setter store checks: paired with no run-time check.
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/good.ll > %t/g.ll
; RUN: cat %t/lib.ll %t/bad.ll > %t/b.ll
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-bounds-stats < %t/b.ll 2>&1 | FileCheck %s --check-prefix=ECB
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-sso-checks=false -cheri-infer-bounds-stats < %t/b.ll 2>&1 | FileCheck %s --check-prefix=NOSSO
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-bounds-stats < %t/g.ll 2>&1 | FileCheck %s --check-prefix=ECG
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks < %t/b.ll | FileCheck %s --check-prefix=IR
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-narrow < %t/b.ll | opt -passes=verify -disable-output

; ECB: spec_sso_stores=1 spec_sso_stores_checked=0
; ECB: matched=3 {{.*}}match_unpaired=2
; ECB-SAME: spec_sso_pairs=1{{$}}
; RC-58: the run-time check counts are the CHERI lowering's (its own line)
; ECB: cheri-spec-lowering: {{.*}} spec_rt_entry_fns=0 spec_rt_entry_pairs=0 spec_rt_store=0 spec_rt_sso=1

; NOSSO: matched=3 {{.*}}match_unpaired=3
; NOSSO-SAME: spec_sso_pairs=0{{$}}
; NOSSO: cheri-spec-lowering: {{.*}}spec_rt_sso=0

; ECG: spec_sso_stores=1 spec_sso_stores_checked=1
; ECG: matched=3 {{.*}}match_unpaired=2
; ECG-SAME: spec_sso_pairs=1{{$}}
; ECG: cheri-spec-lowering: {{.*}}spec_rt_sso=0

; IR-LABEL: define i8 @str_at(
; IR:       in:
; IR:         %data = select i1 %islong, ptr addrspace(200) %lptr, ptr addrspace(200) %sdata
; IR-NEXT:    [[TAG:%.*]] = call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %data)
; IR-NEXT:    [[BASE:%.*]] = call {{.*}}i64 @llvm.cheri.cap.base.get.i64(ptr addrspace(200) %data)
; IR-NEXT:    [[A:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %data)
; IR-NEXT:    [[LEN:%.*]] = call {{.*}}i64 @llvm.cheri.cap.length.get.i64(ptr addrspace(200) %data)
; IR-NEXT:    [[TOP:%.*]] = add i64 [[BASE]], [[LEN]]
; IR-NEXT:    [[C1:%.*]] = icmp ule i64 [[BASE]], [[A]]
; IR-NEXT:    [[C2:%.*]] = icmp ule i64 [[A]], [[TOP]]
; IR-NEXT:    [[C12:%.*]] = and i1 [[C1]], [[C2]]
; IR-NEXT:    [[CAP:%.*]] = and i1 [[TAG]], [[C12]]
; IR-NEXT:    [[ROOM:%.*]] = sub i64 [[TOP]], [[A]]
; IR-NEXT:    [[FITS:%.*]] = icmp ule i64 %size, [[ROOM]]
; IR-NEXT:    [[OK0:%.*]] = and i1 [[CAP]], [[FITS]]
; IR-NEXT:    [[Z:%.*]] = icmp eq i64 %size, 0
; IR-NEXT:    %cheri.spec.count.ok = or i1 [[Z]], [[OK0]]
; IR-NEXT:    [[BAD:%.*]] = xor i1 %cheri.spec.count.ok, true
; IR-NEXT:    br i1 [[BAD]], label %cheri.spec.trap, label %[[USE:.*]], !prof
; IR:       cheri.spec.trap:
; IR-NEXT:    call {{.*}}void @llvm.trap()
; IR-NEXT:    unreachable
; IR:       [[USE]]:
; IR-NEXT:    call {{.*}}@llvm.mem.fact() [ "mem.check"(ptr addrspace(200) %data, i64 %size,
; IR-NEXT:    %p = getelementptr inbounds i8, ptr addrspace(200) %data, i64 %i
; IR-LABEL: define i8 @wrongfield(
; IR-NOT:     cheri.spec
; IR-LABEL: define i8 @nodbg(
; IR-NOT:     cheri.spec
; IR:       declare

;--- lib.ll
target datalayout = "e-m:e-p:64:64-pf200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@spec = internal addrspace(200) constant [197 x i8] c"cheri.spec v1\0Asso file=string esz=1 flag=0 lsize=8 lptr=16 sdata=1 smax=30\0Asso file=string esz=2 flag=0 lsize=8 lptr=16 sdata=2 smax=14\0Asso file=string esz=4 flag=0 lsize=8 lptr=16 sdata=4 smax=6\0A\00", section "llvm.metadata"
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @spec], section "llvm.metadata"

define i8 @str_at(ptr addrspace(200) %s, i64 %i) {
entry:
  %flag = load i8, ptr addrspace(200) %s, align 16, !dbg !3
  %islong = trunc i8 %flag to i1
  %lsizep = getelementptr i8, ptr addrspace(200) %s, i64 8
  %lsize = load i64, ptr addrspace(200) %lsizep, align 8, !dbg !3
  %ssize8 = lshr i8 %flag, 1
  %ssize = zext i8 %ssize8 to i64
  %size = select i1 %islong, i64 %lsize, i64 %ssize
  %ok = icmp ult i64 %i, %size
  br i1 %ok, label %in, label %trap
trap:
  unreachable
in:
  %lptrp = getelementptr i8, ptr addrspace(200) %s, i64 16
  %lptr = load ptr addrspace(200), ptr addrspace(200) %lptrp, align 16, !dbg !5
  %sdata = getelementptr i8, ptr addrspace(200) %s, i64 1
  %data = select i1 %islong, ptr addrspace(200) %lptr, ptr addrspace(200) %sdata
  %p = getelementptr inbounds i8, ptr addrspace(200) %data, i64 %i
  %c = load i8, ptr addrspace(200) %p, align 1
  ret i8 %c
}

define i8 @wrongfield(ptr addrspace(200) %s, i64 %i) {
entry:
  %flag = load i8, ptr addrspace(200) %s, align 16, !dbg !3
  %islong = trunc i8 %flag to i1
  %lsizep = getelementptr i8, ptr addrspace(200) %s, i64 24
  %lsize = load i64, ptr addrspace(200) %lsizep, align 8, !dbg !3
  %ssize8 = lshr i8 %flag, 1
  %ssize = zext i8 %ssize8 to i64
  %size = select i1 %islong, i64 %lsize, i64 %ssize
  %ok = icmp ult i64 %i, %size
  br i1 %ok, label %in, label %trap
trap:
  unreachable
in:
  %lptrp = getelementptr i8, ptr addrspace(200) %s, i64 16
  %lptr = load ptr addrspace(200), ptr addrspace(200) %lptrp, align 16, !dbg !5
  %sdata = getelementptr i8, ptr addrspace(200) %s, i64 1
  %data = select i1 %islong, ptr addrspace(200) %lptr, ptr addrspace(200) %sdata
  %p = getelementptr inbounds i8, ptr addrspace(200) %data, i64 %i
  %c = load i8, ptr addrspace(200) %p, align 1
  ret i8 %c
}

define i8 @nodbg(ptr addrspace(200) %s, i64 %i) {
entry:
  %flag = load i8, ptr addrspace(200) %s, align 16
  %islong = trunc i8 %flag to i1
  %lsizep = getelementptr i8, ptr addrspace(200) %s, i64 8
  %lsize = load i64, ptr addrspace(200) %lsizep, align 8
  %ssize8 = lshr i8 %flag, 1
  %ssize = zext i8 %ssize8 to i64
  %size = select i1 %islong, i64 %lsize, i64 %ssize
  %ok = icmp ult i64 %i, %size
  br i1 %ok, label %in, label %trap
trap:
  unreachable
in:
  %lptrp = getelementptr i8, ptr addrspace(200) %s, i64 16
  %lptr = load ptr addrspace(200), ptr addrspace(200) %lptrp, align 16
  %sdata = getelementptr i8, ptr addrspace(200) %s, i64 1
  %data = select i1 %islong, ptr addrspace(200) %lptr, ptr addrspace(200) %sdata
  %p = getelementptr inbounds i8, ptr addrspace(200) %data, i64 %i
  %c = load i8, ptr addrspace(200) %p, align 1
  ret i8 %c
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, isOptimized: true, runtimeVersion: 0, emissionKind: LineTablesOnly)
!1 = !DIFile(filename: "str.cpp", directory: "/t")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DILocation(line: 1224, column: 12, scope: !4)
!4 = distinct !DISubprogram(name: "size", scope: !7, file: !7, line: 1223, type: !8, scopeLine: 1223, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!5 = !DILocation(line: 1295, column: 37, scope: !6)
!6 = distinct !DISubprogram(name: "operator[]", scope: !7, file: !7, line: 1293, type: !8, scopeLine: 1293, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!7 = !DIFile(filename: "include/string", directory: "/t")
!8 = !DISubroutineType(types: !9)
!9 = !{}
!10 = distinct !DISubprogram(name: "__set_short_size", scope: !7, file: !7, line: 2000, type: !8, scopeLine: 2000, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!11 = !DILocation(line: 2001, column: 3, scope: !10)

;--- good.ll
define void @set_short(ptr addrspace(200) %s, i64 %n) {
entry:
  %small = icmp ult i64 %n, 23
  br i1 %small, label %set, label %out
set:
  %n8 = trunc i64 %n to i8
  %v = shl i8 %n8, 1
  store i8 %v, ptr addrspace(200) %s, align 16, !dbg !11
  br label %out
out:
  ret void
}

;--- bad.ll
define void @set_short(ptr addrspace(200) %s, i64 %n) {
entry:
  %small = icmp ult i64 %n, 41
  br i1 %small, label %set, label %out
set:
  %n8 = trunc i64 %n to i8
  %v = shl i8 %n8, 1
  store i8 %v, ptr addrspace(200) %s, align 16, !dbg !11
  br label %out
out:
  ret void
}

; [LLM-generated] RC-46: -cheri-infer-elide-paired never marks a check whose
; pair rests on an assumed annotation. str_at's (data, size) pair is the
; libc++ string invariant (spec "sso" record) and a setter store is not
; checked (bad set_short):
; - -cheri-contract-spec (unchecked annotations used, the default): the pair
;   is used but assumed: kind 0x50200 (IS_UsedParam), origin none;
; - with -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks the
;   pair is checked at run time where it is used: 0x50600 (RC-58: origin
;   CHKO_Proved in bits 10..11, was RC-46's CHKF_PairSound bit 10).
; Lowering leaves the check alone either way (its marker sits with the access
; and the limit is not a constant).
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-spec-unchecked=true -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-infer-elide-paired < %s | FileCheck %s --check-prefix=ASSUMED
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-elide-paired < %s | FileCheck %s --check-prefix=EC
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-infer-elide-paired -cheri-bounds-stats-out=%t.st < %s | FileCheck %s --check-prefix=LOW
; RUN: FileCheck %s --check-prefix=STATS < %t.st

; ASSUMED-LABEL: define i8 @str_at(
; ASSUMED:         "mem.check"(ptr addrspace(200) %data, i64 %size, i64 1, i64 {{[0-9]+}}, i64 328192)
; EC-LABEL: define i8 @str_at(
; EC:              call {{.*}}void @llvm.trap()
; EC:              "mem.check"(ptr addrspace(200) %data, i64 %size, i64 1, i64 {{[0-9]+}}, i64 329216)
; LOW-LABEL: define i8 @str_at(
; LOW:             %ok = icmp ult i64 %i, %size
; LOW-NEXT:        br i1 %ok, label %in, label %trap
; LOW-NOT:         bounds.set
; LOW:             ret i8
; STATS: elide_sound=1 elide_removed=0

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

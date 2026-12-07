; [LLM-generated] RC-44: the libc++ string size invariant from a spec record
; ("sso file=string esz=1 flag=0 lsize=8 lptr=16 sdata=1 smax=30": byte 0 bit
; 0 is the long flag; long: size at 8, pointer at 16; short: data at 1, size =
; byte 0 >> 1 <= 30). A (data, size) pair read as same-flag selects from loads
; of one string in libc++'s <string> (debug locations) is a (pointer, count)
; pair: str_at's index check is paired.
; - @str_at: basic_string::at (reduced from the corpus): paired with the spec;
; - @wrongfield: the long size read at 24: unpaired;
; - @nodbg: the loads have no <string> location: unpaired.
; Field stores are checked in the setters seen (innermost inlined scope
; __set_short_size etc. in <string>): with -cheri-contract-spec-unchecked=false
; the invariant is used only when every setter store seen checks:
; - good.ll: __set_short_size stores (n << 1) with n <= 22: checked: used;
; - bad.ll: it stores (n << 1) with n <= 40 (n may exceed 30): not used.
; REQUIRES: asserts
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: rm -rf %t && split-file %s %t
; RUN: cat %t/lib.ll %t/good.ll > %t/g.ll
; RUN: cat %t/lib.ll %t/bad.ll > %t/b.ll
; RUN: opt -cheri-contract-spec=false -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -debug-only=cheri-infer-bounds-checks < %t/g.ll 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -cheri-contract-spec-unchecked=true -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %t/b.ll 2>&1 | FileCheck %s --check-prefix=ON
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %t/g.ll 2>&1 | FileCheck %s --check-prefix=CHKG
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-infer-bounds-stats -debug-only=cheri-infer-bounds-checks < %t/b.ll 2>&1 | FileCheck %s --check-prefix=CHKB

; OFF-DAG: cheri-infer: str_at: {{.*}} -> match unpaired
; OFF-DAG: cheri-infer: wrongfield: {{.*}} -> match unpaired
; OFF-DAG: cheri-infer: nodbg: {{.*}} -> match unpaired

; ON: spec_sso=3 spec_sso_stores=1 spec_sso_stores_checked=0
; ON: cheri-contract-spec: sso stores unchecked: 1 short: size not known <= smax
; ON-DAG: cheri-infer: str_at: {{.*}} -> match used_param
; ON-DAG: cheri-infer: wrongfield: {{.*}} -> match unpaired
; ON-DAG: cheri-infer: nodbg: {{.*}} -> match unpaired
; ON: spec_sso_pairs=1

; CHKG: spec_sso_stores=1 spec_sso_stores_checked=1
; CHKG-DAG: cheri-infer: str_at: {{.*}} -> match used_param
; CHKG-DAG: cheri-infer: wrongfield: {{.*}} -> match unpaired

; CHKB: spec_sso_stores=1 spec_sso_stores_checked=0
; CHKB-DAG: cheri-infer: str_at: {{.*}} -> match unpaired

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

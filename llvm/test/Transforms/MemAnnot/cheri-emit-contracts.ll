; [LLM-generated] RC-84: cheri-emit-contracts writes the module contract
; record as named metadata !cheri.contracts.abi and, with
; -cheri-contracts-out, as text. Signature facts of external definitions and
; declarations, call-site facts, forwarded parameter facts, body-derived
; writes (access=w) and uninitialized stack arguments (initstate=uninit).
; RUN: opt -S -passes=cheri-emit-contracts -cheri-contracts-out=%t.rec < %s | FileCheck %s
; RUN: FileCheck %s --check-prefix=REC < %t.rec

define i64 @read_pair(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=0:12,st=proved,org=type" "mem.own"="k=borrow,st=proved,org=type" %p) {
  %v = load i64, ptr %p
  ret i64 %v
}

define void @fill(ptr %p) {
  store i64 7, ptr %p
  ret void
}

define internal void @local_fn(ptr %p) {
  ret void
}

declare void @ext_take(ptr)

define void @caller(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=all,st=proved,org=type" %p) {
  call void @ext_take(ptr %p)
  %m = alloca [16 x i8]
  call void @ext_take(ptr %m)
  call void @local_fn(ptr %p)
  ret void
}

; CHECK: !cheri.contracts.abi = !{
; REC: "cheri-abi-contracts" "1"
; REC-DAG: "def" "read_pair" "arg0" "mem.span" "n=c1,esz=16,acc=r,nn,init=0:12,st=proved,org=type"
; REC-DAG: "def" "read_pair" "arg0" "mem.own" "k=borrow,st=proved,org=type"
; REC-DAG: "def" "fill" "arg0" "access" "w"
; REC-DAG: "call" "ext_take" "arg0" "mem.span" "n=c1,esz=16,acc=r,nn,init=all,st=proved,org=type" "caller" "fwd"
; REC-DAG: "call" "ext_take" "arg0" "initstate" "uninit" "caller" "arg"

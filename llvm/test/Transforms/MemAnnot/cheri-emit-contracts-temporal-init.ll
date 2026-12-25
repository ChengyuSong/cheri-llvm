; [LLM-generated] C contract emission records a proved escape when a pointer
; parameter is stored for use after the call, a borrowed return, a proved
; initialization of an out-parameter (conditional on success when the error
; path skips the writes), and a proved initialization requirement when the
; parameter is read before it is written.
; RUN: opt -S -passes=cheri-emit-contracts -cheri-contracts-out=%t.rec %S/Inputs/cheri-emit-contracts-temporal-init-c.ll -o /dev/null
; RUN: FileCheck %s < %t.rec

; CHECK-DAG: "def" "zstd_set_stable_in" "arg0" "escape" "st=proved,org=infer"
; CHECK-DAG: "def" "view_of" "ret" "mem.own" "k=borrowed,from=a0,st=proved,org=infer"
; CHECK-DAG: "def" "hivex_close" "arg0" "mem.own" "k=consume,fam=malloc,st=proved,org=infer"
; CHECK-DAG: "def" "c_fill_out" "arg0" "mem.inits" "r=0:a1*1,st=proved,org=infer"
; CHECK-DAG: "def" "c_fill_out_on_success" "arg0" "mem.inits" "r=0:a1*1,when=ret:i32==0,st=proved,org=infer"
; CHECK-DAG: "def" "c_read_input" "arg0" "initreq" "read,when=a1!=0,st=proved,org=infer"

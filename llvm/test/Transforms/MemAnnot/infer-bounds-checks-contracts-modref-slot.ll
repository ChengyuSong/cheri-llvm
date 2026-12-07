; [LLM-generated] RC-42 mod/ref: -cheri-contract-modref (with
; -cheri-contract-param-pairs and -cheri-contract-devirt), out-parameter
; slot contracts (the libc++ codecvt utf8/utf16 converter shape: to_nxt =
; to; while (to_nxt < to_end) *to_nxt++ = ...).
; - @conv stores to, then to_nxt + 1 after to_nxt < to_end, to its slot
;   %to_nxt; the call of @bump in the loop writes @cnt only (its points-to
;   summary; alias analysis alone cannot tell), so the slot is written by
;   those stores alone: the slot contract slot_end (s = 2, q = 1), and the
;   check before *to_nxt is upgraded (the load of the slot pairs with
;   to_end: the stores keep the pair, the loaded values assumed while they
;   are checked);
; - in @main the load of %slot after the last call of @conv pairs with %e
;   (@conv's slot contract; nothing writes %slot in between), so that check
;   is upgraded too;
; - @conv_ext calls an external function in the loop: unseen code may run
;   @main (exported), which writes the slot object: no contract, unpaired;
; - @conv_alias passes the slot to @poke, which writes it: no contract,
;   unpaired.
; - @poke itself gets (s = 0, q = 1) contracts: it stores q (an empty pair).
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -S -passes=cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref < %s | FileCheck %s --check-prefix=MD
; RUN: opt -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=STATS
; RUN: opt -cheri-contract-param-pairs=false -cheri-contract-modref=false -disable-output -passes=cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=OFF
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-infer-narrow < %s | opt -passes=verify -disable-output

; MD-DAG: define internal void @poke({{.*}} !cheri.contracts ![[PK:[0-9]+]]
; MD-DAG: ![[PK]] = !{![[S1:[0-9]+]], {{.*}}}
; MD-DAG: ![[S1]] = !{!"slot_end", i32 0, i32 1, i64 1}
; MD-DAG: define internal void @conv({{.*}} !cheri.contracts ![[CV:[0-9]+]]
; MD-DAG: ![[CV]] = !{![[E1:[0-9]+]], {{.*}}, ![[SL:[0-9]+]]}
; MD-DAG: ![[E1]] = !{!"end", i32 0, i32 1, i64 1}
; MD-DAG: ![[SL]] = !{!"slot_end", i32 2, i32 1, i64 1}
; MD-DAG: define internal void @conv_ext({{.*}} !cheri.contracts ![[NO:[0-9]+]]
; MD-DAG: define internal void @conv_alias({{.*}} !cheri.contracts ![[NO]]
; MD-DAG: ![[NO]] = !{![[E1]], ![[E2:[0-9]+]], ![[E4:[0-9]+]]}

; STATS: modref_queries={{[0-9]+}} modref_no={{[1-9][0-9]*}} cand_slot_end=35 slot_end=6
; STATS: matched=4 {{.*}}match_unpaired=2 {{.*}}pair_upgrade=2
; OFF: matched=4 {{.*}}match_unpaired=4 {{.*}}pair_upgrade=0
; OFF-NOT: slot_end

target datalayout = "e-m:e-pf200:128:128:128:64-p:64:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@cnt = internal addrspace(200) global i64 0

define internal void @bump(ptr addrspace(200) %q) {
  %v = load i64, ptr addrspace(200) %q, align 8
  %v1 = add i64 %v, 1
  store i64 %v1, ptr addrspace(200) %q, align 8
  ret void
}

declare void @ext()

define internal void @poke(ptr addrspace(200) %s, ptr addrspace(200) %v) {
  store ptr addrspace(200) %v, ptr addrspace(200) %s, align 16
  ret void
}

define internal void @conv(ptr addrspace(200) %to, ptr addrspace(200) %to_end, ptr addrspace(200) %to_nxt) {
entry:
  store ptr addrspace(200) %to, ptr addrspace(200) %to_nxt, align 16
  br label %loop
loop:
  %p = load ptr addrspace(200), ptr addrspace(200) %to_nxt, align 16
  %c = icmp ult ptr addrspace(200) %p, %to_end
  br i1 %c, label %w, label %exit
w:
  store i8 65, ptr addrspace(200) %p, align 1
  %n = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  store ptr addrspace(200) %n, ptr addrspace(200) %to_nxt, align 16
  call void @bump(ptr addrspace(200) @cnt)
  br label %loop
exit:
  ret void
}

define internal void @conv_ext(ptr addrspace(200) %to, ptr addrspace(200) %to_end, ptr addrspace(200) %to_nxt) {
entry:
  store ptr addrspace(200) %to, ptr addrspace(200) %to_nxt, align 16
  br label %loop
loop:
  %p = load ptr addrspace(200), ptr addrspace(200) %to_nxt, align 16
  %c = icmp ult ptr addrspace(200) %p, %to_end
  br i1 %c, label %w, label %exit
w:
  store i8 65, ptr addrspace(200) %p, align 1
  %n = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  store ptr addrspace(200) %n, ptr addrspace(200) %to_nxt, align 16
  call void @ext()
  br label %loop
exit:
  ret void
}

define internal void @conv_alias(ptr addrspace(200) %to, ptr addrspace(200) %to_end, ptr addrspace(200) %to_nxt) {
entry:
  store ptr addrspace(200) %to, ptr addrspace(200) %to_nxt, align 16
  br label %loop
loop:
  %p = load ptr addrspace(200), ptr addrspace(200) %to_nxt, align 16
  %c = icmp ult ptr addrspace(200) %p, %to_end
  br i1 %c, label %w, label %exit
w:
  store i8 65, ptr addrspace(200) %p, align 1
  %n = getelementptr inbounds i8, ptr addrspace(200) %p, i64 1
  store ptr addrspace(200) %n, ptr addrspace(200) %to_nxt, align 16
  call void @poke(ptr addrspace(200) %to_nxt, ptr addrspace(200) %to_end)
  br label %loop
exit:
  ret void
}

define i64 @main() {
entry:
  %a = alloca [100 x i8], align 1, addrspace(200)
  %e = getelementptr inbounds i8, ptr addrspace(200) %a, i64 100
  %slot = alloca ptr addrspace(200), align 16, addrspace(200)
  call void @conv(ptr addrspace(200) %a, ptr addrspace(200) %e, ptr addrspace(200) %slot)
  call void @conv_ext(ptr addrspace(200) %a, ptr addrspace(200) %e, ptr addrspace(200) %slot)
  call void @conv_alias(ptr addrspace(200) %a, ptr addrspace(200) %e, ptr addrspace(200) %slot)
  call void @conv(ptr addrspace(200) %a, ptr addrspace(200) %e, ptr addrspace(200) %slot)
  %r = load ptr addrspace(200), ptr addrspace(200) %slot, align 16
  %c = icmp ult ptr addrspace(200) %r, %e
  br i1 %c, label %w, label %x
w:
  store i8 66, ptr addrspace(200) %r, align 1
  br label %x
x:
  %y = ptrtoint ptr addrspace(200) %r to i64
  ret i64 %y
}

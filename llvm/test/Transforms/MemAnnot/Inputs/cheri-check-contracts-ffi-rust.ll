target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown-elf"

declare i64 @c_sum(ptr addrspace(200), i64)
declare void @c_key(ptr addrspace(200))
declare i64 @c_asum(ptr addrspace(200), i64)

define i64 @_RNvCs_4rust8ok_slice(ptr addrspace(200) "mem.span"="n=a1,esz=1,acc=r,nn,st=proved,org=type" %s.0, i64 %s.1) {
  %r = call i64 @c_sum(ptr addrspace(200) %s.0, i64 %s.1)
  ret i64 %r
}
define void @_RNvCs_4rust5short(ptr addrspace(200) %p) {
  %b = alloca [16 x i8], align 1, addrspace(200)
  call void @c_key(ptr addrspace(200) %b)
  ret void
}
define i64 @_RNvCs_4rust7assumed(ptr addrspace(200) "mem.span"="n=a1,esz=1,acc=r,nn,st=proved,org=type" %s.0, i64 %s.1) {
  %r = call i64 @c_asum(ptr addrspace(200) %s.0, i64 %s.1)
  ret i64 %r
}

!cheri.contracts.abi = !{!0, !1, !2, !3, !4, !5, !6, !7}
!0 = !{!"cheri-abi-contracts", !"1", !"rust"}
!1 = !{!"decl", !"c_sum", !"arg0", !"mem.span", !"n=a1,esz=1,st=proved,org=infer"}
!2 = !{!"call", !"c_sum", !"arg0", !"mem.span", !"n=a1,esz=1,acc=r,nn,st=proved,org=type", !"_RNvCs_4rust8ok_slice", !"fwd"}
!3 = !{!"call", !"c_sum", !"arg1", !"arg.val", !"a1", !"_RNvCs_4rust8ok_slice", !"arg"}
!4 = !{!"call", !"c_key", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs_4rust5short", !"alloca"}
!5 = !{!"call", !"c_asum", !"arg0", !"mem.span", !"n=a1,esz=1,acc=r,nn,st=proved,org=type", !"_RNvCs_4rust7assumed", !"fwd"}
!6 = !{!"call", !"c_asum", !"arg1", !"arg.val", !"a1", !"_RNvCs_4rust7assumed", !"arg"}
!7 = !{!"decl", !"c_key", !"-", !"-", !"-"}

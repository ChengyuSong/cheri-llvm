target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown-elf"

declare void @c_seal(ptr addrspace(200), i64)

define void @_RNvCs_4rust8seal_big(ptr addrspace(200) "mem.span"="len=a1+16,unit=b,esz=1,acc=w,nn,st=proved,org=type" %s.0, i64 %s.1) {
  call void @c_seal(ptr addrspace(200) %s.0, i64 %s.1)
  ret void
}
define void @_RNvCs_4rust10seal_exact(ptr addrspace(200) "mem.span"="n=a1,esz=1,acc=w,nn,st=proved,org=type" %s.0, i64 %s.1) {
  call void @c_seal(ptr addrspace(200) %s.0, i64 %s.1)
  ret void
}

!cheri.contracts.abi = !{!0, !1, !2, !3, !4}
!0 = !{!"cheri-abi-contracts", !"1", !"rust"}
!1 = !{!"call", !"c_seal", !"arg0", !"mem.span", !"len=a1+16,unit=b,esz=1,acc=w,nn,st=proved,org=type", !"_RNvCs_4rust8seal_big", !"fwd"}
!2 = !{!"call", !"c_seal", !"arg1", !"arg.val", !"a1", !"_RNvCs_4rust8seal_big", !"arg"}
!3 = !{!"call", !"c_seal", !"arg0", !"mem.span", !"n=a1,esz=1,acc=w,nn,st=proved,org=type", !"_RNvCs_4rust10seal_exact", !"fwd"}
!4 = !{!"call", !"c_seal", !"arg1", !"arg.val", !"a1", !"_RNvCs_4rust10seal_exact", !"arg"}

; [LLM-generated] CHERI purecap: type tests on addrspace(200) pointers. Addresses
; are compared with ptrtoaddr, the combined vtable global, the jump table and
; all aliases stay in addrspace(200), and RISC-V jump table entries use the
; capability jump (ctail) and inherit the members' target features.
; RUN: opt -S -passes=lowertypetests %s | FileCheck %s
; RUN: %if riscv-registered-target %{ opt -passes=lowertypetests %s | llc -mattr=+64bit,+m,+a,+f,+d,+xcheri,+xcheripurecap -target-abi l64pc128d -o - | FileCheck --check-prefix=ASM %s %}

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown"

; CHECK: @[[VTS:[0-9]+]] = private addrspace(200) constant { [2 x ptr addrspace(200)] } { [2 x ptr addrspace(200)] [ptr addrspace(200) @f, ptr addrspace(200) @g] }, align 16
; CHECK: @f = alias [8 x i8], ptr addrspace(200) @.cfi.jumptable
; CHECK: @g = alias [8 x i8], getelementptr inbounds ([2 x [8 x i8]], ptr addrspace(200) @.cfi.jumptable, i64 0, i64 1)
; CHECK: @vt1 = alias [2 x ptr addrspace(200)], ptr addrspace(200) @[[VTS]]

@vt1 = addrspace(200) constant [2 x ptr addrspace(200)] [ptr addrspace(200) @f, ptr addrspace(200) @g], !type !0

; CHECK: define hidden i32 @f.cfi(i32 %x) addrspace(200)
define i32 @f(i32 %x) addrspace(200) #0 !type !1 {
  ret i32 %x
}

; CHECK: define hidden i32 @g.cfi(i32 %x) addrspace(200)
define i32 @g(i32 %x) addrspace(200) #0 !type !1 {
  ret i32 1
}

; CHECK-LABEL: define i1 @test_fn(
; CHECK-NEXT: [[A:%.*]] = ptrtoaddr ptr addrspace(200) %p to i64
; CHECK-NEXT: [[D:%.*]] = sub i64 ptrtoaddr (ptr addrspace(200) getelementptr (i8, ptr addrspace(200) @.cfi.jumptable, i64 8) to i64), [[A]]
; CHECK-NEXT: [[R:%.*]] = call addrspace(200) i64 @llvm.fshr.i64(i64 [[D]], i64 [[D]], i64 3)
; CHECK-NEXT: [[C:%.*]] = icmp ule i64 [[R]], 1
; CHECK-NEXT: ret i1 [[C]]
define i1 @test_fn(ptr addrspace(200) %p) addrspace(200) #0 {
  %r = call i1 @llvm.type.test.p200(ptr addrspace(200) %p, metadata !"fn_ii")
  ret i1 %r
}

; CHECK-LABEL: define i1 @test_vt(
; CHECK-NEXT: [[A:%.*]] = ptrtoaddr ptr addrspace(200) %p to i64
; CHECK-NEXT: [[C:%.*]] = icmp eq i64 [[A]], ptrtoaddr (ptr addrspace(200) @[[VTS]] to i64)
; CHECK-NEXT: ret i1 [[C]]
define i1 @test_vt(ptr addrspace(200) %p) addrspace(200) #0 {
  %r = call i1 @llvm.type.test.p200(ptr addrspace(200) %p, metadata !"vt")
  ret i1 %r
}

; CHECK: define private void @.cfi.jumptable() addrspace(200) [[JTATTR:#[0-9]+]]
; CHECK-NEXT: entry:
; CHECK-NEXT: call addrspace(0) void asm sideeffect "ctail $0@plt\0A", "s"(ptr addrspace(200) @f.cfi)
; CHECK-NEXT: call addrspace(0) void asm sideeffect "ctail $0@plt\0A", "s"(ptr addrspace(200) @g.cfi)
; CHECK: attributes [[JTATTR]] = { naked noinline "target-features"="+64bit,+m,+a,+f,+d,+xcheri,+xcheripurecap,-c,-relax" }

; ASM-LABEL: test_fn:
; ASM: auipcc a1, %got_pcrel_hi(.L.cfi.jumptable)
; ASM: sub a0, a1, a0
; ASM-LABEL: .L.cfi.jumptable:
; ASM: ctail f.cfi
; ASM: ctail g.cfi
; ASM: f = .L.cfi.jumptable
; ASM: g = .L.cfi.jumptable+8

declare i1 @llvm.type.test.p200(ptr addrspace(200), metadata)

attributes #0 = { "target-features"="+64bit,+m,+a,+f,+d,+xcheri,+xcheripurecap" }

!0 = !{i64 0, !"vt"}
!1 = !{i64 0, !"fn_ii"}
!llvm.module.flags = !{!2}
!2 = !{i32 1, !"target-abi", !"l64pc128d"}

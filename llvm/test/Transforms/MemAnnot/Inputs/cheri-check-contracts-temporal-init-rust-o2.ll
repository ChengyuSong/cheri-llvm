; ModuleID = 'cases-O2.ll'
source_filename = "cases.500fe7ae9d570331-cgu.0"
target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-unknown-elf"

; Function Attrs: noinline nounwind
define dso_local void @_RNvCs6SasZNaCDcr_5cases10alpm_buggy(ptr addrspace(200) noalias nofree noundef captures(address) dereferenceable(1) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=1,acc=rw,nn,init=all,st=proved,org=type" %borrowed) unnamed_addr addrspace(200) #0 !guid !104 {
_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases7StrcCtxEBD_.exit:
  tail call addrspace(200) void @alpm_free(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %borrowed) #8, !noalias !105
  ret void
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(none)
define dso_local void @_RNvCs6SasZNaCDcr_5cases10alpm_fixed(ptr addrspace(200) noalias nofree noundef readnone captures(none) dereferenceable(1) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=1,acc=rw,nn,init=all,st=proved,org=type" %borrowed) unnamed_addr addrspace(200) #1 !guid !110 {
_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases7StrcCtxEBD_.exit:
  ret void
}

; Function Attrs: noinline nounwind
define dso_local void @_RNvCs6SasZNaCDcr_5cases11hivex_buggy(ptr addrspace(200) noundef %h) unnamed_addr addrspace(200) #0 !guid !111 {
_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_.exit:
  %v = alloca [32 x i8], align 16, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %v)
  store ptr addrspace(200) %h, ptr addrspace(200) %v, align 16
  %0 = getelementptr inbounds nuw i8, ptr addrspace(200) %v, i64 16
  store i8 0, ptr addrspace(200) %0, align 16
  call addrspace(200) void @llvm.mem.fact() [ "mem.store_into"(ptr addrspace(200) %v, ptr addrspace(200) %h) ]
  call addrspace(200) void @_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_buggy(ptr addrspace(200) noalias nofree noundef nonnull align 16 captures(address) dereferenceable(32) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type" %v) #8
  tail call addrspace(200) void @hivex_close(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %h) #8, !noalias !112, !mem.last_use !117
  call addrspace(200) void @llvm.mem.fact() [ "mem.last_use"(i64 4485623353435438333) ]
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %v)
  ret void
}

; Function Attrs: noinline nounwind
define dso_local void @_RNvCs6SasZNaCDcr_5cases11hivex_fixed(ptr addrspace(200) noundef %h) unnamed_addr addrspace(200) #0 !guid !118 {
start:
  %v = alloca [32 x i8], align 16, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %v)
  store ptr addrspace(200) %h, ptr addrspace(200) %v, align 16
  %0 = getelementptr inbounds nuw i8, ptr addrspace(200) %v, i64 16
  store i8 0, ptr addrspace(200) %0, align 16
  call addrspace(200) void @llvm.mem.fact() [ "mem.store_into"(ptr addrspace(200) %v, ptr addrspace(200) %h) ]
  call addrspace(200) void @_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed(ptr addrspace(200) noalias nofree noundef nonnull align 16 captures(address) dereferenceable(32) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type" %v) #8
  tail call addrspace(200) void @llvm.experimental.noalias.scope.decl(metadata !119)
  tail call addrspace(200) void @llvm.experimental.noalias.scope.decl(metadata !122)
  %1 = load i8, ptr addrspace(200) %0, align 16, !range !125, !alias.scope !126, !noundef !127, !mem.valid !127
  %_2.i.i = trunc nuw i8 %1 to i1
  br i1 %_2.i.i, label %_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_.exit, label %bb1.i.i

bb1.i.i:                                          ; preds = %start
  %_4.i.i = load ptr addrspace(200), ptr addrspace(200) %v, align 16, !alias.scope !126, !noundef !127
  tail call addrspace(200) void @hivex_close(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %_4.i.i) #8, !noalias !126, !mem.last_use !128
  br label %_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_.exit

_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_.exit: ; preds = %bb1.i.i, %start
  call addrspace(200) void @llvm.mem.fact() [ "mem.last_use"(i64 3655292780812899116) ]
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %v)
  ret void
}

; Function Attrs: noinline nounwind
define dso_local void @_RNvCs6SasZNaCDcr_5cases14owned_transfer() unnamed_addr addrspace(200) #0 !guid !129 {
start:
  %b = tail call noundef addrspace(200) ptr addrspace(200) @__rust_alloc(i64 noundef 8, i64 noundef 1) #8
  tail call addrspace(200) void @alpm_free(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %b) #8
  ret void
}

; Function Attrs: noinline nounwind
define dso_local noundef i8 @_RNvCs6SasZNaCDcr_5cases15out_always_init() unnamed_addr addrspace(200) #0 !guid !130 {
start:
  %out = alloca [16 x i8], align 1, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %out)
  %_2 = call noundef signext addrspace(200) i32 @c_fill_out(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %out, i64 noundef 16) #8, !mem.last_use !131, !mem.status !132
  %_0 = load i8, ptr addrspace(200) %out, align 1, !noundef !127, !mem.last_use !133, !mem.status !132
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %out)
  ret i8 %_0
}

; Function Attrs: noinline nounwind
define dso_local noundef i8 @_RNvCs6SasZNaCDcr_5cases15out_error_buggy() unnamed_addr addrspace(200) #0 !guid !134 {
start:
  %out = alloca [16 x i8], align 1, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %out)
  %_rc = call noundef signext addrspace(200) i32 @c_fill_out_on_success(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %out, i64 noundef 16) #8, !mem.last_use !135, !mem.status !132
  %_0 = load i8, ptr addrspace(200) %out, align 1, !noundef !127, !mem.last_use !136, !mem.status !132
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %out)
  ret i8 %_0
}

; Function Attrs: noinline nounwind
define dso_local noundef i8 @_RNvCs6SasZNaCDcr_5cases15out_error_fixed() unnamed_addr addrspace(200) #0 !guid !137 {
start:
  %out = alloca [16 x i8], align 1, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %out)
  %rc = call noundef signext addrspace(200) i32 @c_fill_out_on_success(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %out, i64 noundef 16) #8, !mem.last_use !138, !mem.status !132
  %0 = icmp eq i32 %rc, 0
  %1 = load i8, ptr addrspace(200) %out, align 1
  %_0.sroa.0.0 = select i1 %0, i8 %1, i8 0
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %out)
  ret i8 %_0.sroa.0.0
}

; Function Attrs: noinline nounwind
define dso_local noundef i64 @_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy(ptr addrspace(200) noalias nofree noundef nonnull readonly captures(none) "mem.alloc_inbounds" "mem.own"="k=borrow,st=proved,org=type" "mem.span"="n=a1,esz=1,acc=r,nn,init=all,st=proved,org=type" %src.0, i64 noundef range(i64 0, -9223372036854775808) %src.1) unnamed_addr addrspace(200) #0 !guid !139 {
start:
  %out = alloca [16 x i8], align 1, addrspace(200)
  %local = alloca [16 x i8], align 1, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %local)
  call addrspace(200) void @llvm.memset.p200.i64(ptr addrspace(200) noundef nonnull align 1 dereferenceable(16) %local, i8 0, i64 16, i1 false)
  %_4 = icmp samesign ult i64 %src.1, 16
  br i1 %_4, label %bb1, label %bb2

bb2:                                              ; preds = %start
  call addrspace(200) void @llvm.mem.fact() [ "mem.last_use"(i64 3092153572460436110) ]
  br label %bb10

bb1:                                              ; preds = %start
  call addrspace(200) void @llvm.mem.fact() [ "mem.last_use"(i64 2882343678586320995) ]
  br label %bb10

bb10:                                             ; preds = %bb1, %bb2
  %n.sroa.0.0 = phi i64 [ %src.1, %bb1 ], [ 16, %bb2 ]
  %_7.0 = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull %local, i64 %n.sroa.0.0, i64 261)
  %_10.0 = tail call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull %src.0, i64 %n.sroa.0.0, i64 261)
  call addrspace(200) void @llvm.mem.fact() [ "mem.alloc_inbounds"(ptr addrspace(200) %_7.0) ]
  call addrspace(200) void @llvm.mem.fact() [ "mem.alloc_inbounds"(ptr addrspace(200) %_10.0) ]
  %0 = tail call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull readonly %_10.0, i64 range(i64 0, 17) %n.sroa.0.0, i64 263)
  %1 = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull %_7.0, i64 range(i64 0, 17) %n.sroa.0.0, i64 263)
  call addrspace(200) void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) nonnull align 1 %1, ptr addrspace(200) nonnull readonly align 1 %0, i64 range(i64 0, 17) %n.sroa.0.0, i1 false), !alias.scope !140, !noalias !144, !mem.last_use !146
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %out)
  call addrspace(200) void @llvm.memset.p200.i64(ptr addrspace(200) noundef nonnull align 1 dereferenceable(16) %out, i8 0, i64 16, i1 false), !mem.last_use !147, !mem.status !132
  call addrspace(200) void @zstd_set_stable_in(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %local, i64 noundef %n.sroa.0.0) #8, !mem.last_use !148, !mem.status !132
  %_0 = call noundef addrspace(200) i64 @zstd_flush_stable(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %out) #8, !mem.last_use !149, !mem.status !132
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %out)
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %local)
  ret i64 %_0
}

; Function Attrs: noinline nounwind
define dso_local noundef i64 @_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed(ptr addrspace(200) noalias nofree noundef nonnull readonly captures(none) "mem.alloc_inbounds" "mem.own"="k=borrow,st=proved,org=type" "mem.span"="n=a1,esz=1,acc=r,nn,init=all,st=proved,org=type" %src.0, i64 noundef range(i64 0, -9223372036854775808) %src.1) unnamed_addr addrspace(200) #0 !guid !150 {
start:
  %out = alloca [16 x i8], align 1, addrspace(200)
  %local = alloca [16 x i8], align 1, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %local)
  call addrspace(200) void @llvm.memset.p200.i64(ptr addrspace(200) noundef nonnull align 1 dereferenceable(16) %local, i8 0, i64 16, i1 false)
  %_4 = icmp samesign ult i64 %src.1, 16
  br i1 %_4, label %bb1, label %bb2

bb2:                                              ; preds = %start
  call addrspace(200) void @llvm.mem.fact() [ "mem.last_use"(i64 4368806853820027385) ]
  br label %bb10

bb1:                                              ; preds = %start
  call addrspace(200) void @llvm.mem.fact() [ "mem.last_use"(i64 4158996959945912270) ]
  br label %bb10

bb10:                                             ; preds = %bb1, %bb2
  %n.sroa.0.0 = phi i64 [ %src.1, %bb1 ], [ 16, %bb2 ]
  %_7.0 = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull %local, i64 %n.sroa.0.0, i64 261)
  %_10.0 = tail call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull %src.0, i64 %n.sroa.0.0, i64 261)
  call addrspace(200) void @llvm.mem.fact() [ "mem.alloc_inbounds"(ptr addrspace(200) %_7.0) ]
  call addrspace(200) void @llvm.mem.fact() [ "mem.alloc_inbounds"(ptr addrspace(200) %_10.0) ]
  %0 = tail call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull readonly %_10.0, i64 range(i64 0, 17) %n.sroa.0.0, i64 263)
  %1 = call addrspace(200) ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200) nonnull %_7.0, i64 range(i64 0, 17) %n.sroa.0.0, i64 263)
  call addrspace(200) void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) nonnull align 1 %1, ptr addrspace(200) nonnull readonly align 1 %0, i64 range(i64 0, 17) %n.sroa.0.0, i1 false), !alias.scope !151, !noalias !155, !mem.last_use !157
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %out)
  call addrspace(200) void @llvm.memset.p200.i64(ptr addrspace(200) noundef nonnull align 1 dereferenceable(16) %out, i8 0, i64 16, i1 false), !mem.last_use !158, !mem.status !132
  call addrspace(200) void @zstd_set_copied_in(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %local, i64 noundef %n.sroa.0.0) #8, !mem.last_use !159, !mem.status !132
  %_0 = call noundef addrspace(200) i64 @zstd_flush_stable(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %out) #8, !mem.last_use !160, !mem.status !132
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %out)
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %local)
  ret i64 %_0
}

; Function Attrs: noinline nounwind
define dso_local void @_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy(ptr addrspace(200) noalias nofree noundef captures(address) dereferenceable(8) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c8,esz=1,acc=rw,nn,init=all,st=proved,org=type" %owner) unnamed_addr addrspace(200) #0 !guid !161 {
start:
  %v = tail call noundef addrspace(200) ptr addrspace(200) @view_of(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %owner) #8, !mem.last_use !162, !mem.status !132
  tail call addrspace(200) void @__rust_dealloc(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %v, i64 noundef 8, i64 noundef 1) #8, !noalias !163
  ret void
}

; Function Attrs: noinline nounwind
define dso_local noundef i8 @_RNvCs6SasZNaCDcr_5cases18borrowed_ret_fixed(ptr addrspace(200) noalias nofree noundef captures(address) dereferenceable(8) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c8,esz=1,acc=rw,nn,init=all,st=proved,org=type" %owner) unnamed_addr addrspace(200) #0 !guid !168 {
start:
  %v = tail call noundef addrspace(200) ptr addrspace(200) @view_of(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %owner) #8, !mem.last_use !169, !mem.status !132
  %_0 = load i8, ptr addrspace(200) %v, align 1, !noundef !127
  ret i8 %_0
}

; Function Attrs: noinline nounwind
define dso_local noundef i8 @_RNvCs6SasZNaCDcr_5cases18uninit_input_buggy() unnamed_addr addrspace(200) #0 !guid !170 {
start:
  %buf = alloca [16 x i8], align 1, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %buf)
  %_0 = call noundef zeroext addrspace(200) i8 @c_read_input(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %buf, i64 noundef 16) #8, !mem.last_use !171, !mem.status !132
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %buf)
  ret i8 %_0
}

; Function Attrs: noinline nounwind
define dso_local noundef i8 @_RNvCs6SasZNaCDcr_5cases18uninit_input_fixed() unnamed_addr addrspace(200) #0 !guid !172 {
start:
  %buf = alloca [16 x i8], align 1, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %buf)
  call addrspace(200) void @llvm.memset.p200.i64(ptr addrspace(200) noundef nonnull align 1 dereferenceable(16) %buf, i8 0, i64 16, i1 false)
  %_0 = call noundef zeroext addrspace(200) i8 @c_read_input(ptr addrspace(200) noundef nonnull "mem.own"="k=borrow,st=assumed" %buf, i64 noundef 16) #8, !mem.last_use !173, !mem.status !132
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %buf)
  ret i8 %_0
}

; Function Attrs: noinline nounwind
define dso_local void @_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_buggy(ptr addrspace(200) noalias nofree noundef readonly align 16 captures(none) dereferenceable(32) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type" %self) unnamed_addr addrspace(200) #0 !guid !174 {
start:
  %_3 = load ptr addrspace(200), ptr addrspace(200) %self, align 16, !noundef !127
  tail call addrspace(200) void @hivex_close(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %_3) #8
  ret void
}

; Function Attrs: noinline nounwind
define dso_local void @_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed(ptr addrspace(200) noalias nofree noundef align 16 captures(none) dereferenceable(32) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type" %self) unnamed_addr addrspace(200) #0 !guid !175 {
start:
  %0 = getelementptr inbounds nuw i8, ptr addrspace(200) %self, i64 16
  %1 = load i8, ptr addrspace(200) %0, align 16, !range !125, !noundef !127, !mem.valid !127
  %_2 = trunc nuw i8 %1 to i1
  br i1 %_2, label %bb3, label %bb1

bb1:                                              ; preds = %start
  %_4 = load ptr addrspace(200), ptr addrspace(200) %self, align 16, !noundef !127
  tail call addrspace(200) void @hivex_close(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %_4) #8
  store i8 1, ptr addrspace(200) %0, align 16
  br label %bb3

bb3:                                              ; preds = %bb1, %start
  ret void
}

; Function Attrs: nounwind
define dso_local void @_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop(ptr addrspace(200) noalias nofree noundef readonly align 16 captures(none) dereferenceable(32) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type" %self) unnamed_addr addrspace(200) #2 !guid !176 {
start:
  %0 = getelementptr inbounds nuw i8, ptr addrspace(200) %self, i64 16
  %1 = load i8, ptr addrspace(200) %0, align 16, !range !125, !noundef !127, !mem.valid !127
  %_2 = trunc nuw i8 %1 to i1
  br i1 %_2, label %bb3, label %bb1

bb1:                                              ; preds = %start
  %_4 = load ptr addrspace(200), ptr addrspace(200) %self, align 16, !noundef !127
  tail call addrspace(200) void @hivex_close(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %_4) #8
  br label %bb3

bb3:                                              ; preds = %bb1, %start
  ret void
}

; Function Attrs: nounwind
define dso_local void @_RNvXs2_Cs6SasZNaCDcr_5casesNtB5_7StrcCtxNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop(ptr addrspace(200) noalias nofree noundef readonly align 16 captures(none) dereferenceable(32) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type" %self) unnamed_addr addrspace(200) #2 !guid !177 {
start:
  %0 = getelementptr inbounds nuw i8, ptr addrspace(200) %self, i64 16
  %1 = load i8, ptr addrspace(200) %0, align 16, !range !125, !noundef !127, !mem.valid !127
  %_2 = trunc nuw i8 %1 to i1
  br i1 %_2, label %bb1, label %bb3

bb3:                                              ; preds = %bb1, %start
  ret void

bb1:                                              ; preds = %start
  %_4 = load ptr addrspace(200), ptr addrspace(200) %self, align 16, !noundef !127
  tail call addrspace(200) void @alpm_free(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %_4) #8
  br label %bb3
}

; Function Attrs: nounwind
define dso_local void @_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop(ptr addrspace(200) noalias nofree noundef readonly align 16 captures(none) dereferenceable(16) "mem.alloc_inbounds" "mem.own"="k=borrow,mut,st=proved,org=type" "mem.span"="n=c1,esz=16,acc=rw,nn,al=16,init=all,st=proved,org=type" %self) unnamed_addr addrspace(200) #2 !guid !178 {
start:
  %_2 = load ptr addrspace(200), ptr addrspace(200) %self, align 16, !noundef !127
  tail call addrspace(200) void @__rust_dealloc(ptr addrspace(200) noundef "mem.own"="k=borrow,st=assumed" %_2, i64 noundef 8, i64 noundef 1) #8
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare ptr addrspace(200) @llvm.mem.claim.p200(ptr addrspace(200), i64, i64 immarg) addrspace(200) #3

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p200.p200.i64(ptr addrspace(200) noalias writeonly captures(none), ptr addrspace(200) noalias readonly captures(none), i64, i1 immarg) addrspace(200) #4

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p200(ptr addrspace(200) captures(none)) addrspace(200) #4

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(inaccessiblemem: write)
declare void @llvm.mem.fact() addrspace(200) #5

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p200(ptr addrspace(200) captures(none)) addrspace(200) #4

; Function Attrs: nounwind
declare dso_local noundef ptr addrspace(200) @__rust_alloc(i64 noundef, i64 noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local void @alpm_free(ptr addrspace(200) noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local noundef signext i32 @c_fill_out(ptr addrspace(200) noundef, i64 noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local noundef signext i32 @c_fill_out_on_success(ptr addrspace(200) noundef, i64 noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p200.i64(ptr addrspace(200) writeonly captures(none), i8, i64, i1 immarg) addrspace(200) #6

; Function Attrs: nounwind
declare dso_local void @zstd_set_stable_in(ptr addrspace(200) noundef, i64 noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local noundef i64 @zstd_flush_stable(ptr addrspace(200) noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local void @zstd_set_copied_in(ptr addrspace(200) noundef, i64 noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local noundef ptr addrspace(200) @view_of(ptr addrspace(200) noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local noundef zeroext i8 @c_read_input(ptr addrspace(200) noundef, i64 noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local void @hivex_close(ptr addrspace(200) noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nounwind
declare dso_local void @__rust_dealloc(ptr addrspace(200) noundef, i64 noundef, i64 noundef) unnamed_addr addrspace(200) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(inaccessiblemem: readwrite)
declare void @llvm.experimental.noalias.scope.decl(metadata) addrspace(200) #7

attributes #0 = { noinline nounwind "target-cpu"="generic-rv64" "target-features"="+m,+zmmul,+a,+zaamo,+zalrsc,+f,+zicsr,+d,+f,+zicsr,+c,+zca,+zicsr,+zifencei,+xcheri,+xcheripurecap" }
attributes #1 = { mustprogress nofree noinline norecurse nosync nounwind willreturn memory(none) "target-cpu"="generic-rv64" "target-features"="+m,+zmmul,+a,+zaamo,+zalrsc,+f,+zicsr,+d,+f,+zicsr,+c,+zca,+zicsr,+zifencei,+xcheri,+xcheripurecap" }
attributes #2 = { nounwind "target-cpu"="generic-rv64" "target-features"="+m,+zmmul,+a,+zaamo,+zalrsc,+f,+zicsr,+d,+f,+zicsr,+c,+zca,+zicsr,+zifencei,+xcheri,+xcheripurecap" }
attributes #3 = { nocallback nofree nosync nounwind speculatable willreturn memory(none) }
attributes #4 = { nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #5 = { nocallback nofree nosync nounwind willreturn memory(inaccessiblemem: write) }
attributes #6 = { nocallback nofree nosync nounwind willreturn memory(argmem: write) }
attributes #7 = { nocallback nofree nosync nounwind willreturn memory(inaccessiblemem: readwrite) }
attributes #8 = { nounwind }

!llvm.module.flags = !{!0, !1, !2, !4}
!llvm.ident = !{!5}
!cheri.contracts.abi = !{!6, !7, !8, !9, !10, !11, !12, !13, !14, !15, !16, !17, !18, !19, !20, !21, !22, !23, !24, !25, !26, !27, !28, !29, !30, !31, !32, !33, !34, !35, !36, !37, !38, !39, !40, !41, !42, !43, !44, !45, !46, !47, !48, !49, !50, !51, !52, !53, !54, !55, !56, !57, !58, !59, !60, !61, !62, !63, !64, !65, !66, !67, !68, !69, !70, !71, !72, !73, !74, !75, !76, !77, !78, !79, !80, !81, !82, !83, !84, !85, !86, !87, !88, !89, !90, !91, !92, !93, !94, !95, !96, !97, !98, !99, !100, !101, !102, !103}

!0 = !{i32 8, !"cheri.memsafety.abi", i32 0}
!1 = !{i32 8, !"cheri.memsafety.profile", i32 1}
!2 = !{i32 6, !"cheri.memsafety.facts", !3}
!3 = !{!"free", !"move", !"loan", !"store_into", !"owning", !"ffi", !"wipe", !"roots"}
!4 = !{i32 1, !"target-abi", !"l64pc128d"}
!5 = !{!"rustc version 1.100.0-dev"}
!6 = !{!"cheri-abi-contracts", !"1", !"cases-O2.ll"}
!7 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases10alpm_buggy", !"arg0", !"mem.span", !"n=c1,esz=1,acc=rw,nn,init=all,st=proved,org=type"}
!8 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases10alpm_buggy", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!9 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases10alpm_fixed", !"arg0", !"mem.span", !"n=c1,esz=1,acc=rw,nn,init=all,st=proved,org=type"}
!10 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases10alpm_fixed", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!11 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases11hivex_buggy", !"arg0", !"mem.own", !"k=borrow,st=assumed"}
!12 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases11hivex_fixed", !"-", !"-", !"-"}
!13 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases14owned_transfer", !"-", !"-", !"-"}
!14 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases15out_always_init", !"-", !"-", !"-"}
!15 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases15out_error_buggy", !"-", !"-", !"-"}
!16 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases15out_error_fixed", !"-", !"-", !"-"}
!17 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"arg0", !"mem.span", !"n=a1,esz=1,acc=r,nn,init=all,st=proved,org=type"}
!18 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"arg0", !"mem.own", !"k=borrow,st=proved,org=type"}
!19 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"arg0", !"mem.span", !"n=a1,esz=1,acc=r,nn,init=all,st=proved,org=type"}
!20 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"arg0", !"mem.own", !"k=borrow,st=proved,org=type"}
!21 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy", !"arg0", !"mem.span", !"n=c8,esz=1,acc=rw,nn,init=all,st=proved,org=type"}
!22 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!23 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_fixed", !"arg0", !"mem.span", !"n=c8,esz=1,acc=rw,nn,init=all,st=proved,org=type"}
!24 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_fixed", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!25 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_buggy", !"-", !"-", !"-"}
!26 = !{!"def", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_fixed", !"-", !"-", !"-"}
!27 = !{!"def", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_buggy", !"arg0", !"mem.span", !"n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type"}
!28 = !{!"def", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_buggy", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!29 = !{!"call", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_buggy", !"arg0", !"mem.span", !"n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases11hivex_buggy", !"arg"}
!30 = !{!"call", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_buggy", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases11hivex_buggy", !"arg"}
!31 = !{!"def", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed", !"arg0", !"mem.span", !"n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type"}
!32 = !{!"def", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!33 = !{!"def", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed", !"arg0", !"access", !"w"}
!34 = !{!"call", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed", !"arg0", !"mem.span", !"n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases11hivex_fixed", !"arg"}
!35 = !{!"call", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases11hivex_fixed", !"arg"}
!36 = !{!"def", !"_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg0", !"mem.span", !"n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type"}
!37 = !{!"def", !"_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!38 = !{!"def", !"_RNvXs2_Cs6SasZNaCDcr_5casesNtB5_7StrcCtxNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg0", !"mem.span", !"n=c1,esz=32,acc=rw,nn,al=16,init=0:17,st=proved,org=type"}
!39 = !{!"def", !"_RNvXs2_Cs6SasZNaCDcr_5casesNtB5_7StrcCtxNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!40 = !{!"def", !"_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg0", !"mem.span", !"n=c1,esz=16,acc=rw,nn,al=16,init=all,st=proved,org=type"}
!41 = !{!"def", !"_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg0", !"mem.own", !"k=borrow,mut,st=proved,org=type"}
!42 = !{!"call", !"__rust_alloc", !"arg0", !"arg.val", !"c8", !"_RNvCs6SasZNaCDcr_5cases14owned_transfer", !"arg"}
!43 = !{!"call", !"__rust_alloc", !"arg1", !"arg.val", !"c1", !"_RNvCs6SasZNaCDcr_5cases14owned_transfer", !"arg"}
!44 = !{!"call", !"__rust_dealloc", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy", !"arg"}
!45 = !{!"call", !"__rust_dealloc", !"arg1", !"arg.val", !"c8", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy", !"arg"}
!46 = !{!"call", !"__rust_dealloc", !"arg2", !"arg.val", !"c1", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy", !"arg"}
!47 = !{!"call", !"__rust_dealloc", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg"}
!48 = !{!"call", !"__rust_dealloc", !"arg1", !"arg.val", !"c8", !"_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg"}
!49 = !{!"call", !"__rust_dealloc", !"arg2", !"arg.val", !"c1", !"_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg"}
!50 = !{!"call", !"alpm_free", !"arg0", !"mem.span", !"n=c1,esz=1,acc=rw,nn,init=all,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases10alpm_buggy", !"fwd"}
!51 = !{!"call", !"alpm_free", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases10alpm_buggy", !"arg"}
!52 = !{!"call", !"alpm_free", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases14owned_transfer", !"arg"}
!53 = !{!"call", !"alpm_free", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvXs2_Cs6SasZNaCDcr_5casesNtB5_7StrcCtxNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg"}
!54 = !{!"call", !"c_fill_out", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases15out_always_init", !"arg"}
!55 = !{!"call", !"c_fill_out", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases15out_always_init", !"alloca"}
!56 = !{!"call", !"c_fill_out", !"arg0", !"initstate", !"uninit", !"_RNvCs6SasZNaCDcr_5cases15out_always_init", !"arg"}
!57 = !{!"call", !"c_fill_out", !"arg1", !"arg.val", !"c16", !"_RNvCs6SasZNaCDcr_5cases15out_always_init", !"arg"}
!58 = !{!"call", !"c_fill_out_on_success", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases15out_error_buggy", !"arg"}
!59 = !{!"call", !"c_fill_out_on_success", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases15out_error_buggy", !"alloca"}
!60 = !{!"call", !"c_fill_out_on_success", !"arg0", !"initstate", !"uninit", !"_RNvCs6SasZNaCDcr_5cases15out_error_buggy", !"arg"}
!61 = !{!"call", !"c_fill_out_on_success", !"arg1", !"arg.val", !"c16", !"_RNvCs6SasZNaCDcr_5cases15out_error_buggy", !"arg"}
!62 = !{!"call", !"c_fill_out_on_success", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases15out_error_fixed", !"arg"}
!63 = !{!"call", !"c_fill_out_on_success", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases15out_error_fixed", !"alloca"}
!64 = !{!"call", !"c_fill_out_on_success", !"arg0", !"initstate", !"uninit", !"_RNvCs6SasZNaCDcr_5cases15out_error_fixed", !"arg"}
!65 = !{!"call", !"c_fill_out_on_success", !"arg1", !"arg.val", !"c16", !"_RNvCs6SasZNaCDcr_5cases15out_error_fixed", !"arg"}
!66 = !{!"call", !"c_read_input", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_buggy", !"arg"}
!67 = !{!"call", !"c_read_input", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_buggy", !"alloca"}
!68 = !{!"call", !"c_read_input", !"arg0", !"initstate", !"uninit", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_buggy", !"arg"}
!69 = !{!"call", !"c_read_input", !"arg1", !"arg.val", !"c16", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_buggy", !"arg"}
!70 = !{!"call", !"c_read_input", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_fixed", !"arg"}
!71 = !{!"call", !"c_read_input", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_fixed", !"alloca"}
!72 = !{!"call", !"c_read_input", !"arg1", !"arg.val", !"c16", !"_RNvCs6SasZNaCDcr_5cases18uninit_input_fixed", !"arg"}
!73 = !{!"call", !"hivex_close", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases11hivex_buggy", !"arg"}
!74 = !{!"call", !"hivex_close", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases11hivex_fixed", !"arg"}
!75 = !{!"call", !"hivex_close", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_buggy", !"arg"}
!76 = !{!"call", !"hivex_close", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvMs0_Cs6SasZNaCDcr_5casesNtB5_4Hive11close_fixed", !"arg"}
!77 = !{!"call", !"hivex_close", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop", !"arg"}
!78 = !{!"call", !"view_of", !"arg0", !"mem.span", !"n=c8,esz=1,acc=rw,nn,init=all,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy", !"fwd"}
!79 = !{!"call", !"view_of", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_buggy", !"arg"}
!80 = !{!"call", !"view_of", !"arg0", !"mem.span", !"n=c8,esz=1,acc=rw,nn,init=all,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_fixed", !"fwd"}
!81 = !{!"call", !"view_of", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_fixed", !"arg"}
!82 = !{!"call", !"zstd_flush_stable", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"arg"}
!83 = !{!"call", !"zstd_flush_stable", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"alloca"}
!84 = !{!"call", !"zstd_flush_stable", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"arg"}
!85 = !{!"call", !"zstd_flush_stable", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"alloca"}
!86 = !{!"call", !"zstd_set_copied_in", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"arg"}
!87 = !{!"call", !"zstd_set_copied_in", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"alloca"}
!88 = !{!"call", !"zstd_set_copied_in", !"arg1", !"arg.val", !"v", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"arg"}
!89 = !{!"call", !"zstd_set_stable_in", !"arg0", !"mem.own", !"k=borrow,st=assumed", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"arg"}
!90 = !{!"call", !"zstd_set_stable_in", !"arg0", !"mem.span", !"n=c16,esz=1,acc=rw,st=proved,org=type", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"alloca"}
!91 = !{!"call", !"zstd_set_stable_in", !"arg1", !"arg.val", !"v", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"arg"}
!92 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases15out_always_init", !"body", !"access.out", !"out:c_fill_out:arg0,span=c16,extent=c1,acc=r"}
!93 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases15out_error_buggy", !"body", !"access.out", !"out:c_fill_out_on_success:arg0,span=c16,extent=c1,acc=r"}
!94 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases15out_error_fixed", !"body", !"access.out", !"out:c_fill_out_on_success:arg0,span=c16,extent=c1,acc=r"}
!95 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"body", !"mem.claim", !"bytes=v,flags=261,ptr=alloca:16"}
!96 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"body", !"mem.claim", !"bytes=v,flags=261,ptr=arg0"}
!97 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"body", !"mem.claim", !"bytes=v,flags=263,ptr=arg0"}
!98 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_buggy", !"body", !"mem.claim", !"bytes=v,flags=263,ptr=alloca:16"}
!99 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"body", !"mem.claim", !"bytes=v,flags=261,ptr=alloca:16"}
!100 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"body", !"mem.claim", !"bytes=v,flags=261,ptr=arg0"}
!101 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"body", !"mem.claim", !"bytes=v,flags=263,ptr=arg0"}
!102 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases17zstd_stable_fixed", !"body", !"mem.claim", !"bytes=v,flags=263,ptr=alloca:16"}
!103 = !{!"claim", !"_RNvCs6SasZNaCDcr_5cases18borrowed_ret_fixed", !"body", !"access.ret", !"ret:view_of,extent=c1,acc=r"}
!104 = !{i64 5689167548945612563}
!105 = !{!106, !108}
!106 = distinct !{!106, !107, !"_RNvXs2_Cs6SasZNaCDcr_5casesNtB5_7StrcCtxNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop: %self"}
!107 = distinct !{!107, !"_RNvXs2_Cs6SasZNaCDcr_5casesNtB5_7StrcCtxNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop"}
!108 = distinct !{!108, !109, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases7StrcCtxEBD_: %_1"}
!109 = distinct !{!109, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases7StrcCtxEBD_"}
!110 = !{i64 -8092364378340458941}
!111 = !{i64 472610767170815434}
!112 = !{!113, !115}
!113 = distinct !{!113, !114, !"_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop: %self"}
!114 = distinct !{!114, !"_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop"}
!115 = distinct !{!115, !116, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_: %_1"}
!116 = distinct !{!116, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_"}
!117 = !{i64 4485623353435438333}
!118 = !{i64 -8145284445050615665}
!119 = !{!120}
!120 = distinct !{!120, !121, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_: %_1"}
!121 = distinct !{!121, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases4HiveEBD_"}
!122 = !{!123}
!123 = distinct !{!123, !124, !"_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop: %self"}
!124 = distinct !{!124, !"_RNvXs1_Cs6SasZNaCDcr_5casesNtB5_4HiveNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop"}
!125 = !{i8 0, i8 2}
!126 = !{!123, !120}
!127 = !{}
!128 = !{i64 3655292780812899116}
!129 = !{i64 6081430332134193580}
!130 = !{i64 -2731879171329040463}
!131 = !{i64 2816469057646572397}
!132 = !{i64 16781312}
!133 = !{i64 3235345236929636142}
!134 = !{i64 -8252963035298218602}
!135 = !{i64 2590401991438539760}
!136 = !{i64 2380592097564424645}
!137 = !{i64 -7124651480075417130}
!138 = !{i64 2670709029282183722}
!139 = !{i64 -2892876552260274966}
!140 = !{!141, !143}
!141 = distinct !{!141, !142, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases: %dest.0"}
!142 = distinct !{!142, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases"}
!143 = distinct !{!143, !142, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases: %src.0"}
!144 = !{!145}
!145 = distinct !{!145, !142, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases: argument 2"}
!146 = !{i64 4085988432577502805, i64 3083385275620242072}
!147 = !{i64 3263777559250253416, i64 4075685858832256199, i64 3301219857869384739, i64 4082326123873831780, i64 3720096037186002916, i64 3510286143244778937, i64 3929162322561397113}
!148 = !{i64 3872516229932607801}
!149 = !{i64 4291392409249225978}
!150 = !{i64 -6458883136388957655}
!151 = !{!152, !154}
!152 = distinct !{!152, !153, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases: %dest.0"}
!153 = distinct !{!153, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases"}
!154 = distinct !{!154, !153, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases: %src.0"}
!155 = !{!156}
!156 = distinct !{!156, !153, !"_RINvNtCs42Jr3Cd12GZ_4core5slice20copy_from_slice_implhECs6SasZNaCDcr_5cases: argument 2"}
!157 = !{i64 4406621652983731721, i64 3404018495959362124}
!158 = !{i64 3584410779656482333, i64 4396319079171376252, i64 2899972594740848869, i64 4577873139228976015, i64 3318848773990358181, i64 2690906309331900239, i64 2481096415390676260}
!159 = !{i64 3109038880116243066}
!160 = !{i64 3527915059432861242}
!161 = !{i64 -4484129412742135626}
!162 = !{i64 4423927608597194156}
!163 = !{!164, !166}
!164 = distinct !{!164, !165, !"_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop: %self"}
!165 = distinct !{!165, !"_RNvXs_Cs6SasZNaCDcr_5casesNtB4_5OwnedNtNtNtCs42Jr3Cd12GZ_4core3ops4drop4Drop4drop"}
!166 = distinct !{!166, !167, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases5OwnedEBD_: %_1"}
!167 = distinct !{!167, !"_RINvNtCs42Jr3Cd12GZ_4core3ptr9drop_glueNtCs6SasZNaCDcr_5cases5OwnedEBD_"}
!168 = !{i64 9193235567884181121}
!169 = !{i64 2346680428328032323}
!170 = !{i64 -3600588413224926029}
!171 = !{i64 3595017936975065941}
!172 = !{i64 -6642638484081089488}
!173 = !{i64 4317470107777440147}
!174 = !{i64 -636728269750076644}
!175 = !{i64 -6229863923337485069}
!176 = !{i64 389569105704604659}
!177 = !{i64 -1094926185871077512}
!178 = !{i64 4260187477402375860}

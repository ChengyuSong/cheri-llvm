; [LLM-generated] RC-49: -cheri-contract-spec-slot-proofs on the purecap
; target. The slot store checks (RC-45) of rebuilt cursors:
; - fit stores begin moved up by whole elements to at most end, from the
;   entry pair: no check is left on the store (csetaddr, csc);
; - wrap stores begin + (t - begin) for t reloaded from scan's slot of the
;   same end, which is end-paired already: one compare (t < begin) and a
;   trap, not the full tag/bounds/end/whole-elements check;
; - the narrow entry check the proof rests on (fit's) also tests begin <= end
;   (sltu); scan's, with no proof resting on it, does not.
; Without the flag the stores keep the full check (cgetbase, cgetlen, ...).
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: llc -cheri-infer-elide-paired=false -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots -cheri-contract-spec-slot-proofs < %s | FileCheck %s
; RUN: llc -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -mtriple=riscv64 -target-abi l64pc128d -mattr=+m,+a,+f,+d,+c,+xcheri,+xcheripurecap -O2 -cheri-infer-bounds-checks -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots < %s | FileCheck %s --check-prefix=OFF

; CHECK-LABEL: _Z4scanPKtS0_RS0_:
; CHECK:         csetbounds
; CHECK-NOT:     sltu {{[a-z0-9]+}}, a1, a0
; CHECK:         beqz
; CHECK-LABEL: _Z4wrapPKtS0_RS0_:
; CHECK:         ccall _Z4scanPKtS0_RS0_
; CHECK-NEXT:    clc [[T:a[0-9]]], 0(sp)
; CHECK:         csetaddr [[R:a[0-9]]], s0,
; CHECK:         bltu [[T]], s0, {{.*}}
; CHECK-NEXT:  # %bb.
; CHECK-NEXT:    csc [[R]], 0(s1)
; CHECK-NOT:     cgetbase
; CHECK-LABEL: _Z3fitPKtS0_RS0_:
; CHECK:         csetbounds
; CHECK:         sltu {{[a-z0-9]+}}, a1, a3
; CHECK:         beqz
; CHECK:         csetaddr [[F:a[0-9]]], a3, a0
; CHECK:         li a0, 0
; CHECK-NEXT:    csc [[F]], 0(a2)
; CHECK-NEXT:    cret

; OFF-LABEL: _Z4wrapPKtS0_RS0_:
; OFF:           csetaddr
; OFF:           cgetbase
; OFF-LABEL: _Z3fitPKtS0_RS0_:
; OFF-NOT:       sltu {{[a-z0-9]+}}, a1, a3
; OFF:           csetaddr [[F:a[0-9]]], a3, a0
; OFF:           cgetbase

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"

@_ZL4spec = internal addrspace(200) constant [838 x i8] c"cheri.spec v1\0Afn scan(unsigned short const*, unsigned short const*, unsigned short const*&) args=3\0Apair 0 1 2\0Aslot 2 1 2\0Afn wrap(unsigned short const*, unsigned short const*, unsigned short const*&) args=3\0Apair 0 1 2\0Aslot 2 1 2\0Afn fit(unsigned short const*, unsigned short const*, unsigned short const*&) args=3\0Apair 0 1 2\0Aslot 2 1 2\0Afn fitk(unsigned short const*, unsigned short const*, unsigned short const*&) args=3\0Apair 0 1 2\0Aslot 2 1 2\0Afn badslot(unsigned short const*, unsigned short const*, unsigned short const*&) args=3\0Apair 0 1 2\0Aslot 2 1 2\0Afn down(unsigned short const*, unsigned short const*, unsigned short const*&) args=3\0Apair 0 1 2\0Aslot 2 1 2\0Afn conv2(unsigned short const*, unsigned short const*, unsigned short const*&, unsigned char*, unsigned char*, unsigned char*&) args=6\0Apair 0 1 2\0Apair 3 4 1\0Aslot 2 1 2\0Aslot 5 4 1\0A\00", section "llvm.metadata", align 1
@vn = dso_local addrspace(200) global i64 0, align 8
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @_ZL4spec], section "llvm.metadata"

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind memory(argmem: readwrite)
define dso_local noundef signext range(i32 0, 2) i32 @_Z4scanPKtS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(address) %e, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) %nxt) local_unnamed_addr addrspace(200) {
entry:
  %cmp9 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp9, label %land.rhs, label %while.end

land.rhs:                                         ; preds = %entry, %while.body
  %p.010 = phi ptr addrspace(200) [ %incdec.ptr, %while.body ], [ %b, %entry ]
  %0 = load i16, ptr addrspace(200) %p.010, align 2
  %cmp1.not = icmp eq i16 %0, 32767
  br i1 %cmp1.not, label %while.end, label %while.body

while.body:                                       ; preds = %land.rhs
  %incdec.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %p.010, i64 2
  %cmp = icmp ult ptr addrspace(200) %incdec.ptr, %e
  br i1 %cmp, label %land.rhs, label %while.end

while.end:                                        ; preds = %land.rhs, %while.body, %entry
  %p.0.lcssa = phi ptr addrspace(200) [ %b, %entry ], [ %incdec.ptr, %while.body ], [ %p.010, %land.rhs ]
  store ptr addrspace(200) %p.0.lcssa, ptr addrspace(200) %nxt, align 16
  %cmp2 = icmp ne ptr addrspace(200) %p.0.lcssa, %e
  %conv3 = zext i1 %cmp2 to i32
  ret i32 %conv3
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p200(ptr addrspace(200) captures(none)) addrspace(200)

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p200(ptr addrspace(200) captures(none)) addrspace(200)

; Function Attrs: mustprogress nofree noinline nosync nounwind memory(argmem: readwrite)
define dso_local noundef signext range(i32 0, 2) i32 @_Z4wrapPKtS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(address) %e, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) initializes((0, 16)) %nxt) local_unnamed_addr addrspace(200) {
entry:
  %t = alloca ptr addrspace(200), align 16, addrspace(200)
  call addrspace(200) void @llvm.lifetime.start.p200(ptr addrspace(200) nonnull %t)
  %call = call noundef signext addrspace(200) i32 @_Z4scanPKtS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) noundef %e, ptr addrspace(200) noundef nonnull align 16 dereferenceable(16) %t)
  %0 = load ptr addrspace(200), ptr addrspace(200) %t, align 16
  %1 = tail call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %0, ptr addrspace(200) %b)
  %add.ptr = getelementptr inbounds i8, ptr addrspace(200) %b, i64 %1
  store ptr addrspace(200) %add.ptr, ptr addrspace(200) %nxt, align 16
  call addrspace(200) void @llvm.lifetime.end.p200(ptr addrspace(200) nonnull %t)
  ret i32 %call
}

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200), ptr addrspace(200)) addrspace(200)

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(argmem: write)
define dso_local noundef signext i32 @_Z3fitPKtS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(address) %e, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) initializes((0, 16)) %nxt) local_unnamed_addr addrspace(200) {
entry:
  %add.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %b, i64 6
  %cmp.not = icmp ugt ptr addrspace(200) %add.ptr, %e
  %spec.select = select i1 %cmp.not, ptr addrspace(200) %b, ptr addrspace(200) %add.ptr
  store ptr addrspace(200) %spec.select, ptr addrspace(200) %nxt, align 16
  ret i32 0
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(argmem: readwrite)
define dso_local noundef signext range(i32 0, 65536) i32 @_Z4fitkPKtS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(address) %e, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) initializes((0, 16)) %nxt) local_unnamed_addr addrspace(200) {
entry:
  %cmp = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp, label %if.then, label %if.end

if.then:                                          ; preds = %entry
  %arrayidx = getelementptr inbounds nuw i8, ptr addrspace(200) %b, i64 2
  %0 = load i16, ptr addrspace(200) %arrayidx, align 2
  %conv = zext i16 %0 to i32
  br label %if.end

if.end:                                           ; preds = %if.then, %entry
  %x.0 = phi i32 [ %conv, %if.then ], [ 0, %entry ]
  %add.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %b, i64 6
  %cmp1.not = icmp ugt ptr addrspace(200) %add.ptr, %e
  %spec.select = select i1 %cmp1.not, ptr addrspace(200) %b, ptr addrspace(200) %add.ptr
  store ptr addrspace(200) %spec.select, ptr addrspace(200) %nxt, align 16
  ret i32 %x.0
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind memory(readwrite, target_mem: none)
define dso_local noundef signext range(i32 0, 65536) i32 @_Z7badslotPKtS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(none) %e, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) initializes((0, 16)) %nxt) local_unnamed_addr addrspace(200) {
entry:
  %0 = load volatile i64, ptr addrspace(200) @vn, align 8
  %add.ptr = getelementptr inbounds nuw [2 x i8], ptr addrspace(200) %b, i64 %0
  store ptr addrspace(200) %add.ptr, ptr addrspace(200) %nxt, align 16
  %1 = load i16, ptr addrspace(200) %b, align 2
  %conv = zext i16 %1 to i32
  ret i32 %conv
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind memory(readwrite, target_mem: none)
define dso_local noundef signext range(i32 0, 65536) i32 @_Z4downPKtS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(none) %e, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) initializes((0, 16)) %nxt) local_unnamed_addr addrspace(200) {
entry:
  %0 = load volatile i64, ptr addrspace(200) @vn, align 8
  %idx.neg = sub i64 0, %0
  %add.ptr = getelementptr inbounds [2 x i8], ptr addrspace(200) %b, i64 %idx.neg
  %1 = load volatile i64, ptr addrspace(200) @vn, align 8
  %add.ptr1 = getelementptr inbounds nuw [2 x i8], ptr addrspace(200) %add.ptr, i64 %1
  store ptr addrspace(200) %add.ptr1, ptr addrspace(200) %nxt, align 16
  %2 = load i16, ptr addrspace(200) %b, align 2
  %conv = zext i16 %2 to i32
  ret i32 %conv
}

; Function Attrs: mustprogress nofree noinline nosync nounwind memory(argmem: readwrite)
define dso_local noundef signext range(i32 0, 2) i32 @_Z5conv2PKtS0_RS0_PhS2_RS2_(ptr addrspace(200) noundef %frm, ptr addrspace(200) nofree noundef readnone captures(address) %frm_end, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) %frm_nxt, ptr addrspace(200) noundef %to, ptr addrspace(200) nofree noundef readnone %to_end, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) %to_nxt) local_unnamed_addr addrspace(200) {
entry:
  %cmp8 = icmp ult ptr addrspace(200) %frm, %frm_end
  br i1 %cmp8, label %for.body, label %for.end

for.body:                                         ; preds = %entry, %if.end
  %t.010 = phi ptr addrspace(200) [ %incdec.ptr, %if.end ], [ %to, %entry ]
  %f.09 = phi ptr addrspace(200) [ %incdec.ptr2, %if.end ], [ %frm, %entry ]
  %0 = tail call addrspace(200) i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %to_end, ptr addrspace(200) %t.010)
  %cmp1 = icmp slt i64 %0, 1
  br i1 %cmp1, label %for.end, label %if.end

if.end:                                           ; preds = %for.body
  %1 = load i16, ptr addrspace(200) %f.09, align 2
  %conv = trunc i16 %1 to i8
  %incdec.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %t.010, i64 1
  store i8 %conv, ptr addrspace(200) %t.010, align 1
  %incdec.ptr2 = getelementptr inbounds nuw i8, ptr addrspace(200) %f.09, i64 2
  %cmp = icmp ult ptr addrspace(200) %incdec.ptr2, %frm_end
  br i1 %cmp, label %for.body, label %for.end

for.end:                                          ; preds = %if.end, %for.body, %entry
  %f.0.lcssa = phi ptr addrspace(200) [ %frm, %entry ], [ %f.09, %for.body ], [ %incdec.ptr2, %if.end ]
  %t.0.lcssa = phi ptr addrspace(200) [ %to, %entry ], [ %t.010, %for.body ], [ %incdec.ptr, %if.end ]
  %r.0 = phi i32 [ 0, %entry ], [ 1, %for.body ], [ 0, %if.end ]
  store ptr addrspace(200) %f.0.lcssa, ptr addrspace(200) %frm_nxt, align 16
  store ptr addrspace(200) %t.0.lcssa, ptr addrspace(200) %to_nxt, align 16
  ret i32 %r.0
}




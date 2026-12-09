; [LLM-generated] RC-49: -cheri-contract-spec-slot-proofs drops or cuts the
; RC-45 slot store checks (-cheri-contract-spec-checks) where the function's
; entry pair (begin, end) already gives them. The pair holds at entry (checked
; at the callers, a software entry check, or the eager narrow check, which
; then also tests begin <= end).
; - scan: its store is proved by the prover (no record): the eager narrow
;   check is the RC-48 one; fit's has the extra begin <= end term, the proof
;   rests on it;
; - fit: stores a select of begin + 3 elements (under its own compare "<= end")
;   and begin: begin moved up by whole elements to at most end (proved: no
;   check);
; - fitk: the same, its pair kept as a software entry check (it reads b[1]
;   under b < e) that the proof rests on (proved);
; - wrap: stores begin + (t - begin) for t reloaded from scan's slot of the
;   same end: t is end-paired by the prover, so only "t >= begin" is left
;   (cut: one compare and a trap);
; - badslot: stores begin + n, n unknown: kept (le);
; - down: stores (begin - n) + n, not begin moved up: kept (low);
; - conv2: its second slot's store checks against the first slot's pair (the
;   stored value belongs to the other pair: kept, mixed), done only where the
;   two slots' addresses are equal (cheri.spec.slot.alias block, not
;   computed and discarded).
; Without the flag nothing of this changes.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots -cheri-contract-spec-slot-proofs -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=STATS
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots -cheri-contract-spec-slot-proofs < %s | FileCheck %s --check-prefix=SP
; RUN: opt -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots < %s | FileCheck %s --check-prefix=OFF
; RUN: opt -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots < %s > %t.off.ll
; RUN: opt -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots -cheri-contract-spec-slot-proofs=false < %s > %t.off2.ll
; RUN: cmp %t.off.ll %t.off2.ll
; RUN: opt -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots -cheri-contract-spec-slot-proofs -cheri-infer-elide-paired < %s | opt -passes=verify -disable-output

; STATS: spec_rt_entry_fns=3 spec_rt_entry_pairs=3 {{.*}}spec_rt_store=4 {{.*}}spec_rt_slot_proved=2 spec_rt_slot_cut=1 spec_rt_slotkept_le=1 spec_rt_slotkept_low=1 spec_rt_slotkept_mixed=2

; SP-LABEL: define {{.*}} @_Z4scanPKtS0_RS0_(
; SP:          %cheri.spec.narrow = call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b,
; SP-NOT:      icmp ult ptr addrspace(200) %e, %b
; SP:          %cheri.spec.narrow.ok = or i1
; SP-LABEL: define {{.*}} @_Z4wrapPKtS0_RS0_(
; SP:          %cheri.spec.rebuild.set = call {{.*}}@llvm.cheri.cap.address.set.i64(ptr addrspace(200) %b,
; SP:          %cheri.spec.rebuild = select
; SP-NEXT:     [[GE:%.*]] = icmp uge ptr addrspace(200) %{{.*}}, %b
; SP-NEXT:     [[BAD:%.*]] = xor i1 [[GE]], true
; SP-NEXT:     br i1 [[BAD]], label %cheri.spec.trap{{[0-9]*}}, label %[[OK:.*]], !prof
; SP:        [[OK]]:
; SP-NEXT:     store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) %nxt
; SP-NOT:      cheri.spec.pair.ok
; SP-LABEL: define {{.*}} @_Z3fitPKtS0_RS0_(
; SP:          %cheri.spec.narrow = call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b,
; SP:          [[LT:%.*]] = icmp ult ptr addrspace(200) %e, %b
; SP-NEXT:     [[GEB:%.*]] = xor i1 [[LT]], true
; SP:          %cheri.spec.narrow.ok = or i1
; SP:          cheri.spec.narrow.sealed:
; SP:          %spec.select = select
; SP-NEXT:     {{.*}} = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %spec.select)
; SP-NEXT:     %cheri.spec.rebuild.set = call {{.*}}@llvm.cheri.cap.address.set.i64(ptr addrspace(200) %b,
; SP-NEXT:     {{.*}} = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %b)
; SP-NEXT:     {{.*}} = icmp eq i64
; SP-NEXT:     %cheri.spec.rebuild = select i1 {{.*}}, ptr addrspace(200) %b, ptr addrspace(200) %cheri.spec.rebuild.set
; SP-NEXT:     store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) %nxt
; SP-NEXT:     ret i32 0
; SP-LABEL: define {{.*}} @_Z4fitkPKtS0_RS0_(
; SP:          %spec.select = select
; SP-NEXT:     store ptr addrspace(200) %spec.select, ptr addrspace(200) %nxt
; SP-NEXT:     ret i32
; SP-LABEL: define {{.*}} @_Z7badslotPKtS0_RS0_(
; SP:          %add.ptr = getelementptr inbounds nuw [2 x i8], ptr addrspace(200) %b
; SP:          %cheri.spec.pair.ok = or i1
; SP:          store ptr addrspace(200) %add.ptr, ptr addrspace(200) %nxt
; SP-LABEL: define {{.*}} @_Z4downPKtS0_RS0_(
; SP:          %cheri.spec.pair.ok = or i1
; SP:          store ptr addrspace(200) %add.ptr1, ptr addrspace(200) %nxt
; SP-LABEL: define {{.*}} @_Z5conv2PKtS0_RS0_PhS2_RS2_(
; SP:          store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) %frm_nxt
; SP:          {{.*}} = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %to_nxt)
; SP-NEXT:     {{.*}} = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %frm_nxt)
; SP-NEXT:     [[EQ:%.*]] = icmp eq i64
; SP-NEXT:     br i1 [[EQ]], label %cheri.spec.slot.alias{{[0-9]*}}, label %[[ST:.*]], !prof
; SP:        cheri.spec.slot.alias{{[0-9]*}}:
; SP:          %cheri.spec.pair.ok = or i1
; SP:          store ptr addrspace(200) %cheri.spec.rebuild{{[0-9]*}}, ptr addrspace(200) %to_nxt

; OFF-LABEL: define {{.*}} @_Z4wrapPKtS0_RS0_(
; OFF-NOT:     icmp uge
; OFF:         store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) %nxt
; OFF-LABEL: define {{.*}} @_Z3fitPKtS0_RS0_(
; OFF:         %cheri.spec.narrow = call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b,
; OFF-NOT:     icmp ult ptr addrspace(200) %e, %b
; OFF:         %cheri.spec.narrow.ok = or i1
; OFF:         %cheri.spec.pair.ok = or i1
; OFF:         store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) %nxt
; OFF-LABEL: define {{.*}} @_Z5conv2PKtS0_RS0_PhS2_RS2_(
; OFF-NOT:     cheri.spec.slot.alias
; OFF:         %cheri.spec.slot.ok = or i1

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




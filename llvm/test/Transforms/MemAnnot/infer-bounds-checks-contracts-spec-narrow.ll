; [LLM-generated] RC-47, RC-48: -cheri-contract-spec-narrow checks an entry pair
; (begin, end) of -cheri-contract-spec-checks by narrowing begin instead of
; the software check: cap.diff(end, begin), CSetBounds (not exact: the
; request is checked against begin's capability before rounding, a bad one
; clears the tag so the first access faults; every access is proved inside
; [begin, end), so the rounding slack is never used), plus a residual
; whole-element check (and/branch to llvm.trap) when an access is proved by
; "p <u end" alone. All uses of begin take the narrowed pointer.
; - sum16: narrowed (residual: esz 2);
; - outer: narrowed; passes begin to sum16, whose annotation is the same
;   pair (passed=1): RC-48, sum16 gets the original begin (no narrowed value
;   leaves the function), and outer so checks the pair at entry by the
;   narrowed capability's tag (eager);
; kept as software checks:
; - keep: a derived pointer is stored to a global (escape_store);
; - first: a derived pointer is returned (escape_ret);
; - back: reads p[-1], below begin (below);
; - len: reads begin's capability length (cap_read);
; - odd: reads p[1] under p < end (access);
; - copy: stores the cursor to its out-parameter slot (slot);
; - keepm: stores (begin - 4) + 2, keep1: stores begin - 2 (escape_store).
; With -cheri-contract-spec-narrow-slots (RC-48) a value leaving the function
; is rebuilt from the original begin (CSetAddr(begin, address)), the very
; capability the receiver got before, and the pair is checked at entry by the
; narrowed capability's tag: keep (a store to a global) and copy (the slot)
; are narrowed so; first stays (mixed: it returns end or a cursor), keepm
; stays (rebuild_low: (begin - 4) + 2 is neither begin moved up nor one
; step from begin, so CSetAddr could keep a tag the two steps cleared);
; keep1 is narrowed (one CIncOffset from begin is CSetAddr to its address).
; RC-50 (sealed begin: CSetBounds, CSetAddr and CIncOffset clear the tag of a
; sealed capability, CSetAddr/CIncOffset even to the same address): the
; eager check passes a sealed begin (cheri.spec.narrow.sealed: only reached
; when the tag verdict fails; whole elements and begin <= end), the first
; access through the untagged narrowed pointer faults as the unmodified
; program's does, and a rebuilt value with begin's own address is begin
; itself (a select), as the unmodified program's is when it is begin.
; Without -cheri-contract-spec-checks, or with the flag off, nothing changes.
; [LLM-generated] RC-50: the spec stack (-cheri-contract-spec, -spec-checks,
; -spec-narrow, -spec-narrow-slots, -spec-slot-proofs, -cheri-infer-elide-paired),
; -cheri-contract-param-pairs and -cheri-contract-modref are on by default, and
; -cheri-contract-spec-unchecked is off. The RUN lines below name =false (or =true
; for -unchecked) for every part this test checks as off, so they run as before.
; RUN: opt -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=STATS
; RUN: opt -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow < %s | FileCheck %s
; RUN: opt -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots < %s | FileCheck %s --check-prefix=SLOTS
; RUN: opt -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks < %s > %t.ec.ll
; RUN: opt -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow=false < %s > %t.ec2.ll
; RUN: cmp %t.ec.ll %t.ec2.ll
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false < %s > %t.chk.ll
; RUN: opt -cheri-contract-spec-checks=false -cheri-contract-spec-narrow-slots=false -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -S -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-narrow < %s > %t.chk2.ll
; RUN: cmp %t.chk.ll %t.chk2.ll
; RUN: opt -cheri-contract-spec-slot-proofs=false -S -passes=cheri-infer-bounds-checks,cheri-bounds-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots -cheri-infer-elide-paired < %s | opt -passes=verify -disable-output

; RUN: opt -cheri-contract-spec-slot-proofs=false -cheri-infer-elide-paired=false -disable-output -passes=cheri-infer-bounds-checks,cheri-spec-lowering -cheri-contract-facts -cheri-contract-devirt -cheri-contract-param-pairs -cheri-contract-modref -cheri-contract-spec -cheri-contract-spec-unchecked=false -cheri-contract-spec-checks -cheri-contract-spec-narrow -cheri-contract-spec-narrow-slots -cheri-infer-bounds-stats < %s 2>&1 | FileCheck %s --check-prefix=STATS-SLOTS
; STATS: spec_rt_entry_fns=8 spec_rt_entry_pairs=8 {{.*}}spec_rt_narrow=2 spec_rt_narrow_resid=1 spec_rt_narrow_passed=1 spec_rt_narrow_rebuilt=0 spec_rt_narrow_eager=1 spec_rt_kept_access=1 spec_rt_kept_below=1 spec_rt_kept_cap_read=1 spec_rt_kept_escape_ret=1 spec_rt_kept_escape_store=3 spec_rt_kept_slot=1
; STATS-SLOTS: spec_rt_entry_fns=5 spec_rt_entry_pairs=5 {{.*}}spec_rt_narrow=5 spec_rt_narrow_resid=1 spec_rt_narrow_passed=1 spec_rt_narrow_rebuilt=3 spec_rt_narrow_eager=4 spec_rt_kept_access=1 spec_rt_kept_below=1 spec_rt_kept_cap_read=1 spec_rt_kept_mixed=1 spec_rt_kept_rebuild_low=1

; CHECK-LABEL: define {{.*}} @_Z5sum16PKtS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    [[LEN:%.*]] = call {{.*}}i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
; CHECK-NEXT:    %cheri.spec.narrow = call {{.*}}ptr addrspace(200) @llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b, i64 [[LEN]])
; CHECK-NEXT:    [[R:%.*]] = and i64 [[LEN]], 1
; CHECK-NEXT:    [[W:%.*]] = icmp eq i64 [[R]], 0
; CHECK-NEXT:    [[BAD:%.*]] = xor i1 [[W]], true
; CHECK-NEXT:    br i1 [[BAD]], label %cheri.spec.trap, label %[[OK:.*]], !prof
; CHECK:       cheri.spec.trap:
; CHECK-NEXT:    call {{.*}}void @llvm.trap()
; CHECK:       [[OK]]:
; CHECK-NEXT:    icmp ult ptr addrspace(200) %cheri.spec.narrow, %e
; CHECK:         %p.06 = phi ptr addrspace(200) [ %incdec.ptr, %for.body ], [ %cheri.spec.narrow, %[[OK]] ]
; CHECK-NEXT:    %s.05 = phi
; CHECK-NEXT:    load i16, ptr addrspace(200) %p.06
; CHECK-NOT:     cap.tag.get
; CHECK-LABEL: define {{.*}} @_Z4keepPKtS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)
; CHECK-NOT:     cheri.spec.narrow
; CHECK-LABEL: define {{.*}} @_Z5firstPKtS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)
; CHECK-LABEL: define {{.*}} @_Z4backPKtS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)
; CHECK-LABEL: define {{.*}} @_Z3lenPKtS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)
; CHECK-LABEL: define {{.*}} @_Z3oddPKhS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)
; CHECK-LABEL: define {{.*}} @_Z5outerPKtS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    [[LEN:%.*]] = call {{.*}}i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
; CHECK-NEXT:    %cheri.spec.narrow = call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b, i64 [[LEN]])
; CHECK-NEXT:    [[TAG:%.*]] = call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %cheri.spec.narrow)
; CHECK-NEXT:    [[R:%.*]] = and i64 [[LEN]], 1
; CHECK-NEXT:    [[W:%.*]] = icmp eq i64 [[R]], 0
; CHECK-NEXT:    [[TW:%.*]] = and i1 [[TAG]], [[W]]
; CHECK-NEXT:    [[EMPTY:%.*]] = icmp eq i64 [[LEN]], 0
; CHECK-NEXT:    %cheri.spec.narrow.ok = or i1 [[TW]], [[EMPTY]]
; CHECK-NEXT:    [[BAD:%.*]] = xor i1 %cheri.spec.narrow.ok, true
; CHECK-NEXT:    br i1 [[BAD]], label %cheri.spec.narrow.sealed, label %[[OK:.*]], !prof
; CHECK:       cheri.spec.narrow.sealed:
; CHECK-NEXT:    call {{.*}}i1 @llvm.cheri.cap.sealed.get(ptr addrspace(200) %b)
; CHECK:       cheri.spec.trap:
; CHECK-NEXT:    call {{.*}}void @llvm.trap()
; CHECK:       [[OK]]:
; CHECK-NEXT:    call {{.*}}i32 @_Z5sum16PKtS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) noundef %e)
; CHECK:         load i16, ptr addrspace(200) %cheri.spec.narrow
; CHECK-LABEL: define {{.*}} @_Z4copyPKhS0_RS0_(
; CHECK-NEXT:  entry:
; CHECK-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)

; SLOTS-LABEL: define {{.*}} @_Z4keepPKtS0_(
; SLOTS-NEXT:  entry:
; SLOTS-NEXT:    [[LEN:%.*]] = call {{.*}}i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
; SLOTS-NEXT:    %cheri.spec.narrow = call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b, i64 [[LEN]])
; SLOTS-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %cheri.spec.narrow)
; SLOTS:         %cheri.spec.narrow.ok = or i1
; SLOTS:       cheri.spec.trap:
; SLOTS:         load i16, ptr addrspace(200) %p.07
; SLOTS:         %p.0.lcssa = phi ptr addrspace(200) [ %cheri.spec.narrow, %{{.*}} ], [ %incdec.ptr,
; SLOTS-NEXT:    [[A:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %p.0.lcssa)
; SLOTS-NEXT:    %cheri.spec.rebuild.set = call {{.*}}ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200) %b, i64 [[A]])
; SLOTS-NEXT:    [[AB:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %b)
; SLOTS-NEXT:    [[EQ:%.*]] = icmp eq i64 [[A]], [[AB]]
; SLOTS-NEXT:    %cheri.spec.rebuild = select i1 [[EQ]], ptr addrspace(200) %b, ptr addrspace(200) %cheri.spec.rebuild.set
; SLOTS-NEXT:    store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) @saved
; SLOTS-LABEL: define {{.*}} @_Z5firstPKtS0_(
; SLOTS-NEXT:  entry:
; SLOTS-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)
; SLOTS-LABEL: define {{.*}} @_Z4copyPKhS0_RS0_(
; SLOTS-NEXT:  entry:
; SLOTS-NEXT:    [[LEN:%.*]] = call {{.*}}i64 @llvm.cheri.cap.diff.i64(ptr addrspace(200) %e, ptr addrspace(200) %b)
; SLOTS-NEXT:    %cheri.spec.narrow = call {{.*}}@llvm.cheri.cap.bounds.set.i64(ptr addrspace(200) %b, i64 [[LEN]])
; SLOTS-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %cheri.spec.narrow)
; SLOTS:         load i8, ptr addrspace(200) %p.06
; SLOTS:         %p.0.lcssa = phi ptr addrspace(200) [ %cheri.spec.narrow, %{{.*}} ], [ %incdec.ptr,
; SLOTS-NEXT:    %s.0.lcssa = phi
; SLOTS-NEXT:    [[A:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %p.0.lcssa)
; SLOTS-NEXT:    %cheri.spec.rebuild.set = call {{.*}}ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200) %b, i64 [[A]])
; SLOTS-NEXT:    [[AB:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %b)
; SLOTS-NEXT:    [[EQ:%.*]] = icmp eq i64 [[A]], [[AB]]
; SLOTS-NEXT:    %cheri.spec.rebuild = select i1 [[EQ]], ptr addrspace(200) %b, ptr addrspace(200) %cheri.spec.rebuild.set
; SLOTS-NEXT:    store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) %nxt
; SLOTS-NEXT:    ret i32
; SLOTS-LABEL: define {{.*}} @_Z5keepmPKtS0_(
; SLOTS-NEXT:  entry:
; SLOTS-NEXT:    call {{.*}}i1 @llvm.cheri.cap.tag.get(ptr addrspace(200) %b)
; SLOTS-NOT:     cheri.spec.rebuild
; SLOTS-LABEL: define {{.*}} @_Z5keep1PKtS0_(
; SLOTS:         %cheri.spec.narrow = call
; SLOTS:         %q = getelementptr i8, ptr addrspace(200) %cheri.spec.narrow, i64 -2
; SLOTS-NEXT:    [[A:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %q)
; SLOTS-NEXT:    %cheri.spec.rebuild.set = call {{.*}}ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200) %b, i64 [[A]])
; SLOTS-NEXT:    [[AB:%.*]] = call {{.*}}i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %b)
; SLOTS-NEXT:    [[EQ:%.*]] = icmp eq i64 [[A]], [[AB]]
; SLOTS-NEXT:    %cheri.spec.rebuild = select i1 [[EQ]], ptr addrspace(200) %b, ptr addrspace(200) %cheri.spec.rebuild.set
; SLOTS-NEXT:    store ptr addrspace(200) %cheri.spec.rebuild, ptr addrspace(200) @saved

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"


@_ZL4spec = internal addrspace(200) constant [768 x i8] c"cheri.spec v1\0Afn sum16(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0Afn keep(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0Afn first(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0Afn back(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0Afn len(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0Afn odd(unsigned char const*, unsigned char const*) args=2\0Apair 0 1 1\0Afn outer(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0Afn copy(unsigned char const*, unsigned char const*, unsigned char const*&) args=3\0Apair 0 1 1\0Aslot 2 1 1\0Afn keepm(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0Afn keep1(unsigned short const*, unsigned short const*) args=2\0Apair 0 1 2\0A\00", section "llvm.metadata", align 1
@saved = dso_local local_unnamed_addr addrspace(200) global ptr addrspace(200) null, align 16
@llvm.compiler.used = appending addrspace(200) global [1 x ptr addrspace(200)] [ptr addrspace(200) @_ZL4spec], section "llvm.metadata"

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(argmem: read)
define dso_local noundef signext i32 @_Z5sum16PKtS0_(ptr addrspace(200) nofree noundef readonly captures(address) %b, ptr addrspace(200) nofree noundef readnone captures(address) %e) local_unnamed_addr addrspace(200)  {
entry:
  %cmp4 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp4, label %for.body, label %for.cond.cleanup

for.cond.cleanup:                                 ; preds = %for.body, %entry
  %s.0.lcssa = phi i32 [ 0, %entry ], [ %add, %for.body ]
  ret i32 %s.0.lcssa

for.body:                                         ; preds = %entry, %for.body
  %p.06 = phi ptr addrspace(200) [ %incdec.ptr, %for.body ], [ %b, %entry ]
  %s.05 = phi i32 [ %add, %for.body ], [ 0, %entry ]
  %0 = load i16, ptr addrspace(200) %p.06, align 2
  %conv = zext i16 %0 to i32
  %add = add i32 %s.05, %conv
  %incdec.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %p.06, i64 2
  %cmp = icmp ult ptr addrspace(200) %incdec.ptr, %e
  br i1 %cmp, label %for.body, label %for.cond.cleanup
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind memory(write, argmem: read, inaccessiblemem: none, target_mem: none)
define dso_local noundef signext i32 @_Z4keepPKtS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(address) %e) local_unnamed_addr addrspace(200)  {
entry:
  %cmp5 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp5, label %for.body, label %for.end

for.body:                                         ; preds = %entry, %for.body
  %p.07 = phi ptr addrspace(200) [ %incdec.ptr, %for.body ], [ %b, %entry ]
  %s.06 = phi i32 [ %add, %for.body ], [ 0, %entry ]
  %0 = load i16, ptr addrspace(200) %p.07, align 2
  %conv = zext i16 %0 to i32
  %add = add i32 %s.06, %conv
  %incdec.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %p.07, i64 2
  %cmp = icmp ult ptr addrspace(200) %incdec.ptr, %e
  br i1 %cmp, label %for.body, label %for.end

for.end:                                          ; preds = %for.body, %entry
  %s.0.lcssa = phi i32 [ 0, %entry ], [ %add, %for.body ]
  %p.0.lcssa = phi ptr addrspace(200) [ %b, %entry ], [ %incdec.ptr, %for.body ]
  store ptr addrspace(200) %p.0.lcssa, ptr addrspace(200) @saved, align 16
  ret i32 %s.0.lcssa
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(argmem: read)
define dso_local noundef ptr addrspace(200) @_Z5firstPKtS0_(ptr addrspace(200) nofree noundef readonly captures(address, ret: address, provenance) %b, ptr addrspace(200) nofree noundef readnone captures(address, ret: address, provenance) %e) local_unnamed_addr addrspace(200)  {
entry:
  %cmp7 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp7, label %for.body, label %cleanup

for.body:                                         ; preds = %entry, %for.inc
  %p.08 = phi ptr addrspace(200) [ %incdec.ptr, %for.inc ], [ %b, %entry ]
  %0 = load i16, ptr addrspace(200) %p.08, align 2
  %cmp1 = icmp eq i16 %0, 0
  br i1 %cmp1, label %cleanup, label %for.inc

for.inc:                                          ; preds = %for.body
  %incdec.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %p.08, i64 2
  %cmp = icmp ult ptr addrspace(200) %incdec.ptr, %e
  br i1 %cmp, label %for.body, label %cleanup

cleanup:                                          ; preds = %for.body, %for.inc, %entry
  %1 = phi ptr addrspace(200) [ %e, %entry ], [ %e, %for.inc ], [ %p.08, %for.body ]
  ret ptr addrspace(200) %1
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(argmem: read)
define dso_local noundef signext i32 @_Z4backPKtS0_(ptr addrspace(200) nofree noundef readonly captures(address) %b, ptr addrspace(200) nofree noundef readnone captures(address) %e) local_unnamed_addr addrspace(200)  {
entry:
  %cmp7 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp7, label %for.body, label %for.cond.cleanup

for.cond.cleanup:                                 ; preds = %for.body, %entry
  %s.0.lcssa = phi i32 [ 0, %entry ], [ %add2, %for.body ]
  ret i32 %s.0.lcssa

for.body:                                         ; preds = %entry, %for.body
  %p.09 = phi ptr addrspace(200) [ %incdec.ptr, %for.body ], [ %b, %entry ]
  %s.08 = phi i32 [ %add2, %for.body ], [ 0, %entry ]
  %0 = load i16, ptr addrspace(200) %p.09, align 2
  %conv = zext i16 %0 to i32
  %arrayidx = getelementptr inbounds i8, ptr addrspace(200) %p.09, i64 -2
  %1 = load i16, ptr addrspace(200) %arrayidx, align 2
  %conv1 = zext i16 %1 to i32
  %add = add i32 %s.08, %conv
  %add2 = add i32 %add, %conv1
  %incdec.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %p.09, i64 2
  %cmp = icmp ult ptr addrspace(200) %incdec.ptr, %e
  br i1 %cmp, label %for.body, label %for.cond.cleanup
}

; Function Attrs: mustprogress nofree noinline nosync nounwind willreturn memory(none)
define dso_local noundef i64 @_Z3lenPKtS0_(ptr addrspace(200) nofree noundef readnone %b, ptr addrspace(200) nofree noundef readnone captures(address) %e) local_unnamed_addr addrspace(200)  {
entry:
  %cmp = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp, label %cond.true, label %cond.end

cond.true:                                        ; preds = %entry
  %0 = tail call addrspace(200) i64 @llvm.cheri.cap.length.get.i64(ptr addrspace(200) %b)
  br label %cond.end

cond.end:                                         ; preds = %entry, %cond.true
  %cond = phi i64 [ %0, %cond.true ], [ 0, %entry ]
  ret i64 %cond
}

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare i64 @llvm.cheri.cap.length.get.i64(ptr addrspace(200)) addrspace(200) 

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(argmem: read)
define dso_local noundef signext i32 @_Z3oddPKhS0_(ptr addrspace(200) nofree noundef readonly captures(address) %b, ptr addrspace(200) nofree noundef readnone captures(address) %e) local_unnamed_addr addrspace(200)  {
entry:
  %cmp4 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp4, label %for.body, label %for.cond.cleanup

for.cond.cleanup:                                 ; preds = %for.body, %entry
  %s.0.lcssa = phi i32 [ 0, %entry ], [ %add, %for.body ]
  ret i32 %s.0.lcssa

for.body:                                         ; preds = %entry, %for.body
  %p.06 = phi ptr addrspace(200) [ %arrayidx, %for.body ], [ %b, %entry ]
  %s.05 = phi i32 [ %add, %for.body ], [ 0, %entry ]
  %arrayidx = getelementptr inbounds nuw i8, ptr addrspace(200) %p.06, i64 1
  %0 = load i8, ptr addrspace(200) %arrayidx, align 1
  %conv = zext i8 %0 to i32
  %add = add i32 %s.05, %conv
  %cmp = icmp ult ptr addrspace(200) %arrayidx, %e
  br i1 %cmp, label %for.body, label %for.cond.cleanup
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn memory(argmem: read)
define dso_local noundef signext i32 @_Z5outerPKtS0_(ptr addrspace(200) nofree noundef readonly captures(address) %b, ptr addrspace(200) nofree noundef readnone captures(address) %e) local_unnamed_addr addrspace(200)  {
entry:
  %call = tail call noundef signext addrspace(200) i32 @_Z5sum16PKtS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) noundef %e)
  %cmp = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp, label %cond.true, label %cond.end

cond.true:                                        ; preds = %entry
  %0 = load i16, ptr addrspace(200) %b, align 2
  %conv = zext i16 %0 to i32
  br label %cond.end

cond.end:                                         ; preds = %entry, %cond.true
  %cond = phi i32 [ %conv, %cond.true ], [ 0, %entry ]
  %add = add i32 %cond, %call
  ret i32 %add
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind memory(argmem: readwrite)
define dso_local noundef signext i32 @_Z4copyPKhS0_RS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) nofree noundef readnone captures(address) %e, ptr addrspace(200) nofree noundef nonnull writeonly align 16 captures(none) dereferenceable(16) %nxt) local_unnamed_addr addrspace(200)  {
entry:
  %cmp5 = icmp ult ptr addrspace(200) %b, %e
  br i1 %cmp5, label %for.body, label %for.end

for.body:                                         ; preds = %entry, %for.body
  %s.07 = phi i32 [ %add, %for.body ], [ 0, %entry ]
  %p.06 = phi ptr addrspace(200) [ %incdec.ptr, %for.body ], [ %b, %entry ]
  %0 = load i8, ptr addrspace(200) %p.06, align 1
  %conv = zext i8 %0 to i32
  %add = add nuw nsw i32 %s.07, %conv
  %incdec.ptr = getelementptr inbounds nuw i8, ptr addrspace(200) %p.06, i64 1
  %cmp = icmp ult ptr addrspace(200) %incdec.ptr, %e
  br i1 %cmp, label %for.body, label %for.end

for.end:                                          ; preds = %for.body, %entry
  %p.0.lcssa = phi ptr addrspace(200) [ %b, %entry ], [ %incdec.ptr, %for.body ]
  %s.0.lcssa = phi i32 [ 0, %entry ], [ %add, %for.body ]
  store ptr addrspace(200) %p.0.lcssa, ptr addrspace(200) %nxt, align 16
  ret i32 %s.0.lcssa
}

; [LLM-generated] RC-48: stores (begin - 4) + 2 (two steps, down then up: not
; "begin moved up", nor one step from begin)
define dso_local void @_Z5keepmPKtS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) noundef %e) local_unnamed_addr addrspace(200) {
entry:
  %m = getelementptr i8, ptr addrspace(200) %b, i64 -4
  %q = getelementptr i8, ptr addrspace(200) %m, i64 2
  store ptr addrspace(200) %q, ptr addrspace(200) @saved, align 16
  ret void
}

; [LLM-generated] RC-48: stores begin - 2 (one step from begin)
define dso_local void @_Z5keep1PKtS0_(ptr addrspace(200) noundef %b, ptr addrspace(200) noundef %e) local_unnamed_addr addrspace(200) {
entry:
  %q = getelementptr i8, ptr addrspace(200) %b, i64 -2
  store ptr addrspace(200) %q, ptr addrspace(200) @saved, align 16
  ret void
}

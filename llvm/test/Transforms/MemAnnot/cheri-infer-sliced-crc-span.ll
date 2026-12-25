; [LLM-generated] Sliced-traversal span inference (xz lzma_crc32).
; cheri-infer-init records the constant bytes read before any write as an
; init= placeholder span (n=c1,esz=1 for the byte loads of the alignment head).
; That prefix is not the extent: cheri-infer-bounds-checks must replace it with
; the length argument when the buffer is walked to
; aligned_buf + (remaining & -8) and the prefix advanced the pointer and
; decremented the remaining length in lockstep.
; RUN: opt -S -passes='cheri-infer-init,cheri-infer-bounds-checks' < %s | FileCheck %s
; RUN: opt -S -passes='cheri-infer-alloc-const,cheri-infer-init,cheri-temporal-own,cheri-emit-contracts,cheri-link-contracts,cheri-infer-bounds-checks' < %s | FileCheck %s

target datalayout = "e-m:e-p:64:64-pfe200:128:128:128:64-i64:64-i128:128-n32:64-S128-A200-P200-G200"
target triple = "riscv64-unknown-freebsd16"

@lzma_crc32_table = hidden addrspace(200) constant [8 x [256 x i32]] zeroinitializer

; CHECK-LABEL: define dso_local signext i32 @lzma_crc32(ptr addrspace(200) noundef{{.*}}"mem.span"="len=a1,unit=b,esz=1,acc=r,init=all,st=assumed,org=infer" %buf, i64 noundef %size,
; CHECK-LABEL: define void @wrap_crc(ptr addrspace(200){{.*}}"mem.span"="len=a1,unit=b,esz=1,acc=r,init=all,st=assumed,org=infer" %buf, i64 %size)
; The head decrements the remaining length by 2 per byte: no lockstep budget,
; so the placeholder is not replaced by the length argument.
; CHECK-LABEL: define dso_local signext i32 @neg_unsynced_prefix(
; CHECK-NOT: len=a1
; CHECK: ret i32

define dso_local signext i32 @lzma_crc32(ptr addrspace(200) noundef %buf, i64 noundef %size, i32 noundef signext %crc) local_unnamed_addr addrspace(200) #0 {
entry:
  %not.i = xor i32 %crc, -1
  %cmp.i = icmp ugt i64 %size, 8
  br i1 %cmp.i, label %while.cond.preheader.i, label %if.end.i

while.cond.preheader.i:                           ; preds = %entry
  %0 = tail call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %buf)
  %and2.i = and i64 %0, 7
  %1 = tail call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200) %buf, i64 %and2.i)
  %tobool.not3.i = icmp eq ptr addrspace(200) %1, null
  br i1 %tobool.not3.i, label %while.end.i, label %while.body.i

while.body.i:                                     ; preds = %while.body.i, %while.cond.preheader.i
  %buf.addr.06.i = phi ptr addrspace(200) [ %incdec.ptr.i, %while.body.i ], [ %buf, %while.cond.preheader.i ]
  %size.addr.05.i = phi i64 [ %dec.i, %while.body.i ], [ %size, %while.cond.preheader.i ]
  %crc.addr.04.i = phi i32 [ %xor2.i, %while.body.i ], [ %not.i, %while.cond.preheader.i ]
  %incdec.ptr.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.06.i, i64 1
  %2 = load i8, ptr addrspace(200) %buf.addr.06.i, align 1
  %conv.i = zext i8 %2 to i32
  %and1.i = and i32 %crc.addr.04.i, 255
  %xor.i = xor i32 %and1.i, %conv.i
  %idxprom.i = zext nneg i32 %xor.i to i64
  %arrayidx.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) @lzma_crc32_table, i64 %idxprom.i
  %3 = load i32, ptr addrspace(200) %arrayidx.i, align 4
  %shr.i = lshr i32 %crc.addr.04.i, 8
  %xor2.i = xor i32 %3, %shr.i
  %dec.i = add i64 %size.addr.05.i, -1
  %4 = tail call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) nonnull %incdec.ptr.i)
  %and.i = and i64 %4, 7
  %5 = tail call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200) nonnull %incdec.ptr.i, i64 %and.i)
  %tobool.not.i = icmp eq ptr addrspace(200) %5, null
  br i1 %tobool.not.i, label %while.end.i, label %while.body.i

while.end.i:                                      ; preds = %while.body.i, %while.cond.preheader.i
  %crc.addr.0.lcssa.i = phi i32 [ %not.i, %while.cond.preheader.i ], [ %xor2.i, %while.body.i ]
  %size.addr.0.lcssa.i = phi i64 [ %size, %while.cond.preheader.i ], [ %dec.i, %while.body.i ]
  %buf.addr.0.lcssa.i = phi ptr addrspace(200) [ %buf, %while.cond.preheader.i ], [ %incdec.ptr.i, %while.body.i ]
  %and3.i = and i64 %size.addr.0.lcssa.i, -8
  %add.ptr.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.0.lcssa.i, i64 %and3.i
  %and4.i = and i64 %size.addr.0.lcssa.i, 7
  %cmp69.not.i = icmp eq i64 %and3.i, 0
  br i1 %cmp69.not.i, label %if.end.i, label %while.body8.i

while.body8.i:                                    ; preds = %while.body8.i, %while.end.i
  %buf.addr.111.i = phi ptr addrspace(200) [ %add.ptr29.i, %while.body8.i ], [ %buf.addr.0.lcssa.i, %while.end.i ]
  %crc.addr.110.i = phi i32 [ %xor47.i, %while.body8.i ], [ %crc.addr.0.lcssa.i, %while.end.i ]
  call addrspace(200) void @llvm.assume(i1 true) [ "align"(ptr addrspace(200) %buf.addr.111.i, i64 4) ]
  %num.0.copyload.i.i = load i32, ptr addrspace(200) %buf.addr.111.i, align 4
  %xor9.i = xor i32 %num.0.copyload.i.i, %crc.addr.110.i
  %add.ptr10.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.111.i, i64 4
  %and11.i = and i32 %xor9.i, 255
  %idxprom12.i = zext nneg i32 %and11.i to i64
  %arrayidx13.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 7168), i64 %idxprom12.i
  %6 = load i32, ptr addrspace(200) %arrayidx13.i, align 4
  %shr14.i = lshr i32 %xor9.i, 8
  %and15.i = and i32 %shr14.i, 255
  %idxprom16.i = zext nneg i32 %and15.i to i64
  %arrayidx17.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 6144), i64 %idxprom16.i
  %7 = load i32, ptr addrspace(200) %arrayidx17.i, align 4
  %shr19.i = lshr i32 %xor9.i, 16
  %and20.i = and i32 %shr19.i, 255
  %idxprom21.i = zext nneg i32 %and20.i to i64
  %arrayidx22.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 5120), i64 %idxprom21.i
  %8 = load i32, ptr addrspace(200) %arrayidx22.i, align 4
  %shr24.i = lshr i32 %xor9.i, 24
  %idxprom25.i = zext nneg i32 %shr24.i to i64
  %arrayidx26.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 4096), i64 %idxprom25.i
  %9 = load i32, ptr addrspace(200) %arrayidx26.i, align 4
  %num.0.copyload.i1.i = load i32, ptr addrspace(200) %add.ptr10.i, align 4
  %add.ptr29.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.111.i, i64 8
  %and30.i = and i32 %num.0.copyload.i1.i, 255
  %idxprom31.i = zext nneg i32 %and30.i to i64
  %arrayidx32.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 3072), i64 %idxprom31.i
  %10 = load i32, ptr addrspace(200) %arrayidx32.i, align 4
  %shr33.i = lshr i32 %num.0.copyload.i1.i, 8
  %and34.i = and i32 %shr33.i, 255
  %idxprom35.i = zext nneg i32 %and34.i to i64
  %arrayidx36.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 2048), i64 %idxprom35.i
  %11 = load i32, ptr addrspace(200) %arrayidx36.i, align 4
  %shr39.i = lshr i32 %num.0.copyload.i1.i, 16
  %and40.i = and i32 %shr39.i, 255
  %idxprom41.i = zext nneg i32 %and40.i to i64
  %arrayidx42.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 1024), i64 %idxprom41.i
  %12 = load i32, ptr addrspace(200) %arrayidx42.i, align 4
  %shr44.i = lshr i32 %num.0.copyload.i1.i, 24
  %idxprom45.i = zext nneg i32 %shr44.i to i64
  %arrayidx46.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) @lzma_crc32_table, i64 %idxprom45.i
  %13 = load i32, ptr addrspace(200) %arrayidx46.i, align 4
  %xor37.i = xor i32 %7, %6
  %xor18.i = xor i32 %xor37.i, %8
  %xor23.i = xor i32 %xor18.i, %9
  %xor27.i = xor i32 %xor23.i, %10
  %xor38.i = xor i32 %xor27.i, %11
  %xor43.i = xor i32 %xor38.i, %12
  %xor47.i = xor i32 %xor43.i, %13
  %cmp6.i = icmp ult ptr addrspace(200) %add.ptr29.i, %add.ptr.i
  br i1 %cmp6.i, label %while.body8.i, label %if.end.i

if.end.i:                                         ; preds = %while.body8.i, %while.end.i, %entry
  %crc.addr.2.i = phi i32 [ %not.i, %entry ], [ %crc.addr.0.lcssa.i, %while.end.i ], [ %xor47.i, %while.body8.i ]
  %size.addr.1.i = phi i64 [ %size, %entry ], [ %and4.i, %while.end.i ], [ %and4.i, %while.body8.i ]
  %buf.addr.2.i = phi ptr addrspace(200) [ %buf, %entry ], [ %buf.addr.0.lcssa.i, %while.end.i ], [ %add.ptr29.i, %while.body8.i ]
  %cmp51.not14.i = icmp eq i64 %size.addr.1.i, 0
  br i1 %cmp51.not14.i, label %crc32_generic.exit, label %while.body53.i

while.body53.i:                                   ; preds = %while.body53.i, %if.end.i
  %buf.addr.317.i = phi ptr addrspace(200) [ %incdec.ptr54.i, %while.body53.i ], [ %buf.addr.2.i, %if.end.i ]
  %size.addr.216.i = phi i64 [ %dec50.i, %while.body53.i ], [ %size.addr.1.i, %if.end.i ]
  %crc.addr.315.i = phi i32 [ %xor61.i, %while.body53.i ], [ %crc.addr.2.i, %if.end.i ]
  %dec50.i = add nsw i64 %size.addr.216.i, -1
  %incdec.ptr54.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.317.i, i64 1
  %14 = load i8, ptr addrspace(200) %buf.addr.317.i, align 1
  %conv55.i = zext i8 %14 to i32
  %and56.i = and i32 %crc.addr.315.i, 255
  %xor57.i = xor i32 %and56.i, %conv55.i
  %idxprom58.i = zext nneg i32 %xor57.i to i64
  %arrayidx59.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) @lzma_crc32_table, i64 %idxprom58.i
  %15 = load i32, ptr addrspace(200) %arrayidx59.i, align 4
  %shr60.i = lshr i32 %crc.addr.315.i, 8
  %xor61.i = xor i32 %15, %shr60.i
  %cmp51.not.i = icmp eq i64 %dec50.i, 0
  br i1 %cmp51.not.i, label %crc32_generic.exit, label %while.body53.i

crc32_generic.exit:                               ; preds = %while.body53.i, %if.end.i
  %crc.addr.3.lcssa.i = phi i32 [ %crc.addr.2.i, %if.end.i ], [ %xor61.i, %while.body53.i ]
  %not63.i = xor i32 %crc.addr.3.lcssa.i, -1
  ret i32 %not63.i
}

; A wrapper that only forwards its buffer and length to the sliced reader gets
; the callee's length requirement.
define void @wrap_crc(ptr addrspace(200) %buf, i64 %size) {
entry:
  %r = call i32 @lzma_crc32(ptr addrspace(200) %buf, i64 %size, i32 0)
  ret void
}

define dso_local signext i32 @neg_unsynced_prefix(ptr addrspace(200) noundef %buf, i64 noundef %size, i32 noundef signext %crc) local_unnamed_addr addrspace(200) #0 {
entry:
  %not.i = xor i32 %crc, -1
  %cmp.i = icmp ugt i64 %size, 8
  br i1 %cmp.i, label %while.cond.preheader.i, label %if.end.i

while.cond.preheader.i:                           ; preds = %entry
  %0 = tail call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) %buf)
  %and2.i = and i64 %0, 7
  %1 = tail call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200) %buf, i64 %and2.i)
  %tobool.not3.i = icmp eq ptr addrspace(200) %1, null
  br i1 %tobool.not3.i, label %while.end.i, label %while.body.i

while.body.i:                                     ; preds = %while.body.i, %while.cond.preheader.i
  %buf.addr.06.i = phi ptr addrspace(200) [ %incdec.ptr.i, %while.body.i ], [ %buf, %while.cond.preheader.i ]
  %size.addr.05.i = phi i64 [ %dec.i, %while.body.i ], [ %size, %while.cond.preheader.i ]
  %crc.addr.04.i = phi i32 [ %xor2.i, %while.body.i ], [ %not.i, %while.cond.preheader.i ]
  %incdec.ptr.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.06.i, i64 1
  %2 = load i8, ptr addrspace(200) %buf.addr.06.i, align 1
  %conv.i = zext i8 %2 to i32
  %and1.i = and i32 %crc.addr.04.i, 255
  %xor.i = xor i32 %and1.i, %conv.i
  %idxprom.i = zext nneg i32 %xor.i to i64
  %arrayidx.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) @lzma_crc32_table, i64 %idxprom.i
  %3 = load i32, ptr addrspace(200) %arrayidx.i, align 4
  %shr.i = lshr i32 %crc.addr.04.i, 8
  %xor2.i = xor i32 %3, %shr.i
  %dec.i = add i64 %size.addr.05.i, -2
  %4 = tail call addrspace(200) i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200) nonnull %incdec.ptr.i)
  %and.i = and i64 %4, 7
  %5 = tail call addrspace(200) ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200) nonnull %incdec.ptr.i, i64 %and.i)
  %tobool.not.i = icmp eq ptr addrspace(200) %5, null
  br i1 %tobool.not.i, label %while.end.i, label %while.body.i

while.end.i:                                      ; preds = %while.body.i, %while.cond.preheader.i
  %crc.addr.0.lcssa.i = phi i32 [ %not.i, %while.cond.preheader.i ], [ %xor2.i, %while.body.i ]
  %size.addr.0.lcssa.i = phi i64 [ %size, %while.cond.preheader.i ], [ %dec.i, %while.body.i ]
  %buf.addr.0.lcssa.i = phi ptr addrspace(200) [ %buf, %while.cond.preheader.i ], [ %incdec.ptr.i, %while.body.i ]
  %and3.i = and i64 %size.addr.0.lcssa.i, -8
  %add.ptr.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.0.lcssa.i, i64 %and3.i
  %and4.i = and i64 %size.addr.0.lcssa.i, 7
  %cmp69.not.i = icmp eq i64 %and3.i, 0
  br i1 %cmp69.not.i, label %if.end.i, label %while.body8.i

while.body8.i:                                    ; preds = %while.body8.i, %while.end.i
  %buf.addr.111.i = phi ptr addrspace(200) [ %add.ptr29.i, %while.body8.i ], [ %buf.addr.0.lcssa.i, %while.end.i ]
  %crc.addr.110.i = phi i32 [ %xor47.i, %while.body8.i ], [ %crc.addr.0.lcssa.i, %while.end.i ]
  call addrspace(200) void @llvm.assume(i1 true) [ "align"(ptr addrspace(200) %buf.addr.111.i, i64 4) ]
  %num.0.copyload.i.i = load i32, ptr addrspace(200) %buf.addr.111.i, align 4
  %xor9.i = xor i32 %num.0.copyload.i.i, %crc.addr.110.i
  %add.ptr10.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.111.i, i64 4
  %and11.i = and i32 %xor9.i, 255
  %idxprom12.i = zext nneg i32 %and11.i to i64
  %arrayidx13.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 7168), i64 %idxprom12.i
  %6 = load i32, ptr addrspace(200) %arrayidx13.i, align 4
  %shr14.i = lshr i32 %xor9.i, 8
  %and15.i = and i32 %shr14.i, 255
  %idxprom16.i = zext nneg i32 %and15.i to i64
  %arrayidx17.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 6144), i64 %idxprom16.i
  %7 = load i32, ptr addrspace(200) %arrayidx17.i, align 4
  %shr19.i = lshr i32 %xor9.i, 16
  %and20.i = and i32 %shr19.i, 255
  %idxprom21.i = zext nneg i32 %and20.i to i64
  %arrayidx22.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 5120), i64 %idxprom21.i
  %8 = load i32, ptr addrspace(200) %arrayidx22.i, align 4
  %shr24.i = lshr i32 %xor9.i, 24
  %idxprom25.i = zext nneg i32 %shr24.i to i64
  %arrayidx26.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 4096), i64 %idxprom25.i
  %9 = load i32, ptr addrspace(200) %arrayidx26.i, align 4
  %num.0.copyload.i1.i = load i32, ptr addrspace(200) %add.ptr10.i, align 4
  %add.ptr29.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.111.i, i64 8
  %and30.i = and i32 %num.0.copyload.i1.i, 255
  %idxprom31.i = zext nneg i32 %and30.i to i64
  %arrayidx32.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 3072), i64 %idxprom31.i
  %10 = load i32, ptr addrspace(200) %arrayidx32.i, align 4
  %shr33.i = lshr i32 %num.0.copyload.i1.i, 8
  %and34.i = and i32 %shr33.i, 255
  %idxprom35.i = zext nneg i32 %and34.i to i64
  %arrayidx36.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 2048), i64 %idxprom35.i
  %11 = load i32, ptr addrspace(200) %arrayidx36.i, align 4
  %shr39.i = lshr i32 %num.0.copyload.i1.i, 16
  %and40.i = and i32 %shr39.i, 255
  %idxprom41.i = zext nneg i32 %and40.i to i64
  %arrayidx42.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) getelementptr inbounds nuw (i8, ptr addrspace(200) @lzma_crc32_table, i64 1024), i64 %idxprom41.i
  %12 = load i32, ptr addrspace(200) %arrayidx42.i, align 4
  %shr44.i = lshr i32 %num.0.copyload.i1.i, 24
  %idxprom45.i = zext nneg i32 %shr44.i to i64
  %arrayidx46.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) @lzma_crc32_table, i64 %idxprom45.i
  %13 = load i32, ptr addrspace(200) %arrayidx46.i, align 4
  %xor37.i = xor i32 %7, %6
  %xor18.i = xor i32 %xor37.i, %8
  %xor23.i = xor i32 %xor18.i, %9
  %xor27.i = xor i32 %xor23.i, %10
  %xor38.i = xor i32 %xor27.i, %11
  %xor43.i = xor i32 %xor38.i, %12
  %xor47.i = xor i32 %xor43.i, %13
  %cmp6.i = icmp ult ptr addrspace(200) %add.ptr29.i, %add.ptr.i
  br i1 %cmp6.i, label %while.body8.i, label %if.end.i

if.end.i:                                         ; preds = %while.body8.i, %while.end.i, %entry
  %crc.addr.2.i = phi i32 [ %not.i, %entry ], [ %crc.addr.0.lcssa.i, %while.end.i ], [ %xor47.i, %while.body8.i ]
  %size.addr.1.i = phi i64 [ %size, %entry ], [ %and4.i, %while.end.i ], [ %and4.i, %while.body8.i ]
  %buf.addr.2.i = phi ptr addrspace(200) [ %buf, %entry ], [ %buf.addr.0.lcssa.i, %while.end.i ], [ %add.ptr29.i, %while.body8.i ]
  %cmp51.not14.i = icmp eq i64 %size.addr.1.i, 0
  br i1 %cmp51.not14.i, label %crc32_generic.exit, label %while.body53.i

while.body53.i:                                   ; preds = %while.body53.i, %if.end.i
  %buf.addr.317.i = phi ptr addrspace(200) [ %incdec.ptr54.i, %while.body53.i ], [ %buf.addr.2.i, %if.end.i ]
  %size.addr.216.i = phi i64 [ %dec50.i, %while.body53.i ], [ %size.addr.1.i, %if.end.i ]
  %crc.addr.315.i = phi i32 [ %xor61.i, %while.body53.i ], [ %crc.addr.2.i, %if.end.i ]
  %dec50.i = add nsw i64 %size.addr.216.i, -1
  %incdec.ptr54.i = getelementptr inbounds nuw i8, ptr addrspace(200) %buf.addr.317.i, i64 1
  %14 = load i8, ptr addrspace(200) %buf.addr.317.i, align 1
  %conv55.i = zext i8 %14 to i32
  %and56.i = and i32 %crc.addr.315.i, 255
  %xor57.i = xor i32 %and56.i, %conv55.i
  %idxprom58.i = zext nneg i32 %xor57.i to i64
  %arrayidx59.i = getelementptr inbounds nuw [4 x i8], ptr addrspace(200) @lzma_crc32_table, i64 %idxprom58.i
  %15 = load i32, ptr addrspace(200) %arrayidx59.i, align 4
  %shr60.i = lshr i32 %crc.addr.315.i, 8
  %xor61.i = xor i32 %15, %shr60.i
  %cmp51.not.i = icmp eq i64 %dec50.i, 0
  br i1 %cmp51.not.i, label %crc32_generic.exit, label %while.body53.i

crc32_generic.exit:                               ; preds = %while.body53.i, %if.end.i
  %crc.addr.3.lcssa.i = phi i32 [ %crc.addr.2.i, %if.end.i ], [ %xor61.i, %while.body53.i ]
  %not63.i = xor i32 %crc.addr.3.lcssa.i, -1
  ret i32 %not63.i
}

declare i64 @llvm.cheri.cap.address.get.i64(ptr addrspace(200))
declare ptr addrspace(200) @llvm.cheri.cap.address.set.i64(ptr addrspace(200), i64)
declare void @llvm.assume(i1)

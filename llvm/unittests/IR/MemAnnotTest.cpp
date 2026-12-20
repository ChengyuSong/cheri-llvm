//===- MemAnnotTest.cpp - Memory-annotation vocabulary unit tests ---------===//
// [LLM-generated] RC-82: init= on "mem.span" and "mem.inits".
//===----------------------------------------------------------------------===//

#include "llvm/IR/MemAnnot.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/raw_ostream.h"
#include "gtest/gtest.h"
#include <fstream>
#include <set>

using namespace llvm;
using namespace llvm::memannot;

namespace {

TEST(MemAnnot, SpanWithoutInitUnchanged) {
  for (StringRef V : {"n=a1,esz=4,acc=r,nn,al=4,st=proved,org=type",
                      "n=c1,esz=32,acc=rw,nn,al=8,st=proved,org=type",
                      "n=z,esz=1,acc=r,st=assumed,org=src",
                      "n=b2,esz=1,acc=w,ornull,st=assumed"}) {
    std::optional<SpanFact> S = parseSpan(V);
    ASSERT_TRUE(S) << V.str();
    EXPECT_EQ(S->Init, SpanFact::IK_None);
    EXPECT_TRUE(S->InitRanges.empty());
    EXPECT_EQ(printSpan(*S), V.str());
  }
}

TEST(MemAnnot, SpanInitAll) {
  std::optional<SpanFact> S =
      parseSpan("n=a1,esz=4,acc=r,nn,al=4,init=all,st=proved,org=type");
  ASSERT_TRUE(S);
  EXPECT_EQ(S->Init, SpanFact::IK_All);
  EXPECT_TRUE(S->InitRanges.empty());
  EXPECT_EQ(printSpan(*S),
            "n=a1,esz=4,acc=r,nn,al=4,init=all,st=proved,org=type");
  // Key order on input does not matter; output is canonical.
  S = parseSpan("st=assumed,init=all,n=c1,esz=8");
  ASSERT_TRUE(S);
  EXPECT_EQ(printSpan(*S), "n=c1,esz=8,acc=r,init=all,st=assumed");
  // The spec names acc=r, but &mut T is acc=rw: accepted on any access.
  S = parseSpan("n=c1,esz=8,acc=rw,init=all,st=proved,org=type");
  ASSERT_TRUE(S);
  EXPECT_EQ(S->Init, SpanFact::IK_All);
}

TEST(MemAnnot, SpanInitRanges) {
  std::optional<SpanFact> S =
      parseSpan("n=c1,esz=64,acc=r,init=0:8+16:32,st=assumed,org=infer");
  ASSERT_TRUE(S);
  EXPECT_EQ(S->Init, SpanFact::IK_Ranges);
  ASSERT_EQ(S->InitRanges.size(), 2u);
  EXPECT_EQ(S->InitRanges[0].Lo.Value, 0u);
  EXPECT_EQ(S->InitRanges[0].Hi.Value, 8u);
  EXPECT_EQ(S->InitRanges[1].Lo.Value, 16u);
  EXPECT_EQ(S->InitRanges[1].Hi.Value, 32u);
  EXPECT_EQ(printSpan(*S),
            "n=c1,esz=64,acc=r,init=0:8+16:32,st=assumed,org=infer");
  S = parseSpan("n=a2,esz=4,acc=r,init=0:a1*4,st=assumed");
  ASSERT_TRUE(S);
  ASSERT_EQ(S->InitRanges.size(), 1u);
  EXPECT_TRUE(S->InitRanges[0].Hi.Symbolic);
  EXPECT_EQ(S->InitRanges[0].Hi.Value, 1u);
  EXPECT_EQ(S->InitRanges[0].Hi.ElemSize, 4u);
  EXPECT_EQ(printSpan(*S), "n=a2,esz=4,acc=r,init=0:a1*4,st=assumed");
}

TEST(MemAnnot, SpanInitRejectsMalformed) {
  for (StringRef V : {"n=c1,esz=4,acc=r,init=,st=proved",
                      "n=c1,esz=4,acc=r,init=none,st=proved",
                      "n=c1,esz=4,acc=r,init=part,st=proved",
                      "n=c1,esz=4,acc=r,init=ALL,st=proved",
                      "n=c1,esz=4,acc=r,init=8:8,st=proved",
                      "n=c1,esz=4,acc=r,init=9:8,st=proved",
                      "n=c1,esz=4,acc=r,init=0:8+4:12,st=proved",
                      "n=c1,esz=4,acc=r,init=16:24+0:8,st=proved",
                      "n=c1,esz=4,acc=r,init=0:x,st=proved",
                      "n=c1,esz=4,acc=r,init=0:,st=proved",
                      "n=c1,esz=4,acc=r,init=0:8+,st=proved",
                      "n=c1,esz=4,acc=r,init=-1:8,st=proved",
                      "n=c1,esz=4,acc=r,init=a1*0:8,st=proved",
                      "n=c1,esz=4,acc=r,init=all,init=all,st=proved",
                      "n=c1,esz=4,acc=r,init,st=proved",
                      "n=c1,esz=4,acc=r,init=all"}) {
    EXPECT_FALSE(parseSpan(V)) << V.str();
  }
}

TEST(MemAnnot, InitsBasic) {
  std::optional<InitsFact> I = parseInits("r=0:32,st=proved,org=type");
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Ranges.size(), 1u);
  EXPECT_EQ(I->Ranges[0].Lo.Value, 0u);
  EXPECT_EQ(I->Ranges[0].Hi.Value, 32u);
  EXPECT_EQ(I->Status, FS_Proved);
  EXPECT_EQ(I->Origin, FO_Type);
  EXPECT_FALSE(I->AtOut);
  EXPECT_FALSE(I->When);
  EXPECT_TRUE(I->Via.empty());
  EXPECT_EQ(printInits(*I), "r=0:32,st=proved,org=type");

  I = parseInits("r=0:24+32:40,st=proved,org=type");
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Ranges.size(), 2u);
  EXPECT_EQ(I->Ranges[1].Lo.Value, 32u);
  EXPECT_EQ(I->Ranges[1].Hi.Value, 40u);
  EXPECT_EQ(printInits(*I), "r=0:24+32:40,st=proved,org=type");

  I = parseInits("r=0:1+8:32,st=proved,org=type");
  ASSERT_TRUE(I);
  EXPECT_EQ(printInits(*I), "r=0:1+8:32,st=proved,org=type");

  // org is optional, as for spans and ownership.
  I = parseInits("r=16:24,st=assumed");
  ASSERT_TRUE(I);
  EXPECT_EQ(I->Status, FS_Assumed);
  EXPECT_EQ(I->Origin, FO_None);
  EXPECT_EQ(printInits(*I), "r=16:24,st=assumed");
}

TEST(MemAnnot, InitsOptionalKeys) {
  std::optional<InitsFact> I = parseInits("r=0:16,at=out@0,st=proved,org=infer");
  ASSERT_TRUE(I);
  ASSERT_TRUE(I->AtOut);
  EXPECT_EQ(*I->AtOut, 0u);
  EXPECT_EQ(printInits(*I), "r=0:16,at=out@0,st=proved,org=infer");

  I = parseInits("r=0:8+16:40+48:64,when=ret:i32==0,st=proved,org=infer");
  ASSERT_TRUE(I);
  ASSERT_TRUE(I->When);
  EXPECT_EQ(I->When->W, OwnFact::Cond::W_Ret);
  EXPECT_EQ(I->When->Bits, 32u);
  EXPECT_TRUE(I->When->Eq);
  EXPECT_EQ(I->When->Val, 0);
  EXPECT_EQ(printInits(*I),
            "r=0:8+16:40+48:64,when=ret:i32==0,st=proved,org=infer");

  I = parseInits("r=0:8,at=out@8,when=out@8:i64!=-1,st=assumed,org=infer");
  ASSERT_TRUE(I);
  EXPECT_EQ(printInits(*I),
            "r=0:8,at=out@8,when=out@8:i64!=-1,st=assumed,org=infer");

  I = parseInits("r=a1*64:a2*64,at=out@0,st=proved,org=infer,"
                 "via=llvm:initializes");
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Ranges.size(), 1u);
  EXPECT_TRUE(I->Ranges[0].Lo.Symbolic);
  EXPECT_EQ(I->Ranges[0].Lo.Value, 1u);
  EXPECT_EQ(I->Ranges[0].Lo.ElemSize, 64u);
  EXPECT_EQ(I->Ranges[0].Hi.Value, 2u);
  EXPECT_EQ(I->Via, "llvm:initializes");
  EXPECT_EQ(printInits(*I),
            "r=a1*64:a2*64,at=out@0,st=proved,org=infer,via=llvm:initializes");

  // Input order does not matter; output is canonical.
  I = parseInits("org=type,st=proved,r=0:8");
  ASSERT_TRUE(I);
  EXPECT_EQ(printInits(*I), "r=0:8,st=proved,org=type");
}

TEST(MemAnnot, InitsRejectsMalformed) {
  for (StringRef V : {"",
                      "r=,st=proved",
                      "st=proved,org=type",
                      "r=0:8,org=type",
                      "r=0:8,st=maybe",
                      "r=0:8,st=proved,org=bogus",
                      // RC-84: org=sum is a known origin now (was rejected by RC-82).
                      "r=8:8,st=proved",
                      "r=9:8,st=proved",
                      "r=0:8+4:12,st=proved",
                      "r=16:24+0:8,st=proved",
                      "r=0:8+,st=proved",
                      "r=+0:8,st=proved",
                      "r=0:,st=proved",
                      "r=:8,st=proved",
                      "r=0:8:9,st=proved",
                      "r=x:8,st=proved",
                      "r=-1:8,st=proved",
                      "r=a1:8,st=proved",
                      "r=a1*0:8,st=proved",
                      "r=0:8,at=@0,st=proved",
                      "r=0:8,at=out@,st=proved",
                      "r=0:8,when=ret:i32=0,st=proved",
                      "r=0:8,when=ret:i7==0,st=proved",
                      "r=0:8,via=,st=proved",
                      "r=0:8,foo=1,st=proved",
                      "r=0:8,st=proved,",
                      ",r=0:8,st=proved",
                      "r=0:8,,st=proved",
                      "r=0:8,r=0:8,st=proved",
                      "r=0:8,st=proved,st=assumed",
                      "r=0:8;r=8:16,st=proved"}) {
    EXPECT_FALSE(parseInits(V)) << V.str();
  }
}

TEST(MemAnnot, InitsAttributeReader) {
  LLVMContext Ctx;
  AttributeSet AS = AttributeSet::get(
      Ctx, {Attribute::get(Ctx, InitsAttr, "r=0:24+32:40,st=proved,org=type")});
  std::optional<InitsFact> I = getInits(AS);
  ASSERT_TRUE(I);
  EXPECT_EQ(printInits(*I), "r=0:24+32:40,st=proved,org=type");
  EXPECT_FALSE(getInits(AttributeSet()));
  AttributeSet Bad = AttributeSet::get(
      Ctx, {Attribute::get(Ctx, InitsAttr, "r=8:0,st=proved,org=type")});
  EXPECT_FALSE(getInits(Bad));
}

// [LLM-generated] RC-84 (unified u0.1 2.1): org=sum, a fact imported from
// another module's contract record.
TEST(MemAnnot, SumOrigin) {
  EXPECT_EQ(parseFactOrigin("sum"), FO_Sum);
  EXPECT_EQ(factOriginName(FO_Sum), "sum");
  EXPECT_FALSE(parseFactOrigin("summary"));
  std::optional<SpanFact> S =
      parseSpan("n=c1,esz=16,acc=r,nn,al=8,init=0:12,st=proved,org=sum");
  ASSERT_TRUE(S);
  EXPECT_EQ(S->Origin, FO_Sum);
  EXPECT_EQ(S->Init, SpanFact::IK_Ranges);
  EXPECT_EQ(printSpan(*S), "n=c1,esz=16,acc=r,nn,al=8,init=0:12,st=proved,org=sum");
  std::optional<OwnFact> O = parseOwn("k=consume,fam=malloc,st=proved,org=sum");
  ASSERT_TRUE(O);
  EXPECT_EQ(O->Origin, FO_Sum);
  EXPECT_EQ(printOwn(*O), "k=consume,fam=malloc,st=proved,org=sum");
  SmallVector<OwnFact, 2> Es;
  ASSERT_TRUE(parseOwnEntries(
      "k=borrow,mut,st=proved,org=sum;k=own,fam=__rust_alloc,at=out@0,inout,st=proved,org=sum",
      Es));
  ASSERT_EQ(Es.size(), 2u);
  EXPECT_EQ(Es[1].Origin, FO_Sum);
  std::optional<InitsFact> I = parseInits("r=0:8,st=assumed,org=sum");
  ASSERT_TRUE(I);
  EXPECT_EQ(I->Origin, FO_Sum);
  EXPECT_EQ(I->Status, FS_Assumed);
  EXPECT_EQ(printInits(*I), "r=0:8,st=assumed,org=sum");
}

} // namespace

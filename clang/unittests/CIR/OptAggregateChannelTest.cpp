//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Which CHANNEL an optimization counter is serialized into.
//
// The per-TU aggregate has two arrays. `rejects` is meant to be a strict
// partition of the pass's per-site missed records -- the harvest sums it by
// category to produce the fundamental/addressable backlog. `detectors` is for
// counts that are NOT rejections and must stay out of those totals.
//
// dead-moved-from-dtor breaks one reject site into three counters: the parent
// ViaLoad bucket, one shape bucket, and one PTA-resolvability bucket, with
// Sigma(shape) == Sigma(pta) == parent. All three used to go through
// addOptReject(), so every ViaLoad site was counted three times -- and with
// contradictory categories, the parent being Addressable and both cross-cuts
// Fundamental. On a whole-app run that inflated the pass's reject total
// from 183,635 (the per-site record count) to 389,202, a factor of 2.12.
//
// This is not something lit can see: the split lives in the serializer, and
// -print-stats prints every counter whatever channel it lands in. Hence a unit
// test. It asserts channel membership only, so it holds with the counters at
// zero and fails on the old code.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "gtest/gtest.h"

namespace {

const cir::OptPassAggregate *
findPass(const llvm::SmallVectorImpl<cir::OptPassAggregate> &aggs,
         llvm::StringRef pass) {
  for (const cir::OptPassAggregate &a : aggs)
    if (a.pass == pass)
      return &a;
  return nullptr;
}

bool holds(const llvm::SmallVectorImpl<cir::OptRejectCount> &v,
           llvm::StringRef reason) {
  return llvm::any_of(v, [&](const cir::OptRejectCount &r) {
    return llvm::StringRef(r.reason) == reason;
  });
}

TEST(OptAggregateChannel, ViaLoadCrossCutsAreDetectorsNotRejects) {
  llvm::SmallVector<cir::OptPassAggregate, 8> aggs;
  cir::collectOptAggregates(aggs);

  const cir::OptPassAggregate *dmdt =
      findPass(aggs, "cir-dead-moved-from-dtor");
  ASSERT_NE(dmdt, nullptr);

  // The shape buckets partition the per-site stream -- classifyViaLoad() hands
  // the shape reason to the per-site record -- so they are the rejects.
  EXPECT_TRUE(holds(dmdt->rejects, "NumDMDTViaLoadRefLocal"));
  EXPECT_TRUE(holds(dmdt->rejects, "NumDMDTViaLoadRefParam"));
  EXPECT_TRUE(holds(dmdt->rejects, "NumDMDTViaLoadMember"));
  EXPECT_TRUE(holds(dmdt->rejects, "NumDMDTViaLoadUnknownSlot"));

  // The parent and the PTA cross-cut re-count those same sites. The parent
  // reason is never even emitted per-site; it existed only in the aggregate.
  EXPECT_TRUE(holds(dmdt->detectors, "NumDMDTRejectedSourceViaLoad"));
  EXPECT_TRUE(holds(dmdt->detectors, "NumDMDTViaLoadPtaSingletonLocal"));
  EXPECT_TRUE(holds(dmdt->detectors, "NumDMDTViaLoadPtaUnresolvable"));

  EXPECT_FALSE(holds(dmdt->rejects, "NumDMDTRejectedSourceViaLoad"));
  EXPECT_FALSE(holds(dmdt->rejects, "NumDMDTViaLoadPtaSingletonLocal"));
  EXPECT_FALSE(holds(dmdt->rejects, "NumDMDTViaLoadPtaUnresolvable"));
}

// The interprocedural half of dead-moved-from-dtor was invisible to the
// harvest. `applied` reads NumDMDTApplied, which only the intra-procedural path
// bumps; an IPA elimination bumps NumDMDTRemovedIPA, and neither Removed
// counter reached the aggregate. A TU where IPA erased destructors reported
// applied: 0 -- on the pass's own IPA fixture, 7 erased against 0 reported --
// so an opts-vs-opts-ipa comparison run through the harvest concluded IPA was
// worth nothing.
//
// They belong in `detectors` rather than `applied`: erased destructors are a
// different unit from candidates, and `applied + Sigma(rejects) == candidates`
// has to keep holding.
TEST(OptAggregateChannel, DmdtRemovedDtorCountsAreVisibleAsDetectors) {
  llvm::SmallVector<cir::OptPassAggregate, 8> aggs;
  cir::collectOptAggregates(aggs);

  const cir::OptPassAggregate *dmdt =
      findPass(aggs, "cir-dead-moved-from-dtor");
  ASSERT_NE(dmdt, nullptr);

  EXPECT_TRUE(holds(dmdt->detectors, "NumDMDTRemoved"));
  EXPECT_TRUE(holds(dmdt->detectors, "NumDMDTRemovedIPA"));

  // Not rejects: they would corrupt the candidate arithmetic.
  EXPECT_FALSE(holds(dmdt->rejects, "NumDMDTRemoved"));
  EXPECT_FALSE(holds(dmdt->rejects, "NumDMDTRemovedIPA"));
}

// The counter that made a points-to surrender look like an applied site has to
// reach the aggregate, or the harvest silently under-reports the rejects and
// the per-site stream stops reconciling with it. It was missing when the
// reject was first added.
TEST(OptAggregateChannel, MoveOptPtaNoEvidenceIsRegistered) {
  llvm::SmallVector<cir::OptPassAggregate, 8> aggs;
  cir::collectOptAggregates(aggs);

  const cir::OptPassAggregate *mo = findPass(aggs, "cir-move-opt");
  ASSERT_NE(mo, nullptr);
  EXPECT_TRUE(holds(mo->rejects, "NumMORejectedPtaNoEvidence"));
}

} // namespace

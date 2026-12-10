//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Unit tests for the move of noted scope positions that the harvest of
// -fclangir-fat-objects-debug-info makes (ScopeChainMove.h). CIRGen writes a
// chain with every innermost position, so the location forms tested here
// without a chain, and through an opaque location, come only from other
// producers.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/FrontendAction/ScopeChainMove.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Location.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OperationSupport.h"
#include "gtest/gtest.h"
#include <optional>

using namespace mlir;

namespace {

class ScopeChainMoveTest : public ::testing::Test {
protected:
  MLIRContext ctx;

  Location position(unsigned line, unsigned column) {
    return FileLineColLoc::get(&ctx, "a.cpp", line, column);
  }

  /// A position with CIRGen's notes for `chain`: the innermost position,
  /// and with `withChain` the chain too.
  Location noted(Location at, const cir::ScopeChain &chain,
                 bool withChain = true) {
    Type i32 = IntegerType::get(&ctx, 32);
    NamedAttrList attrs;
    attrs.set("llvm.di_scope_line", IntegerAttr::get(i32, chain.front().first));
    attrs.set("llvm.di_scope_column",
              IntegerAttr::get(i32, chain.front().second));
    if (withChain) {
      SmallVector<Attribute> pairs;
      for (auto [line, column] : chain) {
        pairs.push_back(IntegerAttr::get(i32, line));
        pairs.push_back(IntegerAttr::get(i32, column));
      }
      attrs.set("llvm.di_scope_chain", ArrayAttr::get(&ctx, pairs));
    }
    return FusedLoc::get(&ctx, {at}, attrs.getDictionary(&ctx));
  }

  /// A position with a chain of `chain` (which may be empty) and, with
  /// `inner`, that innermost position.
  Location keyed(Location at, const cir::ScopeChain &chain,
                 std::optional<std::pair<unsigned, unsigned>> inner) {
    Type i32 = IntegerType::get(&ctx, 32);
    NamedAttrList attrs;
    if (inner) {
      attrs.set("llvm.di_scope_line", IntegerAttr::get(i32, inner->first));
      attrs.set("llvm.di_scope_column", IntegerAttr::get(i32, inner->second));
    }
    SmallVector<Attribute> pairs;
    for (auto [line, column] : chain) {
      pairs.push_back(IntegerAttr::get(i32, line));
      pairs.push_back(IntegerAttr::get(i32, column));
    }
    attrs.set("llvm.di_scope_chain", ArrayAttr::get(&ctx, pairs));
    return FusedLoc::get(&ctx, {at}, attrs.getDictionary(&ctx));
  }

  Location move(Location loc, ArrayRef<cir::ScopeChainMove> moves) {
    DenseMap<Location, Location> cache;
    return cir::moveScopeChain(loc, moves, cache);
  }

  cir::ScopeChain read(Location loc, bool &innermostOnly) {
    return cir::noteScopeChain(loc, innermostOnly);
  }
};

TEST_F(ScopeChainMoveTest, MovesTheOuterPartOfAChain) {
  cir::ScopeChainMove m{{{25, 5}, {19, 3}, {19, 3}}, false, {{25, 5}, {19, 7}}};
  Location loc = noted(position(26, 9), {{25, 33}, {25, 5}, {19, 3}, {19, 3}});
  bool innermostOnly = true;
  cir::ScopeChain chain = read(move(loc, m), innermostOnly);
  EXPECT_FALSE(innermostOnly);
  EXPECT_EQ(chain, (cir::ScopeChain{{25, 33}, {25, 5}, {19, 7}}));
}

TEST_F(ScopeChainMoveTest, LeavesUnmatchedChains) {
  cir::ScopeChainMove m{{{25, 5}}, false, {{25, 5}, {19, 7}}};
  Location loc = noted(position(20, 3), {{19, 3}, {19, 3}});
  EXPECT_EQ(move(loc, m), loc);
}

TEST_F(ScopeChainMoveTest, LooksThroughOpaqueLocations) {
  cir::ScopeChainMove m{{{3, 5}}, false, {{3, 7}, {2, 1}}};
  Location fallback = noted(position(4, 9), {{3, 5}});
  Location loc = OpaqueLoc::get(uintptr_t(1), TypeID::get<int>(), fallback);
  bool innermostOnly = true;
  EXPECT_EQ(read(loc, innermostOnly), (cir::ScopeChain{{3, 5}}));
  EXPECT_FALSE(innermostOnly);
  Location moved = move(loc, m);
  auto opaque = dyn_cast<OpaqueLoc>(moved);
  ASSERT_TRUE(opaque);
  EXPECT_EQ(opaque.getUnderlyingLocation(), uintptr_t(1));
  EXPECT_EQ(read(opaque.getFallbackLocation(), innermostOnly),
            (cir::ScopeChain{{3, 7}, {2, 1}}));
}

TEST_F(ScopeChainMoveTest, ReadsAnInnermostPositionWithoutAChain) {
  bool innermostOnly = false;
  EXPECT_EQ(
      read(noted(position(4, 9), {{3, 5}}, /*withChain=*/false), innermostOnly),
      (cir::ScopeChain{{3, 5}}));
  EXPECT_TRUE(innermostOnly);
}

TEST_F(ScopeChainMoveTest, AppliesInnermostOnlyNotes) {
  cir::ScopeChainMove m{{{3, 5}}, true, {{3, 7}, {2, 1}}};
  bool innermostOnly = true;
  // A chain whose innermost position is the note's.
  EXPECT_EQ(
      read(move(noted(position(4, 9), {{3, 5}, {1, 1}}), m), innermostOnly),
      (cir::ScopeChain{{3, 7}, {2, 1}}));
  EXPECT_FALSE(innermostOnly);
  // A position with only its innermost scope gets the chain.
  EXPECT_EQ(read(move(noted(position(4, 9), {{3, 5}}, /*withChain=*/false), m),
                 innermostOnly),
            (cir::ScopeChain{{3, 7}, {2, 1}}));
  EXPECT_FALSE(innermostOnly);
}

TEST_F(ScopeChainMoveTest, InnermostOnlyNotesMatchTheInnermostPosition) {
  cir::ScopeChainMove m{{{3, 5}}, true, {{3, 7}, {2, 1}}};
  // (3, 5) is the outermost position here, not the innermost one.
  Location loc = noted(position(4, 9), {{4, 1}, {3, 5}});
  EXPECT_EQ(move(loc, m), loc);
}

TEST_F(ScopeChainMoveTest, PrefersTheLongestChainThenTheFirstMove) {
  cir::ScopeChainMove shorter{{{19, 3}}, false, {{19, 7}}};
  cir::ScopeChainMove longer{
      {{25, 5}, {19, 3}}, false, {{25, 5}, {25, 5}, {19, 7}}};
  cir::ScopeChainMove same{{{25, 5}, {19, 3}}, false, {{30, 1}}};
  bool innermostOnly = false;
  Location loc = noted(position(26, 9), {{25, 33}, {25, 5}, {19, 3}});
  EXPECT_EQ(read(move(loc, {shorter, longer, same}), innermostOnly),
            (cir::ScopeChain{{25, 33}, {25, 5}, {25, 5}, {19, 7}}));
}

TEST_F(ScopeChainMoveTest, ReadsAnEmptyChainAsAbsent) {
  Location loc = keyed(position(4, 9), {}, {{3, 5}});
  bool innermostOnly = false;
  EXPECT_EQ(read(loc, innermostOnly), (cir::ScopeChain{{3, 5}}));
  EXPECT_TRUE(innermostOnly);
  cir::ScopeChainMove m{{{3, 5}}, true, {{3, 7}, {2, 1}}};
  EXPECT_EQ(read(move(loc, m), innermostOnly),
            (cir::ScopeChain{{3, 7}, {2, 1}}));
  EXPECT_FALSE(innermostOnly);
}

TEST_F(ScopeChainMoveTest, LeavesAPositionWithoutAnInnermostOneUnscoped) {
  Location loc = keyed(position(4, 9), {{3, 5}, {1, 1}}, std::nullopt);
  bool innermostOnly = false;
  // The lowering scopes no position that has no innermost position.
  EXPECT_TRUE(read(loc, innermostOnly).empty());
  cir::ScopeChainMove m{{{1, 1}}, false, {{2, 7}}};
  auto fused = dyn_cast<FusedLoc>(move(loc, m));
  ASSERT_TRUE(fused);
  auto dict = dyn_cast<DictionaryAttr>(fused.getMetadata());
  ASSERT_TRUE(dict);
  EXPECT_FALSE(dict.get("llvm.di_scope_line"));
  EXPECT_FALSE(dict.get("llvm.di_scope_column"));
  EXPECT_EQ(read(keyed(position(4, 9), {}, {{3, 5}}), innermostOnly).size(),
            1u);
}

TEST_F(ScopeChainMoveTest, StopsTheChainSearchAtTheFirstChainKey) {
  // The outer dictionary has an empty chain: the lowering takes the
  // innermost position, not the chain of the location inside it.
  Location loc = keyed(keyed(position(4, 9), {{9, 9}}, {{9, 9}}), {}, {{3, 5}});
  bool innermostOnly = false;
  EXPECT_EQ(read(loc, innermostOnly), (cir::ScopeChain{{3, 5}}));
  EXPECT_TRUE(innermostOnly);
}

TEST_F(ScopeChainMoveTest, MovesARangeOfTwoNotedPositions) {
  // CIRGen's location of a source range: two noted positions side by side.
  Location begin = noted(position(112, 38), {{112, 5}});
  Location end = noted(position(115, 5), {{112, 5}});
  Location loc = FusedLoc::get(&ctx, {begin, end});
  cir::ScopeChainMove m{{{112, 5}}, false, {{112, 25}}};
  auto fused = dyn_cast<FusedLoc>(move(loc, m));
  ASSERT_TRUE(fused);
  ASSERT_EQ(fused.getLocations().size(), 2u);
  bool innermostOnly = true;
  for (Location part : fused.getLocations())
    EXPECT_EQ(read(part, innermostOnly), (cir::ScopeChain{{112, 25}}));
}

TEST_F(ScopeChainMoveTest, LeavesScopeKeysInTwoDictionaries) {
  // An outer innermost position around a chain: the lowering and
  // ClangIRGTO.cpp read this differently, so nothing moves.
  Location loc = noted(keyed(position(4, 9), {{3, 5}, {1, 1}}, std::nullopt),
                       {{3, 5}}, /*withChain=*/false);
  cir::ScopeChainMove chain{{{1, 1}}, false, {{2, 2}}};
  cir::ScopeChainMove innermost{{{3, 5}}, true, {{3, 7}, {2, 1}}};
  EXPECT_EQ(move(loc, {chain, innermost}), loc);
}

TEST_F(ScopeChainMoveTest, LeavesAChainUnderAnOuterInnermostPosition) {
  // The same shape with the full form CIRGen writes inside.
  Location loc = noted(noted(position(4, 9), {{3, 5}, {1, 1}}), {{3, 5}},
                       /*withChain=*/false);
  cir::ScopeChainMove chain{{{1, 1}}, false, {{2, 2}}};
  cir::ScopeChainMove innermost{{{3, 5}}, true, {{3, 7}, {2, 1}}};
  EXPECT_EQ(move(loc, {chain, innermost}), loc);
  // The inner location alone moves.
  bool innermostOnly = true;
  EXPECT_EQ(
      read(move(noted(position(4, 9), {{3, 5}, {1, 1}}), {chain, innermost}),
           innermostOnly),
      (cir::ScopeChain{{3, 5}, {2, 2}}));
}

} // namespace

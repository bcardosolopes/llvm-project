//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Unit tests for PointsToAnalysis: the cached symbol table's lifetime, and the
// three budgets the analysis bails out on.
//
// The analysis caches an mlir::SymbolTable so that resolving a direct callee
// is O(1). That table used to be a raw pointer into a local of
// PointsToAnalysis::runOnOperation(), so it dangled the moment construction
// finished -- and every copy of the analysis dangled with it, since copying a
// pointer does not copy what it points at. The two consumers that took the
// analysis by value, RefcountOpt and VectorReserveOpt, inherited that; both now
// take it by reference and the copy constructor is deleted, which is what
// NotCopyable asserts.
//
// Nothing in the pass pipeline dereferences the table after construction
// today, which is why the defect never surfaced as a crash and why no lit test
// can observe it: the failure mode is a use-after-free on a path the passes do
// not currently take. These tests take that path directly.
//
//===----------------------------------------------------------------------===//

#include "PointsToAnalysis.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Parser/Parser.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/StringRef.h"
#include "gtest/gtest.h"

#include <memory>
#include <optional>
#include <string>
#include <type_traits>

using namespace mlir;
using namespace cir;

namespace {

// A module with exactly one direct call. Resolving its callee is only possible
// through the analysis' cached symbol table, so it is the smallest input that
// makes the table observable.
constexpr llvm::StringLiteral kModuleSrc = R"mlir(
!s32i = !cir.int<s, 32>
module {
  cir.func private @callee(!cir.ptr<!s32i>)
  cir.func @caller(%arg0: !cir.ptr<!s32i>) {
    cir.call @callee(%arg0) : (!cir.ptr<!s32i>) -> ()
    cir.return
  }
}
)mlir";

class PointsToAnalysisTest : public ::testing::Test {
protected:
  PointsToAnalysisTest() {
    context.loadDialect<cir::CIRDialect>();
    module = mlir::parseSourceString<mlir::ModuleOp>(kModuleSrc, &context);
  }

  // The single cir.call in the fixture module.
  cir::CallOp getCall() {
    cir::CallOp found;
    module->walk([&](cir::CallOp call) { found = call; });
    return found;
  }

  mlir::MLIRContext context;
  mlir::OwningOpRef<mlir::ModuleOp> module;
};

TEST_F(PointsToAnalysisTest, FixtureParses) {
  ASSERT_TRUE(module);
  ASSERT_TRUE(getCall());
}

// The symbol table must still resolve after construction returns. Under the
// old raw pointer it referred to a local of runOnOperation() that was already
// destroyed by the time the constructor handed the analysis back.
TEST_F(PointsToAnalysisTest, SymbolTableOutlivesConstruction) {
  ASSERT_TRUE(module);
  PointsToAnalysis pta(module.get());

  cir::FuncOp callee = pta.lookupDirectCallee(getCall());
  ASSERT_TRUE(callee);
  EXPECT_EQ(callee.getSymName(), "callee");
}

// The analysis is owned by the AnalysisManager and every consumer takes it by
// reference. `auto pta = getAnalysis<PointsToAnalysis>()` used to make a silent
// copy of the entire solver state; the copy constructor is deleted so that the
// by-value form is a compile error rather than a thing to notice in review.
TEST(PointsToAnalysisTraits, NotCopyable) {
  static_assert(!std::is_copy_constructible_v<PointsToAnalysis>,
                "PointsToAnalysis must not be copyable");
  static_assert(!std::is_copy_assignable_v<PointsToAnalysis>,
                "PointsToAnalysis must not be copy-assignable");
}

// Several analyses over the same module coexist, and destroying one leaves the
// others intact -- each owns its table rather than sharing one.
TEST_F(PointsToAnalysisTest, MultipleInstancesOverTheSameModule) {
  ASSERT_TRUE(module);
  auto first = std::make_unique<PointsToAnalysis>(module.get());
  auto second = std::make_unique<PointsToAnalysis>(module.get());

  EXPECT_TRUE(first->lookupDirectCallee(getCall()));
  EXPECT_TRUE(second->lookupDirectCallee(getCall()));

  first.reset();

  cir::FuncOp callee = second->lookupDirectCallee(getCall());
  ASSERT_TRUE(callee);
  EXPECT_EQ(callee.getSymName(), "callee");
}

// An analysis rooted at a function still finds the enclosing module's symbols,
// and that lookup outlives construction the same way.
TEST_F(PointsToAnalysisTest, SymbolTableFromParentModule) {
  ASSERT_TRUE(module);
  cir::CallOp call = getCall();
  ASSERT_TRUE(call);

  auto func = call->getParentOfType<cir::FuncOp>();
  ASSERT_TRUE(func);

  PointsToAnalysis pta(func.getOperation());
  cir::FuncOp callee = pta.lookupDirectCallee(call);
  ASSERT_TRUE(callee);
  EXPECT_EQ(callee.getSymName(), "callee");
}

//===----------------------------------------------------------------------===//
// Bail-out limits
//
// PointsToAnalysis has three budgets -- MaxFunctionOperations,
// MaxPointsToSetSize and MaxSolverIterations -- and sets `bailedOut` when it
// gives up. Nothing tested them, and `didBailOut()` has no caller anywhere in
// the tree, so a bail-out was invisible both to the passes and to the suite.
//===----------------------------------------------------------------------===//

// A function of `n` independent allocas, followed by cir.return. Each alloca is
// one operation, so `n` is the knob for MaxFunctionOperations.
std::string makeAllocaFunc(unsigned n) {
  std::string src = "!s32i = !cir.int<s, 32>\nmodule {\n  cir.func @big() {\n";
  for (unsigned i = 0; i != n; ++i)
    src += "    %" + std::to_string(i) +
           " = cir.alloca !s32i, !cir.ptr<!s32i>, [\"v" + std::to_string(i) +
           "\"] {alignment = 4 : i64}\n";
  src += "    cir.return\n  }\n}\n";
  return src;
}

// One pointer slot with `n` distinct allocas stored into it, so
// memPointsTo[slot] has `n` members. `n` is the knob for MaxPointsToSetSize.
std::string makeWidePointsToFunc(unsigned n) {
  std::string src =
      "!s32i = !cir.int<s, 32>\nmodule {\n  cir.func @wide() {\n"
      "    %p = cir.alloca !cir.ptr<!s32i>, "
      "!cir.ptr<!cir.ptr<!s32i>>, [\"p\"] {alignment = 8 : i64}\n";
  for (unsigned i = 0; i != n; ++i) {
    std::string v = "%a" + std::to_string(i);
    src += "    " + v + " = cir.alloca !s32i, !cir.ptr<!s32i>, [\"a" +
           std::to_string(i) + "\"] {alignment = 4 : i64}\n";
    src += "    cir.store " + v +
           ", %p : !cir.ptr<!s32i>, !cir.ptr<!cir.ptr<!s32i>>\n";
  }
  src += "    cir.return\n  }\n}\n";
  return src;
}

class PointsToBailOutTest : public ::testing::Test {
protected:
  PointsToBailOutTest() { context.loadDialect<cir::CIRDialect>(); }

  mlir::OwningOpRef<mlir::ModuleOp> parse(llvm::StringRef src) {
    return mlir::parseSourceString<mlir::ModuleOp>(src, &context);
  }

  // The result of the first cir.alloca in `mod`, i.e. an object the analysis is
  // supposed to have an opinion about.
  static mlir::Value firstAlloca(mlir::ModuleOp mod) {
    mlir::Value found;
    mod.walk([&](cir::AllocaOp alloca) {
      if (!found)
        found = alloca.getResult();
    });
    return found;
  }

  mlir::MLIRContext context;
};

// Above MaxFunctionOperations the analysis refuses to run at all.
TEST_F(PointsToBailOutTest, ExceedingTheOperationBudgetBailsOut) {
  auto mod = parse(
      makeAllocaFunc(PointsToAnalysis::DefaultMaxFunctionOperations + 50));
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());
  EXPECT_TRUE(pta.didBailOut());
}

// The negative half, and the reason the test above is not vacuous: the same
// shape just under the budget analyses normally.
TEST_F(PointsToBailOutTest, UnderTheOperationBudgetDoesNotBailOut) {
  auto mod = parse(
      makeAllocaFunc(PointsToAnalysis::DefaultMaxFunctionOperations - 50));
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());
  EXPECT_FALSE(pta.didBailOut());
}

// A bail-out is only safe if it answers "escaped" for everything -- consumers
// read escaped() and drop refcount traffic on whatever it says is local.
TEST_F(PointsToBailOutTest, OperationBudgetBailOutReportsEverythingEscaped) {
  auto mod = parse(
      makeAllocaFunc(PointsToAnalysis::DefaultMaxFunctionOperations + 50));
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());
  ASSERT_TRUE(pta.didBailOut());

  mlir::Value obj = firstAlloca(mod.get());
  ASSERT_TRUE(obj);
  EXPECT_TRUE(pta.escaped(obj));
}

// At the points-to budget nothing is clamped and the set is kept whole.
TEST_F(PointsToBailOutTest, AtThePointsToSetBudgetTheSolverConverges) {
  auto mod =
      parse(makeWidePointsToFunc(PointsToAnalysis::DefaultMaxPointsToSetSize));
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());

  EXPECT_FALSE(pta.didBailOut());
  mlir::Value slot = firstAlloca(mod.get());
  ASSERT_TRUE(slot);
  EXPECT_FALSE(pta.memSetClamped(slot));
  EXPECT_EQ(pta.memPointsTo[slot].size(),
            PointsToAnalysis::DefaultMaxPointsToSetSize);
}

// One store above it the set is clamped -- and the solver still converges.
//
// It did not use to. clampPointsToSet() collapsed an oversized set to
// `unknown`, but solve() applied it at pop time and recorded nothing, so the
// handlers unioned every pointee straight back in and the set oscillated
// between clamped and full until MaxSolverIterations ran out: this module cost
// all 10000 iterations, bailed out, and ended with the oversized set anyway.
// The clamp is now applied where a set grows and remembered, so it sticks.
TEST_F(PointsToBailOutTest, AboveThePointsToSetBudgetTheSetIsClamped) {
  const unsigned n = PointsToAnalysis::DefaultMaxPointsToSetSize + 1;
  auto mod = parse(makeWidePointsToFunc(n));
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());

  EXPECT_FALSE(pta.didBailOut());

  mlir::Value slot = firstAlloca(mod.get());
  ASSERT_TRUE(slot);
  EXPECT_TRUE(pta.memSetClamped(slot));
  EXPECT_EQ(pta.memPointsTo[slot].size(), 1u);
  EXPECT_TRUE(pta.memPointsTo[slot].contains(pta.unknown()));
}

// Collapsing a set discards the identity of everything in it, and escaped()
// answers from identity -- so the members are moved into the escape set on the
// way out. Without that, the clamp would quietly turn "escaped" into "local"
// for all 101 of them, which is the permissive answer in the one place built to
// be conservative.
TEST_F(PointsToBailOutTest, ClampingReportsTheDroppedPointeesAsEscaped) {
  const unsigned n = PointsToAnalysis::DefaultMaxPointsToSetSize + 1;
  auto mod = parse(makeWidePointsToFunc(n));
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());
  ASSERT_TRUE(pta.memSetClamped(firstAlloca(mod.get())));

  unsigned pointees = 0, escaped = 0;
  mod->walk([&](cir::AllocaOp alloca) {
    if (alloca.getName() == "p") // the slot itself, not one of its pointees
      return;
    ++pointees;
    if (pta.escaped(alloca.getResult()))
      ++escaped;
  });
  EXPECT_EQ(pointees, n);
  EXPECT_EQ(escaped, n);
}

// The negative for the test above: one store lower there is no clamp, and this
// module shape escapes nothing on its own -- so the 101 escapes are the clamp's
// doing and not a property of a wide points-to set.
TEST_F(PointsToBailOutTest, AtThePointsToSetBudgetNothingIsEscaped) {
  auto mod =
      parse(makeWidePointsToFunc(PointsToAnalysis::DefaultMaxPointsToSetSize));
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());
  ASSERT_FALSE(pta.memSetClamped(firstAlloca(mod.get())));

  unsigned escaped = 0;
  mod->walk([&](cir::AllocaOp alloca) {
    if (pta.escaped(alloca.getResult()))
      ++escaped;
  });
  EXPECT_EQ(escaped, 0u);
}

//===----------------------------------------------------------------------===//
// PerFunction
//
// Each function is solved on its own and the answers merged. The escape set
// is the union of the per-function ones, and a unit that gives up costs only
// its own values.
//===----------------------------------------------------------------------===//

// @escapes passes its local to an opaque call; @keeps never lets its local go.
// The merged escape set has to hold the first and not the second, and the
// value slot of `unknown` stays the constant {unknown}.
TEST_F(PointsToBailOutTest, PerFunctionUnionsTheEscapeSets) {
  auto mod = parse(R"(
    !s32i = !cir.int<s, 32>
    module attributes {cir.opt_knobs = {"cir-points-to-analysis" = {PerFunction = 1 : i64}}} {
      cir.func private @sink(!cir.ptr<!s32i>)
      cir.func @escapes() {
        %0 = cir.alloca !s32i, !cir.ptr<!s32i>, ["gone"] {alignment = 4 : i64}
        cir.call @sink(%0) : (!cir.ptr<!s32i>) -> ()
        cir.return
      }
      cir.func @keeps() {
        %0 = cir.alloca !s32i, !cir.ptr<!s32i>, ["kept"] {alignment = 4 : i64}
        %1 = cir.const #cir.int<1> : !s32i
        cir.store %1, %0 : !s32i, !cir.ptr<!s32i>
        cir.return
      }
    })");
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());
  ASSERT_FALSE(pta.didBailOut());

  mlir::Value gone, kept;
  mod->walk([&](cir::AllocaOp alloca) {
    (alloca.getName() == "gone" ? gone : kept) = alloca.getResult();
  });
  ASSERT_TRUE(gone && kept);
  EXPECT_TRUE(pta.escaped(gone));
  EXPECT_FALSE(pta.escaped(kept));
  EXPECT_TRUE(pta.hasEvidenceFor(kept));

  const auto &unknownSet = pta.valPointsTo[pta.unknown()];
  EXPECT_EQ(unknownSet.size(), 1u);
  EXPECT_TRUE(unknownSet.contains(pta.unknown()));
}

// The operations outside every function -- here a global's constructor region
// -- are a unit of their own. With a work budget of one unit per seed, that
// region (one slot read ten times) gives up and @light (one store) does not.
// The surrender must cost only the region: @light keeps its analysis, and the
// region's objects answer conservatively.
TEST_F(PointsToBailOutTest, PerFunctionResidualBailOutKeepsTheFunctions) {
  std::string src = R"(
    !s32i = !cir.int<s, 32>
    module attributes {cir.opt_knobs = {"cir-points-to-analysis" = {PerFunction = 1 : i64, MinSolverWork = 0 : i64, SolverWorkPerValue = 1 : i64}}} {
      cir.global external @g = ctor : !s32i {
        %slot = cir.alloca !cir.ptr<!s32i>, !cir.ptr<!cir.ptr<!s32i>>, ["slot"] {alignment = 8 : i64}
        %x = cir.alloca !s32i, !cir.ptr<!s32i>, ["x"] {alignment = 4 : i64}
        cir.store %x, %slot : !cir.ptr<!s32i>, !cir.ptr<!cir.ptr<!s32i>>
)";
  for (unsigned i = 0; i != 10; ++i)
    src += "        %l" + std::to_string(i) +
           " = cir.load %slot : !cir.ptr<!cir.ptr<!s32i>>, !cir.ptr<!s32i>\n";
  src += R"(      }
      cir.func @light() {
        %0 = cir.alloca !s32i, !cir.ptr<!s32i>, ["local"] {alignment = 4 : i64}
        %1 = cir.const #cir.int<1> : !s32i
        cir.store %1, %0 : !s32i, !cir.ptr<!s32i>
        cir.return
      }
    })";
  auto mod = parse(src);
  ASSERT_TRUE(mod);
  PointsToAnalysis pta(mod.get());
  EXPECT_FALSE(pta.didBailOut());

  mlir::Value local, x;
  mod->walk([&](cir::AllocaOp alloca) {
    if (alloca.getName() == "local")
      local = alloca.getResult();
    else if (alloca.getName() == "x")
      x = alloca.getResult();
  });
  ASSERT_TRUE(local && x);
  EXPECT_FALSE(pta.escaped(local));
  EXPECT_TRUE(pta.hasEvidenceFor(local));
  EXPECT_TRUE(pta.escaped(x));
  EXPECT_FALSE(pta.hasEvidenceFor(x));
}

} // namespace

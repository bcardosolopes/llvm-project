//===- UseListEditTest.cpp - Constant-time use-list edits -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
// IROperandBase::getPrevUse, moveUseBefore and moveUseAfter.

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Operation.h"
#include "gtest/gtest.h"

using namespace mlir;

namespace {

Operation *createOp(MLIRContext *context, ArrayRef<Value> operands,
                    ArrayRef<Type> resultTypes = {}) {
  context->allowUnregisteredDialects();
  return Operation::create(
      UnknownLoc::get(context), OperationName("foo.bar", context), resultTypes,
      operands, NamedAttrList(), nullptr, BlockRange(), /*numRegions=*/0);
}

/// The owners of `v`'s uses, in list order.
SmallVector<Operation *> owners(Value v) {
  SmallVector<Operation *> out;
  for (OpOperand &use : v.getUses())
    out.push_back(use.getOwner());
  return out;
}

struct Fixture {
  MLIRContext context;
  Operation *def, *a, *b, *c;
  Value v;
  Fixture() {
    Builder builder(&context);
    def = createOp(&context, {}, builder.getIntegerType(32));
    v = def->getResult(0);
    // Each new use goes to the head: the list is c, b, a.
    a = createOp(&context, v);
    b = createOp(&context, v);
    c = createOp(&context, v);
  }
  ~Fixture() {
    c->destroy();
    b->destroy();
    a->destroy();
    def->destroy();
  }
  OpOperand &use(Operation *op) { return op->getOpOperand(0); }
  detail::IROperandBase *const *head() {
    return v.getImpl()->getFirstUseLink();
  }
};

TEST(UseListEditTest, PrevUse) {
  Fixture f;
  EXPECT_EQ(owners(f.v), (SmallVector<Operation *>{f.c, f.b, f.a}));
  EXPECT_EQ(f.use(f.c).getPrevUse(f.head()), nullptr);
  EXPECT_EQ(f.use(f.b).getPrevUse(f.head()), &f.use(f.c));
  EXPECT_EQ(f.use(f.a).getPrevUse(f.head()), &f.use(f.b));
}

TEST(UseListEditTest, MoveBefore) {
  Fixture f;
  // To the head.
  f.use(f.a).moveUseBefore(&f.use(f.c));
  EXPECT_EQ(owners(f.v), (SmallVector<Operation *>{f.a, f.c, f.b}));
  // Into the middle.
  f.use(f.a).moveUseBefore(&f.use(f.b));
  EXPECT_EQ(owners(f.v), (SmallVector<Operation *>{f.c, f.a, f.b}));
  // Before itself: no change.
  f.use(f.a).moveUseBefore(&f.use(f.a));
  EXPECT_EQ(owners(f.v), (SmallVector<Operation *>{f.c, f.a, f.b}));
  EXPECT_EQ(f.use(f.b).getPrevUse(f.head()), &f.use(f.a));
}

TEST(UseListEditTest, MoveAfter) {
  Fixture f;
  // To the tail.
  f.use(f.c).moveUseAfter(&f.use(f.a));
  EXPECT_EQ(owners(f.v), (SmallVector<Operation *>{f.b, f.a, f.c}));
  // Into the middle.
  f.use(f.c).moveUseAfter(&f.use(f.b));
  EXPECT_EQ(owners(f.v), (SmallVector<Operation *>{f.b, f.c, f.a}));
  // After its predecessor: no change.
  f.use(f.c).moveUseAfter(&f.use(f.b));
  EXPECT_EQ(owners(f.v), (SmallVector<Operation *>{f.b, f.c, f.a}));
  EXPECT_EQ(f.use(f.a).getPrevUse(f.head()), &f.use(f.c));
  EXPECT_EQ(f.use(f.b).getPrevUse(f.head()), nullptr);
}

} // namespace

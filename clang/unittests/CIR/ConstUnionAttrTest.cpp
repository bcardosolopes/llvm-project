//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Unit tests for #cir.const_union and the union-constant helpers that passes
// use: reading the active member, writing a member, a nested update, and the
// legalized form that lowering emits.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"
#include "gtest/gtest.h"

using namespace mlir;

namespace {

class ConstUnionAttrTest : public ::testing::Test {
protected:
  ConstUnionAttrTest() {
    context.loadDialect<cir::CIRDialect>();
    module = ModuleOp::create(UnknownLoc::get(&context));
    s32 = cir::IntType::get(&context, 32, /*isSigned=*/true);
    s64 = cir::IntType::get(&context, 64, /*isSigned=*/true);
    f32 = cir::SingleType::get(&context);
    f64 = cir::DoubleType::get(&context);
    // union U { int i; float f; double d; };
    unionU = cir::RecordType::get(&context, {s32, f32, f64}, /*packed=*/false,
                                  /*padded=*/false, cir::RecordType::Union);
    // struct S { int a; float b; }; union W { S s; long long l; };
    recS = cir::RecordType::get(&context, {s32, f32}, /*packed=*/false,
                                /*padded=*/false, cir::RecordType::Struct);
    unionW = cir::RecordType::get(&context, {recS, s64}, /*packed=*/false,
                                  /*padded=*/false, cir::RecordType::Union);
  }
  ~ConstUnionAttrTest() override { module->erase(); }

  cir::IntAttr i32(int64_t v) { return cir::IntAttr::get(s32, v); }
  cir::FPAttr fp(mlir::Type ty, double v) {
    llvm::APFloat value(v);
    bool losesInfo;
    value.convert(mlir::cast<cir::FPTypeInterface>(ty).getFloatSemantics(),
                  llvm::APFloat::rmNearestTiesToEven, &losesInfo);
    return cir::FPAttr::get(ty, value);
  }

  MLIRContext context;
  ModuleOp module;
  cir::IntType s32, s64;
  cir::SingleType f32;
  cir::DoubleType f64;
  cir::RecordType unionU, recS, unionW;
};

TEST_F(ConstUnionAttrTest, ReadMember) {
  auto u = cir::ConstUnionAttr::get(unionU, 1, fp(f32, 1.0));
  EXPECT_EQ(cir::getUnionMemberValue(u, 1), u.getValue());
  // Another member is not read through.
  EXPECT_FALSE(cir::getUnionMemberValue(u, 0));
  EXPECT_FALSE(cir::getUnionMemberValue(u, 2));
  // A zero or undef union gives zero or undef of any member.
  EXPECT_EQ(cir::getUnionMemberValue(cir::ZeroAttr::get(unionU), 2),
            cir::ZeroAttr::get(f64));
  EXPECT_EQ(cir::getUnionMemberValue(cir::UndefAttr::get(unionU), 0),
            cir::UndefAttr::get(s32));
  EXPECT_FALSE(cir::getUnionMemberValue(cir::ZeroAttr::get(unionU), 3));
}

TEST_F(ConstUnionAttrTest, WriteMember) {
  cir::CIRDataLayout dl(module);
  auto zero = cir::ZeroAttr::get(unionU);

  // A store into a zero union leaves zero padding past a smaller member.
  auto f = mlir::dyn_cast_or_null<cir::ConstUnionAttr>(
      cir::setUnionMember(zero, 1, fp(f32, 2.0), dl));
  ASSERT_TRUE(f);
  EXPECT_EQ(f.getMember(), 1u);
  EXPECT_TRUE(f.getZeroPadding());

  // The storage member covers the union, so there is no padding.
  auto d = mlir::dyn_cast_or_null<cir::ConstUnionAttr>(
      cir::setUnionMember(zero, 2, fp(f64, 3.0), dl));
  ASSERT_TRUE(d);
  EXPECT_FALSE(d.getZeroPadding());

  // From an undef union the padding stays undefined.
  auto fu = mlir::dyn_cast_or_null<cir::ConstUnionAttr>(
      cir::setUnionMember(cir::UndefAttr::get(unionU), 1, fp(f32, 2.0), dl));
  ASSERT_TRUE(fu);
  EXPECT_FALSE(fu.getZeroPadding());

  // A member of the same size replaces the active one and keeps the padding.
  auto i = mlir::dyn_cast_or_null<cir::ConstUnionAttr>(
      cir::setUnionMember(f, 0, i32(7), dl));
  ASSERT_TRUE(i);
  EXPECT_EQ(i.getMember(), 0u);
  EXPECT_TRUE(i.getZeroPadding());

  // A smaller member over a larger one leaves its tail bytes: no constant.
  EXPECT_FALSE(cir::setUnionMember(d, 1, fp(f32, 2.0), dl));

  // A larger member over a smaller one overwrites all of its bytes.
  EXPECT_TRUE(cir::setUnionMember(f, 2, fp(f64, 4.0), dl));

  // The value must have the member's type, and the member must exist.
  EXPECT_FALSE(cir::setUnionMember(zero, 1, i32(1), dl));
  EXPECT_FALSE(cir::setUnionMember(zero, 3, i32(1), dl));
}

TEST_F(ConstUnionAttrTest, NestedUpdate) {
  cir::CIRDataLayout dl(module);
  // w.s.b = 2.0f on a zero W: read the member, rebuild it, set it back.
  auto zero = cir::ZeroAttr::get(unionW);
  mlir::TypedAttr s = cir::getUnionMemberValue(zero, 0);
  ASSERT_EQ(s, cir::ZeroAttr::get(recS));
  auto newS = cir::ConstRecordAttr::get(
      recS, ArrayAttr::get(&context, {i32(0), fp(f32, 2.0)}));
  auto w = mlir::dyn_cast_or_null<cir::ConstUnionAttr>(
      cir::setUnionMember(zero, 0, newS, dl));
  ASSERT_TRUE(w);
  EXPECT_EQ(cir::getUnionMemberValue(w, 0), newS);
  EXPECT_TRUE(cir::containsConstUnion(cir::ConstArrayAttr::get(
      cir::ArrayType::get(unionW, 1), ArrayAttr::get(&context, {w}))));
}

TEST_F(ConstUnionAttrTest, Legalize) {
  cir::CIRDataLayout dl(module);
  auto u8 = cir::IntType::get(&context, 8, /*isSigned=*/false);
  auto pad = cir::ArrayType::get(u8, 4);

  // { float, [4 x u8] undef }, as CIRGen builds `U u = {.f = 1.0f}`.
  auto legal =
      mlir::dyn_cast_or_null<cir::ConstRecordAttr>(cir::legalizeUnionConstants(
          cir::ConstUnionAttr::get(unionU, 1, fp(f32, 1.0)), dl));
  ASSERT_TRUE(legal);
  auto ty = mlir::cast<cir::RecordType>(legal.getType());
  ASSERT_EQ(ty.getMembers().size(), 2u);
  EXPECT_EQ(ty.getMembers()[0], f32);
  EXPECT_EQ(ty.getMembers()[1], pad);
  EXPECT_TRUE(mlir::isa<cir::UndefAttr>(legal.getMembers()[1]));

  // Zero padding is explicit zero bytes.
  auto zeroPadded =
      mlir::dyn_cast_or_null<cir::ConstRecordAttr>(cir::legalizeUnionConstants(
          cir::ConstUnionAttr::get(unionU, 1, fp(f32, 1.0), true), dl));
  ASSERT_TRUE(zeroPadded);
  EXPECT_TRUE(mlir::isa<cir::ConstArrayAttr>(zeroPadded.getMembers()[1]));

  // All zero bytes make a #cir.zero of the record.
  EXPECT_TRUE(mlir::isa_and_present<cir::ZeroAttr>(cir::legalizeUnionConstants(
      cir::ConstUnionAttr::get(unionU, 1, fp(f32, 0.0), true), dl)));

  // A constant with no union constant is left as it is.
  auto plain = cir::ConstRecordAttr::get(
      recS, ArrayAttr::get(&context, {i32(1), fp(f32, 2.0)}));
  EXPECT_EQ(cir::legalizeUnionConstants(plain, dl), plain);
}

} // namespace

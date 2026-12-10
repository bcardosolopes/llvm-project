//===- MemberCoercion.h - Coerce records member by member -------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// With -clangir-member-coercion, CallConvLowering builds the coerced value of
// a record argument or result from the record's members, and stores a coerced
// value into a record member by member, instead of reading or writing the
// record's memory through a pointer cast. SROA can then split the record's
// local after CallConvLowering.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_TARGET_MEMBERCOERCION_H
#define CLANG_CIR_TARGET_MEMBERCOERCION_H

namespace cir {

/// Whether -clangir-member-coercion is on: the lowering runs CallConvLowering
/// with member-wise coercion where it also runs mem2reg, and splits record
/// locals after it.
bool memberCoercion();

/// Whether the CallConvLowering running on this thread coerces records member
/// by member.
bool memberCoercionActive();

/// Sets what memberCoercionActive() answers on this thread until it goes out
/// of scope.
class MemberCoercionScope {
public:
  explicit MemberCoercionScope(bool active);
  ~MemberCoercionScope();

private:
  bool previous;
};

} // namespace cir

#endif // CLANG_CIR_TARGET_MEMBERCOERCION_H

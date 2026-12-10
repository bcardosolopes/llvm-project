//===- LoopContainerAdapter.h - Container calls the loop pass reads -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// TEMPORARY ADAPTER, TO BE REPLACED. The raised std-library layer
// (`StdLibrary.h`, `cir::stdlib::classifyStdCall`) owns these facts. Until
// it offers header-mutation and distinct-buffer queries the loop pass can
// trust, the loop pass reads the few container calls it needs through this
// file, which mirrors that interface's names and meaning so the swap is
// local to the callers.
//
// What stays here after the swap: libc++'s pointer wrapper iterator
// (`__wrap_iter<T *>`), whose calls only loops use.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_LOOPCONTAINERADAPTER_H
#define CLANG_CIR_DIALECT_TRANSFORMS_LOOPCONTAINERADAPTER_H

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include <optional>

namespace cir {
namespace loopopt {

enum class ContainerFamily {
  Vector,
  AliasedVector,
  BasicString,
  SmallVector,
  Array,
  Span
};

inline bool isVectorFamily(ContainerFamily f) {
  return f == ContainerFamily::Vector || f == ContainerFamily::AliasedVector;
}

enum class ContainerMember {
  Begin, // begin(), cbegin()
  End,   // end(), cend()
  Size,  // size()
  Empty, // empty()
  Data,  // data()
  Index, // operator[](n)
};

struct ContainerCall {
  ContainerFamily family;
  ContainerMember member;
  /// The container object: the call's `this` operand.
  mlir::Value object;
  /// For Index, the operand number of the index; -1 otherwise.
  int indexOperand = -1;
};

/// A call to one of the const container members the loop pass understands.
/// Only these members are classified; every other member call is unknown.
std::optional<ContainerCall> classifyContainerCall(cir::CallOp call);

/// A constructor or destructor of a vector, string, array or span, called
/// on its `this` operand. libc++'s do not keep `this` anywhere.
bool isContainerLifetimeCall(cir::CallOp call);

/// A call of std::vector's push_back or emplace_back; `object` is the vector.
bool isVectorAppendCall(cir::CallOp call, mlir::Value &object);

/// The family of a container record type, if it is one of the four.
std::optional<ContainerFamily> getContainerFamily(mlir::Type recordTy,
                                                  mlir::ModuleOp module = {});

/// For `std::array<T, N>`: N, read from its element array member.
std::optional<uint64_t> getStdArrayExtent(mlir::Type recordTy,
                                          mlir::ModuleOp module = {});

/// For primary fixed-extent `std::span<T, N>` (`N > 0`, `N != dynamic_extent`):
/// N, read from its AST template argument.
std::optional<uint64_t> getStdSpanStaticExtent(mlir::Type recordTy,
                                               mlir::ModuleOp module = {});

/// For a direct non-throwing `std::bitset<N>::size()` call: compile-time N,
/// read from its AST template argument (works for both `libstdc++` and
/// `libc++`).
std::optional<uint64_t> getStdBitsetSizeExtent(cir::CallOp call,
                                               mlir::ModuleOp module);

/// The member index path from an audited `ContainerFamily::Span` object
/// (`std::span`, `std::basic_string_view`, `folly::Range<T*>`) to its data
/// pointer: `{0}` for `libc++` `span`/`string_view`, `libstdc++` `span`, and
/// `folly::Range`; `{1}` for `libstdc++` `basic_string_view`. Empty when
/// unknown.
llvm::SmallVector<unsigned, 4> getSpanBeginPath(mlir::Type recordTy,
                                                mlir::ModuleOp module = {});

/// The index of a libc++ vector's `__begin_` member, which holds data().
std::optional<unsigned> getVectorBeginMemberIndex(mlir::Type recordTy);

/// The member indices from a vector object to its data pointer: {0} or {0, 0}
/// for libc++, {0, 0, 0} or {0, 0, 0, 0} for audited GNU libstdc++
/// `std::vector`, {0, 0} for audited `folly::fbvector`. Empty when unknown.
llvm::SmallVector<unsigned, 4> getVectorBeginPath(mlir::Type recordTy,
                                                  mlir::ModuleOp module = {});

/// The member indices from an audited non-COW `ContainerFamily::BasicString`
/// object (`libstdc++` `std::__cxx11::basic_string`) to its live data pointer
/// (`{0, 0}` for `_M_dataplus._M_p`). Empty for SSO-union strings (`libc++`)
/// or unrecognized/COW strings.
llvm::SmallVector<unsigned, 4>
getBasicStringBeginPath(mlir::Type recordTy, mlir::ModuleOp module = {});

/// libc++'s pointer wrapper iterator.
enum class WrapIterOp { Deref, Increment, NotEqual, Equal };

struct WrapIterCall {
  WrapIterOp op;
  /// The iterator objects the call reads, in operand order (one or two).
  llvm::SmallVector<mlir::Value, 2> iterators;
};

/// True if `recordTy` is `std::<inline namespace>::__wrap_iter<T *>` holding
/// one pointer member; `elementPtrTy` receives the pointer type.
bool isWrapIterType(mlir::Type recordTy, cir::PointerType *elementPtrTy);

std::optional<WrapIterCall> classifyWrapIterCall(cir::CallOp call);

} // namespace loopopt
} // namespace cir

#endif

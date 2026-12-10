//===- ContainerFacts.h - The facts about one string or vector -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The lattice of the container state analysis (ContainerStateAnalysis.h):
// for one std::string or std::vector object, its size as an interval, a
// lower bound on its capacity, for a string its representation and, when
// known exactly, its contents, whether its address escaped, and the last
// operation that changed its header. Joins only lose knowledge.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERFACTS_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERFACTS_H

#include "mlir/Analysis/DataFlow/DenseAnalysis.h"
#include "mlir/IR/Value.h"
#include "llvm/ADT/DenseMap.h"
#include <limits>
#include <optional>
#include <string>

namespace cir::stdlib {

/// An inclusive interval of non-negative sizes; hi == kInf is unbounded.
struct SizeInterval {
  static constexpr uint64_t kInf = std::numeric_limits<uint64_t>::max();
  uint64_t lo = 0;
  uint64_t hi = kInf;
  static SizeInterval exact(uint64_t n) { return {n, n}; }
  bool isExact() const { return lo == hi; }
  bool operator==(const SizeInterval &o) const {
    return lo == o.lo && hi == o.hi;
  }
};

enum class StringRep : uint8_t { Unknown, Short, Long };

/// The facts about one container object at one program point.
struct ContainerFacts {
  SizeInterval size;
  /// capacity() >= capacityLowerBound.
  uint64_t capacityLowerBound = 0;
  /// capacity() >= capacitySymbol (an SSA value of integer type), if set.
  mlir::Value capacitySymbol;
  StringRep rep = StringRep::Unknown;
  /// The exact contents (strings), when known.
  std::optional<std::string> contents;
  bool escaped = true;
  /// A mutable accessor (non-const data(), operator[], begin(), ...) handed
  /// out a pointer into the buffer: the contents may change through it at
  /// any later point, so they are never known again.
  bool bufferExposed = true;
  /// The operation that last changed the header on every path, or null.
  mlir::Operation *headerDef = nullptr;

  /// Nothing known (the escaped bit is kept by callers that know it).
  static ContainerFacts unknown(bool escaped, bool bufferExposed = true) {
    ContainerFacts f;
    f.escaped = escaped;
    f.bufferExposed = bufferExposed;
    return f;
  }
  bool operator==(const ContainerFacts &o) const;
  bool operator!=(const ContainerFacts &o) const { return !(*this == o); }
  /// Least upper bound.
  ContainerFacts join(const ContainerFacts &o) const;
  /// True when nothing beyond the escaped bit is known.
  bool isUnknown() const;
};

/// The dense lattice: one ContainerFacts per tracked object. A missing entry
/// means "nothing known, possibly escaped" once the point is reachable.
class ContainerLattice : public mlir::dataflow::AbstractDenseLattice {
public:
  using AbstractDenseLattice::AbstractDenseLattice;

  mlir::ChangeResult join(const AbstractDenseLattice &rhs) override;
  void print(llvm::raw_ostream &os) const override;

  bool isReachable() const { return reachable; }
  /// The facts of `object`, or the unknown facts.
  ContainerFacts get(mlir::Value object) const;
  const llvm::SmallDenseMap<mlir::Value, ContainerFacts, 4> &all() const {
    return facts;
  }

  /// Transfer helpers: return Change if the lattice changed.
  mlir::ChangeResult setReachableWith(
      const llvm::SmallDenseMap<mlir::Value, ContainerFacts, 4> &newFacts);

private:
  bool reachable = false;
  llvm::SmallDenseMap<mlir::Value, ContainerFacts, 4> facts;
};

/// The interval of a sum: the bounds add, saturating at infinity.
SizeInterval addInterval(SizeInterval a, SizeInterval b);

/// Resolve a C string operand to a string literal's contents (up to the first
/// NUL), through array decay of a constant global.
std::optional<std::string> resolveCStringLiteral(mlir::Value v);

/// Resolve an integer operand to a constant.
std::optional<uint64_t> resolveConstantInt(mlir::Value v);

} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERFACTS_H

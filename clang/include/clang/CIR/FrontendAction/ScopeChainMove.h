//===--- ScopeChainMove.h - Move noted scope positions onto blocks --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// -fclangir-fat-objects-debug-info: CIRGen notes on each position the
// (line, column) positions of the lexical scopes around it, innermost first:
// the chain as `llvm.di_scope_chain`, and the innermost position as
// `llvm.di_scope_line` and `llvm.di_scope_column`. Whoever lowers the ClangIR
// without the AST puts the code of a position in the lexical block of those
// positions (scopeRecordedFunctions in the lowering), reading the chain when
// there is one and the innermost position alone otherwise. The harvest moves
// these positions onto the blocks the compile gave its recorded variables.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_CIR_FRONTENDACTION_SCOPECHAINMOVE_H
#define LLVM_CLANG_CIR_FRONTENDACTION_SCOPECHAINMOVE_H

#include "mlir/IR/Location.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include <utility>

namespace cir {

/// The (line, column) positions of lexical scopes, innermost first.
using ScopeChain = llvm::SmallVector<std::pair<unsigned, unsigned>, 4>;

/// The positions CIRGen noted on `loc`, read as the lowering reads them
/// (extractNestedSourceScopeMetadata and extractNestedSourceScopeChain in
/// LowerToLLVM.cpp, where the lowering scopes the ops of a function): none
/// when `loc` has no innermost position, else the first chain found, else
/// the innermost position alone, with `innermostOnly` set. A fused location
/// is read before the locations it fuses, and the chain search stops at the
/// first one whose dictionary has a chain, even an empty one. A name
/// location and an opaque location are read through their child and
/// fallback locations.
ScopeChain noteScopeChain(mlir::Location loc, bool &innermostOnly);

/// A move of the positions noted on a recorded variable's alloca onto the
/// positions of the blocks the compile gave that variable.
struct ScopeChainMove {
  ScopeChain noted;
  /// `noted` is the innermost position alone: the alloca had no chain.
  bool innermostOnly = false;
  ScopeChain given;
};

/// `loc` with the positions noted in it moved by `moves`. A position chain
/// takes the longest move whose noted chain is its outer part: that part
/// becomes the move's given chain and the inner positions stay. When no
/// such move exists, it takes the first innermost-only move whose position
/// is its innermost one, and becomes that move's given chain. A location
/// with only an innermost position, or with an empty chain, is read as a
/// chain of that one position. The innermost position is written only where
/// there was one, and it is the moved chain's.
///
/// Positions alone can tell scopes apart only by where they start: two
/// scopes that start at one line and column are one key here, as they are
/// to the lowering. Two variables whose allocas have the same noted chain
/// and different blocks move it by the first of them. An innermost-only move
/// rewrites only positions whose innermost scope is its note: positions in
/// scopes nested inside that scope keep their chains, so their code stays
/// under the old blocks. At worst the variable's block then holds no code,
/// and DWARF leaves it out.
///
/// Each dictionary with scope keys moves on its own. CIRGen writes one per
/// position, and a range location fuses two such positions side by side.
/// A location with one such dictionary inside another does not move: the
/// readers disagree on it. The lowering reads a location as a whole and
/// stops at the first chain (extractNestedSourceScopeMetadata and
/// extractNestedSourceScopeChain in LowerToLLVM.cpp), and scopeLocation in
/// ClangIRGTO.cpp reads each dictionary and nests their blocks. So such a
/// location keeps its noted positions: at worst a block is dropped, and the
/// move never makes the readers disagree.
mlir::Location
moveScopeChain(mlir::Location loc, llvm::ArrayRef<ScopeChainMove> moves,
               llvm::DenseMap<mlir::Location, mlir::Location> &cache);

} // namespace cir

#endif // LLVM_CLANG_CIR_FRONTENDACTION_SCOPECHAINMOVE_H

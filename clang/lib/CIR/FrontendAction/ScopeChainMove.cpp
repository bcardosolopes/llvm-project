//===--- ScopeChainMove.cpp - Move noted scope positions onto blocks ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/FrontendAction/ScopeChainMove.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OperationSupport.h"
#include <algorithm>
#include <optional>

namespace cir {

namespace {
constexpr llvm::StringLiteral kChainKey = "llvm.di_scope_chain";
constexpr llvm::StringLiteral kLineKey = "llvm.di_scope_line";
constexpr llvm::StringLiteral kColumnKey = "llvm.di_scope_column";

/// The pairs of `dict`'s chain, empty when it has none.
ScopeChain readChain(mlir::DictionaryAttr dict, bool &hasKey) {
  ScopeChain chain;
  auto pairs = dict ? dict.getAs<mlir::ArrayAttr>(kChainKey) : nullptr;
  hasKey = bool(pairs);
  if (!pairs)
    return chain;
  for (size_t i = 0; i + 1 < pairs.size(); i += 2) {
    auto line = mlir::dyn_cast<mlir::IntegerAttr>(pairs[i]);
    auto column = mlir::dyn_cast<mlir::IntegerAttr>(pairs[i + 1]);
    if (line && column)
      chain.emplace_back(line.getInt(), column.getInt());
  }
  return chain;
}

/// `dict`'s innermost position, if it has one.
std::optional<std::pair<unsigned, unsigned>>
readInnermost(mlir::DictionaryAttr dict) {
  if (!dict)
    return std::nullopt;
  auto line = dict.getAs<mlir::IntegerAttr>(kLineKey);
  auto column = dict.getAs<mlir::IntegerAttr>(kColumnKey);
  if (line && column && line.getValue().isNonNegative() &&
      column.getValue().isNonNegative())
    return std::pair<unsigned, unsigned>(line.getInt(), column.getInt());
  return std::nullopt;
}

mlir::DictionaryAttr dictOf(mlir::FusedLoc fused) {
  return mlir::dyn_cast_or_null<mlir::DictionaryAttr>(fused.getMetadata());
}

/// As extractNestedSourceScopeMetadata in the lowering.
std::optional<std::pair<unsigned, unsigned>> findInnermost(mlir::Location loc) {
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
    if (auto own = readInnermost(dictOf(fused)))
      return own;
    for (mlir::Location child : fused.getLocations())
      if (auto inner = findInnermost(child))
        return inner;
  }
  if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc))
    return findInnermost(name.getChildLoc());
  if (auto opaque = mlir::dyn_cast<mlir::OpaqueLoc>(loc))
    return findInnermost(opaque.getFallbackLocation());
  return std::nullopt;
}

/// As extractNestedSourceScopeChain in the lowering: the search stops at the
/// first fused location whose dictionary has a chain, even an empty one, but
/// goes on past a fused location inside it whose chain is empty.
ScopeChain findChain(mlir::Location loc) {
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
    bool hasKey = false;
    ScopeChain own = readChain(dictOf(fused), hasKey);
    if (hasKey)
      return own;
    for (mlir::Location child : fused.getLocations())
      if (ScopeChain inner = findChain(child); !inner.empty())
        return inner;
  }
  if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc))
    return findChain(name.getChildLoc());
  if (auto opaque = mlir::dyn_cast<mlir::OpaqueLoc>(loc))
    return findChain(opaque.getFallbackLocation());
  return {};
}

/// The move for the positions `chain` of one dictionary.
const ScopeChainMove *findMove(const ScopeChain &chain,
                               llvm::ArrayRef<ScopeChainMove> moves) {
  const ScopeChainMove *best = nullptr;
  for (const ScopeChainMove &move : moves) {
    if (move.innermostOnly || move.noted.size() > chain.size())
      continue;
    if ((!best || move.noted.size() > best->noted.size()) &&
        std::equal(move.noted.begin(), move.noted.end(),
                   chain.end() - move.noted.size()))
      best = &move;
  }
  if (best)
    return best;
  // An alloca that had only its innermost position matches by that position,
  // as the lowering reads such a note: the innermost one of the chain.
  for (const ScopeChainMove &move : moves)
    if (move.innermostOnly && !move.noted.empty() &&
        move.noted.front() == chain.front())
      return &move;
  return nullptr;
}
} // namespace

ScopeChain noteScopeChain(mlir::Location loc, bool &innermostOnly) {
  // The lowering scopes only a position with an innermost position, and
  // takes that position alone when the chain it finds is empty.
  innermostOnly = false;
  std::optional<std::pair<unsigned, unsigned>> inner = findInnermost(loc);
  if (!inner)
    return {};
  ScopeChain chain = findChain(loc);
  if (chain.empty()) {
    chain.push_back(*inner);
    innermostOnly = true;
  }
  return chain;
}

namespace {
/// Whether `dict` holds any of the scope keys.
bool hasScopeKeys(mlir::DictionaryAttr dict) {
  return dict &&
         (dict.get(kChainKey) || dict.get(kLineKey) || dict.get(kColumnKey));
}

/// Whether a dictionary with scope keys in `loc` sits inside another one
/// (`inside`: `loc` is inside one already).
bool hasNestedScopeKeys(mlir::Location loc, bool inside) {
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
    bool own = hasScopeKeys(dictOf(fused));
    if (own && inside)
      return true;
    for (mlir::Location child : fused.getLocations())
      if (hasNestedScopeKeys(child, inside || own))
        return true;
    return false;
  }
  if (auto callSite = mlir::dyn_cast<mlir::CallSiteLoc>(loc))
    return hasNestedScopeKeys(callSite.getCallee(), inside) ||
           hasNestedScopeKeys(callSite.getCaller(), inside);
  if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc))
    return hasNestedScopeKeys(name.getChildLoc(), inside);
  if (auto opaque = mlir::dyn_cast<mlir::OpaqueLoc>(loc))
    return hasNestedScopeKeys(opaque.getFallbackLocation(), inside);
  return false;
}

mlir::Location moveIn(mlir::Location loc,
                      llvm::ArrayRef<ScopeChainMove> moves) {
  mlir::Location result = loc;
  mlir::MLIRContext *ctx = loc.getContext();
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
    llvm::SmallVector<mlir::Location> children;
    for (mlir::Location child : fused.getLocations())
      children.push_back(moveIn(child, moves));
    mlir::Attribute metadata = fused.getMetadata();
    auto dict = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(metadata);
    bool hasKey = false;
    ScopeChain chain = readChain(dict, hasKey);
    std::optional<std::pair<unsigned, unsigned>> inner = readInnermost(dict);
    if (chain.empty() && inner)
      chain.push_back(*inner);
    const ScopeChainMove *move =
        chain.empty() ? nullptr : findMove(chain, moves);
    if (move) {
      ScopeChain moved;
      if (!move->innermostOnly)
        moved.append(chain.begin(), chain.end() - move->noted.size());
      moved.append(move->given.begin(), move->given.end());
      mlir::Type i32 = mlir::IntegerType::get(ctx, 32);
      llvm::SmallVector<mlir::Attribute> positions;
      for (auto [line, column] : moved) {
        positions.push_back(mlir::IntegerAttr::get(i32, line));
        positions.push_back(mlir::IntegerAttr::get(i32, column));
      }
      mlir::NamedAttrList attrs(dict);
      attrs.set(kChainKey, mlir::ArrayAttr::get(ctx, positions));
      // A position without an innermost one is not scoped by the lowering:
      // it gets none here either.
      if (inner) {
        attrs.set(kLineKey, mlir::IntegerAttr::get(i32, moved.front().first));
        attrs.set(kColumnKey,
                  mlir::IntegerAttr::get(i32, moved.front().second));
      }
      metadata = attrs.getDictionary(ctx);
    }
    result = mlir::FusedLoc::get(children, metadata, ctx);
  } else if (auto callSite = mlir::dyn_cast<mlir::CallSiteLoc>(loc)) {
    result = mlir::CallSiteLoc::get(moveIn(callSite.getCallee(), moves),
                                    moveIn(callSite.getCaller(), moves));
  } else if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc)) {
    result =
        mlir::NameLoc::get(name.getName(), moveIn(name.getChildLoc(), moves));
  } else if (auto opaque = mlir::dyn_cast<mlir::OpaqueLoc>(loc)) {
    result = mlir::OpaqueLoc::get(opaque.getUnderlyingLocation(),
                                  opaque.getUnderlyingTypeID(),
                                  moveIn(opaque.getFallbackLocation(), moves));
  }
  return result;
}
} // namespace

mlir::Location
moveScopeChain(mlir::Location loc, llvm::ArrayRef<ScopeChainMove> moves,
               llvm::DenseMap<mlir::Location, mlir::Location> &cache) {
  auto it = cache.find(loc);
  if (it != cache.end())
    return it->second;
  // The readers disagree on nested dictionaries with scope keys
  // (ScopeChainMove.h).
  mlir::Location result =
      hasNestedScopeKeys(loc, /*inside=*/false) ? loc : moveIn(loc, moves);
  cache.try_emplace(loc, result);
  return result;
}

} // namespace cir

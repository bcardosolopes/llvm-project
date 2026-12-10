//===- ContainerFacts.cpp - The facts about one string or vector ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ContainerFacts.h"
#include "StdQueries.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/Support/raw_ostream.h"

using namespace mlir;

namespace cir::stdlib {

//===----------------------------------------------------------------------===//
// Facts
//===----------------------------------------------------------------------===//

/// Bounds above this are not worth a fixpoint iteration each: the passes care
/// about small sizes (the 22-character inline buffer, small reserves).
static constexpr uint64_t kWidenAbove = 64;

static uint64_t widenHi(uint64_t hi) {
  return hi > kWidenAbove ? SizeInterval::kInf : hi;
}

/// Lower bounds above kWidenAbove that differ at a join drop to it, so a loop
/// that shrinks a container (pop_back) reaches its fixpoint in about
/// kWidenAbove steps instead of one step per element.
static uint64_t widenLo(uint64_t a, uint64_t b) {
  uint64_t lo = std::min(a, b);
  return a != b && lo > kWidenAbove ? kWidenAbove : lo;
}

static uint64_t satAdd(uint64_t a, uint64_t b) {
  if (a == SizeInterval::kInf || b == SizeInterval::kInf ||
      a > SizeInterval::kInf - b)
    return SizeInterval::kInf;
  return a + b;
}

SizeInterval addInterval(SizeInterval a, SizeInterval b) {
  return {satAdd(a.lo, b.lo), widenHi(satAdd(a.hi, b.hi))};
}

bool ContainerFacts::operator==(const ContainerFacts &o) const {
  return size == o.size && capacityLowerBound == o.capacityLowerBound &&
         capacitySymbol == o.capacitySymbol && rep == o.rep &&
         contents == o.contents && escaped == o.escaped &&
         bufferExposed == o.bufferExposed && headerDef == o.headerDef;
}

ContainerFacts ContainerFacts::join(const ContainerFacts &o) const {
  ContainerFacts r;
  r.size.lo = widenLo(size.lo, o.size.lo);
  r.size.hi = widenHi(std::max(size.hi, o.size.hi));
  r.capacityLowerBound = std::min(capacityLowerBound, o.capacityLowerBound);
  r.capacitySymbol =
      capacitySymbol == o.capacitySymbol ? capacitySymbol : mlir::Value();
  r.rep = rep == o.rep ? rep : StringRep::Unknown;
  if (contents && o.contents && *contents == *o.contents)
    r.contents = contents;
  r.escaped = escaped || o.escaped;
  r.bufferExposed = bufferExposed || o.bufferExposed;
  if (r.bufferExposed)
    r.contents.reset();
  r.headerDef = headerDef == o.headerDef ? headerDef : nullptr;
  return r;
}

bool ContainerFacts::isUnknown() const {
  return size.lo == 0 && size.hi == SizeInterval::kInf &&
         capacityLowerBound == 0 && !capacitySymbol &&
         rep == StringRep::Unknown && !contents && !headerDef;
}

//===----------------------------------------------------------------------===//
// Lattice
//===----------------------------------------------------------------------===//

ContainerFacts ContainerLattice::get(mlir::Value object) const {
  auto it = facts.find(object);
  if (it == facts.end())
    return ContainerFacts::unknown(/*escaped=*/true);
  return it->second;
}

mlir::ChangeResult ContainerLattice::join(const AbstractDenseLattice &rhs) {
  const auto &other = static_cast<const ContainerLattice &>(rhs);
  if (!other.reachable)
    return ChangeResult::NoChange;
  if (!reachable) {
    reachable = true;
    facts = other.facts;
    return ChangeResult::Change;
  }
  ChangeResult changed = ChangeResult::NoChange;
  llvm::SmallVector<mlir::Value> drop;
  for (auto &[object, f] : facts) {
    auto it = other.facts.find(object);
    if (it == other.facts.end()) {
      drop.push_back(object);
      continue;
    }
    ContainerFacts j = f.join(it->second);
    if (j != f) {
      f = j;
      changed = ChangeResult::Change;
    }
  }
  for (mlir::Value object : drop)
    facts.erase(object);
  if (!drop.empty())
    changed = ChangeResult::Change;
  return changed;
}

mlir::ChangeResult ContainerLattice::setReachableWith(
    const llvm::SmallDenseMap<mlir::Value, ContainerFacts, 4> &newFacts) {
  if (!reachable) {
    reachable = true;
    facts = newFacts;
    return ChangeResult::Change;
  }
  // Join, so that repeated visits only move up the lattice.
  ChangeResult changed = ChangeResult::NoChange;
  llvm::SmallVector<mlir::Value> drop;
  for (auto &[object, f] : facts) {
    auto it = newFacts.find(object);
    if (it == newFacts.end()) {
      drop.push_back(object);
      continue;
    }
    ContainerFacts j = f.join(it->second);
    if (j != f) {
      f = j;
      changed = ChangeResult::Change;
    }
  }
  for (mlir::Value object : drop)
    facts.erase(object);
  if (!drop.empty())
    changed = ChangeResult::Change;
  return changed;
}

void ContainerLattice::print(llvm::raw_ostream &os) const {
  if (!reachable) {
    os << "<unreachable>";
    return;
  }
  os << "{";
  for (auto &[object, f] : facts) {
    os << " [" << object.getLoc() << "] size=[" << f.size.lo << ",";
    if (f.size.hi == SizeInterval::kInf)
      os << "inf";
    else
      os << f.size.hi;
    os << "] cap>=" << f.capacityLowerBound;
    if (f.rep == StringRep::Short)
      os << " short";
    else if (f.rep == StringRep::Long)
      os << " long";
    if (f.contents)
      os << " \"" << *f.contents << "\"";
    if (f.escaped)
      os << " escaped";
  }
  os << " }";
}

//===----------------------------------------------------------------------===//
// Operand resolution
//===----------------------------------------------------------------------===//

std::optional<std::string> resolveCStringLiteral(mlir::Value v) {
  // Unwind constant non-negative byte offsets (`cir.ptr_stride`) into a
  // constant `char` array global, then resolve `array_to_ptrdecay`,
  // `cir.get_element`, or `#cir.global_view`.
  uint64_t offset = 0;
  auto addOffset = [&](uint64_t delta) {
    if (delta > std::numeric_limits<uint64_t>::max() - offset)
      return false;
    offset += delta;
    return true;
  };
  auto isBytePtr = [](mlir::Type t) {
    auto pt = mlir::dyn_cast<cir::PointerType>(t);
    auto it =
        pt ? mlir::dyn_cast<cir::IntType>(pt.getPointee()) : cir::IntType();
    return it && it.getWidth() == 8;
  };

  for (unsigned hops = 0; hops < 8; ++hops) {
    auto stride = v.getDefiningOp<cir::PtrStrideOp>();
    if (!stride || !isBytePtr(stride.getBase().getType()))
      break;
    auto step = resolveConstantInt(stride.getStride());
    if (!step || !addOffset(*step))
      return std::nullopt;
    v = stride.getBase();
  }

  cir::GlobalOp global;
  if (auto decay = v.getDefiningOp<cir::CastOp>();
      decay && decay.getKind() == cir::CastKind::array_to_ptrdecay) {
    auto getGlobal = decay.getSrc().getDefiningOp<cir::GetGlobalOp>();
    if (!getGlobal)
      return std::nullopt;
    global = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
        getGlobal, getGlobal.getNameAttr());
  } else if (auto getGlobal = v.getDefiningOp<cir::GetGlobalOp>();
             getGlobal && offset == 0) {
    global = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
        getGlobal, getGlobal.getNameAttr());
  } else if (auto gep = v.getDefiningOp<cir::GetElementOp>()) {
    auto getGlobal = gep.getBase().getDefiningOp<cir::GetGlobalOp>();
    auto idx = resolveConstantInt(gep.getIndex());
    if (!getGlobal || !idx || !addOffset(*idx))
      return std::nullopt;
    global = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
        getGlobal, getGlobal.getNameAttr());
  } else if (auto cOp = v.getDefiningOp<cir::ConstantOp>()) {
    auto gv = mlir::dyn_cast<cir::GlobalViewAttr>(cOp.getValue());
    if (!gv || !isBytePtr(gv.getType()))
      return std::nullopt;
    if (mlir::ArrayAttr indices = gv.getIndices();
        indices && !indices.empty()) {
      if (indices.size() != 1)
        return std::nullopt;
      auto ia = mlir::dyn_cast<mlir::IntegerAttr>(indices[0]);
      if (!ia)
        return std::nullopt;
      llvm::APInt val = ia.getValue();
      if (val.isNegative() || val.getActiveBits() > 63 ||
          !addOffset(val.getZExtValue()))
        return std::nullopt;
    }
    global = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
        cOp, gv.getSymbol());
  } else {
    return std::nullopt;
  }

  if (!global || !global.getConstant() || !global.getInitialValue())
    return std::nullopt;
  // A weak definition, or one the dynamic linker may preempt, can be
  // replaced by another with other contents.
  cir::GlobalLinkageKind linkage = global.getLinkage();
  if (cir::isInterposableLinkage(linkage) ||
      (linkage == cir::GlobalLinkageKind::ExternalLinkage &&
       !externalBindsLocally(global.getDsoLocal(),
                             global.getGlobalVisibility())))
    return std::nullopt;
  auto arrTy = mlir::dyn_cast<cir::ArrayType>(global.getSymType());
  auto elemTy = arrTy ? mlir::dyn_cast<cir::IntType>(arrTy.getElementType())
                      : cir::IntType();
  if (!elemTy || elemTy.getWidth() != 8 || offset >= arrTy.getSize())
    return std::nullopt;
  if (mlir::isa<cir::ZeroAttr>(*global.getInitialValue()))
    return std::string();
  auto array = mlir::dyn_cast<cir::ConstArrayAttr>(*global.getInitialValue());
  if (!array)
    return std::nullopt;
  auto str = mlir::dyn_cast<mlir::StringAttr>(array.getElts());
  if (!str)
    return std::nullopt;
  llvm::StringRef s = str.getValue();
  if (offset >= s.size()) {
    if (!array.hasTrailingZeros())
      return std::nullopt;
    return std::string();
  }
  llvm::StringRef tail = s.drop_front(offset);
  size_t nul = tail.find('\0');
  if (nul == llvm::StringRef::npos) {
    // The terminator must be there: either in the string or as one of the
    // trailing zeros.
    if (!array.hasTrailingZeros())
      return std::nullopt;
    return tail.str();
  }
  return tail.substr(0, nul).str();
}

std::optional<uint64_t> resolveConstantInt(mlir::Value v) {
  // Integral casts between the constant and its use, outermost first; the
  // constant is converted through each of them, innermost first, so a
  // narrowing cast truncates it as it does at run time.
  llvm::SmallVector<cir::CastOp> casts;
  while (auto cast = v.getDefiningOp<cir::CastOp>()) {
    if (cast.getKind() != cir::CastKind::integral)
      break;
    casts.push_back(cast);
    v = cast.getSrc();
  }
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return std::nullopt;
  auto i = mlir::dyn_cast<cir::IntAttr>(c.getValue());
  if (!i)
    return std::nullopt;
  llvm::APInt value = i.getValue();
  bool isSigned = mlir::cast<cir::IntType>(i.getType()).isSigned();
  for (cir::CastOp cast : llvm::reverse(casts)) {
    auto to = mlir::dyn_cast<cir::IntType>(cast.getType());
    if (!to)
      return std::nullopt;
    value = isSigned ? value.sextOrTrunc(to.getWidth())
                     : value.zextOrTrunc(to.getWidth());
    isSigned = to.isSigned();
  }
  if ((isSigned && value.isNegative()) || value.getActiveBits() > 63)
    return std::nullopt;
  return value.getZExtValue();
}

} // namespace cir::stdlib

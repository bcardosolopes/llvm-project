//===- StaticCtors.cpp - Evaluate a unit's static constructors ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// LLVM's GlobalOpt evaluates a translation unit's static constructors in its
// pre-link pipeline (llvm/lib/Transforms/Utils/Evaluator.cpp,
// llvm/lib/Transforms/Utils/CtorUtils.cpp). This is that evaluation on
// ClangIR, with llvm::Evaluator's rules:
//
// - memory is the unit's variables and the constructor's allocas, addressed
//   by symbol and byte offset; a load reads a variable with a definitive
//   initializer (not interposable: linkonce_odr counts), a store writes one
//   with a unique initializer (not weak for the linker) or an alloca;
// - a volatile access, an access through a thread-local address, a call of
//   a declaration, an interposable or variadic function, a loop that runs
//   its body, recursion and any operation not listed below fail;
// - a memset succeeds only where it writes what the memory already holds;
//   memcpy and memmove fail;
// - `invariant.start` over a whole written variable makes it constant;
// - a stored value must be a constant, the address of a variable that is not
//   thread-local, or the address of a function; a stored alloca address
//   fails.
//
//===----------------------------------------------------------------------===//

#include "StaticCtors.h"

#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/SymbolTable.h"
#include "llvm/ADT/APSInt.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/TypeSwitch.h"

#include <cerrno>
#include <cfenv>
#include <cmath>
#include <deque>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>

using namespace mlir;

namespace {

/// A constant address: a variable, function or alloca plus a byte offset,
/// or an integer (no base).
struct Addr {
  StringAttr symbol;
  int alloca = -1;
  int64_t offset = 0;
  /// The view the address was read as, while unchanged; it keeps the
  /// view's form (indices, inrange) when the address is stored.
  cir::GlobalViewAttr view;

  bool isInteger() const { return !symbol && alloca < 0; }
  bool sameBase(const Addr &o) const {
    return symbol == o.symbol && alloca == o.alloca;
  }
};

/// A value: a constant attribute, or an address.
struct Val {
  Attribute attr;
  std::optional<Addr> addr;
  explicit operator bool() const { return attr || addr; }
  static Val of(Attribute a) { return Val{a, std::nullopt}; }
  static Val of(Addr a) { return Val{{}, a}; }
};

/// The memory of one variable or alloca: a constant, or an aggregate whose
/// elements were made separate by a store (llvm::Evaluator::MutableValue).
struct Cell {
  Type type;
  Val leaf;
  std::vector<Cell> elements;
  bool aggregate = false;
};

bool isPointerLike(Type t) { return isa<cir::PointerType, cir::VPtrType>(t); }

/// The field index of `member` in union `rec`, as `cir.get_member` and
/// #cir.const_union count fields: the first field of that type, never the
/// trailing padding member of a padded union.
std::optional<unsigned> unionFieldIndex(cir::RecordType rec, Type member) {
  ArrayRef<Type> members = rec.getMembers();
  size_t fields = members.size() - (rec.getPadded() && !members.empty());
  for (size_t i = 0; i < fields; ++i)
    if (members[i] == member)
      return i;
  return std::nullopt;
}

/// The attribute that pairs a variable with the initializer function that
/// gives it its dynamic value.
constexpr llvm::StringLiteral initOrderAttrName = "cir.global_init_order";

/// The symbol an alloca's address takes inside an aggregate value; no
/// initializer may hold it.
constexpr llvm::StringLiteral allocaPrefix = "\x01cir.static-ctors.alloca.";

bool holdsAllocaAddress(Attribute a) {
  bool found = false;
  a.walk([&](cir::GlobalViewAttr view) {
    if (view.getSymbol().getValue().starts_with(allocaPrefix))
      found = true;
  });
  return found;
}

/// Whether `a` is or holds an undef or poison value: an uninitialized read,
/// a division by zero, a shift by the width or more, an out-of-range
/// float-to-integer conversion. Classic commits such a value; the ClangIR
/// lowering has no poison initializer, so none goes into a variable.
bool holdsUndefOrPoison(Attribute a) {
  bool found = false;
  a.walk([&](Attribute nested) {
    if (isa<cir::UndefAttr, cir::PoisonAttr>(nested))
      found = true;
  });
  return found;
}

enum class Flow { Next, Return, Break, Continue, Yield, Fail };

} // namespace
namespace {

class Evaluator {
public:
  Evaluator(ModuleOp module, SymbolTable &symbols, const cir::CIRDataLayout &dl)
      : module(module), symbols(symbols), dl(dl) {}

  bool evaluateFunction(cir::FuncOp func, ArrayRef<Val> args,
                        std::optional<Val> &result);

  /// The written variables' new contents, in the order first written.
  llvm::MapVector<StringAttr, Cell> mutated;
  llvm::SmallPtrSet<Operation *, 4> invariants;

  /// The attribute of type `type` that `cell` holds, or null.
  Attribute toAttribute(const Cell &cell, Type type);
  /// Whether every address in `cell` may go into an initializer.
  bool isCommittable(const Cell &cell);

private:
  ModuleOp module;
  SymbolTable &symbols;
  const cir::CIRDataLayout &dl;
  std::deque<Cell> allocas;
  SmallVector<Operation *, 4> callStack;

  // Zero for a type without a size, which no access gets past.
  /// A vtable pointer has a pointer's size.
  static Type sized(Type t) {
    if (isa<cir::VPtrType>(t))
      return cir::PointerType::get(cir::VoidType::get(t.getContext()));
    return t;
  }
  uint64_t storeSize(Type t) const {
    t = sized(t);
    return cir::isSized(t) ? uint64_t(dl.getTypeStoreSize(t)) : 0;
  }
  uint64_t allocSize(Type t) const {
    t = sized(t);
    return cir::isSized(t) ? uint64_t(dl.getTypeAllocSize(t)) : 0;
  }
  uint64_t sizeInBits(Type t) const {
    t = sized(t);
    return cir::isSized(t) ? uint64_t(dl.getTypeSizeInBits(t)) : 0;
  }

  /// The element of an aggregate of type `agg` that holds byte `offset`,
  /// with `offset` made relative to it (DataLayout::getGEPIndexForOffset).
  std::optional<unsigned> elementAt(Type agg, int64_t &offset, Type &elemTy);
  /// The constant at `offset` of the aggregate constant `c`.
  std::optional<Val> constantElement(Attribute c, Type ty, unsigned index,
                                     Type elemTy);
  std::optional<Val> fromConstant(Attribute c, Type ty);
  std::optional<Val> zeroOf(Type ty);
  std::optional<Val> loadFromConstant(const Val &c, Type cty, Type ty,
                                      int64_t offset);
  std::optional<Val> convert(const Val &v, Type from, Type to);
  bool castable(Type from, Type to);
  bool makeMutable(Cell &cell);
  std::optional<Val> read(const Cell &cell, Type ty, int64_t offset);
  bool write(Cell &cell, const Val &v, Type ty, int64_t offset);
  /// The members of an aggregate of type `ty` at `offset`, one by one.
  SmallVector<std::pair<Type, int64_t>> membersOf(Type ty, int64_t offset);
  std::optional<Val> readMembers(const Cell &cell, Type ty, int64_t offset);
  std::optional<Val> readLeaf(const Cell &cell, Type ty, int64_t offset);
  bool writeLeaf(Cell &cell, const Val &v, Type ty, int64_t offset);
  bool writeMembers(Cell &cell, const Val &v, Type ty, int64_t offset);
  std::optional<Val> fill(Type ty, uint8_t byte);
  bool holdsEveryByte(Type ty);

  /// The memory an address names, for a load (`forWrite` false) or a store.
  Cell *memoryFor(const Addr &addr, bool forWrite);
  std::optional<int64_t> offsetOfIndices(Type ty, ArrayAttr indices);

  // Execution.
  struct Frame {
    llvm::DenseMap<Value, Val> values;
    std::optional<Val> returned;
    SmallVector<Val> yielded;
    llvm::SmallPtrSet<Block *, 16> executed;
    bool strippedForAliasAnalysis = false;
  };
  Flow runRegion(Region &region, Frame &frame);
  Flow runOp(Operation &op, Frame &frame);
  Flow runCall(cir::CallOp call, Frame &frame);
  Flow runSwitch(cir::SwitchOp op, Frame &frame);
  Flow runLoop(cir::LoopOpInterface loop, Frame &frame);

public:
  /// Loop iterations and operations left for this constructor.
  unsigned loopBudget = 4096;
  unsigned opBudget = 1000000;
  /// Whether a shape-class rule decided this evaluation: a record written
  /// into a variable, a copy through an alloca that is not an integer copy,
  /// or a loop body that ran. Such a fold must initialize only the variable
  /// whose initializer is running ([basic.start.static]p3).
  bool shapeClassUsed = false;
  bool loopRan = false;
  bool loopBudgetHit = false;
  bool opBudgetHit = false;
  /// Each variable written, with the `cir.global_init_order` of the
  /// innermost variable initializer running at the write, if any.
  SmallVector<std::pair<Operation *, std::optional<int64_t>>> writes;
  std::optional<int64_t> runningInitOrder() const;
  /// The bytes of `init` that are not zero; an address counts whole.
  uint64_t nonZeroBytes(Attribute init, Type ty);

private:
  Flow runValueOp(Operation &op, Frame &frame);
  Flow runCast(cir::CastOp c, Frame &frame);
  Flow copyBytes(const Addr &dst, const Addr &src, uint64_t size);
  std::optional<Val> get(Frame &frame, Value v) {
    auto it = frame.values.find(v);
    if (it == frame.values.end())
      return std::nullopt;
    return it->second;
  }
  std::optional<APInt> getInt(Frame &frame, Value v);
  std::optional<bool> getBool(Frame &frame, Value v);
  std::optional<Addr> getAddr(Frame &frame, Value v);
  bool isCommittableVal(const Val &v);
};

/// Whether a store may not change a variable of this linkage: it is not a
/// strong definition for the linker (GlobalVariable::hasUniqueInitializer).
bool evaluatorWeakForLinker(cir::GlobalLinkageKind l) {
  using L = cir::GlobalLinkageKind;
  return l == L::LinkOnceAnyLinkage || l == L::LinkOnceODRLinkage ||
         l == L::WeakAnyLinkage || l == L::WeakODRLinkage ||
         l == L::CommonLinkage || l == L::ExternalWeakLinkage ||
         l == L::AvailableExternallyLinkage;
}

bool evaluatorInterposable(cir::GlobalLinkageKind l) {
  using L = cir::GlobalLinkageKind;
  return l == L::LinkOnceAnyLinkage || l == L::WeakAnyLinkage ||
         l == L::CommonLinkage || l == L::ExternalWeakLinkage;
}

std::optional<unsigned> Evaluator::elementAt(Type agg, int64_t &offset,
                                             Type &elemTy) {
  if (offset < 0)
    return std::nullopt;
  if (auto rec = dyn_cast<cir::RecordType>(agg)) {
    if (rec.getMembers().empty())
      return std::nullopt;
    // A union lowers to a record of its largest member.
    if (rec.isUnion()) {
      Type largest = rec.getLargestMember(dl.layout);
      if (!largest || uint64_t(offset) >= storeSize(largest))
        return std::nullopt;
      elemTy = largest;
      return 0;
    }
    unsigned index = 0;
    for (unsigned i = 0, e = rec.getMembers().size(); i < e; ++i)
      if (rec.getElementOffset(dl.layout, i) <= uint64_t(offset))
        index = i;
    offset -= rec.getElementOffset(dl.layout, index);
    elemTy = rec.getMembers()[index];
    return index;
  }
  Type eltTy;
  uint64_t count;
  if (auto arr = dyn_cast<cir::ArrayType>(agg)) {
    eltTy = arr.getElementType();
    count = arr.getSize();
  } else if (auto vec = dyn_cast<cir::VectorType>(agg)) {
    eltTy = vec.getElementType();
    count = vec.getSize();
  } else {
    return std::nullopt;
  }
  uint64_t size = allocSize(eltTy);
  if (!size || uint64_t(offset) / size >= count)
    return std::nullopt;
  unsigned index = uint64_t(offset) / size;
  offset -= index * size;
  elemTy = eltTy;
  return index;
}

std::optional<Val> Evaluator::zeroOf(Type ty) {
  if (isPointerLike(ty))
    return Val::of(Addr{});
  if (auto it = dyn_cast<cir::IntType>(ty))
    return Val::of(cir::IntAttr::get(it, APInt(it.getWidth(), 0)));
  if (auto bt = dyn_cast<cir::BoolType>(ty))
    return Val::of(cir::BoolAttr::get(ty.getContext(), bt, false));
  if (auto ft = dyn_cast<cir::FPTypeInterface>(ty))
    return Val::of(cir::FPAttr::getZero(ty));
  if (isa<cir::RecordType, cir::ArrayType, cir::VectorType>(ty))
    return Val::of(cir::ZeroAttr::get(ty));
  return std::nullopt;
}

std::optional<int64_t> Evaluator::offsetOfIndices(Type ty, ArrayAttr indices) {
  int64_t offset = 0;
  if (!indices)
    return offset;
  for (Attribute a : indices) {
    auto index = dyn_cast<IntegerAttr>(a);
    if (!index)
      return std::nullopt;
    int64_t i = index.getInt();
    if (auto rec = dyn_cast<cir::RecordType>(ty)) {
      if (i < 0 || uint64_t(i) >= rec.getMembers().size())
        return std::nullopt;
      offset += rec.isUnion() ? 0 : rec.getElementOffset(dl.layout, i);
      ty = rec.getMembers()[i];
    } else if (auto arr = dyn_cast<cir::ArrayType>(ty)) {
      offset += i * int64_t(allocSize(arr.getElementType()));
      ty = arr.getElementType();
    } else if (auto ptr = dyn_cast<cir::PointerType>(ty)) {
      offset += i * int64_t(allocSize(ptr.getPointee()));
      ty = ptr.getPointee();
    } else {
      return std::nullopt;
    }
  }
  return offset;
}

std::optional<Val> Evaluator::fromConstant(Attribute c, Type ty) {
  if (auto ptr = dyn_cast<cir::ConstPtrAttr>(c)) {
    Addr a;
    a.offset = ptr.getValue().getInt();
    return Val::of(a);
  }
  if (auto view = dyn_cast<cir::GlobalViewAttr>(c)) {
    if (!isPointerLike(view.getType()) || view.getAddrAdjustment())
      return std::nullopt;
    Addr a;
    StringRef name = view.getSymbol().getValue();
    if (name.starts_with(allocaPrefix)) {
      unsigned index;
      if (name.drop_front(allocaPrefix.size()).getAsInteger(10, index) ||
          index >= allocas.size())
        return std::nullopt;
      a.alloca = index;
      if (view.getRawByteOffset())
        a.offset = view.getRawByteOffset().getInt();
      return Val::of(a);
    }
    a.symbol = view.getSymbol().getAttr();
    Operation *target = symbols.lookup(a.symbol);
    if (!target)
      return std::nullopt;
    Type base = isa<cir::GlobalOp>(target)
                    ? cast<cir::GlobalOp>(target).getSymType()
                    : Type();
    if (view.getIndices()) {
      if (!base)
        return std::nullopt;
      std::optional<int64_t> off = offsetOfIndices(base, view.getIndices());
      if (!off)
        return std::nullopt;
      a.offset = *off;
    }
    if (view.getRawByteOffset())
      a.offset += view.getRawByteOffset().getInt();
    a.view = view;
    return Val::of(a);
  }
  if (isa<cir::IntAttr, cir::FPAttr, cir::BoolAttr, cir::ZeroAttr,
          cir::UndefAttr, cir::PoisonAttr, cir::ConstRecordAttr,
          cir::ConstUnionAttr, cir::ConstArrayAttr, cir::ConstVectorAttr,
          cir::VTableAttr, cir::TypeInfoAttr>(c))
    return Val::of(c);
  return std::nullopt;
}

} // namespace
namespace {

std::optional<Val> Evaluator::constantElement(Attribute c, Type ty,
                                              unsigned index, Type elemTy) {
  if (isa<cir::ZeroAttr>(c))
    return zeroOf(elemTy);
  if (isa<cir::UndefAttr>(c))
    return Val::of(cir::UndefAttr::get(elemTy));
  if (isa<cir::PoisonAttr>(c))
    return Val::of(cir::PoisonAttr::get(elemTy));
  // The memory of a union is its largest member (see elementAt); a union
  // constant gives it only when that member is the active one.
  if (auto u = dyn_cast<cir::ConstUnionAttr>(c)) {
    std::optional<unsigned> field =
        unionFieldIndex(cast<cir::RecordType>(ty), elemTy);
    TypedAttr value = field ? cir::getUnionMemberValue(u, *field) : TypedAttr();
    if (!value)
      return std::nullopt;
    return fromConstant(value, elemTy);
  }
  ArrayAttr members;
  if (auto rec = dyn_cast<cir::ConstRecordAttr>(c))
    members = rec.getMembers();
  else if (auto vt = dyn_cast<cir::VTableAttr>(c))
    members = vt.getData();
  else if (auto ti = dyn_cast<cir::TypeInfoAttr>(c))
    members = ti.getData();
  else if (auto vec = dyn_cast<cir::ConstVectorAttr>(c))
    members = vec.getElts();
  if (members) {
    if (auto rec = dyn_cast<cir::RecordType>(ty); rec && rec.isUnion()) {
      auto typed =
          members.size() == 1 ? dyn_cast<TypedAttr>(members[0]) : TypedAttr();
      if (!typed || typed.getType() != elemTy)
        return std::nullopt;
      return fromConstant(typed, elemTy);
    }
    if (index >= members.size())
      return std::nullopt;
    return fromConstant(members[index], elemTy);
  }
  if (auto arr = dyn_cast<cir::ConstArrayAttr>(c)) {
    if (auto elts = dyn_cast<ArrayAttr>(arr.getElts())) {
      if (index < elts.size())
        return fromConstant(elts[index], elemTy);
      return zeroOf(elemTy); // trailing zeros
    }
    if (auto str = dyn_cast<StringAttr>(arr.getElts())) {
      auto it = dyn_cast<cir::IntType>(elemTy);
      if (!it)
        return std::nullopt;
      uint64_t byte = index < str.size() ? uint8_t(str.getValue()[index]) : 0;
      return Val::of(cir::IntAttr::get(it, APInt(it.getWidth(), byte)));
    }
  }
  return std::nullopt;
}

bool Evaluator::castable(Type from, Type to) {
  if (from == to)
    return true;
  if (isPointerLike(from) && isPointerLike(to))
    return true;
  bool fromInt = isa<cir::IntType>(from), toInt = isa<cir::IntType>(to);
  bool fromFP = isa<cir::FPTypeInterface>(from),
       toFP = isa<cir::FPTypeInterface>(to);
  if ((fromInt || fromFP) && (toInt || toFP))
    return sizeInBits(from) && sizeInBits(from) == sizeInBits(to);
  // int <=> ptr of the pointer's size (an inttoptr or ptrtoint no-op cast).
  if ((fromInt && isPointerLike(to)) || (toInt && isPointerLike(from))) {
    Type ptr = fromInt ? to : from;
    Type in = fromInt ? from : to;
    return sizeInBits(in) && sizeInBits(in) == sizeInBits(ptr);
  }
  return false;
}

std::optional<Val> Evaluator::convert(const Val &v, Type from, Type to) {
  if (from == to)
    return v;
  if (v.attr && isa<cir::UndefAttr>(v.attr))
    return Val::of(cir::UndefAttr::get(to));
  if (v.attr && isa<cir::PoisonAttr>(v.attr))
    return Val::of(cir::PoisonAttr::get(to));
  if (v.attr && isa<cir::ZeroAttr>(v.attr))
    return zeroOf(to);
  if (isPointerLike(to)) {
    if (v.addr)
      return v;
    if (auto i = dyn_cast_if_present<cir::IntAttr>(v.attr)) {
      Addr a;
      a.offset = i.getValue().getSExtValue();
      return Val::of(a);
    }
    return std::nullopt;
  }
  if (auto it = dyn_cast<cir::IntType>(to)) {
    if (v.addr) {
      if (!v.addr->isInteger())
        return std::nullopt; // a ptrtoint of a symbol
      return Val::of(
          cir::IntAttr::get(it, APInt(it.getWidth(), v.addr->offset, true)));
    }
    if (auto i = dyn_cast_if_present<cir::IntAttr>(v.attr))
      return Val::of(cir::IntAttr::get(it, i.getValue()));
    if (auto f = dyn_cast_if_present<cir::FPAttr>(v.attr))
      return Val::of(cir::IntAttr::get(it, f.getValue().bitcastToAPInt()));
    return std::nullopt;
  }
  if (auto ft = dyn_cast<cir::FPTypeInterface>(to)) {
    if (auto i = dyn_cast_if_present<cir::IntAttr>(v.attr))
      return Val::of(
          cir::FPAttr::get(to, APFloat(ft.getFloatSemantics(), i.getValue())));
    return std::nullopt;
  }
  return std::nullopt;
}

std::optional<Val> Evaluator::loadFromConstant(const Val &c, Type cty, Type ty,
                                               int64_t offset) {
  if (offset < 0 || offset + storeSize(ty) > storeSize(cty))
    return std::nullopt;
  if (c.attr && isa<cir::ZeroAttr>(c.attr))
    return zeroOf(ty);
  if (c.attr && isa<cir::UndefAttr>(c.attr))
    return Val::of(cir::UndefAttr::get(ty));
  if (c.attr && isa<cir::PoisonAttr>(c.attr))
    return Val::of(cir::PoisonAttr::get(ty));
  if (offset == 0 && castable(cty, ty))
    return convert(c, cty, ty);
  // A union constant holds the bytes of its active member; a read inside
  // that member reads them, through whichever member it names.
  if (auto u = dyn_cast_if_present<cir::ConstUnionAttr>(c.attr)) {
    if (offset + storeSize(ty) > storeSize(u.getMemberType()))
      return std::nullopt;
    std::optional<Val> member = fromConstant(u.getValue(), u.getMemberType());
    if (!member)
      return std::nullopt;
    return loadFromConstant(*member, u.getMemberType(), ty, offset);
  }
  if (c.attr && isa<cir::RecordType, cir::ArrayType, cir::VectorType>(cty)) {
    Type elemTy;
    int64_t rel = offset;
    std::optional<unsigned> index = elementAt(cty, rel, elemTy);
    if (!index)
      return std::nullopt;
    std::optional<Val> elem = constantElement(c.attr, cty, *index, elemTy);
    if (!elem)
      return std::nullopt;
    return loadFromConstant(*elem, elemTy, ty, rel);
  }
  // A narrower integer out of an integer, little-endian.
  auto it = dyn_cast<cir::IntType>(ty);
  auto ci = dyn_cast_if_present<cir::IntAttr>(c.attr);
  if (it && ci && !dl.isBigEndian()) {
    APInt bits = ci.getValue().lshr(offset * 8).trunc(it.getWidth());
    return Val::of(cir::IntAttr::get(it, bits));
  }
  return std::nullopt;
}

bool Evaluator::makeMutable(Cell &cell) {
  if (cell.aggregate)
    return true;
  Type ty = cell.type;
  unsigned count;
  if (auto rec = dyn_cast<cir::RecordType>(ty)) {
    count = rec.isUnion() ? 1 : rec.getMembers().size();
  } else if (auto arr = dyn_cast<cir::ArrayType>(ty)) {
    count = arr.getSize();
  } else if (auto vec = dyn_cast<cir::VectorType>(ty)) {
    count = vec.getSize();
  } else {
    return false;
  }
  if (!cell.leaf.attr)
    return false;
  std::vector<Cell> elements(count);
  for (unsigned i = 0; i < count; ++i) {
    Type elemTy;
    if (auto rec = dyn_cast<cir::RecordType>(ty))
      elemTy =
          rec.isUnion() ? rec.getLargestMember(dl.layout) : rec.getMembers()[i];
    else if (auto arr = dyn_cast<cir::ArrayType>(ty))
      elemTy = arr.getElementType();
    else
      elemTy = cast<cir::VectorType>(ty).getElementType();
    std::optional<Val> v = constantElement(cell.leaf.attr, ty, i, elemTy);
    if (!v)
      return false;
    elements[i].type = elemTy;
    elements[i].leaf = *v;
  }
  cell.elements = std::move(elements);
  cell.aggregate = true;
  cell.leaf = Val{};
  return true;
}

std::optional<Val> Evaluator::read(const Cell &cell, Type ty, int64_t offset) {
  if (!storeSize(ty) || !storeSize(cell.type))
    return std::nullopt;
  if (std::optional<Val> v = readLeaf(cell, ty, offset))
    return v;
  // An aggregate load that LLVM's InstCombine splits into its members.
  return readMembers(cell, ty, offset);
}

std::optional<Val> Evaluator::readLeaf(const Cell &cell, Type ty,
                                       int64_t offset) {
  const Cell *c = &cell;
  while (c->aggregate) {
    // A whole aggregate of the cell's own type.
    if (offset == 0 && c->type == ty) {
      Attribute a = toAttribute(*c, ty);
      if (!a)
        return std::nullopt;
      return fromConstant(a, ty);
    }
    if (storeSize(ty) > storeSize(c->type))
      return std::nullopt;
    Type elemTy;
    std::optional<unsigned> index = elementAt(c->type, offset, elemTy);
    if (!index)
      return std::nullopt;
    c = &c->elements[*index];
  }
  return loadFromConstant(c->leaf, c->type, ty, offset);
}

bool Evaluator::write(Cell &cell, const Val &v, Type ty, int64_t offset) {
  if (!storeSize(ty) || !storeSize(cell.type))
    return false;
  // An aggregate store lands whole on a slot of its own type; otherwise LLVM's
  // InstCombine splits it into its members.
  if (isa<cir::RecordType, cir::ArrayType>(ty) && v.attr &&
      !isa<cir::UndefAttr, cir::PoisonAttr>(v.attr)) {
    Cell probe = cell;
    if (writeLeaf(probe, v, ty, offset)) {
      cell = std::move(probe);
      return true;
    }
    return writeMembers(cell, v, ty, offset);
  }
  return writeLeaf(cell, v, ty, offset);
}

bool Evaluator::writeLeaf(Cell &cell, const Val &v, Type ty, int64_t offset) {
  Cell *c = &cell;
  while (offset != 0 || !castable(ty, c->type)) {
    if (!makeMutable(*c))
      return false;
    if (storeSize(ty) > storeSize(c->type))
      return false;
    Type elemTy;
    std::optional<unsigned> index = elementAt(c->type, offset, elemTy);
    if (!index)
      return false;
    c = &c->elements[*index];
  }
  std::optional<Val> converted = convert(v, ty, c->type);
  if (!converted)
    return false;
  c->elements.clear();
  c->aggregate = false;
  c->leaf = *converted;
  return true;
}

SmallVector<std::pair<Type, int64_t>> Evaluator::membersOf(Type ty,
                                                           int64_t offset) {
  SmallVector<std::pair<Type, int64_t>> members;
  if (auto rec = dyn_cast<cir::RecordType>(ty)) {
    if (rec.isUnion())
      return {};
    for (unsigned i = 0, e = rec.getMembers().size(); i < e; ++i)
      members.emplace_back(rec.getMembers()[i],
                           offset + rec.getElementOffset(dl.layout, i));
  } else if (auto arr = dyn_cast<cir::ArrayType>(ty)) {
    int64_t size = allocSize(arr.getElementType());
    if (!size || arr.getSize() > 4096)
      return {};
    for (uint64_t i = 0; i < arr.getSize(); ++i)
      members.emplace_back(arr.getElementType(), offset + i * size);
  }
  return members;
}

std::optional<Val> Evaluator::readMembers(const Cell &cell, Type ty,
                                          int64_t offset) {
  SmallVector<std::pair<Type, int64_t>> members = membersOf(ty, offset);
  if (members.empty())
    return std::nullopt;
  SmallVector<Attribute> attrs;
  for (auto [memberTy, memberOffset] : members) {
    std::optional<Val> v = read(cell, memberTy, memberOffset);
    if (!v)
      return std::nullopt;
    Attribute a = toAttribute(Cell{memberTy, *v, {}, false}, memberTy);
    if (!a)
      return std::nullopt;
    attrs.push_back(a);
  }
  MLIRContext *ctx = ty.getContext();
  if (auto rec = dyn_cast<cir::RecordType>(ty))
    return Val::of(cir::ConstRecordAttr::get(rec, ArrayAttr::get(ctx, attrs)));
  return Val::of(cir::ConstArrayAttr::get(cast<cir::ArrayType>(ty),
                                          ArrayAttr::get(ctx, attrs)));
}

bool Evaluator::writeMembers(Cell &cell, const Val &v, Type ty,
                             int64_t offset) {
  SmallVector<std::pair<Type, int64_t>> members = membersOf(ty, offset);
  if (members.empty())
    return false;
  for (auto [i, member] : llvm::enumerate(members)) {
    std::optional<Val> elem = constantElement(v.attr, ty, i, member.first);
    if (!elem || !write(cell, *elem, member.first, member.second))
      return false;
  }
  return true;
}

bool Evaluator::holdsEveryByte(Type ty) {
  if (auto arr = dyn_cast<cir::ArrayType>(ty))
    return storeSize(arr.getElementType()) == allocSize(arr.getElementType()) &&
           holdsEveryByte(arr.getElementType());
  auto rec = dyn_cast<cir::RecordType>(ty);
  if (!rec)
    return true;
  if (rec.isUnion()) {
    Type largest = rec.getLargestMember(dl.layout);
    return largest && storeSize(largest) == storeSize(ty) &&
           holdsEveryByte(largest);
  }
  // Fields (CIR's explicit padding members included) must tile the record.
  uint64_t end = 0;
  for (unsigned i = 0, e = rec.getMembers().size(); i < e; ++i) {
    Type member = rec.getMembers()[i];
    if (rec.getElementOffset(dl.layout, i) != end || !holdsEveryByte(member))
      return false;
    end += storeSize(member);
  }
  return end == uint64_t(storeSize(ty));
}

std::optional<Val> Evaluator::fill(Type ty, uint8_t byte) {
  // A fill of a type with implicit padding would drop the padding's bytes,
  // which a union's other member, or a copy, can see.
  if (byte != 0 && isa<cir::RecordType, cir::ArrayType>(ty) &&
      !holdsEveryByte(ty))
    return std::nullopt;
  if (isPointerLike(ty)) {
    Addr a;
    a.offset =
        int64_t(APInt::getSplat(sizeInBits(ty), APInt(8, byte)).getZExtValue());
    return Val::of(a);
  }
  if (auto it = dyn_cast<cir::IntType>(ty)) {
    if (it.getWidth() % 8)
      return std::nullopt;
    return Val::of(
        cir::IntAttr::get(it, APInt::getSplat(it.getWidth(), APInt(8, byte))));
  }
  if (auto ft = dyn_cast<cir::FPTypeInterface>(ty)) {
    unsigned bits = sizeInBits(ty);
    if (!bits || bits % 8)
      return std::nullopt;
    return Val::of(
        cir::FPAttr::get(ty, APFloat(ft.getFloatSemantics(),
                                     APInt::getSplat(bits, APInt(8, byte)))));
  }
  if (isa<cir::BoolType>(ty)) {
    if (byte > 1)
      return std::nullopt;
    return Val::of(
        cir::BoolAttr::get(ty.getContext(), cast<cir::BoolType>(ty), byte));
  }
  // A union filled with one byte: all zero, or its largest member filled
  // when that member covers every byte of the union.
  if (auto rec = dyn_cast<cir::RecordType>(ty); rec && rec.isUnion()) {
    if (byte == 0)
      return Val::of(cir::ZeroAttr::get(ty));
    Type largest = rec.getLargestMember(dl.layout);
    std::optional<unsigned> field =
        largest ? unionFieldIndex(rec, largest) : std::nullopt;
    if (!field || storeSize(largest) != storeSize(ty))
      return std::nullopt;
    std::optional<Val> v = fill(largest, byte);
    if (!v)
      return std::nullopt;
    auto value = dyn_cast_if_present<TypedAttr>(
        toAttribute(Cell{largest, *v, {}, false}, largest));
    if (!value)
      return std::nullopt;
    return Val::of(cir::ConstUnionAttr::get(rec, *field, value));
  }
  SmallVector<std::pair<Type, int64_t>> members = membersOf(ty, 0);
  if (members.empty())
    return std::nullopt;
  SmallVector<Attribute> attrs;
  for (auto [memberTy, memberOffset] : members) {
    std::optional<Val> v = fill(memberTy, byte);
    if (!v)
      return std::nullopt;
    Attribute a = toAttribute(Cell{memberTy, *v, {}, false}, memberTy);
    if (!a)
      return std::nullopt;
    attrs.push_back(a);
  }
  MLIRContext *ctx = ty.getContext();
  if (auto rec = dyn_cast<cir::RecordType>(ty))
    return Val::of(cir::ConstRecordAttr::get(rec, ArrayAttr::get(ctx, attrs)));
  return Val::of(cir::ConstArrayAttr::get(cast<cir::ArrayType>(ty),
                                          ArrayAttr::get(ctx, attrs)));
}

uint64_t Evaluator::nonZeroBytes(Attribute init, Type ty) {
  if (!init || isa<cir::ZeroAttr, cir::UndefAttr, cir::PoisonAttr>(init))
    return 0;
  if (auto i = dyn_cast<cir::IntAttr>(init))
    return i.getValue().isZero() ? 0 : storeSize(ty);
  if (auto f = dyn_cast<cir::FPAttr>(init))
    return f.getValue().isPosZero() ? 0 : storeSize(ty);
  if (auto b = dyn_cast<cir::BoolAttr>(init))
    return b.getValue() ? storeSize(ty) : 0;
  if (auto p = dyn_cast<cir::ConstPtrAttr>(init))
    return p.isNullValue() ? 0 : storeSize(ty);
  if (auto u = dyn_cast<cir::ConstUnionAttr>(init))
    return nonZeroBytes(u.getValue(), u.getMemberType());
  if (auto rec = dyn_cast<cir::ConstRecordAttr>(init)) {
    auto rt = dyn_cast<cir::RecordType>(ty);
    if (!rt)
      return storeSize(ty);
    uint64_t n = 0;
    for (auto [member, mt] : llvm::zip(rec.getMembers(), rt.getMembers()))
      n += nonZeroBytes(member, mt);
    return n;
  }
  if (auto arr = dyn_cast<cir::ConstArrayAttr>(init)) {
    auto at = dyn_cast<cir::ArrayType>(ty);
    auto elems = dyn_cast<ArrayAttr>(arr.getElts());
    if (!at || !elems)
      return storeSize(ty); // a string: every byte counts
    uint64_t n = 0;
    for (Attribute e : elems)
      n += nonZeroBytes(e, at.getElementType());
    return n;
  }
  return storeSize(ty);
}

std::optional<int64_t> Evaluator::runningInitOrder() const {
  for (Operation *op : llvm::reverse(callStack))
    if (auto order = op->getAttrOfType<IntegerAttr>(initOrderAttrName))
      return order.getInt();
  return std::nullopt;
}

Cell *Evaluator::memoryFor(const Addr &addr, bool forWrite) {
  if (addr.alloca >= 0)
    return &allocas[addr.alloca];
  if (!addr.symbol)
    return nullptr;
  auto global = dyn_cast_if_present<cir::GlobalOp>(symbols.lookup(addr.symbol));
  if (!global || global.isDeclaration() || global.getTlsModelAttr() ||
      !global.getCtorRegion().empty() || !global.getDtorRegion().empty())
    return nullptr;
  if (forWrite)
    writes.emplace_back(global, runningInitOrder());
  std::optional<Attribute> init = global.getInitialValue();
  if (!init || !*init)
    return nullptr;
  cir::GlobalLinkageKind linkage = global.getLinkage();
  if (forWrite ? evaluatorWeakForLinker(linkage)
               : evaluatorInterposable(linkage))
    return nullptr;
  auto it = mutated.find(addr.symbol);
  if (it != mutated.end())
    return &it->second;
  if (!forWrite) {
    // Reads of a variable nothing wrote see its initializer, without making
    // a cell for it.
    static thread_local Cell scratch;
    std::optional<Val> v = fromConstant(*init, global.getSymType());
    if (!v)
      return nullptr;
    scratch = Cell{global.getSymType(), *v, {}, false};
    return &scratch;
  }
  std::optional<Val> v = fromConstant(*init, global.getSymType());
  if (!v)
    return nullptr;
  Cell &cell = mutated[addr.symbol];
  cell = Cell{global.getSymType(), *v, {}, false};
  return &cell;
}

bool Evaluator::isCommittableVal(const Val &v) {
  if (v.addr) {
    if (v.addr->alloca >= 0)
      return false;
    if (v.addr->symbol) {
      Operation *target = symbols.lookup(v.addr->symbol);
      if (auto g = dyn_cast_if_present<cir::GlobalOp>(target))
        return !g.getTlsModelAttr();
      return isa_and_present<cir::FuncOp>(target);
    }
    return true;
  }
  return v.attr && !holdsAllocaAddress(v.attr) && !holdsUndefOrPoison(v.attr);
}

bool Evaluator::isCommittable(const Cell &cell) {
  if (!cell.aggregate)
    return isCommittableVal(cell.leaf);
  return llvm::all_of(cell.elements,
                      [&](const Cell &c) { return isCommittable(c); });
}

} // namespace
namespace {

bool isZeroAttr(Attribute a) {
  if (isa<cir::ZeroAttr>(a))
    return true;
  if (auto i = dyn_cast<cir::IntAttr>(a))
    return i.getValue().isZero();
  if (auto b = dyn_cast<cir::BoolAttr>(a))
    return !b.getValue();
  if (auto f = dyn_cast<cir::FPAttr>(a))
    return f.getValue().isPosZero();
  if (auto p = dyn_cast<cir::ConstPtrAttr>(a))
    return p.isNullValue();
  return false;
}

Attribute Evaluator::toAttribute(const Cell &cell, Type type) {
  if (!cell.aggregate) {
    const Val &v = cell.leaf;
    if (v.attr) {
      if (auto typed = dyn_cast<TypedAttr>(v.attr);
          typed && typed.getType() != type)
        return {};
      return v.attr;
    }
    if (!v.addr)
      return {};
    const Addr &a = *v.addr;
    auto ptrTy = dyn_cast<cir::PointerType>(type);
    if (a.isInteger()) {
      if (!ptrTy)
        return {};
      return cir::ConstPtrAttr::get(
          ptrTy,
          IntegerAttr::get(IntegerType::get(type.getContext(), 64), a.offset));
    }
    if (a.alloca >= 0) {
      if (!isPointerLike(type))
        return {};
      auto name =
          StringAttr::get(type.getContext(), allocaPrefix + Twine(a.alloca));
      return cir::GlobalViewAttr::get(
          type, FlatSymbolRefAttr::get(name), ArrayAttr{},
          IntegerAttr::get(IntegerType::get(type.getContext(), 64), a.offset));
    }
    // The view the address was read as, retyped to the slot.
    if (a.view) {
      std::optional<Val> back = fromConstant(a.view, a.view.getType());
      if (back && back->addr && back->addr->offset == a.offset)
        return cir::GlobalViewAttr::get(
            type, a.view.getSymbol(), a.view.getIndices(),
            a.view.getRawByteOffset(), a.view.getInRange(),
            a.view.getInbounds(), a.view.getAddrAdjustment(),
            a.view.getNoCFI());
    }
    auto symbol = FlatSymbolRefAttr::get(a.symbol);
    if (a.offset == 0)
      return cir::GlobalViewAttr::get(type, symbol);
    // Member indices where the offset starts an element, else bytes.
    Operation *target = symbols.lookup(a.symbol);
    auto global = dyn_cast_if_present<cir::GlobalOp>(target);
    SmallVector<Attribute> indices;
    if (global) {
      Type ty = global.getSymType();
      int64_t rest = a.offset;
      MLIRContext *ctx = type.getContext();
      auto i32 = IntegerType::get(ctx, 32);
      while (rest != 0 && isa<cir::RecordType, cir::ArrayType>(ty)) {
        Type elemTy;
        std::optional<unsigned> index = elementAt(ty, rest, elemTy);
        if (!index)
          break;
        indices.push_back(IntegerAttr::get(i32, *index));
        ty = elemTy;
      }
      if (rest == 0)
        return cir::GlobalViewAttr::get(type, symbol,
                                        ArrayAttr::get(ctx, indices));
    }
    return cir::GlobalViewAttr::get(
        type, symbol, ArrayAttr{},
        IntegerAttr::get(IntegerType::get(type.getContext(), 64), a.offset));
  }
  SmallVector<Attribute> elements;
  bool allZero = true;
  for (const Cell &c : cell.elements) {
    Attribute a = toAttribute(c, c.type);
    if (!a)
      return {};
    allZero &= isZeroAttr(a);
    elements.push_back(a);
  }
  if (allZero)
    return cir::ZeroAttr::get(type);
  MLIRContext *ctx = type.getContext();
  if (auto rec = dyn_cast<cir::RecordType>(type)) {
    // A union's memory is its largest member: the constant names that member,
    // and the bytes past it stay zero, as static storage starts.
    if (rec.isUnion()) {
      std::optional<unsigned> field =
          unionFieldIndex(rec, cell.elements.front().type);
      auto value = dyn_cast<TypedAttr>(elements.front());
      if (!field || !value)
        return {};
      return cir::setUnionMember(cir::ZeroAttr::get(rec), *field, value, dl);
    }
    return cir::ConstRecordAttr::get(rec, ArrayAttr::get(ctx, elements));
  }
  if (auto arr = dyn_cast<cir::ArrayType>(type))
    return cir::ConstArrayAttr::get(arr, ArrayAttr::get(ctx, elements));
  if (auto vec = dyn_cast<cir::VectorType>(type))
    return cir::ConstVectorAttr::get(vec, ArrayAttr::get(ctx, elements));
  return {};
}

} // namespace
namespace {

std::optional<APInt> Evaluator::getInt(Frame &frame, Value v) {
  std::optional<Val> x = get(frame, v);
  if (!x)
    return std::nullopt;
  if (auto i = dyn_cast_if_present<cir::IntAttr>(x->attr))
    return i.getValue();
  if (auto b = dyn_cast_if_present<cir::BoolAttr>(x->attr))
    return APInt(1, b.getValue());
  return std::nullopt;
}

std::optional<bool> Evaluator::getBool(Frame &frame, Value v) {
  std::optional<Val> x = get(frame, v);
  if (!x)
    return std::nullopt;
  if (auto b = dyn_cast_if_present<cir::BoolAttr>(x->attr))
    return b.getValue();
  return std::nullopt;
}

std::optional<Addr> Evaluator::getAddr(Frame &frame, Value v) {
  std::optional<Val> x = get(frame, v);
  if (!x)
    return std::nullopt;
  if (x->addr)
    return x->addr;
  if (x->attr && isa<cir::ZeroAttr>(x->attr))
    return Addr{};
  return std::nullopt;
}

Flow Evaluator::runLoop(cir::LoopOpInterface loop, Frame &frame) {
  // Each iteration runs the loop's blocks afresh.
  auto again = [&] { loop->walk([&](Block *b) { frame.executed.erase(b); }); };
  Region *step = nullptr;
  if (auto f = dyn_cast<cir::ForOp>(loop.getOperation()))
    step = &f.getStep();
  bool bodyFirst = isa<cir::DoWhileOp>(loop.getOperation());
  while (true) {
    if (!bodyFirst) {
      Flow c = runRegion(loop.getCond(), frame);
      if (c == Flow::Break)
        return Flow::Next;
      if (c != Flow::Continue)
        return Flow::Fail;
    }
    bodyFirst = false;
    shapeClassUsed = loopRan = true;
    Flow b = runRegion(loop.getBody(), frame);
    if (b == Flow::Break)
      return Flow::Next;
    if (b != Flow::Yield && b != Flow::Continue)
      return b;
    if (step && runRegion(*step, frame) != Flow::Yield)
      return Flow::Fail;
    if (isa<cir::DoWhileOp>(loop.getOperation())) {
      Flow c = runRegion(loop.getCond(), frame);
      if (c == Flow::Break)
        return Flow::Next;
      if (c != Flow::Continue)
        return Flow::Fail;
      bodyFirst = true;
    }
    if (loopBudget == 0) {
      loopBudgetHit = true;
      return Flow::Fail;
    }
    --loopBudget;
    again();
  }
}

Flow Evaluator::runRegion(Region &region, Frame &frame) {
  if (region.empty())
    return Flow::Yield;
  Block *block = &region.front();
  while (true) {
    // llvm::Evaluator runs each block of a call at most once.
    if (!frame.executed.insert(block).second)
      return Flow::Fail;
    Block *next = nullptr;
    for (Operation &op : *block) {
      if (auto br = dyn_cast<cir::BrOp>(op)) {
        for (auto [arg, value] :
             llvm::zip(br.getDest()->getArguments(), br.getDestOperands())) {
          std::optional<Val> v = get(frame, value);
          if (!v)
            return Flow::Fail;
          frame.values[arg] = *v;
        }
        next = br.getDest();
        break;
      }
      if (auto br = dyn_cast<cir::BrCondOp>(op)) {
        std::optional<bool> cond = getBool(frame, br.getCond());
        if (!cond)
          return Flow::Fail;
        Block *dest = *cond ? br.getDestTrue() : br.getDestFalse();
        auto operands =
            *cond ? br.getDestOperandsTrue() : br.getDestOperandsFalse();
        for (auto [arg, value] : llvm::zip(dest->getArguments(), operands)) {
          std::optional<Val> v = get(frame, value);
          if (!v)
            return Flow::Fail;
          frame.values[arg] = *v;
        }
        next = dest;
        break;
      }
      Flow flow = runOp(op, frame);
      if (flow != Flow::Next)
        return flow;
    }
    if (!next)
      return Flow::Fail;
    block = next;
  }
}

Flow Evaluator::runSwitch(cir::SwitchOp op, Frame &frame) {
  std::optional<APInt> cond = getInt(frame, op.getCondition());
  if (!cond)
    return Flow::Fail;
  // A case below the switch's top level, as in Duff's device: the switch
  // enters it past the ops before it, which the walk below does not model.
  bool nestedCase = false;
  op.getBody().walk([&](cir::CaseOp c) {
    if (c->getParentOp() != op.getOperation() &&
        c->getParentOfType<cir::SwitchOp>() == op)
      nestedCase = true;
  });
  if (nestedCase)
    return Flow::Fail;
  SmallVector<cir::CaseOp> cases;
  for (Operation &nested : op.getBody().front()) {
    if (auto c = dyn_cast<cir::CaseOp>(nested))
      cases.push_back(c);
    else if (!isa<cir::YieldOp>(nested))
      return Flow::Fail;
  }
  bool isSigned = cast<cir::IntType>(op.getCondition().getType()).isSigned();
  auto valueOf = [&](Attribute a) -> std::optional<APInt> {
    if (auto i = dyn_cast<cir::IntAttr>(a))
      return i.getValue();
    return std::nullopt;
  };
  std::optional<size_t> start;
  for (auto [i, c] : llvm::enumerate(cases)) {
    ArrayAttr values = c.getValue();
    bool match = false;
    switch (c.getKind()) {
    case cir::CaseOpKind::Default:
      break;
    case cir::CaseOpKind::Equal:
    case cir::CaseOpKind::Anyof:
      for (Attribute a : values)
        if (std::optional<APInt> v = valueOf(a); v && *v == *cond)
          match = true;
      break;
    case cir::CaseOpKind::Range: {
      std::optional<APInt> lo = valueOf(values[0]), hi = valueOf(values[1]);
      if (!lo || !hi)
        return Flow::Fail;
      match = isSigned ? lo->sle(*cond) && cond->sle(*hi)
                       : lo->ule(*cond) && cond->ule(*hi);
      break;
    }
    }
    if (match) {
      start = i;
      break;
    }
  }
  if (!start)
    for (auto [i, c] : llvm::enumerate(cases))
      if (c.getKind() == cir::CaseOpKind::Default)
        start = i;
  if (!start)
    return Flow::Next;
  for (size_t i = *start; i < cases.size(); ++i) {
    Flow flow = runRegion(cases[i].getCaseRegion(), frame);
    if (flow == Flow::Break)
      return Flow::Next;
    if (flow != Flow::Yield)
      return flow; // return, continue, failure
  }
  return Flow::Next;
}

} // namespace
namespace {

bool isUndefOrPoison(const Val &v) {
  return v.attr && isa<cir::UndefAttr, cir::PoisonAttr>(v.attr);
}

/// An integer binary operation as LLVM's constant folder does it; poison
/// where LLVM's is.
Attribute foldIntBinOp(cir::BinOpKind kind, cir::IntType ty, const APInt &l,
                       const APInt &r, bool nsw, bool nuw) {
  APInt res;
  bool s = ty.isSigned();
  switch (kind) {
  // ConstantFoldBinaryOpOperands ignores nsw and nuw: the value wraps.
  case cir::BinOpKind::Add:
    res = l + r;
    break;
  case cir::BinOpKind::Sub:
    res = l - r;
    break;
  case cir::BinOpKind::Mul:
    res = l * r;
    break;
  case cir::BinOpKind::Div:
    if (r.isZero() || (s && l.isMinSignedValue() && r.isAllOnes()))
      return cir::PoisonAttr::get(ty);
    res = s ? l.sdiv(r) : l.udiv(r);
    break;
  case cir::BinOpKind::Rem:
    if (r.isZero() || (s && l.isMinSignedValue() && r.isAllOnes()))
      return cir::PoisonAttr::get(ty);
    res = s ? l.srem(r) : l.urem(r);
    break;
  case cir::BinOpKind::And:
    res = l & r;
    break;
  case cir::BinOpKind::Or:
    res = l | r;
    break;
  case cir::BinOpKind::Xor:
    res = l ^ r;
    break;
  case cir::BinOpKind::Max:
    res = s ? (l.sge(r) ? l : r) : (l.uge(r) ? l : r);
    break;
  }
  return cir::IntAttr::get(ty, res);
}

std::optional<bool> compareInts(cir::CmpOpKind kind, bool s, const APInt &l,
                                const APInt &r) {
  switch (kind) {
  case cir::CmpOpKind::lt:
    return s ? l.slt(r) : l.ult(r);
  case cir::CmpOpKind::le:
    return s ? l.sle(r) : l.ule(r);
  case cir::CmpOpKind::gt:
    return s ? l.sgt(r) : l.ugt(r);
  case cir::CmpOpKind::ge:
    return s ? l.sge(r) : l.uge(r);
  case cir::CmpOpKind::eq:
    return l == r;
  case cir::CmpOpKind::ne:
    return l != r;
  default:
    return std::nullopt;
  }
}

std::optional<bool> compareFloats(cir::CmpOpKind kind, const APFloat &l,
                                  const APFloat &r) {
  APFloat::cmpResult c = l.compare(r);
  bool uno = c == APFloat::cmpUnordered;
  switch (kind) {
  case cir::CmpOpKind::lt:
    return c == APFloat::cmpLessThan;
  case cir::CmpOpKind::le:
    return c == APFloat::cmpLessThan || c == APFloat::cmpEqual;
  case cir::CmpOpKind::gt:
    return c == APFloat::cmpGreaterThan;
  case cir::CmpOpKind::ge:
    return c == APFloat::cmpGreaterThan || c == APFloat::cmpEqual;
  case cir::CmpOpKind::eq:
    return c == APFloat::cmpEqual;
  case cir::CmpOpKind::ne:
    return c != APFloat::cmpEqual; // une
  case cir::CmpOpKind::fone:
    return !uno && c != APFloat::cmpEqual;
  case cir::CmpOpKind::funo:
    return uno;
  case cir::CmpOpKind::ford:
    return !uno;
  case cir::CmpOpKind::fueq:
    return uno || c == APFloat::cmpEqual;
  case cir::CmpOpKind::fugt:
    return uno || c == APFloat::cmpGreaterThan;
  case cir::CmpOpKind::fuge:
    return uno || c == APFloat::cmpGreaterThan || c == APFloat::cmpEqual;
  case cir::CmpOpKind::fult:
    return uno || c == APFloat::cmpLessThan;
  case cir::CmpOpKind::fule:
    return uno || c == APFloat::cmpLessThan || c == APFloat::cmpEqual;
  }
  return std::nullopt;
}

} // namespace
namespace {

Flow Evaluator::runOp(Operation &op, Frame &frame) {
  // A budget of operations bounds a constructor whose loops call deep trees.
  if (opBudget == 0) {
    opBudgetHit = true;
    return Flow::Fail;
  }
  --opBudget;
  auto set = [&](Value v, std::optional<Val> x) {
    if (!x || !*x)
      return Flow::Fail;
    frame.values[v] = *x;
    return Flow::Next;
  };
  auto runNested = [&](Region &region) -> Flow {
    Flow flow = runRegion(region, frame);
    return flow == Flow::Yield ? Flow::Next : flow;
  };
  auto setResults = [&](Operation &o) {
    if (frame.yielded.size() != o.getNumResults())
      return Flow::Fail;
    for (auto [r, v] : llvm::zip(o.getResults(), frame.yielded))
      frame.values[r] = v;
    frame.yielded.clear();
    return Flow::Next;
  };

  return llvm::TypeSwitch<Operation *, Flow>(&op)
      // Control flow.
      .Case<cir::ReturnOp>([&](auto ret) {
        if (!ret.getInput().empty()) {
          std::optional<Val> v = get(frame, ret.getInput()[0]);
          if (!v)
            return Flow::Fail;
          frame.returned = *v;
        }
        return Flow::Return;
      })
      .Case<cir::YieldOp>([&](auto y) {
        frame.yielded.clear();
        for (Value a : y.getArgs()) {
          std::optional<Val> v = get(frame, a);
          if (!v)
            return Flow::Fail;
          frame.yielded.push_back(*v);
        }
        return Flow::Yield;
      })
      .Case<cir::BreakOp>([&](auto) { return Flow::Break; })
      .Case<cir::ContinueOp>([&](auto) { return Flow::Continue; })
      .Case<cir::ScopeOp>([&](auto s) {
        frame.yielded.clear();
        Flow flow = runRegion(s.getScopeRegion(), frame);
        if (flow != Flow::Yield)
          return flow;
        return setResults(op);
      })
      .Case<cir::IfOp>([&](auto i) {
        std::optional<bool> c = getBool(frame, i.getCondition());
        if (!c)
          return Flow::Fail;
        frame.yielded.clear();
        Flow flow =
            runRegion(*c ? i.getThenRegion() : i.getElseRegion(), frame);
        if (flow != Flow::Yield)
          return flow;
        return setResults(op);
      })
      .Case<cir::TernaryOp>([&](auto t) {
        std::optional<bool> c = getBool(frame, t.getCond());
        if (!c)
          return Flow::Fail;
        frame.yielded.clear();
        Flow flow =
            runRegion(*c ? t.getTrueRegion() : t.getFalseRegion(), frame);
        if (flow != Flow::Yield)
          return Flow::Fail;
        return setResults(op);
      })
      .Case<cir::TryOp>([&](auto t) { return runNested(t.getTryRegion()); })
      // The cleanup region runs only on an exception, which no evaluation
      // reaches.
      .Case<cir::CleanupScopeOp>([&](auto c) { return runNested(c.getBody()); })
      .Case<cir::SwitchOp>([&](auto s) { return runSwitch(s, frame); })
      // Structured loops run to completion (shape class "loops": classic
      // folds a loop only once its pipeline has unrolled it or turned it into
      // a memset, as llvm::Evaluator runs no block twice), within a budget of
      // iterations per constructor.
      .Case<cir::ForOp, cir::WhileOp, cir::DoWhileOp>(
          [&](auto loop) { return runLoop(loop, frame); })
      .Case<cir::ConditionOp>([&](auto c) {
        std::optional<bool> b = getBool(frame, c.getCondition());
        if (!b)
          return Flow::Fail;
        return *b ? Flow::Continue : Flow::Break;
      })
      // Operations that do nothing here.
      .Case<cir::DebugDeclareOp, cir::DebugValueOp, cir::LifetimeStartOp,
            cir::LifetimeEndOp, cir::AssumeOp>([&](auto) { return Flow::Next; })
      .Case<cir::ConstantOp>([&](auto c) {
        return set(c.getResult(), fromConstant(c.getValue(), c.getType()));
      })
      .Case<cir::GetGlobalOp>([&](auto g) {
        if (g.getTls())
          return Flow::Fail;
        Addr a;
        a.symbol = g.getNameAttr().getAttr();
        return set(g.getAddr(), Val::of(a));
      })
      .Case<cir::AllocaOp>([&](auto a) {
        if (a.getDynAllocSize())
          return Flow::Fail;
        Type ty = a.getAllocaType();
        allocas.push_back(
            Cell{ty, Val::of(cir::UndefAttr::get(ty)), {}, false});
        Addr addr;
        addr.alloca = allocas.size() - 1;
        return set(a.getResult(), Val::of(addr));
      })
      // llvm::Evaluator refuses a volatile load or store; an atomic one it
      // evaluates as a plain one (Evaluator.cpp checks isVolatile only).
      .Case<cir::LoadOp>([&](auto l) {
        if (l.getIsVolatile())
          return Flow::Fail;
        std::optional<Addr> a = getAddr(frame, l.getAddr());
        if (!a)
          return Flow::Fail;
        Cell *cell = memoryFor(*a, /*forWrite=*/false);
        if (!cell)
          return Flow::Fail;
        return set(l.getResult(), read(*cell, l.getType(), a->offset));
      })
      .Case<cir::StoreOp>([&](auto s) {
        if (s.getIsVolatile())
          return Flow::Fail;
        std::optional<Addr> a = getAddr(frame, s.getAddr());
        std::optional<Val> v = get(frame, s.getValue());
        // An alloca may hold any value; a variable only one that can go into
        // an initializer.
        if (!a || !v || (a->alloca < 0 && !isCommittableVal(*v)))
          return Flow::Fail;
        Cell *cell = memoryFor(*a, /*forWrite=*/true);
        if (!cell)
          return Flow::Fail;
        // A record value is written as the record (shape class "ABI-coerced
        // records"): classic stores what the calling convention coerced it
        // to, and llvm::Evaluator refuses that store across fields.
        if (a->alloca < 0 && isa<cir::RecordType>(s.getValue().getType()))
          shapeClassUsed = true;
        if (!write(*cell, *v, s.getValue().getType(), a->offset))
          return Flow::Fail;
        return Flow::Next;
      })
      // llvm::Evaluator refuses a memcpy; LLVM's InstCombine makes one of
      // 1, 2, 4 or 8 bytes an integer load and store, which the pre-link's
      // second GlobalOpt evaluates. A record copy lowers to a memcpy.
      .Case<cir::CopyOp>([&](auto c) {
        if (c.getIsVolatile())
          return Flow::Fail;
        std::optional<Addr> src = getAddr(frame, c.getSrc());
        std::optional<Addr> dst = getAddr(frame, c.getDst());
        if (!src || !dst)
          return Flow::Fail;
        Type ty = cast<cir::PointerType>(c.getDst().getType()).getPointee();
        return copyBytes(*dst, *src, storeSize(ty));
      })
      .Case<cir::MemCpyOp, cir::MemMoveOp>([&](auto m) {
        std::optional<Addr> src = getAddr(frame, m.getSrc());
        std::optional<Addr> dst = getAddr(frame, m.getDst());
        std::optional<APInt> len = getInt(frame, m.getLen());
        if (!src || !dst || !len)
          return Flow::Fail;
        return copyBytes(*dst, *src, len->getLimitedValue());
      })
      // llvm.objectsize, which InstCombine folds for an object it knows.
      .Case<cir::ObjSizeOp>([&](auto o) {
        std::optional<Addr> a = getAddr(frame, o.getPtr());
        auto it = dyn_cast<cir::IntType>(o.getType());
        if (!a || !it || o.getDynamic())
          return Flow::Fail;
        Type objTy;
        if (a->alloca >= 0)
          objTy = allocas[a->alloca].type;
        else if (auto g = dyn_cast_if_present<cir::GlobalOp>(
                     a->symbol ? symbols.lookup(a->symbol) : nullptr);
                 g && !g.isDeclaration() &&
                 !evaluatorInterposable(g.getLinkage()))
          objTy = g.getSymType();
        if (!objTy || !allocSize(objTy))
          return Flow::Fail;
        int64_t size = allocSize(objTy);
        int64_t left = a->offset < 0 || a->offset > size ? 0 : size - a->offset;
        return set(o.getResult(),
                   Val::of(cir::IntAttr::get(it, APInt(it.getWidth(), left))));
      })
      .Case<cir::MemSetOp>([&](auto m) {
        // Only a memset that leaves the memory as it is (Evaluator.cpp).
        std::optional<Addr> a = getAddr(frame, m.getDst());
        std::optional<APInt> len = getInt(frame, m.getLen());
        std::optional<APInt> val = getInt(frame, m.getVal());
        if (!a || !len || !val || a->isInteger() || len->ugt(64 * 1024))
          return Flow::Fail;
        Cell *cell = memoryFor(*a, /*forWrite=*/true);
        if (!cell)
          return Flow::Fail;
        // A memset of a whole alloca, which SROA would have made values
        // before GlobalOpt saw the constructor (auto-initialization).
        if (a->alloca >= 0 && a->offset == 0 &&
            len->getZExtValue() == storeSize(cell->type)) {
          std::optional<Val> v = fill(cell->type, val->trunc(8).getZExtValue());
          if (!v)
            return Flow::Fail;
          *cell = Cell{cell->type, *v, {}, false};
          return Flow::Next;
        }
        auto u8 = cir::IntType::get(op.getContext(), 8, false);
        for (uint64_t i = 0, e = len->getZExtValue(); i < e; ++i) {
          std::optional<Val> b = read(*cell, u8, a->offset + i);
          auto bi = b ? dyn_cast_if_present<cir::IntAttr>(b->attr) : nullptr;
          if (!bi || bi.getValue() != val->trunc(8))
            return Flow::Fail;
        }
        return Flow::Next;
      })
      .Case<cir::GetMemberOp>([&](auto g) {
        std::optional<Addr> a = getAddr(frame, g.getAddr());
        auto rec = dyn_cast<cir::RecordType>(
            cast<cir::PointerType>(g.getAddr().getType()).getPointee());
        if (!a || !rec)
          return Flow::Fail;
        Addr r = *a;
        r.view = {};
        if (!rec.isUnion())
          r.offset += rec.getElementOffset(dl.layout, g.getIndex());
        return set(g.getResult(), Val::of(r));
      })
      .Case<cir::GetElementOp>([&](auto g) {
        std::optional<Addr> a = getAddr(frame, g.getBase());
        std::optional<APInt> index = getInt(frame, g.getIndex());
        auto arr = dyn_cast<cir::ArrayType>(
            cast<cir::PointerType>(g.getBase().getType()).getPointee());
        if (!a || !index || !arr)
          return Flow::Fail;
        Addr r = *a;
        r.view = {};
        r.offset +=
            index->getSExtValue() * int64_t(allocSize(arr.getElementType()));
        return set(g.getResult(), Val::of(r));
      })
      .Case<cir::PtrStrideOp>([&](auto p) {
        std::optional<Addr> a = getAddr(frame, p.getBase());
        std::optional<APInt> stride = getInt(frame, p.getStride());
        if (!a || !stride)
          return Flow::Fail;
        Type pointee =
            cast<cir::PointerType>(p.getBase().getType()).getPointee();
        if (!allocSize(pointee))
          return Flow::Fail;
        Addr r = *a;
        r.view = {};
        r.offset += stride->getSExtValue() * int64_t(allocSize(pointee));
        return set(p.getResult(), Val::of(r));
      })
      .Case<cir::VTableGetVPtrOp>(
          [&](auto g) { return set(g.getResult(), get(frame, g.getSrc())); })
      .Case<cir::BaseClassAddrOp, cir::DerivedClassAddrOp>([&](auto b) {
        std::optional<Addr> a = getAddr(frame, b->getOperand(0));
        if (!a)
          return Flow::Fail;
        Addr r = *a;
        r.view = {};
        bool isNull = r.isInteger() && r.offset == 0;
        if (!(isNull && !b.getAssumeNotNull())) {
          int64_t delta = b.getOffset().getSExtValue();
          r.offset += isa<cir::BaseClassAddrOp>(op) ? delta : -delta;
        }
        return set(b->getResult(0), Val::of(r));
      })
      .Case<cir::VTableAddrPointOp>([&](auto v) {
        auto vtable = dyn_cast_if_present<cir::GlobalOp>(
            symbols.lookup(v.getNameAttr().getAttr()));
        auto rec =
            vtable ? dyn_cast<cir::RecordType>(vtable.getSymType()) : nullptr;
        cir::AddressPointAttr point = v.getAddressPoint();
        if (!rec || point.getIndex() < 0 ||
            unsigned(point.getIndex()) >= rec.getMembers().size())
          return Flow::Fail;
        auto sub = dyn_cast<cir::ArrayType>(rec.getMembers()[point.getIndex()]);
        if (!sub)
          return Flow::Fail;
        int64_t component = allocSize(sub.getElementType());
        int64_t start = rec.getElementOffset(dl.layout, point.getIndex());
        int64_t offset = component * point.getOffset();
        MLIRContext *ctx = op.getContext();
        auto i32 = IntegerType::get(ctx, 32);
        Attribute indices[2] = {IntegerAttr::get(i32, point.getIndex()),
                                IntegerAttr::get(i32, point.getOffset())};
        auto inRange = DenseI32ArrayAttr::get(
            ctx, {int32_t(-offset),
                  int32_t(component * int64_t(sub.getSize()) - offset)});
        Addr a;
        a.symbol = v.getNameAttr().getAttr();
        a.offset = start + offset;
        a.view = cir::GlobalViewAttr::get(
            v.getType(), v.getNameAttr(), ArrayAttr::get(ctx, indices),
            IntegerAttr{}, inRange, /*inbounds=*/true, IntegerAttr{});
        return set(v.getAddr(), Val::of(a));
      })
      .Case<cir::InvariantGroupOp, cir::StripInvariantGroupOp>([&](auto g) {
        frame.strippedForAliasAnalysis = true;
        return set(g->getResult(0), get(frame, g->getOperand(0)));
      })
      .Case<cir::ExpectOp>(
          [&](auto e) { return set(e.getResult(), get(frame, e.getVal())); })
      .Case<cir::LLVMIntrinsicCallOp>([&](auto call) {
        StringRef name = call.getIntrinsicName();
        if (name == "invariant.start") {
          if (call.getResult() && cir::hasNonDebugUses(call.getResult()))
            return Flow::Fail;
          if (call.getArgOps().size() != 2)
            return Flow::Fail;
          std::optional<APInt> size = getInt(frame, call.getArgOps()[0]);
          std::optional<Addr> a = getAddr(frame, call.getArgOps()[1]);
          if (!size || !a)
            return Flow::Fail;
          if (a->symbol && a->offset == 0)
            if (auto g = dyn_cast_if_present<cir::GlobalOp>(
                    symbols.lookup(a->symbol)))
              if (!size->isAllOnes() &&
                  size->getLimitedValue() >= storeSize(g.getSymType()))
                invariants.insert(g);
          return Flow::Next;
        }
        if (name == "sideeffect" || name == "pseudoprobe" ||
            name.starts_with("lifetime.") || name == "assume")
          return Flow::Next;
        return Flow::Fail;
      })
      .Case<cir::CallOp>([&](auto call) { return runCall(call, frame); })
      .Default([&](Operation *) { return runValueOp(op, frame); });
}

} // namespace
namespace {

/// ConstantFolding.cpp:2133 (ConstantFoldFP): the host's double function of
/// the value converted to double, refused if it raised any floating-point
/// exception but inexact or set errno, then rounded to float for a float
/// (GetConstantFoldFPValue, :2065).
std::optional<APFloat> foldWithHost(double (*fn)(double), const APFloat &v,
                                    Type ty) {
  std::feclearexcept(FE_ALL_EXCEPT);
  errno = 0;
  double r = fn(v.convertToDouble());
  bool raised = errno == ERANGE || errno == EDOM ||
                std::fetestexcept(FE_ALL_EXCEPT & ~FE_INEXACT);
  std::feclearexcept(FE_ALL_EXCEPT);
  errno = 0;
  if (raised)
    return std::nullopt;
  APFloat out(r);
  if (isa<cir::SingleType>(ty)) {
    bool lost;
    out.convert(APFloat::IEEEsingle(), APFloat::rmNearestTiesToEven, &lost);
  }
  return out;
}

std::optional<APFloat> foldMath(Operation &op, APFloat v, Type ty) {
  // Exact operations, folded in any environment (:2520-2560).
  auto integral = [&](APFloat::roundingMode mode) {
    v.roundToIntegral(mode);
    return std::optional<APFloat>(v);
  };
  if (isa<cir::FAbsOp>(op)) {
    v.clearSign();
    return v;
  }
  if (isa<cir::CeilOp>(op))
    return integral(APFloat::rmTowardPositive);
  if (isa<cir::FloorOp>(op))
    return integral(APFloat::rmTowardNegative);
  if (isa<cir::TruncOp>(op))
    return integral(APFloat::rmTowardZero);
  if (isa<cir::RoundOp>(op))
    return integral(APFloat::rmNearestTiesToAway);
  // The host's functions, for finite values only (:2706).
  if (!v.isFinite())
    return std::nullopt;
  auto fromDouble = [&](double d) {
    APFloat out(d);
    if (isa<cir::SingleType>(ty)) {
      bool lost;
      out.convert(APFloat::IEEEsingle(), APFloat::rmNearestTiesToEven, &lost);
    }
    return std::optional<APFloat>(out);
  };
  if (isa<cir::LogOp>(op)) { // :2721
    if (v.isZero())
      return fromDouble(-std::numeric_limits<double>::infinity());
    if (v.isNegative())
      return fromDouble(std::numeric_limits<double>::quiet_NaN());
    if (v.isExactlyValue(1.0))
      return fromDouble(0.0);
    return foldWithHost(static_cast<double (*)(double)>(std::log), v, ty);
  }
  if (isa<cir::ExpOp>(op)) // :2747
    return foldWithHost(static_cast<double (*)(double)>(std::exp), v, ty);
  if (isa<cir::SinOp>(op)) // :2755
    return foldWithHost(static_cast<double (*)(double)>(std::sin), v, ty);
  if (isa<cir::CosOp>(op)) // :2757
    return foldWithHost(static_cast<double (*)(double)>(std::cos), v, ty);
  if (isa<cir::SqrtOp>(op)) // :2768
    return foldWithHost(static_cast<double (*)(double)>(std::sqrt), v, ty);
  return std::nullopt;
}

Flow Evaluator::runValueOp(Operation &op, Frame &frame) {
  auto set = [&](Value v, std::optional<Val> x) {
    if (!x || !*x)
      return Flow::Fail;
    frame.values[v] = *x;
    return Flow::Next;
  };
  auto operandsDefined = [&]() {
    for (Value v : op.getOperands()) {
      std::optional<Val> x = get(frame, v);
      if (!x || isUndefOrPoison(*x))
        return false;
    }
    return true;
  };

  if (auto b = dyn_cast<cir::BinOp>(op)) {
    if (!operandsDefined())
      return Flow::Fail;
    std::optional<Val> l = get(frame, b.getLhs()), r = get(frame, b.getRhs());
    if (auto it = dyn_cast<cir::IntType>(b.getType())) {
      auto li = dyn_cast_if_present<cir::IntAttr>(l->attr);
      auto ri = dyn_cast_if_present<cir::IntAttr>(r->attr);
      if (!li || !ri || b.getSaturated())
        return Flow::Fail;
      return set(
          b.getResult(),
          Val::of(foldIntBinOp(b.getKind(), it, li.getValue(), ri.getValue(),
                               b.getNoSignedWrap(), b.getNoUnsignedWrap())));
    }
    if (isa<cir::BoolType>(b.getType())) {
      auto lb = dyn_cast_if_present<cir::BoolAttr>(l->attr);
      auto rb = dyn_cast_if_present<cir::BoolAttr>(r->attr);
      if (!lb || !rb)
        return Flow::Fail;
      bool x = lb.getValue(), y = rb.getValue(), res;
      switch (b.getKind()) {
      case cir::BinOpKind::And:
        res = x && y;
        break;
      case cir::BinOpKind::Or:
        res = x || y;
        break;
      case cir::BinOpKind::Xor:
        res = x != y;
        break;
      default:
        return Flow::Fail;
      }
      return set(b.getResult(),
                 Val::of(cir::BoolAttr::get(
                     op.getContext(), cast<cir::BoolType>(b.getType()), res)));
    }
    if (isa<cir::FPTypeInterface>(b.getType())) {
      auto lf = dyn_cast_if_present<cir::FPAttr>(l->attr);
      auto rf = dyn_cast_if_present<cir::FPAttr>(r->attr);
      if (!lf || !rf)
        return Flow::Fail;
      APFloat x = lf.getValue();
      const APFloat &y = rf.getValue();
      auto rm = APFloat::rmNearestTiesToEven;
      switch (b.getKind()) {
      case cir::BinOpKind::Add:
        x.add(y, rm);
        break;
      case cir::BinOpKind::Sub:
        x.subtract(y, rm);
        break;
      case cir::BinOpKind::Mul:
        x.multiply(y, rm);
        break;
      case cir::BinOpKind::Div:
        x.divide(y, rm);
        break;
      case cir::BinOpKind::Rem:
        x.mod(y);
        break;
      default:
        return Flow::Fail;
      }
      return set(b.getResult(), Val::of(cir::FPAttr::get(b.getType(), x)));
    }
    return Flow::Fail;
  }
  if (auto s = dyn_cast<cir::ShiftOp>(op)) {
    if (!operandsDefined())
      return Flow::Fail;
    auto it = dyn_cast<cir::IntType>(s.getType());
    std::optional<APInt> v = getInt(frame, s.getValue());
    std::optional<APInt> amt = getInt(frame, s.getAmount());
    if (!it || !v || !amt)
      return Flow::Fail;
    if (amt->uge(it.getWidth()))
      return set(s.getResult(), Val::of(cir::PoisonAttr::get(it)));
    unsigned n = amt->getZExtValue();
    APInt res = s.getIsShiftleft() ? v->shl(n)
                : it.isSigned()    ? v->ashr(n)
                                   : v->lshr(n);
    return set(s.getResult(), Val::of(cir::IntAttr::get(it, res)));
  }
  if (auto u = dyn_cast<cir::UnaryOp>(op)) {
    if (!operandsDefined())
      return Flow::Fail;
    std::optional<Val> in = get(frame, u.getInput());
    if (auto it = dyn_cast<cir::IntType>(u.getType())) {
      auto i = dyn_cast_if_present<cir::IntAttr>(in->attr);
      if (!i)
        return Flow::Fail;
      APInt one(it.getWidth(), 1), zero(it.getWidth(), 0);
      switch (u.getKind()) {
      case cir::UnaryOpKind::Inc:
        return set(u.getResult(),
                   Val::of(foldIntBinOp(cir::BinOpKind::Add, it, i.getValue(),
                                        one, u.getNoSignedWrap(), false)));
      case cir::UnaryOpKind::Dec:
        return set(u.getResult(),
                   Val::of(foldIntBinOp(cir::BinOpKind::Sub, it, i.getValue(),
                                        one, u.getNoSignedWrap(), false)));
      case cir::UnaryOpKind::Minus:
        return set(
            u.getResult(),
            Val::of(foldIntBinOp(cir::BinOpKind::Sub, it, zero, i.getValue(),
                                 u.getNoSignedWrap(), false)));
      case cir::UnaryOpKind::Not:
        return set(u.getResult(),
                   Val::of(cir::IntAttr::get(it, ~i.getValue())));
      case cir::UnaryOpKind::Plus:
        return set(u.getResult(), in);
      }
    }
    if (auto bt = dyn_cast<cir::BoolType>(u.getType())) {
      auto b = dyn_cast_if_present<cir::BoolAttr>(in->attr);
      if (!b || u.getKind() != cir::UnaryOpKind::Not)
        return Flow::Fail;
      return set(u.getResult(), Val::of(cir::BoolAttr::get(op.getContext(), bt,
                                                           !b.getValue())));
    }
    if (isa<cir::FPTypeInterface>(u.getType())) {
      auto f = dyn_cast_if_present<cir::FPAttr>(in->attr);
      if (!f)
        return Flow::Fail;
      if (u.getKind() == cir::UnaryOpKind::Plus)
        return set(u.getResult(), in);
      if (u.getKind() == cir::UnaryOpKind::Minus) {
        APFloat x = f.getValue();
        x.changeSign();
        return set(u.getResult(), Val::of(cir::FPAttr::get(u.getType(), x)));
      }
    }
    return Flow::Fail;
  }
  if (auto c = dyn_cast<cir::CmpOp>(op)) {
    if (!operandsDefined())
      return Flow::Fail;
    std::optional<bool> res;
    Type ty = c.getLhs().getType();
    if (isPointerLike(ty)) {
      std::optional<Addr> l = getAddr(frame, c.getLhs());
      std::optional<Addr> r = getAddr(frame, c.getRhs());
      if (!l || !r)
        return Flow::Fail;
      bool eq;
      if (l->sameBase(*r))
        eq = l->offset == r->offset;
      else if ((l->isInteger() && l->offset == 0 && r->symbol) ||
               (r->isInteger() && r->offset == 0 && l->symbol)) {
        // A variable or function that cannot be undefined is not null.
        StringAttr sym = l->symbol ? l->symbol : r->symbol;
        Operation *target = symbols.lookup(sym);
        auto g = dyn_cast_if_present<cir::GlobalOp>(target);
        auto f = dyn_cast_if_present<cir::FuncOp>(target);
        if ((g &&
             g.getLinkage() == cir::GlobalLinkageKind::ExternalWeakLinkage) ||
            (f &&
             f.getLinkage() == cir::GlobalLinkageKind::ExternalWeakLinkage) ||
            (!g && !f))
          return Flow::Fail;
        eq = false;
      } else {
        return Flow::Fail;
      }
      if (c.getKind() == cir::CmpOpKind::eq)
        res = eq;
      else if (c.getKind() == cir::CmpOpKind::ne)
        res = !eq;
    } else if (auto it = dyn_cast<cir::IntType>(ty)) {
      std::optional<APInt> l = getInt(frame, c.getLhs());
      std::optional<APInt> r = getInt(frame, c.getRhs());
      if (!l || !r)
        return Flow::Fail;
      res = compareInts(c.getKind(), it.isSigned(), *l, *r);
    } else if (isa<cir::BoolType>(ty)) {
      std::optional<APInt> l = getInt(frame, c.getLhs());
      std::optional<APInt> r = getInt(frame, c.getRhs());
      if (!l || !r)
        return Flow::Fail;
      res = compareInts(c.getKind(), false, *l, *r);
    } else if (isa<cir::FPTypeInterface>(ty)) {
      auto l = dyn_cast_if_present<cir::FPAttr>(get(frame, c.getLhs())->attr);
      auto r = dyn_cast_if_present<cir::FPAttr>(get(frame, c.getRhs())->attr);
      if (!l || !r)
        return Flow::Fail;
      res = compareFloats(c.getKind(), l.getValue(), r.getValue());
    }
    if (!res)
      return Flow::Fail;
    return set(c.getResult(),
               Val::of(cir::BoolAttr::get(
                   op.getContext(), cast<cir::BoolType>(c.getType()), *res)));
  }
  if (auto s = dyn_cast<cir::SelectOp>(op)) {
    std::optional<bool> c = getBool(frame, s.getCondition());
    if (!c)
      return Flow::Fail;
    return set(s.getResult(),
               get(frame, *c ? s.getTrueValue() : s.getFalseValue()));
  }
  if (auto d = dyn_cast<cir::PtrDiffOp>(op)) {
    std::optional<Addr> l = getAddr(frame, d.getLhs());
    std::optional<Addr> r = getAddr(frame, d.getRhs());
    auto it = dyn_cast<cir::IntType>(d.getType());
    Type pointee = cast<cir::PointerType>(d.getLhs().getType()).getPointee();
    int64_t size = allocSize(pointee);
    if (!l || !r || !it || !l->sameBase(*r) || !size)
      return Flow::Fail;
    return set(
        d.getResult(),
        Val::of(cir::IntAttr::get(
            it, APInt(it.getWidth(), (l->offset - r->offset) / size, true))));
  }
  if (auto c = dyn_cast<cir::CastOp>(op))
    return runCast(c, frame);
  // A math function of a constant, as LLVM's constant folder does for the
  // intrinsic it lowers to (llvm/lib/Analysis/ConstantFolding.cpp).
  if (op.getNumOperands() == 1 && op.getNumResults() == 1 &&
      isa<cir::SqrtOp, cir::LogOp, cir::ExpOp, cir::SinOp, cir::CosOp,
          cir::FAbsOp, cir::FloorOp, cir::CeilOp, cir::TruncOp, cir::RoundOp>(
          op)) {
    std::optional<Val> in = get(frame, op.getOperand(0));
    auto f = in ? dyn_cast_if_present<cir::FPAttr>(in->attr) : nullptr;
    Type ty = op.getResult(0).getType();
    if (!f || !isa<cir::DoubleType, cir::SingleType>(ty))
      return Flow::Fail;
    std::optional<APFloat> r = foldMath(op, f.getValue(), ty);
    if (!r)
      return Flow::Fail;
    return set(op.getResult(0), Val::of(cir::FPAttr::get(ty, *r)));
  }
  return Flow::Fail;
}

} // namespace
namespace {

Flow Evaluator::runCast(cir::CastOp c, Frame &frame) {
  std::optional<Val> in = get(frame, c.getSrc());
  if (!in)
    return Flow::Fail;
  Type from = c.getSrc().getType(), to = c.getType();
  auto set = [&](std::optional<Val> x) {
    if (!x || !*x)
      return Flow::Fail;
    frame.values[c.getResult()] = *x;
    return Flow::Next;
  };
  MLIRContext *ctx = c.getContext();
  using K = cir::CastKind;
  if (isUndefOrPoison(*in) && c.getKind() != K::bitcast &&
      c.getKind() != K::array_to_ptrdecay)
    return Flow::Fail;
  switch (c.getKind()) {
  case K::bitcast:
  case K::array_to_ptrdecay:
    if (isPointerLike(from) && isPointerLike(to)) {
      if (in->addr) {
        Addr a = *in->addr;
        if (c.getKind() == K::array_to_ptrdecay)
          a.view = {};
        return set(Val::of(a));
      }
      return set(in);
    }
    if (castable(from, to))
      return set(convert(*in, from, to));
    return Flow::Fail;
  case K::integral: {
    auto fi = dyn_cast<cir::IntType>(from);
    auto ti = dyn_cast<cir::IntType>(to);
    auto i = dyn_cast_if_present<cir::IntAttr>(in->attr);
    if (!fi || !ti || !i)
      return Flow::Fail;
    APInt v = fi.isSigned() ? i.getValue().sextOrTrunc(ti.getWidth())
                            : i.getValue().zextOrTrunc(ti.getWidth());
    return set(Val::of(cir::IntAttr::get(ti, v)));
  }
  case K::int_to_bool: {
    std::optional<APInt> v = getInt(frame, c.getSrc());
    if (!v)
      return Flow::Fail;
    return set(Val::of(
        cir::BoolAttr::get(ctx, cast<cir::BoolType>(to), !v->isZero())));
  }
  case K::bool_to_int: {
    std::optional<bool> b = getBool(frame, c.getSrc());
    auto ti = dyn_cast<cir::IntType>(to);
    if (!b || !ti)
      return Flow::Fail;
    return set(Val::of(cir::IntAttr::get(ti, APInt(ti.getWidth(), *b))));
  }
  case K::ptr_to_bool: {
    std::optional<Addr> a = getAddr(frame, c.getSrc());
    if (!a)
      return Flow::Fail;
    bool nonNull;
    if (a->isInteger())
      nonNull = a->offset != 0;
    else if (a->alloca >= 0 || a->offset != 0)
      return Flow::Fail;
    else {
      Operation *target = symbols.lookup(a->symbol);
      auto g = dyn_cast_if_present<cir::GlobalOp>(target);
      auto f = dyn_cast_if_present<cir::FuncOp>(target);
      if ((!g && !f) ||
          (g &&
           g.getLinkage() == cir::GlobalLinkageKind::ExternalWeakLinkage) ||
          (f && f.getLinkage() == cir::GlobalLinkageKind::ExternalWeakLinkage))
        return Flow::Fail;
      nonNull = true;
    }
    return set(
        Val::of(cir::BoolAttr::get(ctx, cast<cir::BoolType>(to), nonNull)));
  }
  case K::int_to_ptr:
  case K::ptr_to_int:
    return set(convert(*in, from, to));
  case K::int_to_float: {
    auto fi = dyn_cast<cir::IntType>(from);
    auto ft = dyn_cast<cir::FPTypeInterface>(to);
    auto i = dyn_cast_if_present<cir::IntAttr>(in->attr);
    if (!fi || !ft || !i)
      return Flow::Fail;
    APFloat f(ft.getFloatSemantics());
    f.convertFromAPInt(i.getValue(), fi.isSigned(),
                       APFloat::rmNearestTiesToEven);
    return set(Val::of(cir::FPAttr::get(to, f)));
  }
  case K::float_to_int: {
    auto ti = dyn_cast<cir::IntType>(to);
    auto f = dyn_cast_if_present<cir::FPAttr>(in->attr);
    if (!ti || !f)
      return Flow::Fail;
    APSInt v(ti.getWidth(), !ti.isSigned());
    bool exact;
    if (f.getValue().convertToInteger(v, APFloat::rmTowardZero, &exact) &
        APFloat::opInvalidOp)
      return set(Val::of(cir::PoisonAttr::get(to)));
    return set(Val::of(cir::IntAttr::get(ti, v)));
  }
  case K::floating: {
    auto ft = dyn_cast<cir::FPTypeInterface>(to);
    auto f = dyn_cast_if_present<cir::FPAttr>(in->attr);
    if (!ft || !f)
      return Flow::Fail;
    APFloat v = f.getValue();
    bool lost;
    v.convert(ft.getFloatSemantics(), APFloat::rmNearestTiesToEven, &lost);
    return set(Val::of(cir::FPAttr::get(to, v)));
  }
  case K::float_to_bool: {
    auto f = dyn_cast_if_present<cir::FPAttr>(in->attr);
    if (!f)
      return Flow::Fail;
    return set(Val::of(cir::BoolAttr::get(ctx, cast<cir::BoolType>(to),
                                          !f.getValue().isZero())));
  }
  case K::bool_to_float: {
    std::optional<bool> b = getBool(frame, c.getSrc());
    auto ft = dyn_cast<cir::FPTypeInterface>(to);
    if (!b || !ft)
      return Flow::Fail;
    APFloat f(ft.getFloatSemantics(), *b ? 1 : 0);
    return set(Val::of(cir::FPAttr::get(to, f)));
  }
  default:
    return Flow::Fail;
  }
}

Flow Evaluator::copyBytes(const Addr &dst, const Addr &src, uint64_t size) {
  // A copy to or from an alloca moves the alloca's own element that the
  // bytes cover (shape class "record copies through allocas": classic's
  // SROA may cut the alloca into partitions llvm::Evaluator cannot write
  // across fields). Otherwise only what InstCombine makes an integer load
  // and store; llvm::Evaluator refuses a memcpy.
  Type ty;
  const Addr *side = src.alloca >= 0 ? &src : dst.alloca >= 0 ? &dst : nullptr;
  if (side) {
    Type t = allocas[side->alloca].type;
    int64_t offset = side->offset;
    while (t && !(offset == 0 && storeSize(t) == size)) {
      Type elemTy;
      if (!elementAt(t, offset, elemTy))
        t = nullptr;
      else
        t = elemTy;
    }
    ty = t;
  }
  if (!ty && (size == 1 || size == 2 || size == 4 || size == 8))
    ty = cir::IntType::get(module.getContext(), size * 8, false);
  if (!ty)
    return Flow::Fail;
  if (side && !isa<cir::IntType>(ty))
    shapeClassUsed = true;
  Cell *from = memoryFor(src, /*forWrite=*/false);
  if (!from)
    return Flow::Fail;
  std::optional<Val> v = read(*from, ty, src.offset);
  if (!v || (dst.alloca < 0 && !isCommittableVal(*v)))
    return Flow::Fail;
  Cell *to = memoryFor(dst, /*forWrite=*/true);
  if (!to || !write(*to, *v, ty, dst.offset))
    return Flow::Fail;
  return Flow::Next;
}

Flow Evaluator::runCall(cir::CallOp call, Frame &frame) {
  // The callee: a symbol, or a constant address of a function.
  StringAttr calleeName;
  if (call.isIndirect()) {
    std::optional<Addr> a = getAddr(frame, call.getIndirectCall());
    if (!a || !a->symbol || a->offset != 0)
      return Flow::Fail;
    calleeName = a->symbol;
  } else {
    calleeName = call.getCalleeAttr().getAttr();
  }
  Operation *target = symbols.lookup(calleeName);
  // An alias of a function calls the function.
  if (auto alias = dyn_cast_if_present<cir::AliasOp>(target))
    target = symbols.lookup(alias.getAliasee());
  auto callee = dyn_cast_if_present<cir::FuncOp>(target);
  // An alias of a function calls the function, one level deep
  // (Evaluator.cpp, getFunction).
  if (callee && callee.getAliasee())
    callee = dyn_cast_if_present<cir::FuncOp>(
        symbols.lookup(callee.getAliaseeAttr().getAttr()));
  // LLVM's library-call simplification makes __memcpy_chk with a length
  // within the object size a memcpy.
  if (callee && callee.isDeclaration() &&
      callee.getSymName() == "__memcpy_chk" &&
      call.getArgOperands().size() == 4) {
    auto args = call.getArgOperands();
    std::optional<Addr> dst = getAddr(frame, args[0]);
    std::optional<Addr> src = getAddr(frame, args[1]);
    std::optional<APInt> len = getInt(frame, args[2]);
    std::optional<APInt> objSize = getInt(frame, args[3]);
    if (!dst || !src || !len || !objSize ||
        !(objSize->isAllOnes() || len->ule(*objSize)))
      return Flow::Fail;
    if (copyBytes(*dst, *src, len->getLimitedValue()) != Flow::Next)
      return Flow::Fail;
    if (call.getNumResults())
      frame.values[call.getResult()] = Val::of(*dst);
    return Flow::Next;
  }
  if (!callee || evaluatorInterposable(callee.getLinkage()) ||
      callee.isDeclaration() || callee.getFunctionType().isVarArg())
    return Flow::Fail;
  cir::FuncType fty = callee.getFunctionType();
  auto args = call.getArgOperands();
  if (fty.getNumInputs() != args.size())
    return Flow::Fail;
  for (auto [want, arg] : llvm::zip(fty.getInputs(), args))
    if (want != arg.getType())
      return Flow::Fail;
  if (call.getNumResults() &&
      (fty.hasVoidReturn() ||
       fty.getReturnType() != call.getResult().getType()))
    return Flow::Fail;
  SmallVector<Val> values;
  for (Value arg : args) {
    std::optional<Val> v = get(frame, arg);
    if (!v)
      return Flow::Fail;
    values.push_back(*v);
  }
  std::optional<Val> result;
  if (!evaluateFunction(callee, values, result))
    return Flow::Fail;
  if (call.getNumResults()) {
    if (!result)
      return Flow::Fail;
    frame.values[call.getResult()] = *result;
  }
  return Flow::Next;
}

bool Evaluator::evaluateFunction(cir::FuncOp func, ArrayRef<Val> args,
                                 std::optional<Val> &result) {
  if (llvm::is_contained(callStack, func.getOperation()))
    return false; // recursion
  callStack.push_back(func);
  auto pop = llvm::make_scope_exit([&] { callStack.pop_back(); });
  Frame frame;
  Region &body = func.getBody();
  bool noBody = body.empty(); // debug-ops: a region's blocks are not ops
  if (noBody || body.front().getNumArguments() != args.size())
    return false;
  for (auto [arg, v] : llvm::zip(body.front().getArguments(), args))
    frame.values[arg] = v;
  Flow flow = runRegion(body, frame);
  if (flow != Flow::Return)
    return false;
  if (frame.returned && frame.strippedForAliasAnalysis)
    return false;
  result = frame.returned;
  return true;
}

} // namespace
namespace {

/// Whether `func` is an empty destructor or atexit handler: its entry block
/// starts with its return (GlobalOpt.cpp, IsEmptyAtExitFunction). Calls of
/// empty functions before it count as nothing, as the pre-link inliner
/// removes them before GlobalOpt's second run (a complete destructor that
/// calls an empty base destructor).
bool isEmptyAtExitFunction(SymbolTable &symbols, cir::FuncOp func,
                           unsigned depth = 0) {
  bool noBody = func.getBody().empty(); // debug-ops: blocks are not ops
  if (func.isDeclaration() || noBody || depth > 4 ||
      evaluatorInterposable(func.getLinkage()))
    return false;
  for (Operation &op : func.getBody().front()) {
    if (isa<cir::DebugDeclareOp, cir::DebugValueOp>(op))
      continue;
    // Address arithmetic for those calls (a base subobject's address, a
    // pointer bitcast) has no effect of its own.
    if (isa<cir::BaseClassAddrOp>(op) ||
        (isa<cir::CastOp>(op) &&
         cast<cir::CastOp>(op).getKind() == cir::CastKind::bitcast))
      continue;
    if (auto call = dyn_cast<cir::CallOp>(op)) {
      auto callee = call.isIndirect()
                        ? cir::FuncOp()
                        : dyn_cast_if_present<cir::FuncOp>(
                              symbols.lookup(call.getCalleeAttr().getAttr()));
      // Only a call the pre-link inliner removes. A result, such as the
      // `this` an ARM structor returns, may only be returned.
      bool resultReturned = llvm::all_of(
          call->getUsers(), // debug-uses: debug users are accepted below
          [](Operation *u) {
            return isa<cir::ReturnOp, cir::DebugValueOp, cir::DebugDeclareOp>(
                u);
          });
      if (callee && resultReturned && !callee.getOptNone() &&
          callee.getInlineKind() != cir::InlineKind::NoInline &&
          isEmptyAtExitFunction(symbols, callee, depth + 1))
        continue;
      return false;
    }
    // Any return, as IsEmptyAtExitFunction takes one returning `this`.
    return isa<cir::ReturnOp>(op);
  }
  return false;
}

/// The library function `name` with its C prototype: an int result and
/// `params` pointer parameters (GlobalOpt.cpp, FindAtExitLibFunc).
cir::FuncOp findAtExitFunction(SymbolTable &symbols, StringRef name,
                               unsigned params) {
  auto func = dyn_cast_if_present<cir::FuncOp>(symbols.lookup(name));
  if (!func)
    return {};
  cir::FuncType fty = func.getFunctionType();
  auto ret = dyn_cast<cir::IntType>(fty.getReturnType());
  if (fty.isVarArg() || fty.hasVoidReturn() || !ret || ret.getWidth() != 32 ||
      fty.getNumInputs() != params)
    return {};
  for (Type t : fty.getInputs())
    if (!isa<cir::PointerType>(t))
      return {};
  return func;
}

/// Removes every call of `atExit` that registers an empty function
/// (GlobalOpt.cpp, OptimizeEmptyGlobalAtExitDtors).
bool removeEmptyAtExitCalls(ModuleOp module, SymbolTable &symbols,
                            cir::FuncOp atExit, cir::StaticCtorStats &stats) {
  if (!atExit)
    return false;
  SmallVector<cir::CallOp> calls;
  module.walk([&](cir::CallOp call) {
    if (!call.isIndirect() &&
        call.getCalleeAttr().getAttr() == atExit.getSymNameAttr())
      calls.push_back(call);
  });
  bool changed = false;
  for (cir::CallOp call : calls) {
    if (call.getArgOperands().empty())
      continue;
    Value fn = call.getArgOperands()[0];
    while (auto cast = fn.getDefiningOp<cir::CastOp>()) {
      if (cast.getKind() != cir::CastKind::bitcast)
        break;
      fn = cast.getSrc();
    }
    auto address = fn.getDefiningOp<cir::GetGlobalOp>();
    if (!address)
      continue;
    auto dtor = dyn_cast_if_present<cir::FuncOp>(
        symbols.lookup(address.getNameAttr().getAttr()));
    if (!dtor || !isEmptyAtExitFunction(symbols, dtor))
      continue;
    if (call.getNumResults()) {
      OpBuilder builder(call);
      auto ty = cast<cir::IntType>(call.getResult().getType());
      Value zero = cir::ConstantOp::create(
          builder, call.getLoc(),
          cir::IntAttr::get(ty, APInt(ty.getWidth(), 0)));
      call.getResult().replaceAllUsesWith(zero);
    }
    call.erase();
    ++stats.atExitRemoved;
    changed = true;
  }
  return changed;
}

/// Whether an attribute named `name` holds debug information, which names
/// no function for these purposes (as in cir-global-opt's rules).
bool isDebugInfoName(StringRef name) {
  return name.starts_with("cir.debug") || name.starts_with("llvm.di_") ||
         name.starts_with("llvm.dbg.");
}

/// Every name an attribute may use for a symbol: references and strings.
void collectNames(Attribute attr, llvm::DenseSet<StringAttr> &names) {
  attr.walk<WalkOrder::PreOrder>([&](Attribute nested) -> WalkResult {
    if (isa<LLVM::DINodeAttr, LocationAttr>(nested))
      return WalkResult::skip();
    if (auto dict = dyn_cast<DictionaryAttr>(nested)) {
      for (NamedAttribute entry : dict)
        if (!isDebugInfoName(entry.getName().getValue()))
          collectNames(entry.getValue(), names);
      return WalkResult::skip();
    }
    if (auto ref = dyn_cast<SymbolRefAttr>(nested))
      names.insert(ref.getRootReference());
    else if (auto string = dyn_cast<StringAttr>(nested))
      names.insert(string);
    return WalkResult::advance();
  });
}

/// Whether a function with this linkage, unused, is one no other unit's call
/// can reach: a local or available_externally one. GlobalOpt's next round
/// deletes every unused discardable function (OptimizeFunctions); a
/// linkonce one stays here until symbol DCE, and the link may pick it for
/// another unit, so its uses still count.
bool unreachableIfUnused(cir::GlobalLinkageKind l) {
  return cir::isLocalLinkage(l) ||
         l == cir::GlobalLinkageKind::AvailableExternallyLinkage;
}

/// The local or available_externally functions nothing live names, whose
/// uses OptimizeGlobalVars no longer sees. A function the constructor list
/// names is live.
llvm::DenseSet<Operation *> deadUnreachableFunctions(ModuleOp module,
                                                     SymbolTable &symbols) {
  llvm::DenseSet<Operation *> live;
  SmallVector<Operation *> work;
  auto mark = [&](StringAttr name) {
    if (auto func = dyn_cast_if_present<cir::FuncOp>(symbols.lookup(name)))
      if (live.insert(func).second)
        work.push_back(func);
  };
  auto markOp = [&](Operation *root) {
    root->walk([&](Operation *op) {
      llvm::DenseSet<StringAttr> names;
      for (NamedAttribute attr : op->getAttrs()) {
        StringRef name = attr.getName().getValue();
        if (name == SymbolTable::getSymbolAttrName() || isDebugInfoName(name))
          continue;
        collectNames(attr.getValue(), names);
      }
      for (StringAttr name : names)
        mark(name);
    });
  };
  {
    llvm::DenseSet<StringAttr> names;
    for (NamedAttribute attr : module->getAttrs())
      if (!isDebugInfoName(attr.getName().getValue()))
        collectNames(attr.getValue(), names);
    for (StringAttr name : names)
      mark(name);
  }
  for (Operation &op : *module.getBody()) {
    auto func = dyn_cast<cir::FuncOp>(op);
    if (func && unreachableIfUnused(func.getLinkage()))
      continue;
    if (func && live.insert(func).second)
      work.push_back(func);
    if (!func)
      markOp(&op);
  }
  while (!work.empty())
    markOp(work.pop_back_val());
  llvm::DenseSet<Operation *> dead;
  for (auto func : module.getOps<cir::FuncOp>())
    if (!live.contains(func))
      dead.insert(func);
  return dead;
}

/// Whether `global` is local, not constant, and only loaded outside the
/// `dead` functions: every use a `cir.get_global` whose value only plain
/// loads use (GlobalStatus with no store and no other use).
bool isOnlyLoaded(ModuleOp module, cir::GlobalOp global,
                  const llvm::DenseSet<Operation *> &dead) {
  if (global.getConstant() || !cir::isLocalLinkage(global.getLinkage()))
    return false;
  std::optional<SymbolTable::UseRange> uses = global.getSymbolUses(module);
  if (!uses)
    return false;
  // Addresses derived from it lead only to plain loads, as GlobalStatus
  // follows GEPs and casts; an atomic load is not plain.
  std::function<bool(Value)> onlyLoaded = [&](Value addr) {
    for (Operation *user : cir::nonDebugUsers(addr)) {
      if (auto load = dyn_cast<cir::LoadOp>(user)) {
        if (load.getAddr() != addr || load.getIsVolatile() ||
            load.getMemOrder())
          return false;
        continue;
      }
      if (auto cast = dyn_cast<cir::CastOp>(user)) {
        if ((cast.getKind() != cir::CastKind::bitcast &&
             cast.getKind() != cir::CastKind::array_to_ptrdecay) ||
            !onlyLoaded(cast.getResult()))
          return false;
        continue;
      }
      if (isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp>(user) &&
          user->getOperand(0) == addr && onlyLoaded(user->getResult(0)))
        continue;
      return false;
    }
    return true;
  };
  for (const SymbolTable::SymbolUse &use : *uses) {
    auto func = use.getUser()->getParentOfType<cir::FuncOp>();
    if (func && dead.contains(func))
      continue;
    auto address = dyn_cast<cir::GetGlobalOp>(use.getUser());
    if (!address || !onlyLoaded(address.getAddr()))
      return false;
  }
  return true;
}

} // namespace

bool cir::evaluateStaticCtors(ModuleOp module, StaticCtorStats &stats,
                              const StaticCtorBudget &budget) {
  SymbolTable symbols(module);
  cir::CIRDataLayout dl(module);
  StringRef listName = cir::CIRDialect::getGlobalCtorsAttrName();
  // A module cir-link merged marks each variable with its unit.
  bool linkedModule = llvm::any_of(module.getOps<cir::GlobalOp>(), [](auto g) {
    return g->hasAttr("cir.static_init_unit");
  });
  // Once an entry fails, no entry after it in the list is tried in that
  // round, and no entry of a later priority is tried at all. LLVM's rule
  // still tries the later entries of the failed entry's priority, as if
  // their order did not matter; C++ orders a unit's partially ordered and
  // ordered initializers ([basic.start.dynamic]p3.1), and CIR lists an
  // inline variable's initializer as its own entry before the unit's
  // `_GLOBAL__sub_I_`. A failed entry stays in the list and runs at load
  // time before every entry after it, so a fold after it could read or
  // write a variable before the failed entry does. A later round tries the
  // failed entry again, for an empty destructor's registration may have
  // gone.
  std::optional<uint32_t> firstNotFullyEvaluatedPriority;
  llvm::SetVector<Operation *> written;
  bool changed = false;
  bool localChange = true;
  while (localChange) {
    localChange = false;

    // The constructor list (CtorUtils.cpp, findGlobalCtors and
    // optimizeGlobalCtorsList; GlobalOpt.cpp's per-unit callback).
    auto list = module->getAttrOfType<ArrayAttr>(listName);
    SmallVector<cir::GlobalCtorAttr> ctors;
    bool understood = bool(list);
    if (list)
      for (Attribute a : list) {
        auto ctor = dyn_cast<cir::GlobalCtorAttr>(a);
        auto func = ctor ? dyn_cast_if_present<cir::FuncOp>(
                               symbols.lookup(ctor.getName()))
                         : cir::FuncOp();
        if (!func || func.getFunctionType().getNumInputs() != 0) {
          understood = false;
          break;
        }
        ctors.push_back(ctor);
      }
    if (understood && !ctors.empty()) {
      SmallVector<size_t> order(ctors.size());
      std::iota(order.begin(), order.end(), 0);
      llvm::stable_sort(order, [&](size_t l, size_t r) {
        return ctors[l].getPriority() < ctors[r].getPriority();
      });
      llvm::BitVector remove(ctors.size());
      for (size_t index : order) {
        uint32_t priority = ctors[index].getPriority();
        if (firstNotFullyEvaluatedPriority &&
            *firstNotFullyEvaluatedPriority != priority)
          continue;
        auto func = cast<cir::FuncOp>(symbols.lookup(ctors[index].getName()));
        bool evaluated = false;
        if (!func.isDeclaration()) {
          Evaluator eval(module, symbols, dl);
          eval.loopBudget = budget.loopIterations;
          eval.opBudget = budget.operations;
          std::optional<Val> result;
          bool ran = eval.evaluateFunction(func, {}, result);
          if (!ran && eval.loopBudgetHit)
            ++stats.loopBudgetRefused;
          else if (!ran && eval.opBudgetHit)
            ++stats.opBudgetRefused;
          if (ran) {
            // Every new initializer, before any is set.
            SmallVector<std::pair<cir::GlobalOp, Attribute>> inits;
            evaluated = true;
            for (auto &[name, cell] : eval.mutated) {
              auto global = cast<cir::GlobalOp>(symbols.lookup(name));
              Attribute init = eval.isCommittable(cell)
                                   ? eval.toAttribute(cell, global.getSymType())
                                   : Attribute();
              if (!init) {
                evaluated = false;
                break;
              }
              inits.emplace_back(global, init);
            }
            // A fold a shape class decided initializes only the variable
            // whose initializer wrote it ([basic.start.static]p3). Init
            // orders number each unit from 0, so in a module cir-link merged
            // they do not name one variable: refuse there.
            if (evaluated && eval.shapeClassUsed && linkedModule) {
              evaluated = false;
              ++stats.p3Refused;
            }
            if (evaluated && eval.shapeClassUsed)
              for (auto &[op, writer] : eval.writes) {
                auto order = op->getAttrOfType<IntegerAttr>(initOrderAttrName);
                if (!order || !writer || order.getInt() != *writer) {
                  evaluated = false;
                  ++stats.p3Refused;
                  break;
                }
              }
            // A loop fold may make at most so many bytes non-zero: a table
            // that moves from .bss or code to .data costs file size and,
            // for addresses, relocations at load.
            if (evaluated && eval.loopRan) {
              uint64_t nonZero = 0;
              for (auto &[global, init] : inits)
                nonZero += eval.nonZeroBytes(init, global.getSymType());
              if (nonZero > budget.loopNonZeroBytes) {
                evaluated = false;
                ++stats.nonZeroRefused;
              } else {
                stats.loopNonZeroBytes += nonZero;
              }
            }
            if (evaluated) {
              for (auto &[global, init] : inits)
                global.setInitialValueAttr(init);
              for (Operation *op : eval.invariants)
                cast<cir::GlobalOp>(op).setConstant(true);
              for (auto &[global, init] : inits)
                written.insert(global);
            }
          }
        }
        if (!evaluated) {
          firstNotFullyEvaluatedPriority = priority;
          break;
        }
        ++stats.evaluated;
        remove.set(index);
      }
      if (remove.any()) {
        // The evaluated constructors stay until symbol DCE, as LLVM's stay
        // until GlobalOpt's next round deletes them.
        SmallVector<Attribute> kept;
        for (size_t i = 0; i < ctors.size(); ++i)
          if (!remove.test(i))
            kept.push_back(ctors[i]);
        if (kept.empty())
          module->removeAttr(listName);
        else
          module->setAttr(listName, ArrayAttr::get(module.getContext(), kept));
        localChange = true;
      }
    }

    // OptimizeGlobalVars, for the variables the evaluation wrote: one that
    // only loads read, outside dead local functions such as the evaluated
    // constructors, becomes constant.
    if (!written.empty()) {
      llvm::DenseSet<Operation *> dead =
          deadUnreachableFunctions(module, symbols);
      for (Operation *op : written) {
        auto global = cast<cir::GlobalOp>(op);
        if (isOnlyLoaded(module, global, dead)) {
          global.setConstant(true);
          localChange = true;
        }
      }
    }

    localChange |= removeEmptyAtExitCalls(
        module, symbols, findAtExitFunction(symbols, "__cxa_atexit", 3), stats);
    localChange |= removeEmptyAtExitCalls(
        module, symbols, findAtExitFunction(symbols, "atexit", 1), stats);
    changed |= localChange;
  }
  return changed;
}

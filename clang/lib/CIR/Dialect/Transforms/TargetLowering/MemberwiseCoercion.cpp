//===- MemberwiseCoercion.cpp - Coerce records member by member -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// CallConvLowering passes a small record in registers as a value of a
// "coerced" type: an integer, a pointer, a floating-point value, or an array or
// record of them, such as `[2 x i64]` for a 16-byte record on AArch64. By
// default it gets that value by loading the record's memory through a pointer
// cast, and stores a returned or received value the same way. A local read or
// written like that cannot be split by SROA until LLVM's SROA reassembles it.
//
// With -clangir-member-coercion this builds the coerced value from the record's
// members instead: each floating-point or pointer piece of the coerced type is
// the member at its offset, and each integer piece is the members it covers,
// widened, shifted to their offsets and or-ed together. The other direction
// takes each member back out of its piece and stores it. The members in an
// integer piece must start at its start and leave no hole, and may stop short
// of its end only where the record ends: LLVM and the backends fold
// contiguous members back into one load or store, but not members around a
// hole (measured: on AArch64, two `i32` members become one `ldr x0`, while
// `{i8, i16, i32}` with a padding byte becomes three loads and two `orr`s),
// and padding left zero at the end of a piece costs an `and` when the value
// only passes through registers. A record with a hole, a union, a `bool` or
// a member of another kind, or more than 16 scalars keeps the pointer cast.
//
//===----------------------------------------------------------------------===//

#include "MemberwiseCoercion.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Interfaces/CIRTypeInterfaces.h"
#include "clang/CIR/Target/MemberCoercion.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/CommandLine.h"
#include <algorithm>

namespace cir {

static llvm::cl::opt<bool> ClMemberCoercion(
    "clangir-member-coercion",
    llvm::cl::desc("Coerce record arguments and results member by member in "
                   "CallConvLowering, then split and promote record locals "
                   "after it"),
    llvm::cl::init(false));

bool memberCoercion() { return ClMemberCoercion; }

static thread_local bool activeMemberCoercion = false;

bool memberCoercionActive() { return activeMemberCoercion; }

MemberCoercionScope::MemberCoercionScope(bool active)
    : previous(activeMemberCoercion) {
  activeMemberCoercion = active;
}

MemberCoercionScope::~MemberCoercionScope() { activeMemberCoercion = previous; }

namespace {

constexpr unsigned kMaxScalars = 16;

/// A scalar inside a record or a coerced type: its byte offset and size, its
/// type, and the member and element indices that reach it.
struct Scalar {
  uint64_t offset;
  uint64_t size;
  mlir::Type type;
  llvm::SmallVector<unsigned, 4> path;
};

/// The member types this coerces. `bool` is not one: the byte of a `bool`
/// that comes in a register would be compared with zero and widened again on
/// its way through, where the pointer cast passes the byte as it is.
bool isScalar(mlir::Type type) {
  if (auto intType = mlir::dyn_cast<cir::IntType>(type))
    return intType.isFundamental();
  return mlir::isa<cir::PointerType, cir::FPTypeInterface>(type);
}

/// Appends the scalars of `type` at `base` to `out`; false for a shape this
/// does not coerce.
bool flatten(mlir::Type type, uint64_t base,
             llvm::SmallVectorImpl<unsigned> &path, const CIRDataLayout &layout,
             llvm::SmallVectorImpl<Scalar> &out) {
  if (isScalar(type)) {
    uint64_t size = layout.getTypeStoreSize(type).getFixedValue();
    if (mlir::isa<cir::FPTypeInterface>(type) && size > 8)
      return false;
    out.push_back({base, size, type, {path.begin(), path.end()}});
    return out.size() <= kMaxScalars;
  }
  if (auto record = mlir::dyn_cast<cir::RecordType>(type)) {
    if (record.isUnion() || record.isIncomplete())
      return false;
    // Padding members are byte arrays anywhere in the record; they are read
    // and written like the other members, as the pointer cast would.
    unsigned members = record.getNumElements();
    for (unsigned index = 0; index < members; ++index) {
      path.push_back(index);
      bool ok = flatten(record.getMembers()[index],
                        base + record.getElementOffset(layout.layout, index),
                        path, layout, out);
      path.pop_back();
      if (!ok)
        return false;
    }
    return true;
  }
  if (auto array = mlir::dyn_cast<cir::ArrayType>(type)) {
    if (array.getSize() > kMaxScalars)
      return false;
    uint64_t stride =
        layout.getTypeAllocSize(array.getElementType()).getFixedValue();
    for (unsigned index = 0; index < array.getSize(); ++index) {
      path.push_back(index);
      bool ok = flatten(array.getElementType(), base + index * stride, path,
                        layout, out);
      path.pop_back();
      if (!ok)
        return false;
    }
    return true;
  }
  return false;
}

/// The coerced type's pieces and, for each, the record's scalars it holds.
struct Plan {
  llvm::SmallVector<Scalar> pieces;
  llvm::SmallVector<llvm::SmallVector<Scalar, 4>> members;
};

std::optional<Plan> makePlan(mlir::Type recordType, mlir::Type coercedType,
                             const CIRDataLayout &layout) {
  if (layout.isBigEndian() || !mlir::isa<cir::RecordType>(recordType))
    return std::nullopt;
  Plan plan;
  uint64_t recordSize = layout.getTypeStoreSize(recordType).getFixedValue();
  llvm::SmallVector<unsigned, 4> path;
  llvm::SmallVector<Scalar> scalars;
  if (!flatten(recordType, 0, path, layout, scalars) ||
      !flatten(coercedType, 0, path, layout, plan.pieces))
    return std::nullopt;
  // The pieces must be the coerced type's own members, one level deep.
  for (const Scalar &piece : plan.pieces)
    if (piece.path.size() > 1)
      return std::nullopt;
  plan.members.resize(plan.pieces.size());
  for (const Scalar &scalar : scalars) {
    auto piece = llvm::find_if(plan.pieces, [&](const Scalar &piece) {
      return piece.offset <= scalar.offset &&
             scalar.offset + scalar.size <= piece.offset + piece.size;
    });
    if (piece == plan.pieces.end())
      return std::nullopt;
    plan.members[piece - plan.pieces.begin()].push_back(scalar);
  }
  for (auto [piece, members] : llvm::zip(plan.pieces, plan.members)) {
    if (mlir::isa<cir::IntType>(piece.type)) {
      // Members from the piece's start on, with no hole between them.
      uint64_t next = piece.offset;
      for (const Scalar &member : members) {
        if (member.offset != next)
          return std::nullopt;
        next = member.offset + member.size;
      }
      // Bytes past the last member are left zero. Inside the record they
      // are padding, which a copy from register to register would then have
      // to clear; past its end they are not.
      if (next < std::min<uint64_t>(piece.offset + piece.size, recordSize))
        return std::nullopt;
      continue;
    }
    // A floating-point or pointer piece is one member of its size.
    if (members.size() != 1 || members[0].offset != piece.offset ||
        members[0].size != piece.size)
      return std::nullopt;
    if (mlir::isa<cir::FPTypeInterface>(piece.type) &&
        members[0].type != piece.type)
      return std::nullopt;
    if (mlir::isa<cir::PointerType>(piece.type) &&
        !mlir::isa<cir::PointerType, cir::IntType>(members[0].type))
      return std::nullopt;
  }
  return plan;
}

cir::IntType unsignedOfSize(mlir::MLIRContext *context, uint64_t bytes) {
  return cir::IntType::get(context, bytes * 8, /*isSigned=*/false);
}

/// `value`, a scalar, as an unsigned integer of its size.
mlir::Value toBits(mlir::OpBuilder &builder, mlir::Location loc,
                   mlir::Value value, uint64_t size) {
  mlir::Type type = value.getType();
  auto bits = unsignedOfSize(builder.getContext(), size);
  if (type == bits)
    return value;
  if (mlir::isa<cir::BoolType>(type))
    return cir::CastOp::create(builder, loc, bits, cir::CastKind::bool_to_int,
                               value);
  if (mlir::isa<cir::PointerType>(type))
    return cir::CastOp::create(builder, loc, bits, cir::CastKind::ptr_to_int,
                               value);
  if (mlir::isa<cir::IntType>(type))
    return cir::CastOp::create(builder, loc, bits, cir::CastKind::integral,
                               value);
  return cir::CastOp::create(builder, loc, bits, cir::CastKind::bitcast, value);
}

/// `bits`, an unsigned integer of `type`'s size, as a value of `type`.
mlir::Value fromBits(mlir::OpBuilder &builder, mlir::Location loc,
                     mlir::Value bits, mlir::Type type) {
  if (bits.getType() == type)
    return bits;
  if (mlir::isa<cir::BoolType>(type))
    return cir::CastOp::create(builder, loc, type, cir::CastKind::int_to_bool,
                               bits);
  if (mlir::isa<cir::PointerType>(type))
    return cir::CastOp::create(builder, loc, type, cir::CastKind::int_to_ptr,
                               bits);
  if (mlir::isa<cir::IntType>(type))
    return cir::CastOp::create(builder, loc, type, cir::CastKind::integral,
                               bits);
  return cir::CastOp::create(builder, loc, type, cir::CastKind::bitcast, bits);
}

mlir::Value constantInt(mlir::OpBuilder &builder, mlir::Location loc,
                        cir::IntType type, uint64_t value) {
  return cir::ConstantOp::create(builder, loc, cir::IntAttr::get(type, value));
}

/// The scalar of `value` that `path` reaches.
mlir::Value extract(mlir::OpBuilder &builder, mlir::Location loc,
                    mlir::Value value, llvm::ArrayRef<unsigned> path) {
  for (unsigned index : path) {
    mlir::Type type = value.getType();
    mlir::Type member;
    if (auto record = mlir::dyn_cast<cir::RecordType>(type))
      member = record.getMembers()[index];
    else
      member = mlir::cast<cir::ArrayType>(type).getElementType();
    value = cir::ExtractMemberOp::create(builder, loc, member, value, index);
  }
  return value;
}

/// The address of the scalar of the record at `addr` that `path` reaches.
mlir::Value address(mlir::OpBuilder &builder, mlir::Location loc,
                    mlir::Value addr, llvm::ArrayRef<unsigned> path) {
  for (unsigned index : path) {
    auto ptrType = mlir::cast<cir::PointerType>(addr.getType());
    mlir::Type type = ptrType.getPointee();
    if (auto record = mlir::dyn_cast<cir::RecordType>(type)) {
      mlir::Type member = record.getMembers()[index];
      addr = cir::GetMemberOp::create(
          builder, loc, cir::PointerType::get(member, ptrType.getAddrSpace()),
          addr, "", index);
      continue;
    }
    mlir::Type element = mlir::cast<cir::ArrayType>(type).getElementType();
    auto indexType = cir::IntType::get(builder.getContext(), 64, true);
    addr = cir::GetElementOp::create(
        builder, loc, cir::PointerType::get(element, ptrType.getAddrSpace()),
        addr, constantInt(builder, loc, indexType, index));
  }
  return addr;
}

/// Whether `record` is a value CallConvLowering may take apart: not a load
/// from memory other than a local.
bool isLocalOrValue(mlir::Value record) {
  auto load = record.getDefiningOp<cir::LoadOp>();
  if (!load)
    return true;
  if (load.getIsVolatile())
    return false;
  mlir::Value addr = load.getAddr();
  while (mlir::Operation *def = addr.getDefiningOp()) {
    if (mlir::isa<cir::AllocaOp>(def))
      return true;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() != cir::CastKind::bitcast)
        return false;
      addr = cast.getSrc();
    } else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
      addr = member.getAddr();
    } else {
      return false;
    }
  }
  return false;
}

} // namespace

mlir::Value buildMemberwiseCoercedValue(mlir::OpBuilder &builder,
                                        mlir::Location loc, mlir::Value record,
                                        mlir::Type coercedType,
                                        const CIRDataLayout &layout) {
  if (!isLocalOrValue(record))
    return {};
  std::optional<Plan> plan = makePlan(record.getType(), coercedType, layout);
  if (!plan)
    return {};
  llvm::SmallVector<mlir::Value> pieces;
  for (auto [piece, members] : llvm::zip(plan->pieces, plan->members)) {
    if (!mlir::isa<cir::IntType>(piece.type)) {
      mlir::Value member = extract(builder, loc, record, members[0].path);
      if (member.getType() != piece.type)
        member = mlir::isa<cir::IntType>(member.getType())
                     ? cir::CastOp::create(builder, loc, piece.type,
                                           cir::CastKind::int_to_ptr, member)
                     : cir::CastOp::create(builder, loc, piece.type,
                                           cir::CastKind::bitcast, member);
      pieces.push_back(member);
      continue;
    }
    auto bits = unsignedOfSize(builder.getContext(), piece.size);
    mlir::Value value;
    for (const Scalar &member : members) {
      mlir::Value part =
          toBits(builder, loc, extract(builder, loc, record, member.path),
                 member.size);
      if (part.getType() != bits)
        part = cir::CastOp::create(builder, loc, bits, cir::CastKind::integral,
                                   part);
      if (uint64_t shift = (member.offset - piece.offset) * 8)
        part = cir::ShiftOp::create(builder, loc, bits, part,
                                    constantInt(builder, loc, bits, shift),
                                    /*isShiftleft=*/true);
      value = value ? cir::BinOp::create(builder, loc, bits, cir::BinOpKind::Or,
                                         value, part, {}, {}, {}, {}, {}, {})
                          .getResult()
                    : part;
    }
    if (!value)
      value = constantInt(builder, loc, bits, 0);
    if (value.getType() != piece.type)
      value = cir::CastOp::create(builder, loc, piece.type,
                                  cir::CastKind::integral, value);
    pieces.push_back(value);
  }
  if (plan->pieces.size() == 1 && plan->pieces[0].path.empty())
    return pieces[0];
  mlir::Value result =
      cir::ConstantOp::create(builder, loc, cir::UndefAttr::get(coercedType));
  for (auto [piece, value] : llvm::zip(plan->pieces, pieces))
    result =
        cir::InsertMemberOp::create(builder, loc, result, piece.path[0], value);
  return result;
}

bool storeMemberwiseCoercedValue(mlir::OpBuilder &builder, mlir::Location loc,
                                 mlir::Value coerced, mlir::Value dst,
                                 uint64_t dstAlignment,
                                 const CIRDataLayout &layout) {
  auto dstType = mlir::dyn_cast<cir::PointerType>(dst.getType());
  if (!dstType)
    return false;
  std::optional<Plan> plan =
      makePlan(dstType.getPointee(), coerced.getType(), layout);
  if (!plan)
    return false;
  auto store = [&](mlir::Value value, const Scalar &member) {
    mlir::Value addr = address(builder, loc, dst, member.path);
    uint64_t alignment =
        llvm::commonAlignment(llvm::Align(dstAlignment), member.offset).value();
    cir::StoreOp::create(
        builder, loc, value, addr, /*isVolatile=*/false,
        /*isNontemporal=*/false, builder.getI64IntegerAttr(alignment),
        cir::SyncScopeKindAttr{}, cir::MemOrderAttr{}, cir::TBAAAttr{});
  };
  for (auto [piece, members] : llvm::zip(plan->pieces, plan->members)) {
    mlir::Value value = piece.path.empty()
                            ? coerced
                            : extract(builder, loc, coerced, piece.path);
    if (!mlir::isa<cir::IntType>(piece.type)) {
      mlir::Type memberType = members[0].type;
      if (value.getType() != memberType)
        value = mlir::isa<cir::IntType>(memberType)
                    ? cir::CastOp::create(builder, loc, memberType,
                                          cir::CastKind::ptr_to_int, value)
                    : cir::CastOp::create(builder, loc, memberType,
                                          cir::CastKind::bitcast, value);
      store(value, members[0]);
      continue;
    }
    auto bits = unsignedOfSize(builder.getContext(), piece.size);
    if (value.getType() != bits)
      value = cir::CastOp::create(builder, loc, bits, cir::CastKind::integral,
                                  value);
    for (const Scalar &member : members) {
      mlir::Value part = value;
      if (uint64_t shift = (member.offset - piece.offset) * 8)
        part = cir::ShiftOp::create(builder, loc, bits, part,
                                    constantInt(builder, loc, bits, shift),
                                    /*isShiftleft=*/false);
      auto memberBits = unsignedOfSize(builder.getContext(), member.size);
      if (memberBits != bits)
        part = cir::CastOp::create(builder, loc, memberBits,
                                   cir::CastKind::integral, part);
      store(fromBits(builder, loc, part, member.type), member);
    }
  }
  return true;
}

} // namespace cir

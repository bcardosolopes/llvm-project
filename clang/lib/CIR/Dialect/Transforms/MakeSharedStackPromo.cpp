//===- MakeSharedStackPromo.cpp - promote make_shared to stack alloca
//------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MakeSharedStackPromo.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"

#include "llvm/ADT/Statistic.h"
#include "llvm/Support/Debug.h"

#define DEBUG_TYPE "cir-make-shared-stack-promo"

// NOTE: counters are ALWAYS_ENABLED_STATISTIC (not plain
// STATISTIC) so they keep counting on the shipping/release (NDEBUG) toolchain
// where plain STATISTIC is a no-op. The opportunity-analysis pipeline
// serializes these aggregates, so they must survive on release. Every
// make_shared candidate increments exactly one counter (NumMSPromoted XOR one
// reject reason), so Σ(reject reasons) + NumMSPromoted == #make_shared sites.
ALWAYS_ENABLED_STATISTIC(
    NumMSPromoted,
    "make-shared-stack-promo: make_shared calls promoted to stack alloca");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedInsideMakeSharedBody,
    "make-shared-stack-promo: rejected — call is inside a make_shared/"
    "allocate_shared body (stdlib implementation detail, not a user site)");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedResultEscapes,
    "make-shared-stack-promo: rejected — by-value make_shared result is not "
    "cleanly stored into a single local alloca (escapes)");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedNoAlloca,
    "make-shared-stack-promo: rejected — call has neither a result nor "
    "operands to locate the shared_ptr destination");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedNotLocalAlloca,
    "make-shared-stack-promo: rejected — shared_ptr destination is not a "
    "local alloca (e.g. an sret parameter)");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedEscapes,
    "make-shared-stack-promo: rejected — shared_ptr escapes the function");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedMultipleResultUsers,
    "make-shared-stack-promo: rejected — by-value make_shared result has "
    "multiple/unrecognized users");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedUnknownLayout,
    "make-shared-stack-promo: rejected — unsupported shared_ptr record "
    "layout");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedUnknownManagedType,
    "make-shared-stack-promo: rejected — managed object type not "
    "determinable");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedUnknownSize,
    "make-shared-stack-promo: rejected — allocation size not "
    "determinable");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedTooLarge,
    "make-shared-stack-promo: rejected — managed object exceeds "
    "max-promotion-size");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedConstructionNotModeled,
    "make-shared-stack-promo: rejected — construction of the managed object "
    "is not a plain write of its bytes");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedStackGrowth,
    "make-shared-stack-promo: rejected — the slot would stay on the stack, "
    "or the function may recurse");
ALWAYS_ENABLED_STATISTIC(
    NumMSRejectedEnableSharedFromThis,
    "make-shared-stack-promo: rejected — managed type inherits from "
    "enable_shared_from_this");

// Known shared_ptr layout patterns we can handle.
enum class SharedPtrLayout {
  SIMPLIFIED,       // { T*, void* } -- test layout
  LIBSTDCXX_NORMAL, // { T*, __shared_count<...> } -- real libstdc++
  LIBCXX_NORMAL,    // { T*, __shared_weak_count* } -- libc++
  UNKNOWN           // unrecognized layout
};

// Detect the shared_ptr layout from its record type.
// Returns the layout kind and emits a missed remark if UNKNOWN. `op` is the
// make_shared call site the remark is anchored to (routed through the canonical
// cir::emitOptimizationRemarkMissed helper so it is gated by
// -fclangir-emit-pass-remarks / -Rpass-missed=cir-make-shared-stack-promo).
static SharedPtrLayout detectSharedPtrLayout(cir::RecordType sharedPtrType,
                                             mlir::Operation *op) {
  auto members = sharedPtrType.getMembers();

  // Handle the libstdc++ outer wrapper: shared_ptr<T> { __shared_ptr<T, ...> }
  // If there's only one member and it's a struct named __shared_ptr, unwrap it.
  if (members.size() == 1) {
    if (auto innerRec = mlir::dyn_cast<cir::RecordType>(members[0])) {
      llvm::StringRef name = innerRec.getName().getValue();
      if (name.contains("__shared_ptr")) {
        // Unwrap to the inner __shared_ptr.
        sharedPtrType = innerRec;
        members = sharedPtrType.getMembers();
      }
    }
  }

  if (members.size() < 2)
    return SharedPtrLayout::UNKNOWN;

  // Member 0 must be a pointer to the managed object.
  if (!mlir::isa<cir::PointerType>(members[0]))
    return SharedPtrLayout::UNKNOWN;

  // Member 1 distinguishes the layouts:
  //   - SIMPLIFIED: void* (or any primitive pointer)
  //   - LIBSTDCXX_NORMAL: __shared_count<...> (a struct wrapping the pointer)
  //   - LIBCXX_NORMAL: __shared_weak_count* (a pointer)
  auto member1 = members[1];

  if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(member1)) {
    // Member 1 is a pointer. Could be SIMPLIFIED or LIBCXX_NORMAL.
    auto pointee = ptrTy.getPointee();
    if (mlir::isa<cir::VoidType>(pointee) || mlir::isa<cir::IntType>(pointee)) {
      return SharedPtrLayout::SIMPLIFIED;
    }
    if (auto recTy = mlir::dyn_cast<cir::RecordType>(pointee)) {
      llvm::StringRef name = recTy.getName().getValue();
      if (name.contains("__shared_weak_count") ||
          name.contains("__shared_count")) {
        return SharedPtrLayout::LIBCXX_NORMAL;
      }
    }
    // Unknown pointer type in member 1.
    return SharedPtrLayout::UNKNOWN;
  }

  if (auto recTy = mlir::dyn_cast<cir::RecordType>(member1)) {
    // Member 1 is a struct. Check if it's a known wrapper.
    llvm::StringRef name = recTy.getName().getValue();
    if (name.contains("__shared_count")) {
      return SharedPtrLayout::LIBSTDCXX_NORMAL;
    }
    // Unknown struct type in member 1.
    cir::emitOptimizationRemarkMissed(
        op, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsUnknownLayout,
        "unsupported shared_ptr layout (member 1 is struct \"" + name + "\")");
    return SharedPtrLayout::UNKNOWN;
  }

  // Member 1 is neither pointer nor struct.
  cir::emitOptimizationRemarkMissed(
      op, "cir-make-shared-stack-promo", cir::OptRejectReason::MsUnknownLayout,
      "unsupported shared_ptr layout (member 1 is not a pointer or struct)");
  return SharedPtrLayout::UNKNOWN;
}

// Phase 1: Detection -- Check if a call is std::make_shared or
// std::allocate_shared via mangled name patterns. AST attribute-based
// detection is not used because isStdFunctionCall can crash on some
// AST attributes with unexpected nested name specifier kinds.
bool MakeSharedStackPromoPass::isMakeShared(cir::CallOp call) {
  return isMakeSharedByName(call);
}

// Fallback: Check the callee's mangled name when AST attributes are
// unavailable (e.g., after earlier passes strip them).
bool MakeSharedStackPromoPass::isMakeSharedByName(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  if (!callee)
    return false;
  return isMakeSharedByName(callee);
}

// Check whether a FuncOp is a make_shared / allocate_shared function.
//
// Itanium mangling encodes the inline namespace in the qualified name. We
// match all common libc++ flavors:
//   * mainline libc++       (std::__1)     -> _ZNSt3__1...
//   * Android NDK libc++    (std::__ndk1)  -> _ZNSt6__ndk1...
//   * newer Android NDK     (std::__ndk2)  -> _ZNSt6__ndk2...
//   * libstdc++ / no inline namespace      -> _ZSt...
bool MakeSharedStackPromoPass::isMakeSharedByName(cir::FuncOp func) {
  llvm::StringRef name = func.getName();
  return name.starts_with("_ZSt11make_shared") ||
         name.starts_with("_ZNSt3__111make_shared") ||
         name.starts_with("_ZNSt6__ndk111make_shared") ||
         name.starts_with("_ZNSt6__ndk211make_shared") ||
         name.starts_with("_ZSt15allocate_shared") ||
         name.starts_with("_ZNSt3__115allocate_shared") ||
         name.starts_with("_ZNSt6__ndk115allocate_shared") ||
         name.starts_with("_ZNSt6__ndk215allocate_shared");
}

// The record a C++ method belongs to, read from the function's AST; null
// when the function carries none.
static const clang::RecordDecl *methodParent(cir::FuncOp func) {
  if (!func)
    return nullptr;
  auto method = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      func.getAstAttr());
  if (!method)
    return nullptr;
  return method.getParent().getRawDecl();
}

// Whether `rd` is std::shared_ptr or, in libstdc++, one of the bases that
// carry its members.
static bool isStdSharedPtrRecord(const clang::RecordDecl *rd) {
  if (!rd || !rd->getIdentifier() || !rd->isInStdNamespace())
    return false;
  llvm::StringRef name = rd->getName();
  return name == "shared_ptr" || name == "__shared_ptr" ||
         name == "__shared_ptr_access";
}

// Whether `callee` is the destructor of std::shared_ptr, read from its AST.
// A mangled name says too little: the name of any function whose template
// arguments mention shared_ptr and a lambda in some destructor contains both
// "shared_ptr" and "D1Ev", and such a call (make_shared itself, or a
// converting constructor to shared_ptr<Base>) is not a destructor at all.
bool MakeSharedStackPromoPass::isSharedPtrDestructor(cir::FuncOp callee) {
  if (!callee)
    return false;
  if (!mlir::dyn_cast_if_present<cir::ASTCXXDestructorDeclInterface>(
          callee.getAstAttr()))
    return false;
  return isStdSharedPtrRecord(methodParent(callee));
}

bool MakeSharedStackPromoPass::isSharedPtrDestructor(cir::CallOp callOp) {
  return isSharedPtrDestructor(callOp.getDirectCallee(*symTable));
}

// The std::shared_ptr members whose call cannot keep the shared_ptr, read
// from the callee's AST. operator->, operator* and get() return the managed
// object's address, whose own uses the caller checks; operator bool returns
// whether that address is null. use_count() and unique() read the control
// block, which a promoted shared_ptr does not have, so they are not here.
MakeSharedStackPromoPass::AccessorKind
MakeSharedStackPromoPass::sharedPtrAccessorKind(cir::FuncOp callee) {
  if (!callee || !isStdSharedPtrRecord(methodParent(callee)))
    return AccessorKind::None;
  auto named = mlir::dyn_cast_if_present<cir::ASTNamedDeclInterface>(
      callee.getAstAttr());
  if (!named)
    return AccessorKind::None;
  clang::DeclarationName name = named.getDeclName();
  switch (name.getNameKind()) {
  case clang::DeclarationName::CXXOperatorName:
    if (name.getCXXOverloadedOperator() == clang::OO_Arrow ||
        name.getCXXOverloadedOperator() == clang::OO_Star)
      return AccessorKind::Address;
    return AccessorKind::None;
  case clang::DeclarationName::CXXConversionFunctionName:
    return name.getCXXNameType()->isBooleanType() ? AccessorKind::Value
                                                  : AccessorKind::None;
  case clang::DeclarationName::Identifier:
    if (name.getAsIdentifierInfo()->getName() == "get" ||
        name.getAsIdentifierInfo()->getName() == "_M_get")
      return AccessorKind::Address;
    return AccessorKind::None;
  default:
    return AccessorKind::None;
  }
}

// Whether every use of `addr`, the address of the managed object or of one of
// its members, keeps that address inside this function: it is only loaded
// from, stored to, or narrowed to a member. Any other use, a call included,
// may keep the address after the frame that would hold the object is gone.
bool MakeSharedStackPromoPass::managedAddressStaysLocal(mlir::Value addr,
                                                        unsigned depth) {
  if (depth > 16)
    return false;
  for (auto &use : addr.getUses()) {
    mlir::Operation *user = use.getOwner();
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (load.getAddr() == addr)
        continue;
      return false;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getAddr() == addr && store.getValue() != addr)
        continue;
      return false;
    }
    if (auto member = mlir::dyn_cast<cir::GetMemberOp>(user)) {
      if (!managedAddressStaysLocal(member.getResult(), depth + 1))
        return false;
      continue;
    }
    return false;
  }
  return true;
}

// Recursively check whether all uses of `val` are safe (i.e., they do not
// cause the shared_ptr to escape).  `makeSharedCall` is the original
// make_shared CallOp so we can skip it.  Returns true when all uses are
// safe.
bool MakeSharedStackPromoPass::checkUsesAreSafe(
    mlir::Value val, cir::CallOp makeSharedCall, cir::StoreOp resultStore,
    llvm::SmallPtrSetImpl<mlir::Value> &visited) {
  // Avoid infinite loops on cyclic use chains.
  if (!visited.insert(val).second)
    return true;

  for (auto &use : val.getUses()) {
    auto *user = use.getOwner();

    // The make_shared call itself -- will be removed.
    if (user == makeSharedCall.getOperation())
      continue;

    // Store/Copy are safe only when the shared_ptr slot is what is being
    // WRITTEN TO. When it is what is being written, its address (or its bytes,
    // control block and all) lands in some other object -- a lambda capture, a
    // struct field, an out-parameter -- and that object can outlive this
    // frame.
    //
    // This is not hypothetical. `folly::collectAll` does
    //
    //     auto ctx = std::make_shared<Context>();
    //     futures::detail::foreach([&](auto i, auto&& f) {
    //       f.setCallback_([i, ctx](auto&&, auto&& t) { ... });   // COPIES ctx
    //     }, ...);
    //
    // and the by-reference outer lambda lowers to exactly one store of the
    // slot's address into the closure:
    //
    //     %clo = cir.alloca !rec_anon2E22, ["ref.tmp0"]
    //     %f   = cir.get_member %clo[0] {name = "ctx"}
    //     cir.store %ctxSlot, %f
    //
    // `foreach` then reaches through it and the inner lambda copies the
    // shared_ptr into the future's callback, which the event-base thread runs
    // after collectAll has returned. Promoting that Context to collectAll's
    // frame made the eventual release decrement a refcount in a dead frame:
    // SIGSEGV in __shared_count::__release_shared, in an app.
    //
    // Writing the slot is no better: after promotion the slot must hold the
    // promoted object until its destructor call, which the transform removes,
    // so a store of any other shared_ptr would never be released. The one
    // store allowed is make_shared's own result store, and a store back of a
    // value just loaded from the slot.
    if (auto storeOp = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (storeOp == resultStore)
        continue;
      if (auto loaded = storeOp.getValue().getDefiningOp<cir::LoadOp>())
        if (storeOp.getAddr() == val && loaded.getAddr() == val)
          continue;
      return false;
    }

    // GetMemberOp yields the address of a field of the slot -- `__ptr_`,
    // `__cntrl_`. Whatever escapes through that address escapes the slot, so
    // the result has to be checked too rather than waved through.
    if (auto getMember = mlir::dyn_cast<cir::GetMemberOp>(user)) {
      if (!checkUsesAreSafe(getMember.getResult(), makeSharedCall, resultStore,
                            visited))
        return false;
      continue;
    }

    // LoadOp: a load of the shared_ptr SSA value is the *one* point where
    // the contents of the refcount slot leave the alloca. After promotion
    // that slot is zeroed, so any consumer that reads `_M_refcount` (or any
    // libc++/libstdc++ structural equivalent) from the loaded value will
    // observe a NULL/garbage control-block pointer and either:
    //   (a) deref it directly (e.g. shared_ptr's destructor / copy ctor /
    //       move ctor walks `_M_refcount._M_pi` to do `++_M_use_count` or
    //       `_M_release()` -> SEGV at `lock incl (%rax)` with %rax=0/0x1),
    // or
    //   (b) propagate the zero into another shared_ptr (e.g. by-value pass
    //       to a wrapper ctor like `duckdb::shared_ptr(std::shared_ptr<T>)`
    //       whose `internal(other)` copy ctor copies `_M_refcount`, then
    //       the wrapper's later destruction triggers (a)).
    //
    // We therefore allow only two narrow uses of the loaded SSA value:
    //   1. it is stored straight back to the same alloca (a no-op
    //      load/store roundtrip),
    //   2. it has no users at all (dead load -- harmless).
    //
    // EVERY other use -- ReturnOp, StoreOp to another address, by-value
    // CallOp argument, conditional, base_class_addr / cast on the loaded
    // value, etc. -- is treated as an escape of the refcount slot. The
    // previous version of this branch only checked for ReturnOp and the
    // alien-StoreOp case; ALL other users silently fell through and were
    // wrongly classified as safe. That gap was the residual MSSP DuckDB
    // miscompile (`Value::Value(string)+66`,
    // `ColumnDataCollectionSegment` ctor): in both, the loaded shared_ptr
    // value was passed by value to a wrapper ctor that copied
    // `_M_refcount` from the (zeroed) slot.
    //
    // This is intentionally a structural safety check, not a C++-semantic
    // one: we do not try to enumerate "safe" callees (the only currently-
    // safe ones take the alloca's *address*, not a loaded value -- those
    // hit the `CallOp` branch below, not this one). Soundness > recall.
    if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
      mlir::Value loadedVal = loadOp.getResult();
      for (auto &loadUse : loadedVal.getUses()) {
        auto *loadUser = loadUse.getOwner();
        // Allowed: store the loaded value back to the same alloca.
        if (auto storeOp = mlir::dyn_cast<cir::StoreOp>(loadUser)) {
          if (storeOp.getAddr() == val && storeOp.getValue() == loadedVal)
            continue;
        }
        // Anything else (ReturnOp, by-value CallOp arg, alien StoreOp,
        // base_class_addr on the loaded value, conditional, ...) escapes
        // the refcount slot. Reject conservatively.
        return false;
      }
      continue;
    }

    // BaseClassAddr / DerivedClassAddr are pointer casts within the
    // inheritance hierarchy (e.g., shared_ptr -> __shared_ptr_access).
    // They are safe, but we must recursively check uses of the result.
    if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(user)) {
      if (!checkUsesAreSafe(bca.getResult(), makeSharedCall, resultStore,
                            visited))
        return false;
      continue;
    }
    if (auto dca = mlir::dyn_cast<cir::DerivedClassAddrOp>(user)) {
      if (!checkUsesAreSafe(dca.getResult(), makeSharedCall, resultStore,
                            visited))
        return false;
      continue;
    }

    // CastOp (e.g., bitcast) -- transparent, check the result's uses.
    if (auto castOp = mlir::dyn_cast<cir::CastOp>(user)) {
      if (!checkUsesAreSafe(castOp.getResult(), makeSharedCall, resultStore,
                            visited))
        return false;
      continue;
    }

    // A call is allowed only as a member of std::shared_ptr called on the
    // slot itself: its destructor, which the transform removes, or an
    // accessor. The address an accessor returns must stay in this function
    // too; operator bool returns no address.
    if (auto userCall = mlir::dyn_cast<cir::CallOp>(user)) {
      auto callee = userCall.getDirectCallee(*symTable);
      if (!callee || userCall.getNumOperands() != 1 ||
          userCall.getOperand(0) != val)
        return false;
      if (isSharedPtrDestructor(callee))
        continue;
      switch (sharedPtrAccessorKind(callee)) {
      case AccessorKind::Value:
        continue;
      case AccessorKind::Address:
        if (userCall.getNumResults() != 1 ||
            !managedAddressStaysLocal(userCall.getResult(), 0))
          return false;
        continue;
      case AccessorKind::None:
        return false;
      }
      return false;
    }

    // TryCallOp: only the destructor, which the transform removes.
    if (auto userTryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
      auto callee = userTryCall.getDirectCallee(*symTable);
      if (callee && userTryCall.getNumOperands() == 1 &&
          userTryCall.getOperand(0) == val && isSharedPtrDestructor(callee))
        continue;
      return false;
    }

    // Lifetime markers (ASan and -O2 emit them) only bound the slot's
    // storage.
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;

    // Unknown use -- conservatively treat as escape.
    return false;
  }

  return true;
}

// The shared_ptr make_shared writes. When make_shared returns it by value,
// the result must have exactly one use, a store into the destination; any
// other use, a second store included, keeps the shared_ptr somewhere the
// promotion would not see, and erasing the call would leave that use without
// a value. When the call returns nothing, operand 0 is the destination.
bool MakeSharedStackPromoPass::findDestination(cir::CallOp call,
                                               mlir::Value &sharedPtrAlloca,
                                               cir::StoreOp &resultStore) {
  if (call.getNumResults() > 0) {
    mlir::Value result = call.getResult();
    cir::StoreOp store;
    if (result.hasOneUse())
      store = mlir::dyn_cast<cir::StoreOp>(*result.getUsers().begin());
    if (!store || store.getValue() != result) {
      ++NumMSRejectedMultipleResultUsers;
      cir::emitOptimizationRemarkMissed(
          call, "cir-make-shared-stack-promo",
          cir::OptRejectReason::MsMultipleResultUsers,
          "by-value make_shared result has multiple or unrecognized uses; "
          "cannot promote safely");
      return false;
    }
    sharedPtrAlloca = store.getAddr();
    resultStore = store;
    return true;
  }
  if (call.getNumOperands() > 0) {
    sharedPtrAlloca = call.getOperand(0);
    return true;
  }
  ++NumMSRejectedNoAlloca;
  cir::emitOptimizationRemarkMissed(
      call, "cir-make-shared-stack-promo", cir::OptRejectReason::MsNoAlloca,
      "call has neither a result nor a destination alloca");
  return false;
}

// Whether writing bytes is the whole of make_shared<T>(args...)'s
// construction of T, so the transform can do it without T's constructor:
//  - T is an integer, floating-point or pointer type, and there is no
//    argument (value-initialization: zero) or one reference to a T (a copy);
//  - T is an aggregate with no base, no virtual function, no bit-field, a
//    trivial destructor and only such scalar fields, and there is no
//    argument and its default constructor is trivial (zero), or one
//    reference per field to exactly that field's type (a member-wise copy).
// Anything else, a user-provided constructor, a converting argument, fewer
// arguments than fields or allocate_shared's allocator, is refused.
static bool isPlainScalar(mlir::Type type) {
  return mlir::isa<cir::IntType, cir::PointerType>(type) ||
         cir::isAnyFloatingPointType(type);
}
static bool isReferenceTo(mlir::Value arg, mlir::Type type) {
  auto ptr = mlir::dyn_cast<cir::PointerType>(arg.getType());
  return ptr && ptr.getPointee() == type;
}
bool MakeSharedStackPromoPass::constructionIsModeled(
    mlir::Type managedObjType, llvm::ArrayRef<mlir::Value> ctorArgs) {
  if (isPlainScalar(managedObjType))
    return ctorArgs.empty() ||
           (ctorArgs.size() == 1 && isReferenceTo(ctorArgs[0], managedObjType));
  auto recordTy = mlir::dyn_cast<cir::RecordType>(managedObjType);
  if (!recordTy || !recordTy.getAst())
    return false;
  auto *rd = llvm::dyn_cast_if_present<clang::CXXRecordDecl>(
      recordTy.getAst().getRawDecl());
  if (!rd || !rd->hasDefinition() || rd->isUnion() || !rd->isAggregate() ||
      rd->getNumBases() != 0 || rd->isPolymorphic() ||
      !rd->hasTrivialDestructor())
    return false;
  unsigned fields = 0;
  for (const clang::FieldDecl *field : rd->fields()) {
    if (field->isBitField() || field->getType()->isReferenceType())
      return false;
    ++fields;
  }
  auto members = recordTy.getMembers();
  if (members.size() != fields || !llvm::all_of(members, isPlainScalar))
    return false;
  if (ctorArgs.empty())
    return rd->hasTrivialDefaultConstructor();
  if (ctorArgs.size() != fields)
    return false;
  for (unsigned i = 0; i < fields; ++i)
    if (!isReferenceTo(ctorArgs[i], members[i]))
      return false;
  return true;
}

// Whether `func` may run again while a call of it is active. It may when it,
// or any function it reaches through direct calls to bodies in this module,
// calls `func` directly, makes an indirect or virtual call, or calls a
// function whose body is not here, a builtin included (which could call
// back: `__builtin_coro_resume` runs another coroutine's body). The candidate
// make_shared call and the shared_ptr destructor calls on its slot are left
// out: the transform removes them. Every promoted object then takes stack in
// each active call of `func` once, as a local variable would; a deep chain of
// distinct functions that each promote is bounded like a chain of functions
// that each have a local of that size, the precedent LLVM's heap-to-stack
// promotion (the Attributor's) accepts.
bool MakeSharedStackPromoPass::mayRecurse(cir::FuncOp func,
                                          cir::CallOp candidate,
                                          mlir::Value sharedPtrAlloca) {
  llvm::SmallPtrSet<mlir::Operation *, 32> visited;
  llvm::SmallVector<cir::FuncOp, 16> work{func};
  visited.insert(func);
  while (!work.empty()) {
    cir::FuncOp current = work.pop_back_val();
    bool unsafe = false;
    current->walk([&](mlir::Operation *op) {
      if (unsafe)
        return;
      if (!mlir::isa<cir::CallOp, cir::TryCallOp>(op))
        return;
      if (op == candidate.getOperation())
        return;
      cir::FuncOp callee;
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        callee = call.getDirectCallee(*symTable);
        if (callee && call.getNumOperands() == 1 &&
            call.getOperand(0) == sharedPtrAlloca &&
            isSharedPtrDestructor(callee))
          return;
      } else {
        auto tryCall = mlir::cast<cir::TryCallOp>(op);
        callee = tryCall.getDirectCallee(*symTable);
        if (callee && tryCall.getNumOperands() == 1 &&
            tryCall.getOperand(0) == sharedPtrAlloca &&
            isSharedPtrDestructor(callee))
          return;
      }
      if (!callee || callee == func || callee.isDeclaration()) {
        unsafe = true;
        return;
      }
      if (!callee.isDeclaration() && visited.insert(callee).second)
        work.push_back(callee);
    });
    if (unsafe)
      return true;
  }
  return false;
}

// Whether LLVM can remove the promoted shared_ptr's slot, and with it the
// object, from the frame: SROA does so only in a function it optimizes, once
// every call on the slot is inlined. The calls left on the slot are the
// accessors; each needs a body here that may be inlined (`-fno-inline` marks
// every function noinline). The destructors go with the transform.
bool MakeSharedStackPromoPass::slotWillBeRemoved(mlir::Value addr,
                                                 unsigned depth) {
  if (depth > 16)
    return false;
  for (auto &use : addr.getUses()) {
    mlir::Operation *user = use.getOwner();
    if (mlir::isa<cir::BaseClassAddrOp, cir::DerivedClassAddrOp, cir::CastOp,
                  cir::GetMemberOp>(user)) {
      if (!slotWillBeRemoved(user->getResult(0), depth + 1))
        return false;
      continue;
    }
    cir::FuncOp callee;
    if (auto call = mlir::dyn_cast<cir::CallOp>(user))
      callee = call.getDirectCallee(*symTable);
    else if (auto call = mlir::dyn_cast<cir::TryCallOp>(user))
      callee = call.getDirectCallee(*symTable);
    else
      continue;
    if (!callee)
      return false;
    if (isSharedPtrDestructor(callee))
      continue;
    if (callee.isDeclaration() || callee.getOptNone() ||
        callee.getInlineKind() == cir::InlineKind::NoInline)
      return false;
  }
  return true;
}

// T of make_shared<T>, from the callee's AST: its template argument. Null
// when the callee carries no AST or is not a specialization.
static const clang::FunctionDecl *makeSharedDecl(cir::FuncOp func) {
  auto attr =
      mlir::dyn_cast_if_present<cir::ASTFunctionDeclAttr>(func.getAstAttr());
  return attr ? attr.getAst() : nullptr;
}
static clang::QualType makeSharedElementType(const clang::FunctionDecl *fd) {
  const clang::TemplateArgumentList *args =
      fd ? fd->getTemplateSpecializationArgs() : nullptr;
  if (!args || args->size() == 0 ||
      args->get(0).getKind() != clang::TemplateArgument::Type)
    return {};
  return args->get(0).getAsType();
}
// Whether make_shared reads a volatile object for T's constructor: the
// promoted object copies it with plain loads, which may merge or drop the
// reads that the volatile object needs.
static bool readsVolatileArgument(const clang::FunctionDecl *fd) {
  for (const clang::ParmVarDecl *param : fd->parameters()) {
    clang::QualType type = param->getType();
    if (type->isReferenceType())
      type = type->getPointeeType();
    if (type.isVolatileQualified())
      return true;
  }
  return false;
}

// Whether the transform can build the managed object at all, checked before
// the escape analysis so that a refusal names this reason when both apply:
// T from make_shared's template argument, not an array, not read from a
// volatile argument, and a construction that writing bytes models.
bool MakeSharedStackPromoPass::managedTypeIsModeled(cir::CallOp call,
                                                    mlir::Value sharedPtrAlloca,
                                                    cir::StoreOp resultStore) {
  cir::FuncOp makeSharedFunc = call.getDirectCallee(*symTable);
  mlir::Type managedObjType = getManagedTypeFromSharedPtr(sharedPtrAlloca);
  const clang::FunctionDecl *makeSharedAST =
      makeSharedFunc ? makeSharedDecl(makeSharedFunc) : nullptr;
  clang::QualType elementType = makeSharedElementType(makeSharedAST);
  llvm::SmallVector<mlir::Value, 4> ctorArgs;
  for (mlir::Value operand :
       call.getArgOperands().drop_front(resultStore ? 0 : 1))
    ctorArgs.push_back(operand);
  if (managedObjType && !elementType.isNull() && !elementType->isArrayType() &&
      !elementType->isDependentType() && !elementType->isIncompleteType() &&
      !readsVolatileArgument(makeSharedAST) &&
      !makeSharedFunc.getName().contains("allocate_shared") &&
      constructionIsModeled(managedObjType, ctorArgs))
    return true;
  ++NumMSRejectedConstructionNotModeled;
  cir::emitOptimizationRemarkMissed(
      call, "cir-make-shared-stack-promo",
      cir::OptRejectReason::MsConstructionNotModeled,
      "cannot promote, constructing the managed object needs its "
      "constructor or allocator, or it is an array, of unknown type, or "
      "read from a volatile argument");
  return false;
}

// Phase 2: Analysis -- Check if a make_shared result can be promoted to stack.
// We perform a custom escape analysis instead of relying solely on
// PointsToAnalysis::escaped(), because the PTA conservatively treats
// destructor calls and the make_shared call itself as escapes, but we
// know these will be removed during promotion.
//
// The analysis is transitive: when a shared_ptr alloca flows through
// base_class_addr / derived_class_addr / cast operations, we recursively
// check that the resulting pointer also does not escape.
//
// Two calling conventions are handled:
//   (a) sret:     cir.call @make_shared(%alloca, args...)
//   (b) by-value: %r = cir.call @make_shared(args...)
//                 cir.store %r, %alloca
bool MakeSharedStackPromoPass::canPromote(cir::CallOp call,
                                          PointsToAnalysis &pta) {
  // Skip calls that are INSIDE a make_shared / allocate_shared body.
  // Those are implementation details of the standard library, not user
  // call sites that we want to promote.
  auto parentFunc = call->getParentOfType<cir::FuncOp>();
  if (parentFunc && isMakeSharedByName(parentFunc)) {
    ++NumMSRejectedInsideMakeSharedBody;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsInsideMakeSharedBody,
        "call is inside a make_shared/allocate_shared body");
    return false;
  }

  mlir::Value sharedPtrAlloca;
  cir::StoreOp resultStore;
  if (!findDestination(call, sharedPtrAlloca, resultStore))
    return false;

  // The shared_ptr must be a LOCAL alloca.  If it's a function argument
  // (e.g., the sret parameter of a function that returns shared_ptr by
  // value), then the managed object would live on a dead stack frame
  // after the function returns -- a use-after-free.
  if (!sharedPtrAlloca.getDefiningOp() ||
      !mlir::isa<cir::AllocaOp>(sharedPtrAlloca.getDefiningOp())) {
    ++NumMSRejectedNotLocalAlloca;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsNotLocalAlloca,
        "shared_ptr destination is not a local alloca");
    return false;
  }

  if (!managedTypeIsModeled(call, sharedPtrAlloca, resultStore))
    return false;

  llvm::SmallPtrSet<mlir::Value, 8> visited;

  if (!checkUsesAreSafe(sharedPtrAlloca, call, resultStore, visited)) {
    ++NumMSRejectedEscapes;
    cir::emitOptimizationRemarkMissed(call, "cir-make-shared-stack-promo",
                                      cir::OptRejectReason::MsSharedPtrEscapes,
                                      "cannot promote, shared_ptr escapes");
    return false;
  }

  // Reject when the managed type T (or any base) inherits from
  // enable_shared_from_this. A stack-promoted T has no control block, so the
  // implicit __weak_this_ / _M_weak_this member set up by make_shared is
  // never installed; any subsequent T::shared_from_this() (or aliasing
  // shared_ptr construction that walks the control block) dereferences
  // garbage and crashes at runtime. This was the DuckDB SEGV: DuckDB's
  // DatabaseInstance derives from duckdb::enable_shared_from_this and is
  // wrapped via duckdb::shared_ptr(std::shared_ptr<...>) which calls
  // __enable_weak_this(internal.get(), internal.get()), which in turn
  // performs an aliasing-ctor copy that requires a valid control block.
  mlir::Type managedObjTypeForGate =
      getManagedTypeFromSharedPtr(sharedPtrAlloca);
  if (managedObjTypeForGate &&
      managedTypeUsesEnableSharedFromThis(managedObjTypeForGate)) {
    ++NumMSRejectedEnableSharedFromThis;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsEnableSharedFromThis,
        "cannot promote, managed type inherits from enable_shared_from_this "
        "(stack promotion would leave the embedded weak_ptr / control block "
        "uninitialized and crash on shared_from_this())");
    return false;
  }

  return true;
}

// Scan the make_shared function body for a _Znwm (operator new) call and
// return its constant size argument. Returns 0 if not found.
uint64_t
MakeSharedStackPromoPass::getAllocSizeFromMakeShared(cir::FuncOp func) {
  uint64_t allocSize = 0;
  func->walk([&](cir::CallOp innerCall) {
    if (allocSize)
      return;
    auto innerCallee = innerCall.getDirectCallee(*symTable);
    if (!innerCallee)
      return;
    llvm::StringRef name = innerCallee.getName();
    if (name != "_Znwm" && name != "_Znam")
      return;
    // The first argument to operator new is the size.
    if (innerCall.getNumOperands() == 0)
      return;
    auto sizeVal = innerCall.getOperand(0);
    if (auto constOp = sizeVal.getDefiningOp<cir::ConstantOp>()) {
      if (auto intAttr = mlir::dyn_cast<cir::IntAttr>(constOp.getValue()))
        allocSize = intAttr.getUInt();
    }
  });
  return allocSize;
}

// Pure detect/classify step for a single make_shared call site.
//
// Runs every reject check WITHOUT mutating IR, bumping the matching reject
// counter + emitting a missed remark on failure. On success it bumps
// NumMSPromoted, emits the applied remark, fills `plan`, and returns true. The
// applied counter/remark are gated on classification (NOT on whether the
// transform later runs), so evaluate-only reports exactly what a transform run
// would fire on.
//
// The shared_ptr layout check is performed here, BEFORE any IR mutation, so
// that detect and transform form a clean seam (in the old promote() it ran
// after the stack alloca had already been created).
bool MakeSharedStackPromoPass::classifyPromotion(
    cir::CallOp call, MakeSharedPromotionPlan &plan) {
  auto makeSharedFunc = call.getDirectCallee(*symTable);
  if (!makeSharedFunc)
    return false;

  mlir::Value sharedPtrAlloca;
  cir::StoreOp resultStore; // the store of the by-value result (if any)
  if (!findDestination(call, sharedPtrAlloca, resultStore))
    return false;

  // Extract the managed object type from the shared_ptr record type.
  // shared_ptr<T> has structure:
  //   shared_ptr<T> { __shared_ptr<T, ...> { T*, __shared_count { ... } } }
  // The managed type T* is the first member of the innermost record.
  mlir::Type managedObjType = getManagedTypeFromSharedPtr(sharedPtrAlloca);

  if (!managedObjType) {
    // Fallback: try to find it from the make_shared body (bitcast after
    // _Znwm).
    makeSharedFunc->walk([&](cir::CastOp castOp) {
      if (managedObjType)
        return;
      if (castOp.getKind() != cir::CastKind::bitcast)
        return;
      auto srcTy = mlir::dyn_cast<cir::PointerType>(castOp.getSrc().getType());
      auto dstTy = mlir::dyn_cast<cir::PointerType>(castOp.getType());
      if (!srcTy || !dstTy)
        return;
      if (mlir::isa<cir::VoidType>(srcTy.getPointee()) &&
          !mlir::isa<cir::VoidType>(dstTy.getPointee())) {
        managedObjType = dstTy.getPointee();
      }
    });
  }

  if (!managedObjType) {
    ++NumMSRejectedUnknownManagedType;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsUnknownManagedType,
        "cannot determine managed object type");
    return false;
  }

  // Compute allocation size from the managed type.
  uint64_t allocSize = getTypeAllocSize(managedObjType);
  if (allocSize == 0) {
    // Fallback: try to extract from the make_shared body (_Znwm call).
    allocSize = getAllocSizeFromMakeShared(makeSharedFunc);
  }
  if (allocSize == 0) {
    ++NumMSRejectedUnknownSize;
    cir::emitOptimizationRemarkMissed(call, "cir-make-shared-stack-promo",
                                      cir::OptRejectReason::MsUnknownSize,
                                      "cannot determine allocation size");
    return false;
  }

  // Check size threshold.
  if (allocSize > maxPromotionSize) {
    ++NumMSRejectedTooLarge;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo", cir::OptRejectReason::MsTooLarge,
        llvm::Twine("object too large (") + llvm::Twine(allocSize) +
            " bytes, max " + llvm::Twine(maxPromotionSize) + ")");
    return false;
  }

  // Detect the shared_ptr layout and bail if unsupported. This is a pure
  // function of the shared_ptr record type, so it belongs in detect -- hoisted
  // ahead of any IR mutation (the transform re-derives the wrapper unwrap from
  // the same types).
  auto spPtrType = mlir::cast<cir::PointerType>(sharedPtrAlloca.getType());
  auto spRecordType = mlir::cast<cir::RecordType>(spPtrType.getPointee());
  SharedPtrLayout layout = detectSharedPtrLayout(spRecordType, call);
  if (layout == SharedPtrLayout::UNKNOWN) {
    ++NumMSRejectedUnknownLayout;
    cir::emitOptimizationRemarkMissed(call, "cir-make-shared-stack-promo",
                                      cir::OptRejectReason::MsUnknownLayout,
                                      "cannot promote, unsupported layout");
    return false;
  }

  // The arguments to T's constructor: every operand of a by-value call, every
  // operand after the destination otherwise.
  llvm::SmallVector<mlir::Value, 4> ctorArgs;
  for (mlir::Value operand :
       call.getArgOperands().drop_front(resultStore ? 0 : 1))
    ctorArgs.push_back(operand);
  if (!isMakeSharedByName(makeSharedFunc) ||
      makeSharedFunc.getName().contains("allocate_shared") ||
      !constructionIsModeled(managedObjType, ctorArgs)) {
    ++NumMSRejectedConstructionNotModeled;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsConstructionNotModeled,
        "cannot promote, constructing the managed object needs its "
        "constructor or allocator");
    return false;
  }

  // T, its alignment and its size come from make_shared's template argument,
  // never from the shared_ptr's element pointer: for an array T that
  // pointer's type is the element type. make_shared must not read a volatile
  // object for the constructor.
  const clang::FunctionDecl *makeSharedAST = makeSharedDecl(makeSharedFunc);
  clang::QualType elementType = makeSharedElementType(makeSharedAST);
  if (elementType.isNull() || elementType->isArrayType() ||
      elementType->isDependentType() || elementType->isIncompleteType() ||
      readsVolatileArgument(makeSharedAST)) {
    ++NumMSRejectedConstructionNotModeled;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsConstructionNotModeled,
        "cannot promote, the managed type is an array or unknown, or "
        "make_shared reads a volatile argument");
    return false;
  }
  clang::ASTContext &astContext = makeSharedAST->getASTContext();
  uint64_t typeSize = astContext.getTypeSizeInChars(elementType).getQuantity();
  auto parentFunc = call->getParentOfType<cir::FuncOp>();
  uint64_t used = parentFunc ? promotedBytes.lookup(parentFunc) : 0;
  if (typeSize != allocSize || used + typeSize > maxPromotionSize) {
    ++NumMSRejectedTooLarge;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo", cir::OptRejectReason::MsTooLarge,
        llvm::Twine("object too large or of unknown size (") +
            llvm::Twine(typeSize) + " bytes, " + llvm::Twine(used) +
            " already promoted in this function, max " +
            llvm::Twine(maxPromotionSize) + ")");
    return false;
  }

  // A stack object can take more stack than the heap allocation ever held
  // memory: where LLVM keeps the slot for the whole call (-O0, an optnone
  // function, an accessor that cannot be inlined), or in a function that
  // may recurse.
  auto optInfo = mlir::cast_if_present<cir::OptInfoAttr>(
      theModule->getAttr(cir::CIRDialect::getOptInfoAttrName()));
  if (!optInfo || optInfo.getLevel() == 0 || !parentFunc ||
      parentFunc.getOptNone() || !slotWillBeRemoved(sharedPtrAlloca, 0) ||
      mayRecurse(parentFunc, call, sharedPtrAlloca)) {
    ++NumMSRejectedStackGrowth;
    cir::emitOptimizationRemarkMissed(
        call, "cir-make-shared-stack-promo",
        cir::OptRejectReason::MsStackGrowth,
        "cannot promote, the slot would stay on the stack (-O0, optnone, "
        "an accessor that is not inlined) or the function may recurse");
    return false;
  }

  // Applied: gated on classification, not on the transform. This makes the
  // applied count in evaluate-only identical to a transform run.
  ++NumMSPromoted;
  cir::emitOptimizationRemark(call, "cir-make-shared-stack-promo",
                              "promoted to stack allocation");

  plan.call = call;
  plan.sharedPtrAlloca = sharedPtrAlloca;
  plan.resultStore = resultStore;
  plan.managedObjType = managedObjType;
  plan.ctorArgs = std::move(ctorArgs);
  plan.alignment = astContext.getTypeAlignInChars(elementType).getQuantity();
  promotedBytes[parentFunc] = used + typeSize;
  return true;
}

// Pure transform step: perform the stack promotion described by `plan` (already
// validated by classifyPromotion). Mutates IR; emits no remarks and bumps no
// counters.
//
// The caller looks like:
//   %sp = cir.alloca shared_ptr<T>
//   %r = cir.call @make_shared(%args...)
//   cir.store %r, %sp
//   ...use %sp...
//   cir.call @shared_ptr_dtor(%sp)
//
// After promotion it becomes:
//   %sp = cir.alloca shared_ptr<T>
//   %obj = cir.alloca T                    // the managed object, on the stack
//   ...write T's bytes, as constructionIsModeled describes...
//   cir.store zero, %sp                    // no control block
//   cir.store %obj, %sp.ptr
//   ...use %sp...
//   // destructor removed: T is trivially destructible
void MakeSharedStackPromoPass::applyPromotion(
    const MakeSharedPromotionPlan &plan) {
  cir::CallOp call = plan.call;
  mlir::Value sharedPtrAlloca = plan.sharedPtrAlloca;
  cir::StoreOp resultStore = plan.resultStore;
  mlir::Type managedObjType = plan.managedObjType;

  // Classification saw exactly these uses of the result; if anything else
  // uses it now, erasing the call would leave that use without a value.
  if (call.getNumResults() > 0 &&
      !(resultStore && call.getResult().hasOneUse()))
    return;

  auto &ctx = *call->getContext();
  CIRBaseBuilderTy builder(ctx);
  builder.setInsertionPoint(call);

  auto ptrType = cir::PointerType::get(managedObjType);
  auto loc = call.getLoc();

  // Create a stack alloca for the managed object.
  // T's alignment from the AST (classifyPromotion), so that alignas, an
  // over-aligned typedef or __int128 keeps it.
  uint64_t alignBytes = plan.alignment;
  auto alignment = builder.getI64IntegerAttr(alignBytes);
  auto stackAlloc =
      cir::AllocaOp::create(builder, loc, ptrType, managedObjType,
                            /*name=*/"__make_shared_promoted", alignment);

  // Construct T by writing its bytes: zero for value-initialization, else a
  // copy of each argument, which constructionIsModeled has matched to T or
  // to T's fields one for one.
  auto loadArg = [&](mlir::Value arg) -> mlir::Value {
    return cir::LoadOp::create(
        builder, loc, arg, /*isDeref=*/false, /*isVolatile=*/false,
        /*is_nontemporal=*/false, /*alignment=*/mlir::IntegerAttr{},
        /*sync_scope=*/cir::SyncScopeKindAttr{},
        /*mem_order=*/cir::MemOrderAttr{}, /*tbaa=*/{});
  };
  auto storeTo = [&](mlir::Value value, mlir::Value addr) {
    cir::StoreOp::create(builder, loc, value, addr,
                         /*is_volatile=*/false, /*is_nontemporal=*/false,
                         /*alignment=*/mlir::IntegerAttr{},
                         /*sync_scope=*/cir::SyncScopeKindAttr{},
                         /*mem_order=*/cir::MemOrderAttr{}, /*tbaa=*/{});
  };
  if (plan.ctorArgs.empty()) {
    storeTo(builder.getNullValue(managedObjType, loc), stackAlloc);
  } else if (auto recordTy = mlir::dyn_cast<cir::RecordType>(managedObjType)) {
    auto members = recordTy.getMembers();
    for (unsigned i = 0; i < plan.ctorArgs.size(); ++i) {
      auto member = cir::GetMemberOp::create(builder, loc,
                                             cir::PointerType::get(members[i]),
                                             stackAlloc, /*name=*/"", i);
      storeTo(loadArg(plan.ctorArgs[i]), member);
    }
  } else {
    storeTo(loadArg(plan.ctorArgs[0]), stackAlloc);
  }

  // Set up the shared_ptr: no control block, _M_ptr = stackAlloc. An alloca
  // is not zeroed, so the whole shared_ptr is written zero first; its
  // control block pointer stays null, and a shared_ptr member that reads it
  // sees no owner. The layout was validated in classifyPromotion; here we
  // only need the record type to unwrap the wrapper for the _M_ptr store.
  auto spPtrType = mlir::cast<cir::PointerType>(sharedPtrAlloca.getType());
  auto spRecordType = mlir::cast<cir::RecordType>(spPtrType.getPointee());
  storeTo(builder.getNullValue(spRecordType, loc), sharedPtrAlloca);

  // Unwrap the outer shared_ptr<T> wrapper if needed (libstdc++ pattern).
  // This mirrors the unwrapping done in detectSharedPtrLayout.
  auto memberTypes = spRecordType.getMembers();
  mlir::Value targetAlloca = sharedPtrAlloca;
  if (memberTypes.size() == 1) {
    if (auto innerRec = mlir::dyn_cast<cir::RecordType>(memberTypes[0])) {
      llvm::StringRef name = innerRec.getName().getValue();
      if (name.contains("__shared_ptr")) {
        // Get a pointer to the inner __shared_ptr member (index 0).
        auto innerPtrType = cir::PointerType::get(memberTypes[0]);
        targetAlloca = cir::GetMemberOp::create(builder, loc, innerPtrType,
                                                sharedPtrAlloca, "", 0);
        memberTypes = innerRec.getMembers();
      }
    }
  }

  // Get _M_ptr member (index 0) and store the stack object pointer.
  if (memberTypes.size() >= 1) {
    auto mPtrFieldType = cir::PointerType::get(memberTypes[0]);
    auto getMPtr = cir::GetMemberOp::create(builder, loc, mPtrFieldType,
                                            targetAlloca, "_M_ptr", 0);
    // Cast the stack alloca result to the member pointer type if needed.
    mlir::Value storedPtr = stackAlloc;
    if (stackAlloc.getType() != memberTypes[0]) {
      storedPtr = cir::CastOp::create(builder, loc, memberTypes[0],
                                      cir::CastKind::bitcast, stackAlloc);
    }
    cir::StoreOp::create(builder, loc, storedPtr, getMPtr,
                         /*is_volatile=*/false, /*is_nontemporal=*/false,
                         /*alignment=*/mlir::IntegerAttr{},
                         /*sync_scope=*/cir::SyncScopeKindAttr{},
                         /*mem_order=*/cir::MemOrderAttr{}, /*tbaa=*/{});
  }

  // T is trivially destructible: the shared_ptr destructor calls go.
  handleDestructorCalls(sharedPtrAlloca);

  // NOTE: the applied counter (NumMSPromoted) and applied remark are bumped in
  // classifyPromotion, so they fire in evaluate-only too (no transform needed).

  // For by-value return pattern, also erase the store of the result
  // into the alloca (since we're replacing it with direct construction).
  if (resultStore)
    resultStore.erase();

  // Remove the make_shared call.
  call.erase();
}

// Extract the managed type T from a shared_ptr<T> alloca.
//
// The shared_ptr<T> layout in libstdc++ CIR is:
//   shared_ptr<T> { __shared_ptr<T, _S_atomic> { T*, __shared_count { ... } } }
//
// We dig into the nested records to find the first pointer member whose
// pointee is NOT a shared_ptr implementation type.
mlir::Type MakeSharedStackPromoPass::getManagedTypeFromSharedPtr(
    mlir::Value sharedPtrAlloca) {
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(sharedPtrAlloca.getType());
  if (!ptrTy)
    return {};

  // Unwrap layers of single-member record types.
  // shared_ptr<T> -> __shared_ptr<T, ...> -> members
  mlir::Type curType = ptrTy.getPointee();
  for (int depth = 0; depth < 3; ++depth) {
    auto recTy = mlir::dyn_cast<cir::RecordType>(curType);
    if (!recTy)
      return {};

    auto members = recTy.getMembers();
    if (members.empty())
      return {};

    // Check if the first member is a pointer (the managed object pointer).
    if (auto memberPtrTy = mlir::dyn_cast<cir::PointerType>(members[0])) {
      auto pointee = memberPtrTy.getPointee();
      // Verify this is NOT a shared_ptr implementation type by checking
      // if it's a record whose name contains "shared_ptr" or
      // "__shared_count".
      if (auto pointeeRec = mlir::dyn_cast<cir::RecordType>(pointee)) {
        llvm::StringRef name = pointeeRec.getName().getValue();
        if (name.contains("shared_ptr") || name.contains("__shared_count") ||
            name.contains("_Sp_counted")) {
          // This is an implementation pointer, not the managed type.
          // Continue unwrapping.
          curType = members[0];
          continue;
        }
      }
      return pointee;
    }

    // First member is a nested record -- unwrap one more level.
    curType = members[0];
  }

  return {};
}

// Compute the allocation size in bytes for a given CIR type.
// For record types with AST information, we use ASTContext for accuracy.
// For primitive types, we use known sizes.
uint64_t MakeSharedStackPromoPass::getTypeAllocSize(mlir::Type type) {
  // Record types: query the AST.
  if (auto recordTy = mlir::dyn_cast<cir::RecordType>(type)) {
    auto ast = recordTy.getAst();
    if (ast) {
      auto *rawDecl = ast.getRawDecl();
      if (rawDecl->isCompleteDefinition()) {
        auto &astCtx = rawDecl->getASTContext();
        auto &layout = astCtx.getASTRecordLayout(rawDecl);
        return layout.getSize().getQuantity();
      }
    }
  }

  // Integer types: compute from bit width.
  if (auto intTy = mlir::dyn_cast<cir::IntType>(type))
    return (intTy.getWidth() + 7) / 8;

  // Float types.
  if (auto fpTy = mlir::dyn_cast<cir::SingleType>(type))
    return 4;
  if (auto fpTy = mlir::dyn_cast<cir::DoubleType>(type))
    return 8;

  // Pointer types are 8 bytes on 64-bit.
  if (mlir::isa<cir::PointerType>(type))
    return 8;

  return 0; // Unknown type.
}

// Detect whether the managed type T (or any of its base classes) inherits
// from a class named "enable_shared_from_this".
//
// Why this matters for MSSP: any T deriving from enable_shared_from_this
// holds a hidden weak_ptr member (libstdc++: _M_weak_this; libc++ /
// libc++-likes such as DuckDB's vendored shared_ptr: __weak_this_) that is
// initialized by the make_shared / shared_ptr construction path via the
// control block. Stack-promoting make_shared<T> elides both the heap
// allocation AND the control block, leaving that hidden weak_ptr default-
// constructed (or worse, zero-bit-pattern aliased over the wrong slot).
// The first call site that performs T::shared_from_this(), T::weak_from_this(),
// or any wrapper (e.g. duckdb::shared_ptr's converting constructor that
// calls __enable_weak_this) then walks a NULL/garbage control-block pointer
// and crashes with a SEGV at the use-count increment. This is exactly the
// DuckDB benchmark_runner miscompile (DatabaseInstance:
// enable_shared_from_this).
//
// Detection is intentionally name-based ("enable_shared_from_this" anywhere in
// any base-class name): this catches std::enable_shared_from_this (in any
// inline namespace such as std::__1, std::__ndk1, std::__ndk2),
// libc++/libstdc++ internal helper variants like __enable_shared_from_this, AND
// user-vendored look-alikes such as duckdb::enable_shared_from_this. A
// purely-structural member-name check (look for "weak_this") would also work
// but is more fragile across stdlib versions; the class-name signal is a
// stronger invariant: "this type opts into shared_from_this semantics, which
// require a real control block".
bool MakeSharedStackPromoPass::managedTypeUsesEnableSharedFromThis(
    mlir::Type managedObjType) {
  auto recordTy = mlir::dyn_cast<cir::RecordType>(managedObjType);
  if (!recordTy)
    return false;

  auto ast = recordTy.getAst();
  if (!ast)
    return false;

  auto *rawDecl = ast.getRawDecl();
  auto *cxxRD = llvm::dyn_cast<clang::CXXRecordDecl>(rawDecl);
  if (!cxxRD || !cxxRD->isCompleteDefinition() || !cxxRD->hasDefinition())
    return false;

  // The derived type itself is checked first (rare but possible).
  if (cxxRD->getName().contains("enable_shared_from_this"))
    return true;

  // Walk all (transitive) bases. forallBases visits every base class
  // (including indirect / virtual bases) and returns true iff the predicate
  // returns true for every base; we want "any" semantics, so we OR-collect
  // through a captured flag.
  bool found = false;
  cxxRD->forallBases([&](const clang::CXXRecordDecl *base) {
    if (base->getName().contains("enable_shared_from_this")) {
      found = true;
      // We could short-circuit by returning false here (forallBases stops on
      // false), but returning true is just as cheap and keeps the lambda
      // semantics obvious — we are not using the predicate's return value.
    }
    return true;
  });
  return found;
}

// Remove the std::shared_ptr destructor calls on the promoted shared_ptr. The
// managed type is trivially destructible (constructionIsModeled), so nothing
// has to run in their place.
void MakeSharedStackPromoPass::handleDestructorCalls(
    mlir::Value sharedPtrAlloca) {
  llvm::SmallVector<mlir::Operation *, 4> toErase;
  for (auto &use : sharedPtrAlloca.getUses()) {
    mlir::Operation *user = use.getOwner();
    if (auto callOp = mlir::dyn_cast<cir::CallOp>(user)) {
      if (isSharedPtrDestructor(callOp))
        toErase.push_back(callOp);
    } else if (auto tryCallOp = mlir::dyn_cast<cir::TryCallOp>(user)) {
      if (isSharedPtrDestructor(tryCallOp.getDirectCallee(*symTable)))
        toErase.push_back(tryCallOp);
    }
  }
  for (auto *op : toErase)
    op->erase();
}

void MakeSharedStackPromoPass::runOnOperation() {
  mlir::Operation *op = getOperation();

  // Record the current module.
  if (mlir::isa<mlir::ModuleOp>(op))
    theModule = mlir::cast<mlir::ModuleOp>(op);

  // Build a symbol table once for O(1) lookups.
  mlir::SymbolTable symTableStorage(theModule);
  symTable = &symTableStorage;

  // Run the points-to analysis.
  auto &pta = getAnalysis<PointsToAnalysis>();
  reportPointsToBailOut(pta, op, "cir-make-shared-stack-promo");

  // Collect all make_shared call sites and classify them.
  unsigned totalMakeShared = 0;
  unsigned promotable = 0;
  llvm::SmallVector<cir::CallOp> candidates;

  op->walk([&](cir::CallOp call) {
    if (!isMakeShared(call))
      return;

    totalMakeShared++;

    if (canPromote(call, pta)) {
      promotable++;
      candidates.push_back(call);
      cir::emitOptimizationRemarkAnalysis(call, "cir-make-shared-stack-promo",
                                          "promotable to stack allocation");
    }
  });

  if (totalMakeShared > 0) {
    cir::emitOptimizationRemarkAnalysis(
        op, "cir-make-shared-stack-promo",
        llvm::Twine("found ") + llvm::Twine(totalMakeShared) +
            " make_shared call(s), " + llvm::Twine(promotable) + " promotable");
  }

  if (candidates.empty())
    return;

  // Phase 2: detect (classify) then, unless in evaluate-only mode, transform
  // each candidate. classifyPromotion bumps ALL counters (applied + per-reason
  // rejects) and emits the applied/missed remarks WITHOUT mutating IR; only
  // applyPromotion mutates. Under -fclangir-opt-evaluate-only we run classify
  // (so the counts + remarks are identical to a real run) but skip the
  // transform.
  for (auto call : candidates) {
    MakeSharedPromotionPlan plan;
    if (classifyPromotion(call, plan) && !evaluateOnly)
      applyPromotion(plan);
  }
}

std::unique_ptr<mlir::Pass> mlir::createMakeSharedStackPromoPass() {
  return std::make_unique<MakeSharedStackPromoPass>();
}

std::unique_ptr<mlir::Pass>
mlir::createMakeSharedStackPromoPass(bool evaluateOnly) {
  auto pass = std::make_unique<MakeSharedStackPromoPass>();
  pass->setEvaluateOnly(evaluateOnly);
  return std::move(pass);
}

// -fclangir-opt-evaluate-only aggregate contributor.
void cir::collectMakeSharedStackPromoAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-make-shared-stack-promo";
  agg.applied = NumMSPromoted.getValue();
  cir::addOptReject(agg, NumMSRejectedInsideMakeSharedBody,
                    cir::OptRejectReason::MsInsideMakeSharedBody);
  cir::addOptReject(agg, NumMSRejectedResultEscapes,
                    cir::OptRejectReason::MsResultEscapes);
  cir::addOptReject(agg, NumMSRejectedNoAlloca,
                    cir::OptRejectReason::MsNoAlloca);
  cir::addOptReject(agg, NumMSRejectedNotLocalAlloca,
                    cir::OptRejectReason::MsNotLocalAlloca);
  cir::addOptReject(agg, NumMSRejectedEscapes,
                    cir::OptRejectReason::MsSharedPtrEscapes);
  cir::addOptReject(agg, NumMSRejectedMultipleResultUsers,
                    cir::OptRejectReason::MsMultipleResultUsers);
  cir::addOptReject(agg, NumMSRejectedUnknownLayout,
                    cir::OptRejectReason::MsUnknownLayout);
  cir::addOptReject(agg, NumMSRejectedUnknownManagedType,
                    cir::OptRejectReason::MsUnknownManagedType);
  cir::addOptReject(agg, NumMSRejectedUnknownSize,
                    cir::OptRejectReason::MsUnknownSize);
  cir::addOptReject(agg, NumMSRejectedTooLarge,
                    cir::OptRejectReason::MsTooLarge);
  cir::addOptReject(agg, NumMSRejectedEnableSharedFromThis,
                    cir::OptRejectReason::MsEnableSharedFromThis);
  out.push_back(std::move(agg));
}

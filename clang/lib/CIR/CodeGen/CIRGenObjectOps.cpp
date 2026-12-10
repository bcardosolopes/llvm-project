//===- CIRGenObjectOps.cpp - Compiler-managed object lifetimes ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Under -mllvm -cir-object-ops, CIRGen wraps the code that destroys an object
// at the end of its C++ lifetime in a `cir.obj.destroy` operation, which names
// the object and the ownership class of its type. The code inside is the code
// CIRGen emits without the option, and `cir-expand-object-ops` puts it back,
// so the option changes no output by itself.
//
//===----------------------------------------------------------------------===//

#include "CIRGenFunction.h"

#include "mlir/IR/Dominance.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/CIR/ObjectOps.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Support/CommandLine.h"

using namespace clang;
using namespace clang::CIRGen;

static llvm::cl::opt<bool> clObjectOps(
    "cir-object-ops", llvm::cl::init(false), llvm::cl::Hidden,
    llvm::cl::desc("ClangIR: emit the destruction of each object whose "
                   "lifetime C++ scoping ends (automatic variables, "
                   "temporaries) as a cir.obj.destroy operation. The "
                   "operations are expanded back before the first pass that "
                   "does not understand them, so output does not change."));

bool cir::objectOpsEnabled() { return clObjectOps; }

namespace {

/// Ownership classification of C++ types. `Trivial` is internal: it marks a
/// trivially copyable and trivially destructible part, which never gets a
/// destroy operation of its own.
enum class Kind { Trivial, Value, Refcounted, MoveOnly, Custom };

class OwnershipClassifier {
public:
  explicit OwnershipClassifier(const ASTContext &ctx) : ctx(ctx) {}

  Kind classify(QualType type) {
    type = ctx.getBaseElementType(type).getCanonicalType().getUnqualifiedType();
    if (type->isReferenceType())
      return Kind::Custom;
    const auto *rd = type->getAsCXXRecordDecl();
    if (!rd) {
      if (type->isRecordType())
        return type.isTriviallyCopyableType(ctx) ? Kind::Trivial : Kind::Custom;
      return Kind::Trivial;
    }
    rd = rd->getDefinition();
    if (!rd)
      return Kind::Custom;
    if (rd->isTriviallyCopyable() && rd->hasTrivialDestructor())
      return Kind::Trivial;
    // The owner classes of the refcounted families refcount-opt knows, so
    // that a copy of class `refcounted` is the copy that pass looks for.
    if (cir::isRefcountedOwnerClass(rd))
      return Kind::Refcounted;
    // A record can hold itself through a container of itself; such a cycle
    // is never proved to be a value.
    if (!visiting.insert(rd).second)
      return Kind::Custom;
    Kind k = rd->isInStdNamespace() ? classifyStd(rd) : classifyUser(rd);
    visiting.erase(rd);
    return k;
  }

private:
  /// Combines the kinds of the parts of an aggregate.
  static Kind combine(Kind a, Kind b) {
    if (a == Kind::Custom || b == Kind::Custom)
      return Kind::Custom;
    if (a == Kind::Refcounted || b == Kind::Refcounted)
      return Kind::Custom;
    if (a == Kind::MoveOnly || b == Kind::MoveOnly)
      return Kind::MoveOnly;
    if (a == Kind::Value || b == Kind::Value)
      return Kind::Value;
    return Kind::Trivial;
  }

  static bool isStdTemplate(QualType type, llvm::StringRef name) {
    const auto *rd = type.getCanonicalType()->getAsCXXRecordDecl();
    return rd && rd->isInStdNamespace() && rd->getIdentifier() &&
           rd->getName() == name;
  }

  /// The kind of a container or wrapper whose parts are its type template
  /// arguments: value if every part is a value or trivial.
  Kind classifyByArgs(const TemplateArgumentList &args, unsigned first,
                      unsigned count) {
    Kind k = Kind::Value;
    for (unsigned i = first, e = std::min(args.size(), first + count); i < e;
         ++i) {
      const TemplateArgument &arg = args[i];
      if (arg.getKind() == TemplateArgument::Pack) {
        for (const TemplateArgument &p : arg.pack_elements())
          if (p.getKind() == TemplateArgument::Type)
            k = combine(k, classify(p.getAsType()));
        continue;
      }
      if (arg.getKind() == TemplateArgument::Type)
        k = combine(k, classify(arg.getAsType()));
    }
    return k == Kind::Trivial ? Kind::Value : k;
  }

  Kind classifyStd(const CXXRecordDecl *rd) {
    if (!rd->getIdentifier())
      return Kind::Custom;
    llvm::StringRef name = rd->getName();
    const auto *spec = dyn_cast<ClassTemplateSpecializationDecl>(rd);
    if (name == "shared_ptr" || name == "weak_ptr")
      return Kind::Refcounted;
    if (!spec)
      return Kind::Custom;
    const TemplateArgumentList &args = spec->getTemplateArgs();
    auto argType = [&](unsigned i) -> QualType {
      if (i >= args.size() || args[i].getKind() != TemplateArgument::Type)
        return QualType();
      return args[i].getAsType();
    };
    if (name == "unique_ptr") {
      QualType deleter = argType(1);
      return !deleter.isNull() && isStdTemplate(deleter, "default_delete")
                 ? Kind::MoveOnly
                 : Kind::Custom;
    }
    if (name == "basic_string") {
      QualType alloc = argType(2);
      return !alloc.isNull() && isStdTemplate(alloc, "allocator")
                 ? Kind::Value
                 : Kind::Custom;
    }
    if (name == "vector") {
      QualType alloc = argType(1);
      if (alloc.isNull() || !isStdTemplate(alloc, "allocator"))
        return Kind::Custom;
      return classifyByArgs(args, 0, 1);
    }
    if (name == "optional" || name == "pair" || name == "tuple")
      return classifyByArgs(args, 0, args.size());
    if (name == "array")
      return classifyByArgs(args, 0, 1);
    return Kind::Custom;
  }

  Kind classifyUser(const CXXRecordDecl *rd) {
    if (rd->isUnion() || rd->isPolymorphic() || rd->getNumVBases())
      return Kind::Custom;
    for (const CXXConstructorDecl *ctor : rd->ctors())
      if (ctor->isCopyOrMoveConstructor() && ctor->isUserProvided())
        return Kind::Custom;
    for (const CXXMethodDecl *m : rd->methods())
      if ((m->isCopyAssignmentOperator() || m->isMoveAssignmentOperator()) &&
          m->isUserProvided())
        return Kind::Custom;
    if (const CXXDestructorDecl *dtor = rd->getDestructor())
      if (dtor->isUserProvided())
        return Kind::Custom;
    Kind k = Kind::Trivial;
    for (const CXXBaseSpecifier &base : rd->bases())
      k = combine(k, classify(base.getType()));
    for (const FieldDecl *field : rd->fields())
      k = combine(k, classify(field->getType()));
    if (k == Kind::Trivial)
      return Kind::Value;
    return k;
  }

  const ASTContext &ctx;
  llvm::SmallPtrSet<const CXXRecordDecl *, 8> visiting;
};

} // namespace

cir::OwnershipClass cir::classifyOwnership(const ASTContext &ctx,
                                           QualType type) {
  switch (OwnershipClassifier(ctx).classify(type)) {
  case Kind::Value:
    return cir::OwnershipClass::Value;
  case Kind::Refcounted:
    return cir::OwnershipClass::Refcounted;
  case Kind::MoveOnly:
    return cir::OwnershipClass::MoveOnly;
  case Kind::Trivial:
  case Kind::Custom:
    break;
  }
  return cir::OwnershipClass::Custom;
}

/// The complete-object destructor that `body` calls, when the body is that one
/// direct call plus side-effect-free address computations.
static mlir::FlatSymbolRefAttr findDestructorCallee(mlir::Block &body) {
  mlir::FlatSymbolRefAttr callee;
  for (mlir::Operation &op : body) {
    if (mlir::isa<cir::YieldOp>(op))
      continue;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (callee || !call.getCalleeAttr())
        return {};
      callee = call.getCalleeAttr();
      continue;
    }
    if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::ConstantOp>(op))
      continue;
    return {};
  }
  return callee;
}

/// Where code emitted from now on starts: the insertion block and the
/// operation before the insertion point.
static std::pair<mlir::Block *, mlir::Operation *>
emitStart(CIRGenBuilderTy &builder) {
  mlir::Block *block = builder.getInsertionBlock();
  mlir::Block::iterator ip = builder.getInsertionPoint();
  return {block, ip == block->begin() ? nullptr : &*std::prev(ip)};
}

/// Marks what was emitted since `emitStart` returned `block` and `prev` with
/// `markAttr`, the group's [id, operation count] followed by `extra`, and
/// gives the operation defining `addr` the id. The operations must still be
/// in the block they started in; otherwise nothing is marked.
static void markEmitted(CIRGenBuilderTy &builder, mlir::Block *block,
                        mlir::Operation *prev, Address addr,
                        llvm::StringRef markAttr,
                        llvm::ArrayRef<mlir::Attribute> extra) {
  if (!builder.getInsertionBlock() || builder.getInsertionBlock() != block)
    return;
  mlir::Block::iterator end = builder.getInsertionPoint();
  mlir::Block::iterator begin =
      prev ? std::next(prev->getIterator()) : block->begin();
  mlir::Operation *addrOp = addr.getPointer().getDefiningOp();
  if (begin == end || !addrOp || addrOp->getNumResults() != 1)
    return;

  static int64_t nextMarkId = 0;
  int64_t id = ++nextMarkId;
  llvm::SmallVector<mlir::Attribute> fields = {
      builder.getI64IntegerAttr(id),
      builder.getI64IntegerAttr(std::distance(begin, end))};
  fields.append(extra.begin(), extra.end());
  mlir::ArrayAttr mark = builder.getArrayAttr(fields);
  for (mlir::Operation &op : llvm::make_range(begin, end))
    op.setAttr(markAttr, mark);
  llvm::SmallVector<mlir::Attribute> ids;
  if (auto old = addrOp->getAttrOfType<mlir::ArrayAttr>(cir::kObjAddrMarkAttr))
    ids.append(old.begin(), old.end());
  ids.push_back(builder.getI64IntegerAttr(id));
  addrOp->setAttr(cir::kObjAddrMarkAttr, builder.getArrayAttr(ids));
}

void CIRGenFunction::emitObjectDestroy(Address addr, QualType type,
                                       bool isForEH,
                                       llvm::function_ref<void()> emitBody) {
  if (!cir::objectOpsEnabled() || !haveInsertPoint() ||
      getContext().getBaseElementType(type).isDestructedType() !=
          QualType::DK_cxx_destructor) {
    emitBody();
    return;
  }

  // Emit the destruction exactly as without the option and mark what was
  // emitted; cir::wrapObjectOps wraps it once the module is complete, so
  // that no CIRGen decision (cleanup restructuring, hoisting) sees the
  // operation.
  auto [block, prev] = emitStart(builder);
  emitBody();
  bool isArray = getContext().getAsArrayType(type) != nullptr;
  markEmitted(
      builder, block, prev, addr, cir::kObjDestroyMarkAttr,
      {cir::OwnershipClassAttr::get(builder.getContext(),
                                    cir::classifyOwnership(getContext(), type)),
       builder.getBoolAttr(isForEH), builder.getBoolAttr(isArray)});
}

CIRGenFunction::ObjectAggregateInitScope::ObjectAggregateInitScope(
    CIRGenFunction &cgf, Address addr, QualType type)
    : cgf(cgf), addr(addr), type(type) {
  if (!cir::objectOpsEnabled() || !cgf.haveInsertPoint() ||
      cgf.inObjectAggregateInit || !type->isRecordType() ||
      type.isDestructedType() != QualType::DK_cxx_destructor)
    return;
  active = true;
  cgf.inObjectAggregateInit = true;
  std::tie(block, prev) = emitStart(cgf.getBuilder());
}

CIRGenFunction::ObjectAggregateInitScope::~ObjectAggregateInitScope() {
  if (!active)
    return;
  cgf.inObjectAggregateInit = false;
  CIRGenBuilderTy &builder = cgf.getBuilder();
  markEmitted(builder, block, prev, addr, cir::kObjAggregateInitMarkAttr,
              {cir::OwnershipClassAttr::get(
                  builder.getContext(),
                  cir::classifyOwnership(cgf.getContext(), type))});
}

/// Marks `call`, CIRGen's call of the complete-object constructor `d`, for
/// cir::wrapObjectOps.
void CIRGenFunction::markObjectInit(cir::CallOp call,
                                    const CXXConstructorDecl *d) {
  if (!cir::objectOpsEnabled() || !call)
    return;
  cir::ObjInitKind kind = cir::ObjInitKind::Other;
  if (d->isDefaultConstructor())
    kind = cir::ObjInitKind::Default;
  else if (d->isCopyConstructor())
    kind = cir::ObjInitKind::Copy;
  else if (d->isMoveConstructor())
    kind = cir::ObjInitKind::Move;
  QualType type = getContext().getCanonicalTagType(d->getParent());
  mlir::MLIRContext *mlirCtx = builder.getContext();
  call->setAttr(cir::kObjInitMarkAttr,
                builder.getArrayAttr(
                    {cir::OwnershipClassAttr::get(
                         mlirCtx, cir::classifyOwnership(getContext(), type)),
                     cir::ObjInitKindAttr::get(mlirCtx, kind)}));
}

/// Wraps the groups of operations that CIRGen marked with `markAttr`, each
/// in the region operation `create` makes in front of the group from the
/// object's address and the mark. A group is wrapped only when its
/// operations are all still there, in one block, one after the other, define
/// no value used after them, and come after the object's address. Removes
/// every `markAttr`.
static void
wrapGroups(mlir::ModuleOp module, llvm::StringRef markAttr,
           llvm::function_ref<mlir::Operation *(mlir::OpBuilder &, mlir::Value,
                                                mlir::ArrayAttr)>
               create) {
  llvm::DenseMap<int64_t, mlir::Value> addrOf;
  llvm::MapVector<std::pair<int64_t, mlir::Block *>,
                  llvm::SmallVector<mlir::Operation *>>
      groups;
  module.walk([&](mlir::Operation *op) {
    if (auto ids = op->getAttrOfType<mlir::ArrayAttr>(cir::kObjAddrMarkAttr)) {
      if (op->getNumResults() == 1)
        for (mlir::Attribute id : ids)
          addrOf[mlir::cast<mlir::IntegerAttr>(id).getInt()] = op->getResult(0);
    }
    if (auto mark = op->getAttrOfType<mlir::ArrayAttr>(markAttr))
      groups[{mlir::cast<mlir::IntegerAttr>(mark[0]).getInt(), op->getBlock()}]
          .push_back(op);
  });

  mlir::OpBuilder builder(module.getContext());
  llvm::DenseMap<mlir::Operation *, std::unique_ptr<mlir::DominanceInfo>> domOf;
  for (auto &[key, ops] : groups) {
    auto mark = ops.front()->getAttrOfType<mlir::ArrayAttr>(markAttr);
    for (mlir::Operation *op : ops)
      op->removeAttr(markAttr);
    int64_t count = mlir::cast<mlir::IntegerAttr>(mark[1]).getInt();
    if ((int64_t)ops.size() != count)
      continue;
    bool contiguous = true;
    for (size_t k = 1; k < ops.size() && contiguous; ++k)
      contiguous = ops[k - 1]->getNextNode() == ops[k];
    if (!contiguous)
      continue;
    llvm::SmallPtrSet<mlir::Operation *, 8> inGroup(ops.begin(), ops.end());
    bool usedAfter = false;
    for (mlir::Operation *op : ops)
      for (mlir::Value result : op->getResults())
        for (mlir::Operation *user : result.getUsers()) {
          mlir::Operation *top = key.second->findAncestorOpInBlock(*user);
          if (!top || !inGroup.contains(top))
            usedAfter = true;
        }
    auto addrIt = addrOf.find(key.first);
    if (usedAfter || addrIt == addrOf.end())
      continue;
    mlir::Value addr = addrIt->second;
    auto func = ops.front()->getParentOfType<cir::FuncOp>();
    mlir::Operation *addrDef = addr.getDefiningOp();
    if (!func || addrDef->getParentOfType<cir::FuncOp>() != func)
      continue;
    std::unique_ptr<mlir::DominanceInfo> &dom = domOf[func];
    if (!dom)
      dom = std::make_unique<mlir::DominanceInfo>(func);
    if (!dom->properlyDominates(addr, ops.front()))
      continue;

    builder.setInsertionPoint(ops.front());
    mlir::Operation *op = create(builder, addr, mark);
    mlir::Block *body = builder.createBlock(&op->getRegion(0));
    for (mlir::Operation *inner : ops)
      inner->moveBefore(body, body->end());
    builder.setInsertionPointToEnd(body);
    cir::YieldOp::create(builder, ops.back()->getLoc());
    if (auto destroy = mlir::dyn_cast<cir::ObjDestroyOp>(op))
      if (!destroy.getArray())
        if (mlir::FlatSymbolRefAttr callee = findDestructorCallee(*body))
          destroy.setDtorAttr(callee);
  }
}

/// Wraps the member-by-member constructions and then the destructions that
/// CIRGen marked; a destruction inside a construction is wrapped inside its
/// body.
static void wrapObjectGroups(mlir::ModuleOp module) {
  wrapGroups(module, cir::kObjAggregateInitMarkAttr,
             [](mlir::OpBuilder &builder, mlir::Value addr,
                mlir::ArrayAttr mark) -> mlir::Operation * {
               return cir::ObjInitOp::create(
                   builder, addr.getDefiningOp()->getLoc(), addr,
                   mlir::cast<cir::OwnershipClassAttr>(mark[2]),
                   cir::ObjInitKindAttr::get(builder.getContext(),
                                             cir::ObjInitKind::Aggregate),
                   /*source=*/mlir::Value(),
                   /*ctor=*/mlir::FlatSymbolRefAttr());
             });
  wrapGroups(module, cir::kObjDestroyMarkAttr,
             [](mlir::OpBuilder &builder, mlir::Value addr,
                mlir::ArrayAttr mark) -> mlir::Operation * {
               bool isForEH = mlir::cast<mlir::BoolAttr>(mark[3]).getValue();
               bool isArray = mlir::cast<mlir::BoolAttr>(mark[4]).getValue();
               return cir::ObjDestroyOp::create(
                   builder, addr.getDefiningOp()->getLoc(), addr,
                   mlir::cast<cir::OwnershipClassAttr>(mark[2]),
                   /*dtor=*/mlir::FlatSymbolRefAttr(),
                   isForEH ? builder.getUnitAttr() : mlir::UnitAttr(),
                   isArray ? builder.getUnitAttr() : mlir::UnitAttr());
             });
  module.walk(
      [](mlir::Operation *op) { op->removeAttr(cir::kObjAddrMarkAttr); });
}

void cir::wrapObjectOps(mlir::ModuleOp module) {
  wrapObjectGroups(module);
  llvm::SmallVector<cir::CallOp> calls;
  module.walk([&](cir::CallOp call) {
    if (call->hasAttr(kObjInitMarkAttr))
      calls.push_back(call);
  });
  mlir::OpBuilder builder(module.getContext());
  for (cir::CallOp call : calls) {
    auto mark = call->getAttrOfType<mlir::ArrayAttr>(kObjInitMarkAttr);
    call->removeAttr(kObjInitMarkAttr);
    if (!mark || mark.size() != 2 || call.getNumArgOperands() == 0 ||
        call->getNumResults() != 0)
      continue;
    auto ownership = mlir::dyn_cast<cir::OwnershipClassAttr>(mark[0]);
    auto kind = mlir::dyn_cast<cir::ObjInitKindAttr>(mark[1]);
    if (!ownership || !kind)
      continue;
    mlir::Value source;
    if ((kind.getValue() == cir::ObjInitKind::Copy ||
         kind.getValue() == cir::ObjInitKind::Move) &&
        call.getNumArgOperands() >= 2 &&
        mlir::isa<cir::PointerType>(call.getArgOperand(1).getType()))
      source = call.getArgOperand(1);
    builder.setInsertionPoint(call);
    auto op =
        cir::ObjInitOp::create(builder, call.getLoc(), call.getArgOperand(0),
                               ownership, kind, source, call.getCalleeAttr());
    mlir::Block *body = builder.createBlock(&op.getBody());
    call->moveBefore(body, body->end());
    builder.setInsertionPointToEnd(body);
    cir::YieldOp::create(builder, call.getLoc());
  }
}

//===- CIRClassHierarchy.h - The class hierarchy table and its analyses ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The polymorphic classes of a module as data: `cir.class_info` ops, which
// CIRGen emits under -clangir-class-hierarchy, and `cir.vtable.load_virtual_fn`
// call sites, which name the static class and slot of each virtual call.
//
// ClassHierarchy answers the questions devirtualization and virtual function
// elimination ask of that table: which classes derive from a class, what a
// class's address point for one of its bases holds in a slot, and whether the
// module can install a class's vtable in an object at all. receiverClasses
// walks back from a call's object pointer to the storage or new-expression
// that fixes its dynamic type.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIRCLASSHIERARCHY_H
#define CLANG_CIR_DIALECT_IR_CIRCLASSHIERARCHY_H

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"

#include <memory>
#include <optional>
#include <string>

namespace cir {

/// -clangir-class-hierarchy, or a consumer that needs the table: CIRGen emits
/// `cir.class_info` ops and `cir.vtable.load_virtual_fn` call sites.
bool isClassHierarchyEnabled();
/// -clangir-hierarchy-devirt: run class-hierarchy devirtualization.
bool isHierarchyDevirtEnabled();
/// -clangir-hierarchy-vfe: null the dead slots of local classes' vtables.
bool isHierarchyVFEEnabled();
/// The file the compile's hierarchy pass appends its counts to, under
/// -clangir-hierarchy-stats-dir: one per process, or `-` for stderr. Empty
/// without the option.
std::string hierarchyStatsFile();

/// The module attribute that says every unit of the module emitted its table.
inline constexpr llvm::StringLiteral classHierarchyAttrName =
    "cir.class_hierarchy";
/// The attribute on a new-expression's result: it designates a complete
/// object of the named `cir.class_info`.
inline constexpr llvm::StringLiteral dynamicTypeAttrName = "cir.dynamic_type";
/// The attribute on a method's definition naming its class: the method's
/// `this` points to an object of that class or of a class derived from it.
inline constexpr llvm::StringLiteral thisClassAttrName = "cir.this_class";
/// The prefix of a `cir.class_info` symbol.
inline constexpr llvm::StringLiteral classInfoSymbolPrefix = "class:";

/// Puts the module in the form CIRGen emits without the class hierarchy:
/// expands each `cir.vtable.load_virtual_fn` into the vtable slot load it
/// stands for, erases the `cir.class_info` ops and drops the hierarchy's
/// attributes. Locations are kept. Does nothing on a module without them.
void expandClassHierarchy(mlir::ModuleOp module);

/// One possible dynamic type of a call's object: the complete class, and
/// whether the object may be under construction or destruction when the call
/// runs (a global, member or array element reached by another path than the
/// constructor's `this`), so that a base class's vtable may be installed.
enum class ReceiverSource {
  Local,   // A local variable or temporary of class type.
  New,     // A new-expression's result.
  Storage, // A global, a member or an array element of class type.
  This,    // The `this` of a method of the class: the class or a subclass.
  Final,   // A typed pointer/reference or cast to a `final` class (no bitcast).
};

struct ReceiverClass {
  ClassInfoOp cls;
  bool phased = false;
  ReceiverSource source = ReceiverSource::Local;
  /// The object's class is `cls` or any class derived from it.
  bool anySubclass = false;
  /// The walk reached the source through a parameter of a function whose
  /// callers are all in the module.
  bool interprocedural = false;
  bool operator==(const ReceiverClass &o) const {
    return cls == o.cls && phased == o.phased && anySubclass == o.anySubclass;
  }
};

/// Why the walk from a call's object pointer stopped without a class.
enum class ReceiverStop {
  None,
  Parameter, // A function argument.
  Call,      // A call's result.
  Memory,    // A load from memory the walk does not follow.
  Other,     // Any other value.
  NoClass,   // Storage of a type the table does not describe.
  Limit,     // The walk's depth limit.
};

class ClassHierarchy {
public:
  explicit ClassHierarchy(mlir::ModuleOp module);

  mlir::ModuleOp getModule() const { return module; }
  bool empty() const { return classes.empty(); }
  llvm::ArrayRef<ClassInfoOp> getClasses() const { return classes; }

  ClassInfoOp lookup(llvm::StringRef symbol) const {
    return bySymbol.lookup(symbol);
  }
  ClassInfoOp lookup(mlir::FlatSymbolRefAttr symbol) const {
    return symbol ? lookup(symbol.getValue()) : ClassInfoOp();
  }
  /// The class whose record type is `type`, if one.
  ClassInfoOp lookupByRecord(mlir::Type type) const {
    return byRecord.lookup(type);
  }

  /// Every class `cls` is or derives from, through any base edge.
  llvm::ArrayRef<ClassInfoOp> basesOrSelf(ClassInfoOp cls);
  /// Every class that is or derives from `cls`.
  llvm::ArrayRef<ClassInfoOp> derivedOrSelf(ClassInfoOp cls);
  /// Whether `derived` is or derives from `base`.
  bool isDerivedOrSelf(ClassInfoOp derived, ClassInfoOp base);
  /// Whether `cls` or a class it derives from has a virtual base.
  bool hasVirtualBaseInChain(ClassInfoOp cls);

  /// The address points of `cls`'s vtable group that serve its `base`
  /// subobjects (one per subobject; empty if `base` is not a base).
  llvm::SmallVector<VTableAddressPointAttr, 1>
  addressPointsFor(ClassInfoOp cls, ClassInfoOp base) const;

  /// The number of function slots a call through `cls` can index: the slots
  /// of its own address point.
  std::optional<unsigned> slotCount(ClassInfoOp cls) const;

  /// Whether code or a constant initializer in the module references `cls`'s
  /// vtable, so that an object can have it installed. The table itself, the
  /// vtable's own initializer and the vtable's alias do not count.
  bool mayBeInstalled(ClassInfoOp cls);

  /// The classes whose vtable an object of complete class `complete` can
  /// have installed while a virtual call through a `base` pointer runs: the
  /// complete class, and, when `phased`, each class on the path from `base`
  /// to it (their constructors and destructors install their own vtables).
  /// Empty when the path crosses a virtual base.
  llvm::SmallVector<ClassInfoOp>
  dispatchClasses(ClassInfoOp base, ClassInfoOp complete, bool phased);

  /// The possible dynamic types of the object `object` points to, or nothing
  /// if the walk back from it stops (with the reason in `stop`).
  std::optional<llvm::SmallVector<ReceiverClass, 2>>
  receiverClasses(mlir::Value object, ReceiverStop *stop = nullptr);

  /// The object pointer whose vtable pointer `vptr` is: the operand of the
  /// `cir.vtable.get_vptr` its load reads, or null.
  static mlir::Value objectOfVPtr(mlir::Value vptr);

  /// The direct calls of `fn` when they are all its uses: `fn` has local
  /// linkage and nothing takes its address. Null otherwise.
  const llvm::SmallVector<mlir::Operation *> *knownCallers(cir::FuncOp fn);

private:
  mlir::ModuleOp module;
  // Built once: a lookup by name through the module is linear in its size.
  mlir::SymbolTable symbols;
  llvm::SmallVector<ClassInfoOp> classes;
  llvm::StringMap<ClassInfoOp> bySymbol;
  llvm::DenseMap<mlir::Type, ClassInfoOp> byRecord;
  llvm::DenseMap<mlir::Operation *, llvm::SmallVector<ClassInfoOp>> bases;
  llvm::DenseMap<mlir::Operation *, llvm::SmallVector<ClassInfoOp>> derived;
  llvm::DenseMap<mlir::Operation *,
                 std::unique_ptr<llvm::SmallVector<ClassInfoOp>>>
      basesCache;
  bool derivedComputed = false;
  std::optional<llvm::StringSet<>> referencedSymbols;
  llvm::DenseMap<mlir::Value,
                 std::optional<llvm::SmallVector<ReceiverClass, 2>>>
      receiverCache;

  std::optional<
      llvm::DenseMap<mlir::Operation *, llvm::SmallVector<mlir::Operation *>>>
      directCallers;
  llvm::StringSet<> addressTaken;
  void computeCallers();
  void computeDerived();
  bool walk(mlir::Value value, unsigned depth, bool sawBitcast,
            llvm::DenseSet<mlir::Value> visited[2],
            llvm::SmallVectorImpl<ReceiverClass> &out, ReceiverStop &stop);
  bool walkParameter(mlir::BlockArgument arg, unsigned depth, bool sawBitcast,
                     llvm::DenseSet<mlir::Value> visited[2],
                     llvm::SmallVectorImpl<ReceiverClass> &out,
                     ReceiverStop &stop);
  bool addStorage(mlir::Type type, bool phased, ReceiverSource source,
                  llvm::SmallVectorImpl<ReceiverClass> &out,
                  ReceiverStop &stop);
};

} // namespace cir

#endif // CLANG_CIR_DIALECT_IR_CIRCLASSHIERARCHY_H

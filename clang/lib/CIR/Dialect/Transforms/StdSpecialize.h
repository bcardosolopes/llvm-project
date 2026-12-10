//===- StdSpecialize.h - Clones of callees under facts about parameters ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A memoized engine that clones a callee under facts that hold, on entry, of
// the objects its parameters point to, lets each fact kind rewrite the clone,
// forwards facts into inner calls (recursively, to a bounded depth), and
// simplifies what became dead. The call site is then pointed at the clone.
//
// Two kinds live in this layer: a std::string known to be in its inline
// buffer ("short": libc++'s __is_long() folds to false) and a std::vector
// known to have room for one more element ("spare_capacity": the growth path
// of push_back/emplace_back is dropped). The class hierarchy work registers a
// third ("dyn_type") through the same interface.
//
// Clones are internal and carry no comdat: a clone is specialized to a fact
// proven at one call site, and a shared comdat group would let the linker
// keep another translation unit's body for it.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDSPECIALIZE_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDSPECIALIZE_H

#include "StdQueries.h"

#include "mlir/IR/BuiltinOps.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include <functional>
#include <map>
#include <string>

namespace cir::stdlib {

/// A fact about the object parameter `param` points to, on entry.
struct ParamFact {
  unsigned param = 0;
  mlir::StringAttr kind;
  mlir::Attribute payload;
};

class FactSpecializer;

/// What a fact kind sees while it rewrites one clone.
class SpecializeContext {
public:
  SpecializeContext(FactSpecializer &specializer, cir::FuncOp clone,
                    unsigned depth, bool objectsEscaped);

  cir::FuncOp getClone() const { return clone; }
  unsigned getDepth() const { return depth; }
  /// Whether the facts' objects may be reachable from memory unknown code
  /// can see (decides whether unrelated calls count as writes). The walk
  /// follows pointers into an object only through values and the clone's own
  /// local slots: a clone that stores such a pointer anywhere else (a global,
  /// another parameter's object, its return slot) needs `objectsEscaped`.
  bool objectsEscaped() const { return escaped; }
  FactSpecializer &getSpecializer() { return specializer; }
  mlir::SymbolTableCollection &getSymbols();

  /// The parameter whose object `v` points to (the object itself, not a
  /// member of it): through the parameter's spill slot and pointer casts.
  std::optional<unsigned> traceToParam(mlir::Value v);

  /// Every value that may point into the object of parameter `param`:
  /// projections, casts, values reloaded from local slots (or their members
  /// and elements) holding such a pointer, values yielded from regions or
  /// passed to block arguments, pointer or record results of calls that take
  /// one or the address of such a slot, integers converted from such a
  /// pointer and integer arithmetic on them, and every integer cast to a
  /// pointer.
  const llvm::DenseSet<mlir::Value> &getDerived(unsigned param);

  /// Operations that may write the object of parameter `param`: stores and
  /// copies into it, calls that are not write-free and receive a pointer
  /// into it or the address of a local slot holding one, and, when the
  /// objects may have escaped, any call that is not write-free. For a
  /// constructor, writes through an address computed from `this` by
  /// projections alone never reach the object of another parameter.
  llvm::ArrayRef<mlir::Operation *> getWriters(unsigned param);

  /// True when no writer of `param` can execute before `op`: every writer
  /// comes after `op` in program order, and no loop and no span between a
  /// backward jump and its target holds both. `op` itself is such a writer
  /// when a loop or a backward jump can run it again.
  bool noWriterBefore(unsigned param, mlir::Operation *op);

  WriteFreeCache &getWriteFreeCache();

  /// Clear cached Value/Operation* maps after erasing IR from `clone`.
  void invalidateCaches() {
    derived.clear();
    holders.clear();
    writers.clear();
  }

private:
  FactSpecializer &specializer;
  cir::FuncOp clone;
  unsigned depth;
  bool escaped;
  /// Does `addr` point into a local slot holding a value derived from
  /// `param` (getDerived(param) must have run)?
  bool isHolderAddr(unsigned param, mlir::Value addr);

  // Node-based maps: a reference one lookup returned stays valid while
  // another parameter's entry is added.
  std::map<unsigned, llvm::DenseSet<mlir::Value>> derived;
  std::map<unsigned, llvm::DenseSet<mlir::Operation *>> holders;
  llvm::DenseMap<unsigned, llvm::SmallVector<mlir::Operation *>> writers;
};

struct FactKind {
  std::string name;
  /// Rewrite the clone given the facts of this kind. Return true if anything
  /// changed.
  std::function<bool(cir::FuncOp clone, llvm::ArrayRef<ParamFact> facts,
                     SpecializeContext &ctx)>
      apply;
  /// May `fact` be forwarded to operand `operand` of the inner call `inner`
  /// (whose operand points to the fact's object)?
  std::function<bool(cir::CallOp inner, unsigned operand, const ParamFact &fact,
                     SpecializeContext &ctx)>
      forward;
};

struct SpecializeBudget {
  unsigned perModule = 512;
  unsigned perCallee = 8;
  unsigned depth = 4;
  /// Forward facts into direct calls to user functions defined in the module
  /// (not only into library members). Off by default: such a clone keeps
  /// the original alive when the helper has other callers, which grows code.
  bool forwardIntoUserCallees = false;
};

class FactSpecializer {
public:
  FactSpecializer(mlir::ModuleOp module, mlir::SymbolTableCollection &symbols,
                  SpecializeBudget budget = {})
      : module(module), symbols(symbols), budget(budget) {}

  void registerKind(FactKind kind);

  /// The memoized clone of `callee` under `facts`, or null: budget spent, no
  /// body, or nothing to rewrite. `objectsEscaped` is part of the key.
  cir::FuncOp getOrCreate(cir::FuncOp callee, llvm::ArrayRef<ParamFact> facts,
                          bool objectsEscaped, unsigned depth = 0);

  /// Point `call` at the clone; false when there is none.
  bool specializeCall(cir::CallOp call, llvm::ArrayRef<ParamFact> facts,
                      bool objectsEscaped);

  /// Erase clones that ended up with no callers.
  void eraseUnusedClones();

  unsigned getNumClones() const { return numClones; }
  /// Every clone made so far, in creation order (erased ones included until
  /// eraseUnusedClones runs).
  llvm::ArrayRef<cir::FuncOp> getClones() const { return clones; }
  mlir::SymbolTableCollection &getSymbols() { return symbols; }
  const SpecializeBudget &getBudget() const { return budget; }
  WriteFreeCache &getWriteFreeCache() { return writeFreeCache; }
  const FactKind *lookupKind(mlir::StringAttr name) const;

private:
  mlir::ModuleOp module;
  mlir::SymbolTableCollection &symbols;
  SpecializeBudget budget;
  llvm::SmallVector<FactKind> kinds;
  std::map<std::string, cir::FuncOp> memo;
  llvm::DenseMap<mlir::Operation *, unsigned> clonesPerCallee;
  llvm::SmallVector<cir::FuncOp> clones;
  unsigned numClones = 0;
  WriteFreeCache writeFreeCache;
};

/// The fact kinds of this layer. With SpecializeBudget::forwardIntoUserCallees,
/// "short" and "literal" also forward into direct calls to functions defined
/// in the module that receive the object before any writer of it.
FactKind makeShortStringKind();
/// A std::string whose contents are the payload (a StringAttr, no NUL):
/// size() and empty() fold to constants, and == against a C string literal
/// folds to true or false.
FactKind makeLiteralStringKind();
FactKind makeSpareCapacityKind();

/// Fold constant-condition cir.if / cir.ternary in `fn` and erase what
/// became dead. Returns true if anything changed.
bool simplifyConstantBranches(cir::FuncOp fn);

/// True when `fn` has no effect a caller can observe: no writes outside its
/// own locals, no unknown calls, no traps (see isWriteFreeFunction) and it
/// returns nothing.
bool isEffectFreeVoidFunction(cir::FuncOp fn,
                              mlir::SymbolTableCollection &symbols,
                              WriteFreeCache &cache);

/// True when deleting a call of the destructor `fn` changes nothing a program
/// can observe: it returns nothing, and it touches only its own locals and the
/// object it destroys (touchesOnlyLocalsAndObject). Only for destructor calls.
bool isEffectFreeDestructor(cir::FuncOp fn,
                            mlir::SymbolTableCollection &symbols);

} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDSPECIALIZE_H

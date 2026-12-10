//===- LoopAnalysis.h - Structured-loop facts from C++ semantics ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The shared analysis of the loop pass. For a `cir.for` it recognizes the
// iteration space (a counted local integer, or pointer-like iterators over a
// contiguous range), the memory each access touches as a base object plus a
// byte offset affine in the induction variables of the enclosing nest, and
// the loop's effects. Every transform reads these facts; none of them
// re-matches loads and stores.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_LOOPANALYSIS_H
#define CLANG_CIR_DIALECT_TRANSFORMS_LOOPANALYSIS_H

#include "LoopContainerAdapter.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallVector.h"
#include <optional>

namespace cir {
namespace loopopt {

/// A volatile or atomic load or store, which the analysis treats as an
/// access it cannot see into: neither an induction variable's traffic nor a
/// plain local's.
inline bool isVolatileOrAtomic(cir::LoadOp ld) {
  return ld.getIsVolatile() || ld.getMemOrder();
}
inline bool isVolatileOrAtomic(cir::StoreOp st) {
  return st.getIsVolatile() || st.getMemOrder();
}

/// True when `op` is a pure, deterministic, non-convergent, non-trapping,
/// register-only `cir.call_llvm_intrinsic` with `>= 1` result and zero pointer
/// operands or results.
bool isPureLLVMIntrinsic(mlir::Operation *op);

/// Why a loop was not recognized; the census counts these.
enum class Reject {
  None,
  MultiBlockBody,
  Break,
  Continue,
  Return,
  Goto,
  StepShape,
  CondShape,
  CondSideEffects,
  IVEscapes,
  IVWrittenInLoop,
  IVUsedAfterLoop,
  CountDown,
  NonUnitPointerStep,
  UnsupportedCompare,
  BoundNotInvariant,
  BoundContainerMayChange,
  UnknownIterator,
};

llvm::StringRef rejectName(Reject r);

enum class LoopKind {
  /// `for (T i = lb; i < ub; i += step)` over a local integer.
  Counted,
  /// A range-for or iterator loop whose iterators are pointers or libc++'s
  /// pointer wrapper iterator: `for (p = b; p != e; ++p)`.
  PointerRange,
};

/// An integer expression `sum(coeff * iv) + constant + symCoeff * symbol`,
/// where each iv is the induction variable of a loop of the nest and the
/// symbol is one loop-invariant value.
struct Affine {
  bool valid = false;
  llvm::SmallVector<std::pair<mlir::Operation *, int64_t>, 2> terms;
  int64_t constant = 0;
  mlir::Value symbol;
  int64_t symbolCoeff = 0;

  static Affine invalid() { return Affine(); }
  static Affine constantOf(int64_t c) {
    Affine a;
    a.valid = true;
    a.constant = c;
    return a;
  }
  int64_t coeffOf(mlir::Operation *loop) const;
  bool sameSymbolic(const Affine &o) const {
    return symbol == o.symbol && symbolCoeff == o.symbolCoeff;
  }
  bool dependsOnAnyLoop() const;
};

Affine add(const Affine &a, const Affine &b, int64_t bScale = 1);
Affine scale(const Affine &a, int64_t s);

/// Where an address points.
enum class BaseKind {
  /// A local (`cir.alloca`): root is the alloca result.
  Local,
  /// A global variable: root is null, `global` names it.
  Global,
  /// The heap buffer a container owns (vector, string): root is the
  /// container object's address.
  ContainerBuffer,
  /// A pointer value the loop does not change (an argument, a pointer loaded
  /// from a local that the loop does not write): root is that value or the
  /// local it is loaded from.
  Pointer,
  Unknown,
};

struct Address {
  BaseKind kind = BaseKind::Unknown;
  mlir::Value root;
  mlir::StringAttr global;
  ContainerFamily family = ContainerFamily::Vector;
  /// The container object, decomposed, for ContainerBuffer.
  std::shared_ptr<Address> object;
  /// For ContainerBuffer: the element type.
  mlir::Type elementType;
  /// The address names a member of a record object other than a container
  /// (a field of `*this`, of a local struct ...): that record type.
  mlir::Type memberOf;
  /// Byte offset from the base.
  Affine offset;
  /// The subscripts into arrays of known extent on the way to the address
  /// (`cir.get_element` on a `!cir.array<T x extent>`), outermost first. C++
  /// requires each to stay in [0, extent) when the address is accessed.
  struct Subscript {
    Affine index;
    uint64_t extent;
  };
  std::vector<Subscript> subscripts;

  bool sameBase(const Address &o) const;
};

/// Two buffers that containers own exclusively: either one container's
/// (when the objects are the same) or disjoint. A dependence test that holds
/// for one shared base holds for both.
bool sameOrDisjointBuffers(const Address &x, const Address &y);

struct Access {
  mlir::Operation *op = nullptr;
  Address addr;
  int64_t size = 0;
  /// The type read or written.
  mlir::Type type;
  bool write = false;
  /// The access is to a local declared inside the loop's own body, so each
  /// iteration has its own copy.
  bool iterationPrivate = false;
  /// A probe for a container object's header bytes.
  bool isContainerHeader = false;
};

/// Everything a loop does to memory.
struct LoopEffects {
  llvm::SmallVector<Access> accesses;
  /// Container objects whose header the loop reads through a classified const
  /// member call (size, begin, operator[] ...).
  llvm::SmallVector<Address> headerReads;
  /// A call the analysis cannot see into, or an operation with unknown
  /// memory effects.
  bool unknownCall = false;
  bool unknownRead = false;
  bool mayThrow = false;
  unsigned numCalls = 0;
  unsigned numUnknownCalls = 0;
  /// Calls to callees whose bodies touch only their own locals (see
  /// CalleeFacts); not counted in numCalls.
  unsigned numFactCalls = 0;
};

/// Facts read from the bodies of small callees in one module. A callee
/// whose body loads and stores only its own locals, with no call, makes a
/// call that reads and writes nothing of the caller's; when it returns a
/// pointer computed from its arguments by member, element and pointer
/// steps, the analysis decomposes the call's result like that address.
/// The callee must run the body the module holds: no weak, linkonce_any,
/// extern_weak or common definition, and an external one must be dso_local
/// or hidden.
struct CalleeFacts {
  mlir::SymbolTableCollection tables;
  llvm::DenseMap<mlir::Operation *, bool> memoryFree;
};

struct LoopShape {
  cir::ForOp loop;
  LoopKind kind = LoopKind::Counted;

  /// Counted: the induction variable; PointerRange: the begin iterator.
  cir::AllocaOp ivAlloca;
  /// The store of the start value, before the loop in the same block.
  cir::StoreOp initStore;

  // Counted.
  cir::IntType ivType;
  mlir::Value lowerBound;
  /// The exclusive upper bound when `boundOps` is empty; otherwise the
  /// value they compute, read inside the condition.
  mlir::Value upperBound;
  bool inclusive = false;
  /// The condition is `i != n`.
  bool notEqual = false;
  /// The condition compares the induction variable widened to the bound's
  /// type (`(size_t)i < n`); the bound converts to the IV type for raising.
  bool narrowBound = false;
  int64_t step = 1;
  /// The condition-region operations that compute the bound, in order; all
  /// loop-invariant, so they can move before the loop.
  llvm::SmallVector<mlir::Operation *> boundOps;

  // PointerRange.
  cir::AllocaOp endAlloca;
  cir::StoreOp endStore;
  bool wrapIter = false;
  cir::PointerType elementPtrType;

  /// The container a range covers, or whose `size()` bounds a counted loop.
  std::optional<Address> container;
  /// The container call that produced the bound (counted: size(); range:
  /// end()).
  std::optional<ContainerCall> boundCall;

  std::optional<int64_t> constTripCount;

  /// The loop leaves early (break, return), skips to the next iteration
  /// (continue) or its counter is read after it. Transforms that edit the
  /// loop in place accept it; transforms that raise it to scf.for do not.
  bool inPlaceOnly = false;

  /// Operations inside the loop that read the induction variable or the
  /// iterator: loads of `ivAlloca`, `load deref` of the begin iterator, and
  /// the wrapper's deref calls.
  llvm::SmallVector<mlir::Operation *> ivReads;
};

/// The number of iterations of a counted loop as one SSA value, when the
/// loop runs from 0 by 1 to an exclusive bound: that bound. The value is
/// defined before the loop or in its condition, and is invariant in it.
std::optional<mlir::Value> tripCountValue(const LoopShape &s);

/// A recognized loop's trip count as seen at its entry, for passes that
/// reason about a loop from outside it, such as a capacity proof.
struct EntryTrip {
  /// A constant trip count.
  std::optional<int64_t> constant;
  /// A value equal to the trip count: the exclusive bound of a counted loop
  /// from 0 by 1. It is invariant in the loop; when `boundInCondition`, it is
  /// computed in the condition (by `LoopShape::boundOps`), not before it.
  mlir::Value value;
  bool boundInCondition = false;
  /// The loop runs once per element of this container: a range over it, or
  /// a counted loop from 0 to its size().
  std::optional<Address> sizeOf;
};
EntryTrip entryTrip(const LoopShape &s);

/// A vector that the loop body grows by exactly one element per iteration.
struct AppendPerIteration {
  /// The vector object, decomposed; it does not change in the loop.
  Address object;
  /// The push_back or emplace_back call, in the body.
  cir::CallOp call;
};

/// Per-function analysis state.
class LoopAnalysis {
public:
  /// `objectModel`: also use that a vector of scalars wider than a byte
  /// holds no record object. C++ guarantees it, but code built without
  /// strict aliasing may use such a vector as raw storage.
  LoopAnalysis(cir::FuncOp func, const mlir::DataLayout &dl,
               bool objectModel = false)
      : func(func), dl(dl), objectModel(objectModel), dom(func) {}

  /// Recognize `loop`; on failure returns the reason.
  std::optional<LoopShape> recognize(cir::ForOp loop, Reject &why);
  /// Recognize every cir.for of the function, outer loops first.
  void
  recognizeAll(llvm::DenseMap<mlir::Operation *, Reject> *rejects = nullptr);

  /// The vectors whose push_back or emplace_back the body of `s` calls
  /// exactly once per iteration: one call on that vector in the whole body,
  /// outside any if, switch, ternary, nested loop or catch handler, in a
  /// loop with no break, return or continue. The vector object does not
  /// change in the loop. Set `allowInPlace` before recognizing to include
  /// loops such as `for (int i ...) v.push_back(i)`, whose counter's address
  /// the call reads.
  llvm::SmallVector<AppendPerIteration> appendsPerIteration(const LoopShape &s);

  /// Decompose an address used inside the loop nest whose loops are known.
  Address decompose(mlir::Value ptr);
  /// The callee facts of the running pass, or null: no callee is read.
  static thread_local CalleeFacts *calleeFacts;
  /// The callee of `call` when calleeFacts says it touches only its own
  /// locals; null otherwise.
  cir::FuncOp memoryFreeCallee(cir::CallOp call);
  /// The address a memory-free callee returns, in the caller's terms.
  std::optional<Address> decomposeCall(cir::CallOp call);
  /// The integer value as an affine form in the known loops' IVs.
  Affine affineOf(mlir::Value v);

  /// Effects of `loop`'s three regions, for the known shapes of the loops
  /// nested in it.
  LoopEffects effectsOf(cir::ForOp loop);

  /// True if `alloca`'s address never leaves the function: every use is a
  /// load, a store to it, address arithmetic leading to those, a lifetime
  /// marker, or a classified container call on it.
  bool isNonEscapingLocal(mlir::Value alloca);

  bool mayAlias(const Access &a, const Access &b);
  /// True if the memory `a` names may change while `loop` runs.
  bool mayBeWritten(const Address &a, int64_t size, const LoopEffects &eff,
                    cir::ForOp loop, bool isHeader = false);
  /// True if `load` may read a different value while `loop` runs.
  bool loadMayChange(cir::LoadOp load, const LoopEffects &eff, cir::ForOp loop);
  /// True if `addr` names a member of a container object (its header).
  bool isContainerHeaderAddress(mlir::Value addr);
  /// True if the container whose object is `object` keeps its size and
  /// data() while `loop` runs: its header bytes are not written, and either
  /// it is a local whose address does not escape or the loop has no call the
  /// analysis cannot see into.
  bool containerHeaderInvariant(const Address &object, const LoopEffects &eff,
                                cir::ForOp loop);
  /// True if two container objects own distinct element storage.
  bool ownDistinctBuffers(const Address &a, const Address &b);

  /// True if `v`, used inside `loop`, has the same value in every iteration;
  /// when it is computed inside the loop's condition, the operations to move
  /// are appended to `toHoist` in order.
  bool isInvariant(mlir::Value v, cir::ForOp loop, const LoopEffects &eff,
                   llvm::SmallVectorImpl<mlir::Operation *> &toHoist,
                   Reject &why);

  /// Also recognize loops that only in-place transforms may change: see
  /// LoopShape::inPlaceOnly.
  bool allowInPlace = false;

  /// The shapes recognized so far, by loop.
  llvm::MapVector<mlir::Operation *, LoopShape> shapes;

  uint64_t typeSize(mlir::Type t);
  const mlir::DataLayout &getDataLayout() const { return dl; }
  bool isNoThrowContainerCallBody(cir::FuncOp fn, unsigned depth = 0);
  bool isNoThrowContainerCall(cir::CallOp call);

private:
  bool recognizeCounted(cir::ForOp loop, LoopShape &s, Reject &why);
  bool recognizePointerRange(cir::ForOp loop, LoopShape &s, Reject &why);
  bool checkControlFlow(cir::ForOp loop, Reject &why);
  void computeConstTripCount(LoopShape &s);
  const LoopShape *shapeReading(mlir::Operation *op, mlir::Value &iterAlloca);
  /// The value a pointer local holds at `load`, when the local is written
  /// exactly once and that store dominates the load.
  mlir::Value singleStoredValue(cir::LoadOp load);
  /// Where a container call's element addresses start.
  Address elementBaseOf(const ContainerCall &cc);

  cir::FuncOp func;
  const mlir::DataLayout &dl;
  bool objectModel = false;
  mlir::DominanceInfo dom;
  mlir::SymbolTableCollection symbolTable;
  llvm::DenseMap<mlir::Value, bool> escapeCache;
  llvm::DenseMap<mlir::Operation *, bool> noThrowCache;
};

/// The loops of a function in nests: what interchange, collapse and the
/// parallel fact read.
struct LoopNestNode {
  cir::ForOp loop;
  LoopNestNode *parent = nullptr;
  llvm::SmallVector<LoopNestNode *> children;
  unsigned depth = 0;
  /// The body holds only the inner loop plus scopes, lifetime markers,
  /// locals and constants.
  bool perfect = false;
  bool recognized = false;
};

/// True when `op` carries `nnan` or `ninf` fast-math flags (either via a
/// typed `FastMathFlags` attribute or `"cir.fmf"`).
bool hasPoisonFastMath(mlir::Operation *op);

/// True when `op` is a pure, zero-`errno`, zero-poison native CIR math or
/// bit-manipulation op safe to speculate before a potentially 0-trip loop
/// (after stripping `nnan`/`ninf` fast-math flags on FP ops). Excludes
/// FP-to-int ops (`lround`/`llround`) and `poison_zero` `clz`/`ctz`.
bool isPureMathOrBitBuiltinOp(mlir::Operation *op);

/// True when `bin` is an IEEE-754 floating-point division (`Single`, `Double`,
/// `FP16`, or `BF16` — never integer division, which can trap on zero or
/// `INT_MIN / -1`).
bool isSafeFloatDivOp(cir::BinOp bin);

/// True when `bin` is a scalar or vector integer `div` or `rem` whose RHS is a
/// constant (`cir::IntAttr` or `cir::ConstVectorAttr`) with every lane
/// non-zero, and for signed integers also not `-1` (so neither divide-by-zero
/// nor `INT_MIN / -1` overflow can trap).
bool isSafeConstantIntDivOrRemOp(cir::BinOp bin);

/// True when `sh` shifts a scalar or vector integer by a constant amount with
/// every lane strictly in `[0, elementWidth)`.
bool isSafeConstantShift(cir::ShiftOp sh);

/// True when `call` is a 0-trip-safe, side-effect-free, non-trapping,
/// zero-`errno` scalar math call: either an external declaration to an audited
/// CUDA `libdevice` / no-`errno` C99 math function, or a non-interposable
/// single-block scalar wrapper whose body performs only local stack-slot
/// transfers, poison-free non-trapping scalar ops, pure intrinsics, and
/// recursive pure scalar calls.
bool isPureScalarMathCall(cir::CallOp call, mlir::ModuleOp mod,
                          unsigned depth = 0);

/// True when `op` carries constrained-FP attributes (`strictfp`, rounding
/// mode, or FP exception behavior).
bool hasStrictFPConstraints(mlir::Operation *op);

/// True when `fn` carries the `strictfp` function attribute.
bool hasStrictFPFuncAttr(cir::FuncOp fn);

} // namespace loopopt
} // namespace cir

#endif

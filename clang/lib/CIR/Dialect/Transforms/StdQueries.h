//===- StdQueries.h - Queries over code that uses libc++ --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Queries the container analysis and its rewrites ask about values and
// callees, on top of the raised std-library layer (StdLibrary.h): where an
// iterator came from, what a reference slot holds, whether a callee body
// writes memory or keeps a pointer to an operand, and whether that body is
// the code a call runs.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDQUERIES_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDQUERIES_H

#include "StdLibrary.h"

#include "llvm/ADT/DenseMap.h"

#include <tuple>

namespace cir::stdlib {

/// Where an iterator object came from: every store into it is the result of
/// begin()/end() (or a copy, or an offset, of such an iterator) on the same
/// container. `container` is canonical: reloads of a reference or parameter
/// slot are looked through to the value stored in it.
struct IteratorOrigin {
  mlir::Value container;
  StdFamily family = StdFamily::None;
  bool fromBegin = false;
  bool fromEnd = false;
  bool offset = false; // some store is begin()/end() plus or minus n
};
std::optional<IteratorOrigin>
traceIteratorOrigin(mlir::Value iterator, mlir::SymbolTableCollection &symbols);

/// The value a pointer stands for through local slots that hold exactly one
/// stored value (reference variables, parameter spill slots) and casts.
mlir::Value canonicalPointer(mlir::Value v);

/// True for the zero or pattern fill that -ftrivial-auto-var-init puts
/// before a local's initializer (a store or memset marked `cir.auto_init`).
bool isAutoInitFill(mlir::Operation *op);

/// The one value stored into local slot `slot`, not counting auto-init
/// fills, when every other use only reads the slot and that store comes
/// before every load of it in the structured control flow; else null.
mlir::Value singleStoredValue(cir::AllocaOp slot);

/// True when `call` calls std::move, std::forward, std::addressof or
/// std::as_const: its result is its argument.
bool isIdentityCall(cir::CallOp call, mlir::SymbolTableCollection &symbols);

/// The function an alias stands for (following alias chains), the function
/// itself when it is not an alias, or null when the chain ends in a symbol
/// that is not a function with a body. An alias is a definition with no
/// body: every body-reading query must look through it.
cir::FuncOp resolveAlias(cir::FuncOp fn, mlir::SymbolTableCollection &symbols);

/// Whether the link binds every reference to an external symbol with this
/// `dso_local` flag and visibility to its own definition: a `dso_local`
/// one, or one with hidden or protected visibility. A default-visibility
/// symbol that is not `dso_local` may be preempted by another module's
/// definition when the code is position independent.
bool externalBindsLocally(bool dsoLocal, cir::VisibilityKind visibility);

/// True when a call to `fn` runs `fn`'s own body: it is not an ifunc, its
/// linkage is not interposable (weak, linkonce, common, extern_weak), and
/// an external definition binds locally (externalBindsLocally).
/// One-definition-rule copies (linkonce_odr, weak_odr) count. A summary from
/// any other body may describe code the call never runs: a weak default the
/// link replaces, or another module's definition.
bool isExactDefinition(cir::FuncOp fn);

/// Whether reading the address `g` names may run program code. The first
/// access to a thread_local in a thread runs its dynamic initializer and
/// registers its destructor. Before LoweringPrepare, the access in the
/// wrapper function of such a thread_local defined in this unit, and every
/// copy an inliner or a clone made of it, is marked `tls_init`: it stands
/// for the call to the initializer that LoweringPrepare puts in front of it.
/// The wrapper of an `extern thread_local` calls its `_ZTH` function itself,
/// and a direct access to a declaration (`__thread`, `constinit`) has no
/// initializer to run. LoweringPrepare clears the marks.
inline bool mayRunThreadLocalInit(cir::GetGlobalOp g) {
  return g.mayRunInitializer();
}

/// Whether `op` orders memory with other threads or devices: an atomic or
/// volatile load or store, or any atomic operation, fences included. After
/// one, another thread may have written any object it can reach.
bool synchronizes(mlir::Operation *op);

/// True when `op` is a pure, deterministic, non-convergent, non-trapping,
/// register-only `cir.call_llvm_intrinsic` with `>= 1` result and zero pointer
/// operands or results (excludes time/preemption-varying registers such as
/// `clock*`/`globaltimer`/`warpid`/`smid`/`rdtsc`/`rdrand` and convergent or
/// synchronizing ops such as `barrier*`/`shfl*`/`vote*`/`mfence`).
bool isPureLLVMIntrinsic(mlir::Operation *op);

/// True when `callee` is a declaration of a known read-only, non-throwing,
/// callback-free C/POSIX string/memory search or comparison function on a
/// non-NVPTX module without `no-builtins` / `no-builtin-<name>` on `caller` or
/// `callee`. When `argIdx` is set, also verifies `*argIdx` is a read-only
/// pointer operand of `callee`.
bool isKnownReadOnlyLibcDecl(cir::FuncOp callee, cir::FuncOp caller,
                             std::optional<unsigned> argIdx = std::nullopt);

/// Memoized answers of isWriteFreeFunction, by function and remaining depth.
/// The depth is part of the key so that an answer never depends on which
/// queries ran before it: a depth-limited answer is cached only for its depth.
using WriteFreeCache =
    llvm::DenseMap<std::pair<mlir::Operation *, unsigned>, bool>;

/// True when calling `fn` cannot write memory, trap or throw: its body is
/// checked recursively (to a small depth) for stores, unknown calls and traps.
/// Declarations are never write-free. Results are memoized in `cache`.
bool isWriteFreeFunction(cir::FuncOp fn, mlir::SymbolTableCollection &symbols,
                         WriteFreeCache &cache, unsigned depth = 6);

/// Like `isWriteFreeFunction`, but also looks through a synthetic
/// noexcept-enforcement `cir.try` (`catch all { _ZSt9terminatev(); unreachable
/// }`) wrapping a `cir.call exception` with a yield-only cleanup whose
/// non-declaration callee is itself proven write-free. Suitable for
/// write-barrier queries that do not erase the call (e.g.
/// `SpecializeContext::getWriters`), not for dead-call or destructor elision.
bool isWriteFreeThroughSyntheticTry(cir::FuncOp fn,
                                    mlir::SymbolTableCollection &symbols,
                                    WriteFreeCache &cache, unsigned depth = 6);

/// True when calling `fn` reads and writes nothing but its own locals and the
/// object its first parameter points to, reached from that parameter by
/// member and base-class projections alone. Its calls must do the same, to
/// `depth`: a call may touch the object or a local of the caller only through
/// its own first operand. It cannot throw, trap, synchronize or loop;
/// synthetic noexcept-enforcement tries are looked through. Only for deleting
/// a destructor call: no program reads the object after its destructor, so
/// stores into it are dead, and a load through a pointer the object holds,
/// which could fault, keeps the call.
bool touchesOnlyLocalsAndObject(cir::FuncOp fn,
                                mlir::SymbolTableCollection &symbols,
                                unsigned depth = 10);

/// True when the callee neither writes the object operand `operand` points to
/// (its header nor its contents) nor keeps a pointer into it past the call:
/// checked on the callee body, through inner calls to a small depth. Sound
/// without any assumption about const; at cir-link, with every body visible,
/// it decides most calls. Memoized in `cache`.
/// Memoized by function, operand and remaining depth, for the same reason.
using ParamSummaryCache =
    llvm::DenseMap<std::tuple<mlir::Operation *, unsigned, unsigned>, bool>;
bool isReadOnlyNoCaptureOperand(cir::FuncOp callee, unsigned operand,
                                mlir::SymbolTableCollection &symbols,
                                WriteFreeCache &wf, ParamSummaryCache &cache,
                                unsigned depth = 4);

unsigned stampCalleeSummaries(mlir::ModuleOp module);

/// True when `call` is a classified observer whose callee body has been
/// verified write-free (see isWriteFreeFunction), carries no exception
/// cleanup and is marked nothrow or has no unwind.
bool isVerifiedObserver(const StdCallInfo &info,
                        mlir::SymbolTableCollection &symbols,
                        WriteFreeCache &cache);

} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDQUERIES_H

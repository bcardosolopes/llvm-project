//===- StdLibraryModel.h - What the std-library layer knows of a library -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The raised std-library layer (StdLibrary.h) asks a model of each C++
// library which records and functions belong to it and what its members do.
// The layer's passes are written against these answers, not against any
// library's names. The libc++ model (LibcxxModel.cpp) gives the layer's
// answers for libc++; another library adds a model of its own and lists it
// in allModels() (StdLibraryModel.cpp).
//
// Families. A family is one record of one library, and the first part of a
// stamp (`cir.std = "<family>.<member>"`). libc++'s families are the values
// of StdFamily, with their stamp names. Another model registers its families
// when it is created (FamilyRegistrar), under names with its own prefix such
// as "glibcxx.basic_string", and gets values after StdFamily::Last. Every
// family has a kind, which is what the passes switch on.
//
// Recognition is by declaration: a model looks at a record's or a function's
// enclosing namespaces (Clang's isStdNamespace and isInStdNamespace skip
// inline namespaces), its template and arguments, and its members, never at
// a mangled or printed name. A record or function that two models claim gets
// neither, so overlapping models fail closed; so does a member of a record
// that another model claims, a function outside any record that takes such a
// record, and an answer with a family the answering model does not own.
// One exception: the loop pass recognizes libc++'s records by their names
// (LoopContainerAdapter.cpp), and libcxxNameRulesApply gates it with the
// same two rules.
//
// The audit rule. A model's answers unlock no rewrite until they are
// audited: only the families of the models -cir-std-models-audited names
// ("libc++" by default) give the passes anything (isAudited). The families
// of the other models are still classified and stamped, so the whole-app
// stage and tests can read them, but classifyStdCall gives nothing for their
// calls and the container analyses track none of their objects.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDLIBRARYMODEL_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDLIBRARYMODEL_H

#include "StdLibrary.h"

#include "clang/AST/Type.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <memory>
#include <optional>

namespace clang {
class CXXRecordDecl;
class Decl;
class FunctionDecl;
class RecordDecl;
} // namespace clang

namespace cir {
class CallOp;
class FuncOp;
class IfOp;
} // namespace cir

namespace mlir {
class Region;
class SymbolTableCollection;
class Value;
} // namespace mlir

namespace cir::stdlib {

/// Recognized library branch-hint wrapper call (e.g. libc++ 22's
/// `std::__1::__if_likely_else(cond, if_fn, else_fn)`), named by branch
/// meaning rather than fast/slow: `takenCallee` runs when `cond ==
/// likelyValue`, `otherCallee` runs otherwise.
struct LikelySplit {
  mlir::Value cond;
  bool likelyValue = true;
  cir::FuncOp takenCallee;
  cir::FuncOp otherCallee;
  mlir::Value takenClosure;
  mlir::Value otherClosure;
};

/// One branch of a container growth check: either a structured `cir.if` region
/// (libc++ 19 / libstdc++) or a lambda callee + closure value (libc++ 22's
/// `__if_likely_else`).
struct GrowthPath {
  mlir::Region *region = nullptr;
  cir::FuncOp callee;
  mlir::Value closure;
};

/// Result of `findGrowthSplit`: identifies the capacity check of a sequence
/// `push_back` / `emplace_back` member uniformly across libc++ 19 (`ifOp`),
/// libstdc++ (`ifOp`), and libc++ 22 (`splitCall`).
struct GrowthSplit {
  cir::IfOp ifOp;
  cir::CallOp splitCall;
  bool growthInThen = false;
  mlir::Value roomCondition;
  GrowthPath roomPath;
  GrowthPath growPath;
};

/// The shape of a family's records: what the passes switch on.
enum class StdKind : uint8_t {
  None,
  Sequence,    // a growable buffer of elements: vector
  String,      // a growable buffer of characters, maybe stored inline
  View,        // a pointer and a size into storage it does not own
  Fixed,       // a fixed number of elements inside the object: array
  Ordered,     // map, set and their multi forms
  HashTable,   // unordered_map, unordered_set and their multi forms
  TaggedUnion, // variant
  Optional,    // optional
  Buffer,      // a buffer that may be shared or chained
  Iterator,    // an iterator class: libc++'s __wrap_iter
  Helper,      // only static members: char_traits
};
llvm::StringRef getKindName(StdKind kind);

/// How the objects of a family with an inline buffer move between the inline
/// buffer and the heap, as the container dataflow (ContainerDataFlow.cpp)
/// tracks it in ContainerFacts::rep.
enum class TierRule : uint8_t {
  /// The dataflow never knows the representation.
  None,
  /// libc++ basic_string's rule, with the inline capacity of
  /// StdRecordInfo::shortCapacity: a default-constructed object is inline;
  /// a constructed or assigned one is inline exactly when its size fits; an
  /// object on the heap stays there as its size changes, and an inline one
  /// stays inline while its size fits; reserve beyond the capacity moves it
  /// to the heap. A model may choose this rule only for a record whose own
  /// transitions an audit showed to be these.
  SizeThreshold,
};

/// What constructing an element from one argument of its own type may run.
enum class ElementCost : uint8_t {
  UserCode,   // code of the program, which could reach the container
  NoUserCode, // only library code, which calls no allocation function
  Allocates,  // only library code, which may call ::operator new
};

/// Registers the families of a model while the registry is built.
class FamilyRegistrar {
public:
  virtual ~FamilyRegistrar();
  /// A new family named `name`, of kind `kind`, owned by the model being
  /// registered. The name must be new; it may hold a '.', since a stamp is
  /// split at its last one.
  virtual StdFamily add(llvm::StringRef name, StdKind kind) = 0;
};

/// What the layer knows of one C++ library.
class LibraryModel {
public:
  virtual ~LibraryModel();
  /// The model's name, as -cir-std-models-audited lists it: "libc++".
  virtual llvm::StringRef id() const = 0;
  /// Registers the families the model adds after the built-in ones. The
  /// libc++ model owns the built-in families and adds none.
  virtual void registerFamilies(FamilyRegistrar &registrar) {}
  /// The family of record `rd`, or StdFamily::None. With `stage`, the finer
  /// classification of the fat object's stamps (stampStdTagsForStage).
  virtual StdFamily recognizeRecord(const clang::RecordDecl *rd,
                                    bool stage) const = 0;
  /// The identity of function `fd`, or nullopt: a member of a record the
  /// model recognizes, or a function of the library outside any record.
  /// `stage` as for recognizeRecord.
  virtual std::optional<StdFnTag> classify(const clang::FunctionDecl *fd,
                                           bool stage) const = 0;
  /// What `member` of `family` does, as the passes rely on it. Called only
  /// for the model's own families.
  virtual StdMemberTraits traits(StdFamily family, StdMember member) const = 0;
  /// For a family with an inline buffer: the number of elements the inline
  /// buffer of `rd` holds; 0 when the family has none or it is unknown.
  virtual uint64_t inlineCapacity(StdFamily family,
                                  const clang::CXXRecordDecl *rd) const {
    return 0;
  }
  /// How the objects of `family` move between their inline buffer and the
  /// heap.
  virtual TierRule tierRule(StdFamily family) const { return TierRule::None; }
  /// For a member that tests the representation (libc++'s __is_long): what
  /// it returns on an object whose elements are in the inline buffer. The
  /// container passes fold such calls in a clone made for an inline object.
  virtual std::optional<bool> valueWhenInline(StdFamily family,
                                              StdMember member) const {
    return std::nullopt;
  }
  /// Whether the call `info` cannot run code of the program: it calls no
  /// allocation function (a replaced ::operator new or delete is program
  /// code) and no constructor, destructor or assignment of an element type
  /// that is program code. Called only for the model's own families.
  virtual bool runsNoProgramCode(const StdCallInfo &info) const {
    return false;
  }
  /// For a call that takes a second object of the family as its source (a
  /// copy, an append, a comparison): whether the call only reads the source
  /// and keeps no pointer into it or into memory it owns. Copying elements
  /// whose copy is program code can write them or keep their addresses.
  /// Called only for the model's own families.
  virtual bool readsSourceOnly(const StdCallInfo &info) const { return false; }
  /// For an element type the model knows, such as a smart pointer or a
  /// container of the library: what constructing one from an argument of its
  /// own type runs, a move when `isMove`; nullopt for any other type.
  /// `nestedCopy` gives the cost of copying a type that `elem` holds (the
  /// elements of a vector).
  virtual std::optional<ElementCost> elementCost(
      clang::QualType elem, bool isMove,
      llvm::function_ref<ElementCost(clang::QualType)> nestedCopy) const {
    return std::nullopt;
  }
  /// Recognizes a library branch-hint wrapper call (such as libc++ 22's
  /// `std::__1::__if_likely_else`) after verifying both its declaration and
  /// its definition's exact branch shape; fails closed (nullopt) otherwise.
  virtual std::optional<LikelySplit>
  matchLikelySplit(cir::CallOp call,
                   mlir::SymbolTableCollection &symbols) const {
    return std::nullopt;
  }
};

/// The libc++ model, owner of the built-in families.
std::unique_ptr<LibraryModel> createLibcxxModel();

/// The GNU libstdc++ model (GCC 11+ std::__cxx11::basic_string and vector).
std::unique_ptr<LibraryModel> createGlibcxxModel();

/// The folly library model (fbstring, fbvector, small_vector, F14*, IOBuf).
std::unique_ptr<LibraryModel> createFollyModel();

/// Every registered model, libc++'s first.
llvm::ArrayRef<const LibraryModel *> getLibraryModels();

/// The kind of `family`; StdKind::None for StdFamily::None or an unknown
/// value.
StdKind getKind(StdFamily family);
/// The model that owns `family`, or null.
const LibraryModel *getModel(StdFamily family);
/// Whether `model`'s answers may unlock rewrites: -cir-std-models-audited
/// names it.
bool isAudited(const LibraryModel &model);
/// Whether the passes may rely on `family`: its model is audited. True for
/// StdFamily::None, whose functions (std::move and the like) the libc++
/// model classifies by the C++ standard's own definition.
bool isAudited(StdFamily family);

/// Whether a pass may apply libc++'s name rules to declaration `d` (a record
/// or a function): libc++ is audited, and no other model claims `d` or the
/// record of a member `d`. Without a declaration (CIR read back without its
/// AST), only when libc++ is audited and no other model is registered.
bool libcxxNameRulesApply(const clang::Decl *d);

/// The cost that the one audited model knowing `elem` gives it
/// (LibraryModel::elementCost); nullopt when no model knows it, when the
/// model is not audited, or when more than one model knows it.
std::optional<ElementCost>
getElementCost(clang::QualType elem, bool isMove,
               llvm::function_ref<ElementCost(clang::QualType)> nestedCopy);

/// The registered families after the built-in ones, by value; used by the
/// name tables of StdLibrary.cpp.
llvm::StringRef getRegisteredFamilyName(StdFamily family);
std::optional<StdFamily> parseRegisteredFamily(llvm::StringRef name);

/// True when copying and copy-assigning `t` from `const T&` copies raw bytes
/// without volatile/atomic loads or user code. Shared by library models for
/// `readsSourceOnly` and `runsNoProgramCode`.
bool elementCopiesBytes(clang::QualType t, clang::ASTContext &ast);

/// True when `elementCopiesBytes(t, ast)` holds and moving/move-assigning `t`
/// from rvalues and destroying `t` run no user code.
bool elementMovesAsBytes(clang::QualType t, clang::ASTContext &ast);

/// Dispatches `LibraryModel::matchLikelySplit` across audited models, failing
/// closed if no audited model claims `call` or if more than one model claims
/// it.
std::optional<LikelySplit>
matchLikelySplit(cir::CallOp call, mlir::SymbolTableCollection &symbols);

/// Finds the capacity check of a sequence `push_back`/`emplace_back` member
/// uniformly across direct `cir.if` bodies (libc++ 19 / libstdc++) and
/// library branch-hint wrappers (`matchLikelySplit`, libc++ 22).
std::optional<GrowthSplit> findGrowthSplit(
    cir::FuncOp member, unsigned thisParam,
    mlir::SymbolTableCollection &symbols,
    llvm::function_ref<std::optional<unsigned>(mlir::Value)> traceToParam);

/// Specializes a matched `GrowthSplit` inside `clone` to take the non-growing
/// room path unconditionally (setting the `cir.if` condition on libc++ 19 /
/// libstdc++, or replacing `__if_likely_else` with a direct call to the room
/// lambda on a hoisted closure slot on libc++ 22).
void commitToRoom(GrowthSplit split, cir::FuncOp clone);

} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDLIBRARYMODEL_H

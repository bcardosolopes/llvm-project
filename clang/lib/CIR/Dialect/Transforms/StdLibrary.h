//===- StdLibrary.h - Semantic identity of C++ standard library calls -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The raised standard-library layer of ClangIR. A libc++ function keeps being
// called through an ordinary cir.call; what it *is* (std::string::size,
// std::vector::reserve, libc++'s own representation predicate
// basic_string::__is_long, ...) is carried by a semantic identity:
//
//   cir.func @_ZNKSt6__ndk112basic_string...4sizeEv(...) attributes
//       {cir.std = "basic_string.size"}
//
// and, per module, a record table naming the container records and the facts
// about their libc++ representation the passes need:
//
//   module attributes {cir.std_records = {
//       "std::__ndk1::string" = {family = "basic_string", sso_cap = 22 : i64}}}
//
// Both are plain builtin attributes, so they survive bytecode serialization:
// a fat object read back by cir-link, which has no AST, classifies the same
// calls. The classifier reads the stamp when present and falls back to the
// AST (cc1), so a pass can use it with or without running the stamp first.
//
// What the layer knows of each library is a library model
// (StdLibraryModel.h); libc++'s is LibcxxModel.cpp.
//
// Calls stay calls on purpose: most container operations can throw and sit
// in synthetic try or cleanup.scope regions, and the original call (with its
// AST call expression, nothrow, side_effect and extra_attrs) must remain
// recoverable for consumers that re-resolve it. Nothing here changes the IR
// except the stamps, which stripStdTags removes.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDLIBRARY_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDLIBRARY_H

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include <optional>

namespace clang {
class FunctionDecl;
class ClassTemplateSpecializationDecl;
} // namespace clang

namespace cir::stdlib {

/// The container (or library component) a function belongs to. These are
/// libc++'s families; the families of other library models have values after
/// Last, registered with the models (StdLibraryModel.h).
enum class StdFamily : uint8_t {
  None,
  BasicString,
  Vector,
  Array,
  Span,
  // Associative containers: classified by the map work (see
  // registerAssociativeMembers); listed here so every consumer shares one
  // enumeration.
  Map,
  MultiMap,
  Set,
  MultiSet,
  UnorderedMap,
  UnorderedMultiMap,
  UnorderedSet,
  UnorderedMultiSet,
  // libc++'s pointer wrapper iterator (__wrap_iter): the iterator of
  // vector, basic_string and span.
  SeqIter,
  // Classified only for the fat object's stamps (stampStdTagsForStage):
  // basic_string_view<char> and char_traits<char>.
  StringView,
  CharTraits,
  Last = CharTraits,
};

/// What a function does to (or reads from) its container.
enum class StdMember : uint16_t {
  None,
  // --- Construction and destruction -------------------------------------
  CtorDefault, // T()  /  T(const allocator&)
  CtorCopy,    // T(const T&)
  CtorMove,    // T(T&&)
  CtorCStr,    // basic_string(const char*)
  CtorCStrLen, // basic_string(const char*, size_type)
  CtorFill,    // basic_string(size_type, char) / vector(size_type, const T&)
  CtorCount,   // vector(size_type)
  CtorOther,   // any other constructor: constructs, state unknown
  Dtor,
  // --- Assignment -------------------------------------------------------
  CopyAssign,  // operator=(const T&)
  MoveAssign,  // operator=(T&&)
  AssignCStr,  // basic_string::operator=(const char*) / assign(const char*)
  AssignOther, // any other operator= / assign
  // --- Observers (never change the object) ------------------------------
  Size, // size() / length()
  Empty,
  Capacity,
  Data, // data() / c_str()
  Begin,
  End,
  Index, // operator[]
  At,
  Front,
  Back,
  MaxSize,
  // --- Mutators -----------------------------------------------------------
  Clear,
  Reserve,
  Resize,
  ShrinkToFit,
  PushBack,
  EmplaceBack,
  PopBack,
  AppendCStr, // append(const char*) / operator+=(const char*)
  AppendStr,  // append(const basic_string&) / operator+=(const basic_string&)
  AppendChar, // operator+=(char)  (push_back(char) is PushBack)
  AppendOther,
  Insert,
  Erase,
  Swap,
  MutateOther, // a non-const member we do not model further
  // --- Non-member functions ----------------------------------------------
  EqualStrStr,  // operator==(const basic_string&, const basic_string&)
  EqualStrCStr, // operator==(const basic_string&, const char*)
  EqualCStrStr, // operator==(const char*, const basic_string&)
  // --- Const members we do not model further ------------------------------
  ObserveOther,
  // --- stdlib internals the passes rely on --------------------------------
  RepIsLong,    // basic_string::__is_long(): true when heap-allocated
  RepIsLocal,   // basic_string::_M_is_local(): true when inline
  GrowSlowPath, // vector push/emplace reallocation slow path
  // --- Associative containers (map work) ----------------------------------
  Find,
  Count,
  Contains,
  TryEmplace,
  Emplace,
  EraseKey,
  EraseIter,
  LowerBound,
  UpperBound,
  EqualRange,
  Extract,
  Merge,
  Rehash,
  IterEq,
  IterInc,
  IterDeref,
  // --- Sequence iterators (also usable by associative iterators) -----------
  IterNe,
  IterDec,
  IterArrow,
  IterAdvance, // operator+=
  IterRetreat, // operator-=
  IterIndex,   // operator[]
  IterOffset,  // it + n, n + it, it - n: a new iterator
  IterDiff,    // it - it
  IterCmp,     // <, <=, >, >=
  IterBase,    // base(): the wrapped pointer
  // --- Not container members ------------------------------------------------
  Identity, // std::move, std::forward, std::addressof, std::as_const
  // --- Classified only for the fat object's stamps (stampStdTagsForStage)
  // ----- None of these is a verified observer, and the layer's own passes
  // never see them: the compile's stamps (stampStdTags) do not use them.
  CtorInitList, // T(initializer_list<...>), associative ones included
  ToView,       // basic_string::operator basic_string_view() const
  CompareStr,   // compare(const basic_string&) const
  CompareCStr,  // compare(const char*) const
  CompareView,  // compare(basic_string_view) / compare(const T&) to a view
  CompareSub,   // any compare overload that takes positions
  // Non-member relational operators: string and string, string and C string,
  // C string and string, and basic_string_view on both sides.
  LessStrStr,
  LessStrCStr,
  LessCStrStr,
  LessEqStrStr,
  LessEqStrCStr,
  LessEqCStrStr,
  GreaterStrStr,
  GreaterStrCStr,
  GreaterCStrStr,
  GreaterEqStrStr,
  GreaterEqStrCStr,
  GreaterEqCStrStr,
  ThreeWayStrStr, // operator<=>
  ThreeWayStrCStr,
  ThreeWayCStrStr,
  EqualViewView,
  LessViewView,
  LessEqViewView,
  GreaterViewView,
  GreaterEqViewView,
  ThreeWayViewView,
  TraitsCompare, // char_traits<char>::compare
  TraitsMemcmp,  // libc++'s __constexpr_memcmp<char, char>
  Last = TraitsMemcmp,
};

/// Static properties of a member, written once in the table rather than in
/// pass code.
struct StdMemberTraits {
  /// Reads the object and nothing else, never writes memory, never throws,
  /// never traps (checked against the callee body before it is relied on;
  /// see isVerifiedObserver).
  bool observer = false;
  /// May change the object's header (size, capacity, representation).
  bool mutatesHeader = false;
  /// Starts the object's lifetime.
  bool constructs = false;
  /// Ends the object's lifetime.
  bool destroys = false;
};

/// What `member` of `family` does, from the model that owns the family.
StdMemberTraits getTraits(StdFamily family, StdMember member);
llvm::StringRef getFamilyName(StdFamily family);
llvm::StringRef getMemberName(StdMember member);
std::optional<StdFamily> parseFamily(llvm::StringRef name);
std::optional<StdMember> parseMember(llvm::StringRef name);

/// The decoded semantic identity of a function.
struct StdFnTag {
  StdFamily family = StdFamily::None;
  StdMember member = StdMember::None;
  bool operator==(const StdFnTag &o) const {
    return family == o.family && member == o.member;
  }
};

/// Attribute names of the stamps.
inline constexpr llvm::StringLiteral kStdTagAttrName = "cir.std";
inline constexpr llvm::StringLiteral kStdRecordsAttrName = "cir.std_records";

/// The semantic identity of `fn`: from its cir.std stamp when present,
/// otherwise from its AST declaration. Returns nullopt for anything that is
/// not a classified library function.
std::optional<StdFnTag> classifyFunction(cir::FuncOp fn);

/// The function declaration behind `fn` (null when the AST is gone).
const clang::FunctionDecl *getFunctionDecl(cir::FuncOp fn);

/// Facts about a container record.
struct StdRecordInfo {
  StdFamily family = StdFamily::None;
  cir::RecordType record;
  /// For basic_string<char>: the number of characters the inline buffer
  /// holds, excluding the terminator (libc++'s __min_cap - 1). 0 when unknown.
  uint64_t shortCapacity = 0;
  /// The template specialization (null after cir-link).
  const clang::ClassTemplateSpecializationDecl *spec = nullptr;
};

/// Classify a record type as a container this layer knows. Uses the
/// cir.std_records table of `module` when the AST is not available.
std::optional<StdRecordInfo> classifyStdRecord(mlir::Type type,
                                               mlir::ModuleOp module);

/// A classified call.
struct StdCallInfo {
  StdFamily family = StdFamily::None;
  StdMember member = StdMember::None;
  // Op handles have no const accessors.
  mutable cir::CallOp call;
  mutable cir::FuncOp callee;
  /// The container pointer: `this` for members, the first by-reference
  /// container argument for non-members.
  mlir::Value object;
  unsigned objectOperand = 0;
  /// A second container operand: the source of a copy/move constructor or
  /// assignment, the other string of operator==, the argument of append(str)
  /// or swap.
  mlir::Value otherObject;
  std::optional<unsigned> otherObjectOperand;
  /// For Index/At/Reserve/Resize/CtorCount: the operand holding the size or
  /// index. For CtorCStr/CtorCStrLen/AssignCStr/AppendCStr/EqualStrCStr:
  /// the C string. For CtorCStrLen also lengthOperand.
  std::optional<unsigned> indexOperand;
  std::optional<unsigned> cstrOperand;
  std::optional<unsigned> lengthOperand;
  /// For AppendChar/PushBack on strings: the character operand.
  std::optional<unsigned> charOperand;
};

/// Classify a direct call to a library function.
std::optional<StdCallInfo>
classifyStdCall(cir::CallOp call, mlir::SymbolTableCollection &symbols);

/// Stamp cir.std on every classified function of `module` and record the
/// container records in cir.std_records. Needs the AST. Returns the number
/// of functions stamped.
unsigned stampStdTags(mlir::ModuleOp module);

/// Remove every stamp this layer wrote.
void stripStdTags(mlir::ModuleOp module);

/// The stamps of a fat object's ClangIR, for the whole-app stage: like
/// stampStdTags, with the members only the stage uses (CtorInitList through
/// TraitsMemcmp, string_view and char_traits, the associative constructors,
/// insert and emplace members), and with the records of every global (looking
/// through arrays and record members) in cir.std_records. Writes no callee
/// summaries. Needs the AST. Returns the number of functions stamped.
unsigned stampStdTagsForStage(mlir::ModuleOp module);

/// Attribute names of the serialized callee summaries, written by
/// stampCalleeSummaries next to the cir.std stamps and removed with them:
/// the operand numbers isReadOnlyNoCaptureOperand holds for, and whether the
/// function is write-free. A declaration that carries them (a module merged
/// from summaries) answers those queries without a body.
inline constexpr llvm::StringLiteral kReadOnlyNoCaptureAttrName =
    "cir.std_readonly_nocapture";
inline constexpr llvm::StringLiteral kWriteFreeAttrName = "cir.std_write_free";
/// Hook for the associative-container table (map work). The callback gets a
/// classified record family and the AST declaration and returns the member,
/// or StdMember::None.
using MemberClassifier = StdMember (*)(StdFamily family,
                                       const clang::FunctionDecl *decl);
void registerAssociativeMembers(MemberClassifier classifier);

/// Whether -cir-std-containers is on (the analysis and its transforms).
bool isStdContainersEnabled();
/// Whether -cir-std-containers-stats is on.
bool printStdStats();

/// Strip casts that do not change the pointed-to object.
mlir::Value stripPointerCasts(mlir::Value v);

} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_STDLIBRARY_H

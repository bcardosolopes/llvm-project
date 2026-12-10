//===- StdLibrary.cpp - Semantic identity of C++ standard library calls ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "StdLibrary.h"
#include "StdLibraryModel.h"

#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/StringExtras.h"

#include <functional>

using namespace mlir;

namespace cir::stdlib {

//===----------------------------------------------------------------------===//
// Tables
//===----------------------------------------------------------------------===//

static constexpr llvm::StringLiteral familyNames[] = {"none",
                                                      "basic_string",
                                                      "vector",
                                                      "array",
                                                      "span",
                                                      "map",
                                                      "multimap",
                                                      "set",
                                                      "multiset",
                                                      "unordered_map",
                                                      "unordered_multimap",
                                                      "unordered_set",
                                                      "unordered_multiset",
                                                      "seq_iter",
                                                      "string_view",
                                                      "char_traits"};
static_assert(std::size(familyNames) == unsigned(StdFamily::Last) + 1);

static constexpr llvm::StringLiteral memberNames[] = {
    "none",
    "ctor_default",
    "ctor_copy",
    "ctor_move",
    "ctor_cstr",
    "ctor_cstr_len",
    "ctor_fill",
    "ctor_count",
    "ctor_other",
    "dtor",
    "copy_assign",
    "move_assign",
    "assign_cstr",
    "assign_other",
    "size",
    "empty",
    "capacity",
    "data",
    "begin",
    "end",
    "index",
    "at",
    "front",
    "back",
    "max_size",
    "clear",
    "reserve",
    "resize",
    "shrink_to_fit",
    "push_back",
    "emplace_back",
    "pop_back",
    "append_cstr",
    "append_str",
    "append_char",
    "append_other",
    "insert",
    "erase",
    "swap",
    "mutate_other",
    "equal_str_str",
    "equal_str_cstr",
    "equal_cstr_str",
    "observe_other",
    "rep_is_long",
    "rep_is_local",
    "grow_slow_path",
    "find",
    "count",
    "contains",
    "try_emplace",
    "emplace",
    "erase_key",
    "erase_iter",
    "lower_bound",
    "upper_bound",
    "equal_range",
    "extract",
    "merge",
    "rehash",
    "iter_eq",
    "iter_inc",
    "iter_deref",
    "iter_ne",
    "iter_dec",
    "iter_arrow",
    "iter_advance",
    "iter_retreat",
    "iter_index",
    "iter_offset",
    "iter_diff",
    "iter_cmp",
    "iter_base",
    "identity",
    "ctor_init_list",
    "to_view",
    "compare_str",
    "compare_cstr",
    "compare_view",
    "compare_sub",
    "less_str_str",
    "less_str_cstr",
    "less_cstr_str",
    "less_eq_str_str",
    "less_eq_str_cstr",
    "less_eq_cstr_str",
    "greater_str_str",
    "greater_str_cstr",
    "greater_cstr_str",
    "greater_eq_str_str",
    "greater_eq_str_cstr",
    "greater_eq_cstr_str",
    "three_way_str_str",
    "three_way_str_cstr",
    "three_way_cstr_str",
    "equal_view_view",
    "less_view_view",
    "less_eq_view_view",
    "greater_view_view",
    "greater_eq_view_view",
    "three_way_view_view",
    "traits_compare",
    "traits_memcmp",
};
static_assert(std::size(memberNames) == unsigned(StdMember::Last) + 1,
              "every StdMember needs a name");

StdMemberTraits getTraits(StdFamily family, StdMember member) {
  if (const LibraryModel *model = getModel(family))
    return model->traits(family, member);
  // A family no model owns: assume the call may change the object.
  StdMemberTraits unknown;
  unknown.mutatesHeader = true;
  return unknown;
}
llvm::StringRef getFamilyName(StdFamily family) {
  if (unsigned(family) < std::size(familyNames))
    return familyNames[unsigned(family)];
  return getRegisteredFamilyName(family);
}
llvm::StringRef getMemberName(StdMember member) {
  return memberNames[unsigned(member)];
}
std::optional<StdFamily> parseFamily(llvm::StringRef name) {
  for (unsigned i = 1; i < std::size(familyNames); ++i)
    if (familyNames[i] == name)
      return StdFamily(i);
  return parseRegisteredFamily(name);
}
std::optional<StdMember> parseMember(llvm::StringRef name) {
  for (unsigned i = 1; i < std::size(memberNames); ++i)
    if (memberNames[i] == name)
      return StdMember(i);
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// AST classification
//===----------------------------------------------------------------------===//

const clang::FunctionDecl *getFunctionDecl(cir::FuncOp fn) {
  mlir::Attribute a = fn.getAstAttr();
  if (!a)
    return nullptr;
  if (auto x = mlir::dyn_cast<cir::ASTFunctionDeclAttr>(a))
    return x.getAst();
  if (auto x = mlir::dyn_cast<cir::ASTCXXMethodDeclAttr>(a))
    return x.getAst();
  if (auto x = mlir::dyn_cast<cir::ASTCXXConstructorDeclAttr>(a))
    return x.getAst();
  if (auto x = mlir::dyn_cast<cir::ASTCXXDestructorDeclAttr>(a))
    return x.getAst();
  if (auto x = mlir::dyn_cast<cir::ASTCXXConversionDeclAttr>(a))
    return x.getAst();
  return nullptr;
}

/// The family that the registered models give record `rd`, and the model
/// that gives it. StdFamily::None when no model claims it, when more than
/// one does, or when a model answers with a family it does not own.
static std::pair<StdFamily, const LibraryModel *>
recognizeRecord(const clang::RecordDecl *rd, bool stage) {
  std::pair<StdFamily, const LibraryModel *> found{StdFamily::None, nullptr};
  for (const LibraryModel *model : getLibraryModels()) {
    StdFamily family = model->recognizeRecord(rd, stage);
    if (family == StdFamily::None)
      continue;
    if (found.second || getModel(family) != model)
      return {StdFamily::None, nullptr};
    found = {family, model};
  }
  return found;
}

/// The identity that the registered models give `fd`. nullopt when no model
/// claims it, when more than one does, when a model answers with a family it
/// does not own, when `fd` is a member of a record that another model, or
/// more than one model, claims, or when `fd` is a function of a family outside
/// any record that takes a record another model claims. With `stage`, the
/// finer classification of the fat object's stamps (stampStdTagsForStage);
/// without it, the layer's own, which its passes and audits rely on.
static std::optional<StdFnTag> classifyDecl(const clang::FunctionDecl *fd,
                                            bool stage = false) {
  if (!fd)
    return std::nullopt;
  std::optional<StdFnTag> found;
  const LibraryModel *owner = nullptr;
  for (const LibraryModel *model : getLibraryModels()) {
    std::optional<StdFnTag> tag = model->classify(fd, stage);
    if (!tag)
      continue;
    if (owner || getModel(tag->family) != model)
      return std::nullopt;
    found = tag;
    owner = model;
  }
  if (!found)
    return std::nullopt;
  if (const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd))
    return recognizeRecord(md->getParent(), stage).second == owner
               ? found
               : std::nullopt;
  // A function of a family outside any record (a comparison of two strings,
  // an operator of an iterator): no other model may claim a record it takes.
  // StdFamily::None and StdMember::Identity hold functions the C++ standard
  // defines (std::move, std::forward, std::addressof, std::as_const),
  // whatever their argument.
  if (found->family == StdFamily::None || found->member == StdMember::Identity)
    return found;
  for (const clang::ParmVarDecl *param : fd->parameters()) {
    const clang::RecordDecl *rd =
        param->getType().getNonReferenceType()->getAsRecordDecl();
    if (!rd)
      continue;
    for (const LibraryModel *model : getLibraryModels())
      if (model != owner &&
          model->recognizeRecord(rd, stage) != StdFamily::None)
        return std::nullopt;
  }
  return found;
}

static std::optional<StdFnTag> decodeTag(mlir::Attribute attr) {
  auto str = mlir::dyn_cast_if_present<mlir::StringAttr>(attr);
  if (!str)
    return std::nullopt;
  // Member names hold no '.', and a registered family's name may.
  auto [familyName, memberName] = str.getValue().rsplit('.');
  auto family = familyName == "none" ? std::optional<StdFamily>(StdFamily::None)
                                     : parseFamily(familyName);
  auto member = parseMember(memberName);
  if (!family || !member)
    return std::nullopt;
  return StdFnTag{*family, *member};
}

std::optional<StdFnTag> classifyFunction(cir::FuncOp fn) {
  if (auto tag = decodeTag(fn->getAttr(kStdTagAttrName)))
    return tag;
  return classifyDecl(getFunctionDecl(fn));
}

//===----------------------------------------------------------------------===//
// Records
//===----------------------------------------------------------------------===//

/// A record's name without the suffix cir-link gives a record it renames
/// (`<name>.m<n>`): the name its inputs' cir.std_records know it by.
static llvm::StringRef sourceRecordName(llvm::StringRef name) {
  size_t dot = name.rfind(".m");
  if (dot != llvm::StringRef::npos && dot + 2 < name.size() &&
      llvm::all_of(name.drop_front(dot + 2), llvm::isDigit))
    return name.take_front(dot);
  return name;
}

/// classifyStdRecord from the record's AST; `stage` as for classifyDecl.
static std::optional<StdRecordInfo> classifyASTRecord(cir::RecordType rec,
                                                      bool stage) {
  auto ast = rec.getAst();
  if (!ast)
    return std::nullopt;
  const clang::RecordDecl *rd = ast.getRawDecl();
  auto [family, model] = recognizeRecord(rd, stage);
  // A record with static members only (char_traits) holds no state.
  if (family == StdFamily::None || getKind(family) == StdKind::Helper)
    return std::nullopt;
  StdRecordInfo info;
  info.family = family;
  info.record = rec;
  info.spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
  info.shortCapacity =
      model->inlineCapacity(family, llvm::dyn_cast<clang::CXXRecordDecl>(rd));
  return info;
}

std::optional<StdRecordInfo> classifyStdRecord(mlir::Type type,
                                               mlir::ModuleOp module) {
  auto rec = mlir::dyn_cast_if_present<cir::RecordType>(type);
  if (!rec)
    return std::nullopt;
  if (rec.getAst())
    return classifyASTRecord(rec, /*stage=*/false);
  if (!module || !rec.getName())
    return std::nullopt;
  auto table = module->getAttrOfType<mlir::DictionaryAttr>(kStdRecordsAttrName);
  if (!table)
    return std::nullopt;
  auto entry = table.getAs<mlir::DictionaryAttr>(rec.getName());
  // A record cir-link renamed (its body differs from another input's record
  // of the same name) is known by its source name. The template, and so the
  // family, is the same; facts about the representation may not be, so they
  // are not taken.
  bool renamed = false;
  if (!entry) {
    llvm::StringRef source = sourceRecordName(rec.getName().getValue());
    if (source.size() == rec.getName().getValue().size())
      return std::nullopt;
    entry = table.getAs<mlir::DictionaryAttr>(source);
    renamed = true;
  }
  if (!entry)
    return std::nullopt;
  auto familyAttr = entry.getAs<mlir::StringAttr>("family");
  auto family = familyAttr ? parseFamily(familyAttr.getValue()) : std::nullopt;
  if (!family)
    return std::nullopt;
  StdRecordInfo info;
  info.family = *family;
  info.record = rec;
  if (auto cap = entry.getAs<mlir::IntegerAttr>("sso_cap"); cap && !renamed)
    info.shortCapacity = cap.getInt();
  return info;
}

//===----------------------------------------------------------------------===//
// Calls
//===----------------------------------------------------------------------===//

mlir::Value stripPointerCasts(mlir::Value v) {
  while (auto cast = v.getDefiningOp<cir::CastOp>()) {
    if (cast.getKind() != cir::CastKind::bitcast)
      break;
    v = cast.getSrc();
  }
  return v;
}

/// The operand shape of a non-member on basic_string: 0 for two strings, 1
/// for a string and a C string, 2 for a C string and a string; -1 for
/// anything else.
static int nonMemberShape(StdMember m) {
  using M = StdMember;
  switch (m) {
  case M::EqualStrStr:
  case M::LessStrStr:
  case M::LessEqStrStr:
  case M::GreaterStrStr:
  case M::GreaterEqStrStr:
  case M::ThreeWayStrStr:
  case M::EqualViewView:
  case M::LessViewView:
  case M::LessEqViewView:
  case M::GreaterViewView:
  case M::GreaterEqViewView:
  case M::ThreeWayViewView:
    return 0;
  case M::EqualStrCStr:
  case M::LessStrCStr:
  case M::LessEqStrCStr:
  case M::GreaterStrCStr:
  case M::GreaterEqStrCStr:
  case M::ThreeWayStrCStr:
    return 1;
  case M::EqualCStrStr:
  case M::LessCStrStr:
  case M::LessEqCStrStr:
  case M::GreaterCStrStr:
  case M::GreaterEqCStrStr:
  case M::ThreeWayCStrStr:
    return 2;
  default:
    return -1;
  }
}

/// Iterator operators that may be non-members (decided per call by the
/// callee: a member has `this` first).
static bool isIterBinary(StdMember m) {
  return m == StdMember::IterEq || m == StdMember::IterNe ||
         m == StdMember::IterCmp || m == StdMember::IterDiff;
}

std::optional<StdCallInfo>
classifyStdCall(cir::CallOp call, mlir::SymbolTableCollection &symbols) {
  if (call.isIndirect())
    return std::nullopt;
  auto callee =
      symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, call.getCalleeAttr());
  if (!callee)
    return std::nullopt;
  auto tag = classifyFunction(callee);
  if (!tag || tag->member == StdMember::Identity)
    return std::nullopt;
  // The audit rule: no fact of a family whose model is not audited.
  if (!isAudited(tag->family))
    return std::nullopt;

  StdCallInfo info;
  info.family = tag->family;
  info.member = tag->member;
  info.call = call;
  info.callee = callee;
  auto args = call.getArgOperands();
  unsigned n = args.size();
  auto isPtr = [&](unsigned i) {
    return i < n && mlir::isa<cir::PointerType>(args[i].getType());
  };
  auto setOther = [&](unsigned i) {
    if (!isPtr(i))
      return false;
    info.otherObject = args[i];
    info.otherObjectOperand = i;
    return true;
  };

  // Helpers such as char_traits have no container state.
  if (getKind(tag->family) == StdKind::Helper)
    return std::nullopt;

  if (int shape = nonMemberShape(tag->member); shape >= 0) {
    if (n != 2)
      return std::nullopt;
    if (getKind(tag->family) == StdKind::View && shape == 0) {
      info.object = args[0];
      info.objectOperand = 0;
      info.otherObject = args[1];
      info.otherObjectOperand = 1;
      return info;
    }
    if (!isPtr(0) || !isPtr(1))
      return std::nullopt;
    switch (shape) {
    case 0:
      info.object = args[0];
      info.objectOperand = 0;
      setOther(1);
      break;
    case 1:
      info.object = args[0];
      info.objectOperand = 0;
      info.cstrOperand = 1;
      break;
    default:
      info.object = args[1];
      info.objectOperand = 1;
      info.cstrOperand = 0;
      break;
    }
    return info;
  }

  if (getKind(tag->family) == StdKind::Iterator) {
    // Members and non-members alike: the first iterator operand is the
    // object; the second iterator of a binary operator is the other.
    if (n == 0)
      return std::nullopt;
    unsigned first = isPtr(0) ? 0 : 1;
    if (!isPtr(first))
      return std::nullopt;
    info.object = args[first];
    info.objectOperand = first;
    if (isIterBinary(tag->member) && n == 2 && isPtr(1) && first == 0)
      setOther(1);
    if (tag->member == StdMember::IterIndex ||
        tag->member == StdMember::IterAdvance ||
        tag->member == StdMember::IterRetreat ||
        (tag->member == StdMember::IterOffset && n == 2))
      info.indexOperand = first == 0 ? 1 : 0;
    return info;
  }

  // Members: `this` first.
  if (!isPtr(0))
    return std::nullopt;
  info.object = args[0];
  info.objectOperand = 0;
  bool isString = getKind(tag->family) == StdKind::String;
  switch (tag->member) {
  case StdMember::CtorCopy:
  case StdMember::CtorMove:
  case StdMember::CopyAssign:
  case StdMember::MoveAssign:
  case StdMember::AppendStr:
  case StdMember::Swap:
  case StdMember::CompareStr:
    if (!setOther(1))
      return std::nullopt;
    break;
  case StdMember::CompareCStr:
    if (!isPtr(1))
      return std::nullopt;
    info.cstrOperand = 1;
    break;
  case StdMember::CtorCStr:
  case StdMember::AssignCStr:
  case StdMember::AppendCStr:
    if (!isPtr(1))
      return std::nullopt;
    info.cstrOperand = 1;
    break;
  case StdMember::CtorCStrLen:
    if ((n != 3 && n != 4) || !isPtr(1))
      return std::nullopt;
    info.cstrOperand = 1;
    info.lengthOperand = 2;
    break;
  case StdMember::CtorFill:
    if (n < 2)
      return std::nullopt;
    info.indexOperand = 1;
    if (isString && (n == 3 || n == 4) &&
        mlir::isa<cir::IntType>(args[2].getType()))
      info.charOperand = 2;
    break;
  case StdMember::Index:
  case StdMember::At:
  case StdMember::Reserve:
  case StdMember::Resize:
  case StdMember::CtorCount:
    if (n < 2)
      return std::nullopt;
    info.indexOperand = 1;
    break;
  case StdMember::AppendChar:
    if (n != 2)
      return std::nullopt;
    info.charOperand = 1;
    break;
  case StdMember::PushBack:
    if (isString) {
      if (n != 2)
        return std::nullopt;
      info.charOperand = 1;
    }
    break;
  default:
    break;
  }
  return info;
}

//===----------------------------------------------------------------------===//
// Stamping
//===----------------------------------------------------------------------===//

/// stampStdTags, and with `stage` stampStdTagsForStage.
static unsigned stamp(mlir::ModuleOp module, bool stage) {
  unsigned stamped = 0;
  mlir::MLIRContext *ctx = module.getContext();
  llvm::MapVector<mlir::StringAttr, mlir::DictionaryAttr> records;

  auto noteRecordInfo = [&](cir::RecordType rec) {
    if (!rec || !rec.getName() || records.count(rec.getName()))
      return;
    auto info = stage ? classifyASTRecord(rec, /*stage=*/true)
                      : classifyStdRecord(rec, module);
    if (!info)
      return;
    llvm::SmallVector<mlir::NamedAttribute> entries;
    entries.emplace_back(
        mlir::StringAttr::get(ctx, "family"),
        mlir::StringAttr::get(ctx, getFamilyName(info->family)));
    if (info->shortCapacity)
      entries.emplace_back(
          mlir::StringAttr::get(ctx, "sso_cap"),
          mlir::IntegerAttr::get(mlir::IntegerType::get(ctx, 64),
                                 info->shortCapacity));
    records[rec.getName()] = mlir::DictionaryAttr::get(ctx, entries);
  };
  auto noteRecord = [&](mlir::Type t) {
    auto ptr = mlir::dyn_cast<cir::PointerType>(t);
    noteRecordInfo(mlir::dyn_cast<cir::RecordType>(ptr ? ptr.getPointee() : t));
  };

  module.walk([&](cir::FuncOp fn) {
    if (auto tag = classifyDecl(getFunctionDecl(fn), stage)) {
      std::string text =
          (getFamilyName(tag->family) + "." + getMemberName(tag->member)).str();
      fn->setAttr(kStdTagAttrName, mlir::StringAttr::get(ctx, text));
      ++stamped;
      for (mlir::Type in : fn.getFunctionType().getInputs())
        noteRecord(in);
    }
  });
  module.walk(
      [&](cir::AllocaOp alloca) { noteRecord(alloca.getAllocaType()); });

  // The stage's static objects: the records a global holds, in arrays and
  // record members included.
  if (stage) {
    llvm::DenseSet<mlir::Type> seen;
    std::function<void(mlir::Type)> noteHeld = [&](mlir::Type t) {
      if (!seen.insert(t).second)
        return;
      if (auto array = mlir::dyn_cast<cir::ArrayType>(t))
        return noteHeld(array.getElementType());
      auto rec = mlir::dyn_cast<cir::RecordType>(t);
      if (!rec)
        return;
      noteRecordInfo(rec);
      if (!rec.isIncomplete())
        for (mlir::Type member : rec.getMembers())
          noteHeld(member);
    };
    for (auto global : module.getOps<cir::GlobalOp>())
      noteHeld(global.getSymType());
  }

  if (!records.empty()) {
    llvm::SmallVector<mlir::NamedAttribute> entries;
    for (auto &[name, dict] : records)
      entries.emplace_back(name, dict);
    module->setAttr(kStdRecordsAttrName,
                    mlir::DictionaryAttr::get(ctx, entries));
  }
  return stamped;
}

unsigned stampStdTags(mlir::ModuleOp module) {
  return stamp(module, /*stage=*/false);
}

unsigned stampStdTagsForStage(mlir::ModuleOp module) {
  return stamp(module, /*stage=*/true);
}

void stripStdTags(mlir::ModuleOp module) {
  module->removeAttr(kStdRecordsAttrName);
  module.walk([](cir::FuncOp fn) {
    fn->removeAttr(kStdTagAttrName);
    fn->removeAttr(kReadOnlyNoCaptureAttrName);
    fn->removeAttr(kWriteFreeAttrName);
  });
}

} // namespace cir::stdlib

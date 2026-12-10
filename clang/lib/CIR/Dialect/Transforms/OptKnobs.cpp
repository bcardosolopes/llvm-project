//===- OptKnobs.cpp - Tunable limits for CIR optimization passes ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/OptKnobs.h"
#include "PointsToAnalysis.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

using namespace cir;

//===----------------------------------------------------------------------===//
// The schema
//===----------------------------------------------------------------------===//

// A minimum of 0 is allowed on purpose for every budget: setting a cap to 0
// gives the fully-conservative control arm (clamp/bail immediately) with no
// code change, which is the natural negative control for any sweep of it.
static constexpr OptKnobSpec PointsToAnalysisKnobs[] = {
    {"MinSolverWork", PointsToAnalysis::DefaultMinSolverWork, 0, 100000000,
     "Floor on the solver work budget, in work units (one per use visited)."},
    {"SolverWorkPerValue", PointsToAnalysis::DefaultSolverWorkPerValue, 0,
     100000,
     "Work budget granted per seeded value; scales the budget to module size."},
    {"MaxSolverWorkAbsolute", PointsToAnalysis::DefaultMaxSolverWorkAbsolute, 0,
     100000000, "Ceiling on the solver work budget regardless of seed count."},
    {"MaxPointsToSetSize", PointsToAnalysis::DefaultMaxPointsToSetSize, 0,
     1000000,
     "Points-to set size above which the set collapses to `unknown` and its "
     "members are marked escaped. The dominant blocker on large C++."},
    {"MaxFunctionOperations", PointsToAnalysis::DefaultMaxFunctionOperations, 0,
     100000000,
     "Per-function operation budget; functions above it are skipped."},
    {"MaxModuleOperations", PointsToAnalysis::DefaultMaxModuleOperations, 0,
     1000000000,
     "Whole-module operation budget; above it the analysis bails entirely. "
     "Ignored under PerFunction, whose cost is linear in the module."},
    {"PerFunction", PointsToAnalysis::DefaultPerFunction, 0, 1,
     "1 = solve every function on its own and merge the results, with the "
     "solver budget and its bail-out per function. Same answers for any one "
     "function as a module holding only that function; meant for whole-library "
     "modules, where one shared problem grows super-linearly."},
};

static constexpr OptKnobPassSpec Registry[] = {
    {"cir-points-to-analysis", PointsToAnalysisKnobs},
};

llvm::ArrayRef<OptKnobPassSpec> cir::getOptKnobRegistry() { return Registry; }

static const OptKnobPassSpec *findPass(llvm::StringRef pass) {
  for (const auto &p : Registry)
    if (p.pass == pass)
      return &p;
  return nullptr;
}

static const OptKnobSpec *findKnob(const OptKnobPassSpec &p,
                                   llvm::StringRef knob) {
  for (const auto &k : p.knobs)
    if (k.name == knob)
      return &k;
  return nullptr;
}

// Errors name the alternatives. A rejected knob file is usually a typo, and the
// difference between "unknown knob 'MaxPointsToSize'" and that plus the list of
// real names is the difference between a five-second fix and a grep through the
// compiler source.
static std::string listPasses() {
  std::string out;
  llvm::raw_string_ostream os(out);
  llvm::interleaveComma(Registry, os,
                        [&](const OptKnobPassSpec &p) { os << p.pass; });
  return out;
}

static std::string listKnobs(const OptKnobPassSpec &p) {
  std::string out;
  llvm::raw_string_ostream os(out);
  llvm::interleaveComma(p.knobs, os,
                        [&](const OptKnobSpec &k) { os << k.name; });
  return out;
}

//===----------------------------------------------------------------------===//
// Parsing
//===----------------------------------------------------------------------===//

llvm::Expected<OptKnobs> OptKnobs::parse(llvm::StringRef json) {
  auto doc = llvm::json::parse(json);
  if (!doc)
    return doc.takeError();

  const llvm::json::Object *root = doc->getAsObject();
  if (!root)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "knob file must be a JSON object mapping "
                                   "pass name -> knob name -> value");

  OptKnobs result;
  for (const auto &passEntry : *root) {
    llvm::StringRef passName = passEntry.first;
    const OptKnobPassSpec *spec = findPass(passName);
    if (!spec)
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "unknown pass '%s' in knob file; known passes: %s",
          passName.str().c_str(), listPasses().c_str());

    const llvm::json::Object *knobs = passEntry.second.getAsObject();
    if (!knobs)
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "value for pass '%s' must be an object of knob -> integer",
          passName.str().c_str());

    for (const auto &knobEntry : *knobs) {
      llvm::StringRef knobName = knobEntry.first;
      const OptKnobSpec *k = findKnob(*spec, knobName);
      if (!k)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "unknown knob '%s' for pass '%s'; known knobs: %s",
            knobName.str().c_str(), passName.str().c_str(),
            listKnobs(*spec).c_str());

      // Reject a float or string outright rather than truncating it. A knob
      // silently rounded to something the user did not write is a measurement
      // whose label is wrong.
      std::optional<int64_t> v = knobEntry.second.getAsInteger();
      if (!v)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(), "knob '%s.%s' must be an integer",
            passName.str().c_str(), knobName.str().c_str());

      if (*v < static_cast<int64_t>(k->minValue) ||
          *v > static_cast<int64_t>(k->maxValue))
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "knob '%s.%s' value %lld is out of range [%u, %u]",
            passName.str().c_str(), knobName.str().c_str(),
            static_cast<long long>(*v), k->minValue, k->maxValue);

      result.overrides[passName][knobName] = static_cast<unsigned>(*v);
    }
  }
  return result;
}

unsigned OptKnobs::get(llvm::StringRef pass, llvm::StringRef knob) const {
  const OptKnobPassSpec *spec = findPass(pass);
  assert(spec && "queried an unregistered pass");
  const OptKnobSpec *k = findKnob(*spec, knob);
  assert(k && "queried an unregistered knob");

  auto passIt = overrides.find(pass);
  if (passIt != overrides.end()) {
    auto knobIt = passIt->second.find(knob);
    if (knobIt != passIt->second.end())
      return knobIt->second;
  }
  return k->defaultValue;
}

//===----------------------------------------------------------------------===//
// Module attribute round-trip
//===----------------------------------------------------------------------===//

void OptKnobs::attachTo(mlir::Operation *module) const {
  // No overrides => no attribute. Keeping the default path byte-identical is
  // what makes this safe to leave wired in unconditionally.
  if (overrides.empty() || !module)
    return;

  mlir::MLIRContext *ctx = module->getContext();
  mlir::Builder b(ctx);

  llvm::SmallVector<mlir::NamedAttribute> passAttrs;
  for (const auto &passEntry : overrides) {
    llvm::SmallVector<mlir::NamedAttribute> knobAttrs;
    for (const auto &knobEntry : passEntry.second)
      knobAttrs.push_back(b.getNamedAttr(
          knobEntry.first(), b.getI64IntegerAttr(knobEntry.second)));
    passAttrs.push_back(b.getNamedAttr(
        passEntry.first(), mlir::DictionaryAttr::get(ctx, knobAttrs)));
  }
  module->setAttr(AttrName, mlir::DictionaryAttr::get(ctx, passAttrs));
}

OptKnobs OptKnobs::fromModule(mlir::Operation *op) {
  OptKnobs result;
  if (!op)
    return result;

  // The analysis is anchored at module scope but may be handed an inner op.
  mlir::Operation *module = op;
  if (!module->hasAttr(AttrName))
    if (auto parent = op->getParentOfType<mlir::ModuleOp>())
      module = parent;

  auto dict = module->getAttrOfType<mlir::DictionaryAttr>(AttrName);
  if (!dict)
    return result;

  for (const mlir::NamedAttribute &passAttr : dict) {
    auto knobs = mlir::dyn_cast<mlir::DictionaryAttr>(passAttr.getValue());
    if (!knobs)
      continue;
    for (const mlir::NamedAttribute &knobAttr : knobs)
      if (auto i = mlir::dyn_cast<mlir::IntegerAttr>(knobAttr.getValue()))
        result.overrides[passAttr.getName().strref()]
                        [knobAttr.getName().strref()] =
            static_cast<unsigned>(i.getInt());
  }
  return result;
}

//===----------------------------------------------------------------------===//
// Provenance
//===----------------------------------------------------------------------===//

std::string OptKnobs::effectiveJSON() const {
  llvm::json::Object root;
  for (const auto &p : Registry) {
    llvm::json::Object passObj;
    for (const auto &k : p.knobs)
      passObj[k.name] = static_cast<int64_t>(get(p.pass, k.name));
    root[p.pass] = std::move(passObj);
  }
  std::string out;
  llvm::raw_string_ostream os(out);
  os << llvm::json::Value(std::move(root));
  return out;
}

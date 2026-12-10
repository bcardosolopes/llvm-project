//===- OptAggregateReport.cpp - The aggregate counter document ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "clang/CIR/Dialect/Transforms/OptKnobs.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

// Build the per-TU AGGREGATE opportunity snapshot serialized under
// -fclangir-opt-evaluate-only or -fclangir-emit-pass-remarks=embed. Each CIR
// optimization pass contributes its ALWAYS_ENABLED_STATISTIC counters (applied
// + per-reason rejects, each tagged fundamental|addressable via
// optRejectCategory()); this is a distinct JSON document appended to the SAME
// cir.opportunity_report attr as the per-site =embed records, so the existing
// takeOpportunityScanReport / embedOpportunityScanReport lowering path writes
// it into .cir_opportunity. Schema:
// {"version":1,"kind":"aggregate",["stage":"link",]"evaluate_only":bool,
//   "passes":[{"pass","applied",
//   "rejects":[{"reason","category","count"}],
//   "detectors":[{"reason","category","count"}]}]}.
// `evaluate_only` says whether `applied` counts transforms that happened or
// ones that would have. `rejects` is a strict partition of the pass's per-site
// missed records and is gated against them; `detectors` holds counts that are
// not rejections (see OptPassAggregate::detectors) and is emitted only when
// non-empty, so a pass with no detectors serializes exactly as before.
std::string cir::buildOptAggregateReport(const cir::OptKnobs &knobs,
                                         bool evaluateOnly,
                                         llvm::StringRef stage) {
  llvm::SmallVector<cir::OptPassAggregate, 8> aggs;
  cir::collectOptAggregates(aggs);
  std::string out;
  llvm::raw_string_ostream os(out);
  llvm::json::OStream J(os, /*IndentSize=*/2);
  J.object([&] {
    J.attribute("version", 1);
    J.attribute("kind", "aggregate");
    if (!stage.empty())
      J.attribute("stage", stage);
    J.attribute("evaluate_only", evaluateOnly);
    // The budgets this census was taken under, ALWAYS the full effective set
    // rather than just the overrides. The point of tunable knobs is producing
    // many censuses with different values, and two such censuses are
    // indistinguishable after the fact unless the values ride in the artifact
    // -- a counter total means nothing without the cap it was measured against.
    // Emitted unconditionally so a reader never has to know what the defaults
    // were on the day the run happened.
    J.attributeObject("knobs", [&] {
      for (const cir::OptKnobPassSpec &p : cir::getOptKnobRegistry())
        J.attributeObject(p.pass, [&] {
          for (const cir::OptKnobSpec &k : p.knobs)
            J.attribute(k.name,
                        static_cast<int64_t>(knobs.get(p.pass, k.name)));
        });
    });
    J.attributeArray("passes", [&] {
      for (const cir::OptPassAggregate &agg : aggs) {
        J.object([&] {
          J.attribute("pass", agg.pass);
          J.attribute("applied", static_cast<int64_t>(agg.applied));
          J.attributeArray("rejects", [&] {
            for (const cir::OptRejectCount &r : agg.rejects) {
              J.object([&] {
                J.attribute("reason", r.reason);
                J.attribute("category", cir::optRejectCategoryName(r.category));
                J.attribute("count", static_cast<int64_t>(r.count));
              });
            }
          });
          if (!agg.detectors.empty()) {
            J.attributeArray("detectors", [&] {
              for (const cir::OptRejectCount &d : agg.detectors) {
                J.object([&] {
                  J.attribute("reason", d.reason);
                  J.attribute("category",
                              cir::optRejectCategoryName(d.category));
                  J.attribute("count", static_cast<int64_t>(d.count));
                });
              }
            });
          }
        });
      }
    });
  });
  os << "\n";
  return os.str();
}

// Verify -fclangir-opt-evaluate-only turns the FunctionDevirt pass
// (cir-function-devirt) into an analysis-only / dry run for BOTH the
// intra-procedural devirtualization and the interprocedural (IPA)
// clone-and-specialize path: the pass still performs its real detection and
// classification -- emitting the applied remark and bumping the
// NumDevirtIntra / NumIPADevirt ALWAYS_ENABLED_STATISTIC counters -- but skips
// the IR-mutating transforms (no indirect-call rewrite, and NO specialized
// clone materialized / call site redirected), leaving the IR unmutated.
//
// The evaluate-only
// "would-fire" count must equal exactly what a normal transform run fires on,
// with zero IR mutation.
//
// The -print-stats counter dump needs an asserts build, so the whole test is
// gated on it (same as vector-reserve-opt-evaluate-only.cpp in this directory).
// REQUIRES: asserts

#include <functional>

// Intra: a local stateless std::function is constructed from a lambda and
// invoked in the same function -> the call through the type-erasure invoker is
// devirtualized to a direct call to the lambda's operator().
int test_lambda_basic() {
  std::function<int(int)> fn = [](int x) { return x * 2; };
  return fn(21);
}

// IPA: `apply` only invokes its std::function parameter (never stores/returns/
// escapes it), and the caller passes a known callable -> the pass clones and
// specializes `apply` and redirects the call site to the clone.
static int apply(std::function<int(int)> f, int x) { return f(x); }
int caller_ipa() { return apply([](int y) { return y + 1; }, 41); }

//===----------------------------------------------------------------------===//
// (1) Applied remarks still fire under evaluate-only (with
//     -fclangir-emit-pass-remarks + -Rpass): the pass classified both the intra
//     site and the IPA site as devirtualizable even though it did not transform.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -fclangir-opt-evaluate-only -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-function-devirt -std=c++17 -fcxx-exceptions -fexceptions \
// RUN:   -emit-cir -S %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=EVAL-REMARK
//
// EVAL-REMARK-DAG: remark: devirtualized std::function call{{.*}}-Rpass=cir-function-devirt
// EVAL-REMARK-DAG: remark: function devirt: redirected to specialized callee (IPA){{.*}}-Rpass=cir-function-devirt

//===----------------------------------------------------------------------===//
// (2) Intra: under evaluate-only the transform did NOT run -- the call site in
//     test_lambda_basic keeps its std::function::operator() invoker call and is
//     NOT rewritten to a direct call to the lambda body.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-opt-evaluate-only \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=EVAL-IR
//
// EVAL-IR-LABEL: cir.func{{.*}}@_Z17test_lambda_basicv
// EVAL-IR: cir.call exception @_ZNKSt8functionIFiiEEclEi
// EVAL-IR: cir.func

//===----------------------------------------------------------------------===//
// (3) Intra control: a normal (transform) run DOES rewrite the call site in
//     test_lambda_basic to a direct call to the lambda's operator(), and the
//     std::function invoker call is gone from that function body. This confirms
//     it is evaluate-only that suppressed the mutation, not the input shape.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=XFORM-IR
//
// XFORM-IR-LABEL: cir.func{{.*}}@_Z17test_lambda_basicv
// XFORM-IR: cir.call exception @_ZZ17test_lambda_basicvENK3$_0clEi
// XFORM-IR-NOT: @_ZNKSt8functionIFiiEEclEi
// XFORM-IR: cir.func

//===----------------------------------------------------------------------===//
// (4) IPA: under evaluate-only NO specialized clone is materialized (the pass
//     records the would-fire signal but never creates a `.devirt.` clone).
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -fclangir-opt-evaluate-only -std=c++17 -fcxx-exceptions -fexceptions \
// RUN:   -emit-cir %s -o - 2>/dev/null | FileCheck %s --check-prefix=EVAL-IPA-IR
//
// EVAL-IPA-IR-NOT: .devirt.

//===----------------------------------------------------------------------===//
// (5) IPA control: a normal (transform) run materializes the specialized clone.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=XFORM-IPA-IR
//
// XFORM-IPA-IR: .devirt.

//===----------------------------------------------------------------------===//
// (6) The applied counters are IDENTICAL with and without evaluate-only
//     (detection is unchanged): both the intra and the IPA run report the SAME
//     NumDevirtIntra / NumIPADevirt value. Each STATS check-prefix is run
//     against BOTH command lines (transform vs evaluate-only).
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -Xclang -print-stats \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STATS-INTRA
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-opt-evaluate-only \
// RUN:   -Xclang -print-stats \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STATS-INTRA
//
// STATS-INTRA: {{^ *}}1 cir-function-devirt {{.*}}intra-procedural type-erased call sites devirtualized
//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -Xclang -print-stats \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STATS-IPA
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -fclangir-opt-evaluate-only -Xclang -print-stats \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STATS-IPA
//
// STATS-IPA: {{^ *}}1 cir-function-devirt {{.*}}interprocedural type-erased call sites devirtualized

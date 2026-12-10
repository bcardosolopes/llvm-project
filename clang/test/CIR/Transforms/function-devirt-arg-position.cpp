// "devirt arg-position operands" drill.
//
// FINDING (soundness-first): when a std::function's known callable appears as a
// NON-ZERO (argument) operand of a call -- i.e. the std::function is *passed
// into a callee* rather than invoked locally -- the actual operator() invocation
// lives inside the CALLEE, not in the caller. There is therefore nothing at the
// arg-position use in the caller to rewrite: a caller-side "arg-position devirt"
// is neither possible nor sound (the callee could, in principle, reassign/swap
// the std::function through the pointer). The ONLY sound per-TU recovery is
// interprocedural specialization, which this pass ALREADY implements via the
// interprocedural path (-fclangir-function-devirt-ipa): trace the arg to its
// converting ctor, prove the callee only invokes the parameter, then
// clone+specialize the callee. Without that flag the arg-position site is
// (correctly) rejected -- it is a missed remark, never an applied transform;
// with it, the site is a real devirtualization.
//
// The residual that the interprocedural path still cannot lift per-TU is the
// *transitive* case, where a callee forwards its std::function parameter into
// yet another call instead of invoking it ("callee parameter is not
// devirtualizable"): recovering it needs bounded transitive specialization, and
// it is cross-TU/LTO-shaped when the callees are not all in the TU . This test does not force that case; it locks the boundary that
// the arg-position count is the interprocedural opportunity, not a missing
// intra-procedural transform.
//
// REQUIRES: asserts

#include <functional>

// `sink` only INVOKES its std::function parameter (never stores/returns/escapes
// it) -> its parameter is devirtualizable across the call boundary.
static int sink(std::function<int(int)> f, int x) { return f(x); }

// Arg-position, single hop: the lambda-backed std::function is materialized in
// the caller and passed as a non-this (argument) operand to `sink`.
int caller_argpos() { return sink([](int y) { return y + 1; }, 7); }

//===----------------------------------------------------------------------===//
// (1) Intra-only run (no interprocedural flag): the arg-position std::function
//     is DETECTED and REJECTED (a missed remark), and NO devirtualization
//     transform fires -- neither an intra-procedural direct-call rewrite nor an
//     interprocedural redirect. Documents that there is no sound caller-side
//     arg-position transform.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-function-devirt -Rpass-missed=cir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=ARGREJECT
//
// ARGREJECT: remark: rejected:{{.*}}-Rpass-missed=cir-function-devirt
// ARGREJECT-NOT: remark: devirtualized std::function call
// ARGREJECT-NOT: remark: function devirt: redirected to specialized callee

//===----------------------------------------------------------------------===//
// (2) Interprocedural run (would-fire signal, via evaluate-only so no clone is
//     materialized): the SAME arg-position site fires -- the callee is
//     specialized and the call redirected. This is the sound recovery
//     mechanism (already implemented); no new caller-side transform is
//     warranted.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -fclangir-opt-evaluate-only -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=ARGIPA
//
// ARGIPA: remark: function devirt: redirected to specialized callee{{.*}}-Rpass=cir-function-devirt

//===----------------------------------------------------------------------===//
// (3) Interprocedural transform run: a specialized `.devirt.` clone is
//     materialized for the arg-position call (proves (2) is a real devirt, not
//     just a counted signal).
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=ARGCLONE
//
// ARGCLONE: .devirt.

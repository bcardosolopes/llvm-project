// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu \
// RUN:   -O2 -fclangir -emit-cir -mllvm -clangir-loop-opt=licm,parallel,object-model \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu \
// RUN:   -menable-no-nans -menable-no-infs -O2 -fclangir -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=licm %s -o %t.fm.cir
// RUN: FileCheck %s --check-prefix=FM --input-file=%t.fm.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu \
// RUN:   -O2 -fclangir -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies:
// 1. IEEE-754 FP division (`1.0f / sqrtf(var + eps)`, `1.0f / scale`) hoists
//    before `cir.for` in `transformLicm` (with `nnan`/`ninf` stripped under
//    `-ffast-math`), while integer `Div`/`Rem` NEVER hoists (zero SIGFPE risk).
// 2. Non-interposable defined scalar math wrappers containing native CIR
//    transcendentals/bit ops and IEEE-754 FP division (`sigmoid(x) = 1.0f /
//    (1.0f + expf(-x))`, `popcnt_mix`) qualify as `isPureScalarMathCall`,
//    unlocking both `transformParallel` (`cir.loop_parallel`) and invariant
//    hoisting of `sigmoid(bias)`.

#include "Inputs/loop-opt-std.h"

extern "C" {
float expf(float);
float sqrtf(float);
}

static float sigmoid(float x) noexcept { return 1.0f / (1.0f + expf(-x)); }
static unsigned popcnt_mix(unsigned x) noexcept {
  return static_cast<unsigned>(__builtin_popcount(x)) ^ __builtin_bswap32(x);
}

// 1. Hoists invariant `sigmoid(bias)` and `1.0f / sqrtf(var + eps)` before
//    `cir.for` and marks the `sigmoid(in[i])` loop parallel!
// CIR-LABEL: cir.func dso_local @_Z21pos_layernorm_sigmoid
// CIR: cir.call @_ZL7sigmoidf
// CIR: cir.sqrt
// CIR: cir.binop(div,
// CIR: cir.for
// CIR: parallel = true
// CIR: cir.return
void pos_layernorm_sigmoid(const std::vector<float> &in,
                           std::vector<float> &out, float var, float eps,
                           float bias) {
  unsigned long n = in.size();
  for (unsigned long i = 0; i < n; ++i)
    out[i] = sigmoid(in[i]) * (1.0f / sqrtf(var + eps)) + sigmoid(bias);
}

// 2. Defined bit-manipulation wrapper (`__builtin_popcount` + `bswap32`)
//    hoists invariant `popcnt_mix(seed)` and marks the loop parallel!
// CIR-LABEL: cir.func dso_local @_Z14pos_popcnt_mix
// CIR: cir.call @_ZL10popcnt_mixj
// CIR: cir.for
// CIR: parallel = true
// CIR: cir.return
void pos_popcnt_mix(const std::vector<unsigned> &in,
                    std::vector<unsigned> &out, unsigned seed) {
  unsigned long n = in.size();
  for (unsigned long i = 0; i < n; ++i)
    out[i] = popcnt_mix(in[i]) ^ popcnt_mix(seed);
}

// 3. NEGATIVE: integer `Div` and `Rem` (`a / b`, `a % b`) MUST stay inside
//    `cir.for` (potential SIGFPE on `b == 0` in 0-trip loops)!
// CIR-LABEL: cir.func dso_local @_Z11neg_int_divPKiPimii
// CIR-NOT: cir.binop(div,
// CIR-NOT: cir.binop(rem,
// CIR: cir.for
// CIR: cir.binop(div,
// CIR: cir.binop(rem,
// CIR: cir.return
void neg_int_div(const int *in, int *out, unsigned long n, int a, int b) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + (a / b) + (a % b);
}

// 4. Fast-math 0-trip guard: hoisted FP `div` strips `nnan`/`ninf`!
// FM-LABEL: cir.func dso_local @_Z16pos_fastmath_divPKfPfmff
// FM: cir.binop(div,
// FM-NOT: nnan
// FM-NOT: ninf
// FM: cir.for
// FM-NOT: cir.binop(div,
// FM: cir.return
void pos_fastmath_div(const float *in, float *out, unsigned long n, float a,
                      float b) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + (a / b);
}

// OFF-LABEL: cir.func dso_local @_Z16pos_fastmath_divPKfPfmff
// OFF-NOT: cir.binop(div,
// OFF: cir.for
// OFF: cir.binop(div,

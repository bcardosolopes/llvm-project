// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fmath-errno -emit-cir -mllvm -clangir-loop-opt=bounds,parallel,licm,object-model \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fmath-errno -pic-level 2 -fsemantic-interposition -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=bounds,parallel,object-model %s -o %t.pic.cir
// RUN: FileCheck %s --check-prefix=PIC --input-file=%t.pic.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fmath-errno -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopAnalysis::effectsOf recognizes pure zero-memory CUDA libdevice
// (`__nv_*`), no-errno C99 scalar math, and non-interposable poison-free pure
// scalar wrappers as memory-free & non-throwing, unlocking:
// 1. `transformParallel` (`loopHint = {parallel = true}` on `std::vector`).
// 2. `transformLicm` hoisting of invariant memory loads (`cfg.scale`) across
//    pure scalar calls.
// Negatives: mutating helper, errno-setting `tgammaf`, trapping `div_helper`,
// and interposable external wrappers under `-fPIC -fsemantic-interposition`
// keep `parallel` unset.

#include "Inputs/loop-opt-std.h"

extern "C" {
float cbrtf(float);
float tgammaf(float);
float __nv_fmaf_rn(float, float, float);
float __nv_saturatef(float);
}

struct Params {
  float scale;
  float bias;
};

static int g_mut = 0;

static float pure_nv_wrap(float x, float s, float b) noexcept {
  return __nv_saturatef(__nv_fmaf_rn(x, s, b));
}
static float pure_affine(float x, float s, float b) noexcept {
  return x * s + b;
}
static int div_helper(int a, int b) noexcept { return a / b; }
static float mut_helper(float x) noexcept {
  ++g_mut;
  return x;
}
float ext_interp_helper(float x, float s) noexcept { return x + s; }

// 1. Positive: `pure_nv_wrap` + `pure_affine` + `cbrtf` are memory-free ->
//    `cfg.scale` hoists BEFORE `cir.for` AND loop gets `parallel = true`!
// CIR-LABEL: cir.func dso_local @_Z20pos_parallel_and_memRNSt3__16vectorIfNS_9allocatorIfEEEERK6Params
// CIR: cir.get_member {{.*}} {name = "scale"}
// CIR: cir.for
// CIR: loopHint = {{{.*}}parallel = true
// CIR: cir.return
void pos_parallel_and_mem(std::vector<float> &v, const Params &cfg) {
  for (auto &x : v) {
    float r = pure_nv_wrap(x, cfg.scale, cfg.bias);
    x = pure_affine(cbrtf(r), cfg.scale, cfg.bias);
  }
}

// 2. NEGATIVE: mutating helper MUST NOT mark loop parallel!
// CIR-LABEL: cir.func dso_local @_Z14neg_mut_helperRNSt3__16vectorIfNS_9allocatorIfEEEERK6Params
// CIR: cir.for
// CIR-NOT: parallel = true
// CIR: cir.return
void neg_mut_helper(std::vector<float> &v, const Params &cfg) {
  for (auto &x : v)
    x = mut_helper(x) + cfg.scale;
}

// 3. NEGATIVE: errno-setting `tgammaf` MUST NOT mark loop parallel!
// CIR-LABEL: cir.func dso_local @_Z11neg_tgammafRNSt3__16vectorIfNS_9allocatorIfEEEERK6Params
// CIR: cir.for
// CIR-NOT: parallel = true
// CIR: cir.return
void neg_tgammaf(std::vector<float> &v, const Params &cfg) {
  for (auto &x : v)
    x = tgammaf(x) + cfg.scale;
}

// 4. NEGATIVE: trapping `div_helper` MUST NOT mark loop parallel!
// CIR-LABEL: cir.func dso_local @_Z14neg_div_helperRNSt3__16vectorIiNS_9allocatorIiEEEE
// CIR: cir.for
// CIR-NOT: parallel = true
// CIR: cir.return
void neg_div_helper(std::vector<int> &v) {
  for (auto &x : v)
    x = div_helper(x, 3);
}

// 5. NEGATIVE under `-fPIC -fsemantic-interposition`: non-`dso_local` external
//    wrapper may be interposed -> MUST NOT mark loop parallel!
// PIC-LABEL: cir.func @_Z14neg_ext_interpRNSt3__16vectorIfNS_9allocatorIfEEEERK6Params
// PIC: cir.for
// PIC-NOT: parallel = true
// PIC: cir.return
void neg_ext_interp(std::vector<float> &v, const Params &cfg) {
  for (auto &x : v)
    x = ext_interp_helper(x, cfg.scale);
}

// OFF-LABEL: cir.func dso_local @_Z20pos_parallel_and_mem
// OFF-NOT: parallel = true
// OFF: cir.for

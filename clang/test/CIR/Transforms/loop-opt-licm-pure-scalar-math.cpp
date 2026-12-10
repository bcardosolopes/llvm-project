// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -clangir-loop-opt=licm %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -pic-level 2 -fsemantic-interposition -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=licm %s -o %t.pic.cir
// RUN: FileCheck %s --check-prefix=PIC --input-file=%t.pic.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopOptPass::transformLicm hoists 0-trip-safe invariant pure scalar
// math calls (C99 no-errno math, CUDA `__nv_*` libdevice, and non-interposable
// pure single-block scalar wrappers), while keeping errno-setting host `sqrtf`,
// trapping `div` helpers, mutating helpers, and interposable external wrappers
// under `-fPIC -fsemantic-interposition` inside `cir.for`.

extern "C" {
float cbrtf(float);
float fmaxf(float, float);
float tgammaf(float);
float __nv_fmaf_rn(float, float, float);
float __nv_saturatef(float);
}

static int g_counter = 0;

static float pure_nv_wrap(float a, float b, float c) noexcept {
  return __nv_saturatef(__nv_fmaf_rn(a, b, c));
}
static float pure_affine(float a, float b, float c) noexcept {
  return a * b + c;
}
static int div_helper(int a, int b) noexcept { return a / b; }
static int nsw_add_helper(int a, int b) noexcept { return a + b; }
static float mut_helper(float x) noexcept {
  ++g_counter;
  return x;
}
float ext_interp_helper(float a, float b) noexcept { return a + b; }

// 1. Positive: C99 no-errno `cbrtf` + `fmaxf` (`cir.fmaxnum`) + pure CUDA
//    wrapper + inline `pure_affine` ALL hoist BEFORE `cir.for`!
// CIR-LABEL: cir.func dso_local @_Z19pos_licm_pure_callsPKfPfmfff
// CIR: cir.call @cbrtf(
// CIR: cir.fmaxnum
// CIR: cir.call @_ZL12pure_nv_wrapfff(
// CIR: cir.call @_ZL11pure_affinefff(
// CIR: cir.for
// CIR-NOT: cir.call @cbrtf(
// CIR-NOT: cir.call @_ZL12pure_nv_wrapfff(
// CIR-NOT: cir.call @_ZL11pure_affinefff(
// CIR: cir.return
void pos_licm_pure_calls(const float *in, float *out, unsigned long n,
                         float a, float b, float c) {
  for (unsigned long i = 0; i < n; ++i) {
    float r = cbrtf(a);
    float m = fmaxf(r, b);
    float s = pure_nv_wrap(m, b, c);
    float t = pure_affine(s, b, c);
    out[i] = in[i] + t;
  }
}

// 2. NEGATIVE: host `tgammaf` can set `errno` -> stays inside loop!
// CIR-LABEL: cir.func dso_local @_Z16neg_host_tgammafPKfPfmf
// CIR-NOT: cir.call @tgammaf(
// CIR: cir.for
// CIR: cir.call @tgammaf(
// CIR: cir.return
void neg_host_tgammaf(const float *in, float *out, unsigned long n, float x) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + tgammaf(x);
}

// 3. NEGATIVE: `div_helper` can trap on `b == 0` when `n == 0` -> stays in loop!
// CIR-LABEL: cir.func dso_local @_Z14neg_div_helperPKiPimii
// CIR-NOT: cir.call @_ZL10div_helperii(
// CIR: cir.for
// CIR: cir.call @_ZL10div_helperii(
// CIR: cir.return
void neg_div_helper(const int *in, int *out, unsigned long n, int a, int b) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + div_helper(a, b);
}

// 4. NEGATIVE: mutating helper (`++g_counter`) -> stays in loop!
// CIR-LABEL: cir.func dso_local @_Z14neg_mut_helperPKfPfmf
// CIR-NOT: cir.call @_ZL10mut_helperf(
// CIR: cir.for
// CIR: cir.call @_ZL10mut_helperf(
// CIR: cir.return
void neg_mut_helper(const float *in, float *out, unsigned long n, float x) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + mut_helper(x);
}

// 5. NEGATIVE: potentially-poisoning shift (`a << s`) and `nsw` integer wrapper
//    MUST stay inside `cir.for` (never feed poison to a `noundef` call on a
//    0-trip loop)!
// CIR-LABEL: cir.func dso_local @_Z19neg_poison_0trip_shPKfPfmii
// CIR-NOT: cir.call @cbrtf(
// CIR: cir.for
// CIR: cir.call @cbrtf(
// CIR: cir.return
void neg_poison_0trip_sh(const float *in, float *out, unsigned long n, int a,
                         int s) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + cbrtf(float(a << s));
}

// CIR-LABEL: cir.func dso_local @_Z15neg_nsw_wrapperPKiPimii
// CIR-NOT: cir.call @_ZL14nsw_add_helperii(
// CIR: cir.for
// CIR: cir.call @_ZL14nsw_add_helperii(
// CIR: cir.return
void neg_nsw_wrapper(const int *in, int *out, unsigned long n, int a, int b) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + nsw_add_helper(a, b);
}

// 6. NEGATIVE under `-fPIC -fsemantic-interposition`: non-`dso_local` external
//    wrapper may be interposed -> MUST stay inside `cir.for`!
// PIC-LABEL: cir.func @_Z20neg_ext_interp_callePKfPfmff
// PIC-NOT: cir.call @_Z17ext_interp_helperff(
// PIC: cir.for
// PIC: cir.call @_Z17ext_interp_helperff(
// PIC: cir.return
void neg_ext_interp_calle(const float *in, float *out, unsigned long n,
                          float a, float b) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + ext_interp_helper(a, b);
}

// OFF-LABEL: cir.func dso_local @_Z19pos_licm_pure_callsPKfPfmfff
// OFF: cir.for
// OFF: cir.call @cbrtf(

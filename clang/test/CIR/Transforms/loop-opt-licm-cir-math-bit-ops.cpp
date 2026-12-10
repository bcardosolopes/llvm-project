// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=licm %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -menable-no-infs -menable-no-nans -fno-signed-zeros -freciprocal-math \
// RUN:   -mreassociate -fapprox-func -emit-cir -mllvm -clangir-loop-opt=licm \
// RUN:   %s -o %t.fm.cir
// RUN: FileCheck %s --check-prefix=FM --input-file=%t.fm.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fmath-errno -emit-cir -mllvm -clangir-loop-opt=licm %s -o %t.err.cir
// RUN: FileCheck %s --check-prefix=ERR --input-file=%t.err.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `LoopOpt::transformLicm` hoists 0-trip-safe native CIR math and
// bit-manipulation ops (`cir.exp`, `cir.sqrt`, `cir.fmaxnum`, `cir.bit.popcount`,
// `cir.bswap`), strips `nnan`/`ninf` fast-math flags on speculatively hoisted
// ops (and rejects `nnan`/`ninf` wrappers in `isPureScalarMathCall`), while
// keeping `poison_zero` `cir.bit.clz`, `cir.lround`, and `-fmath-errno` `expf`
// inside `cir.for`.

extern "C" {
float expf(float);
float sqrtf(float);
float cbrtf(float);
float fmaxf(float, float);
long lroundf(float);
}

static float fm_wrap(float x, float y) noexcept { return x * y + 1.0f; }
static float wrap_cbrt(float x) noexcept { return cbrtf(x); }

// 1. Positive: `cir.exp`, `cir.sqrt`, `cir.fmaxnum`, `cir.popcount`, and
//    `cir.byte_swap` hoist BEFORE `cir.for`!
// CIR-LABEL: cir.func dso_local @_Z17pos_hoist_cir_opsPKfPfmffjj
// CIR: cir.exp
// CIR: cir.sqrt
// CIR: cir.fmaxnum
// CIR: cir.popcount
// CIR: cir.byte_swap
// CIR: cir.for
// CIR-NOT: cir.exp
// CIR-NOT: cir.sqrt
// CIR-NOT: cir.fmaxnum
// CIR-NOT: cir.popcount
// CIR-NOT: cir.byte_swap
// CIR: cir.return
// ERR-LABEL: cir.func dso_local @_Z17pos_hoist_cir_opsPKfPfmffjj
// ERR: cir.for
// ERR: cir.call @expf
// ERR: cir.return
void pos_hoist_cir_ops(const float *in, float *out, unsigned long n, float a,
                       float b, unsigned mask, unsigned tag) {
  for (unsigned long i = 0; i < n; ++i) {
    float s = expf(a) + sqrtf(b) + fmaxf(a, b);
    unsigned bits = static_cast<unsigned>(__builtin_popcount(mask)) +
                    __builtin_bswap32(tag);
    out[i] = in[i] + s + static_cast<float>(bits);
  }
}

// 2. Fast-math 0-trip poison guard: hoisted `cir.sqrt` strips `nnan`/`ninf`,
//    while `fm_wrap` and `cbrtf`/`wrap_cbrt` carrying `nnan`/`ninf` or
//    `no-nans-fp-math`/`no-infs-fp-math` stay inside `cir.for`!
// FM-LABEL: cir.func dso_local @_Z18pos_fastmath_stripPKfPfmff
// FM: cir.sqrt {{.*}} : !cir.float
// FM-NOT: nnan
// FM-NOT: ninf
// FM-NOT: cir.call @cbrtf
// FM-NOT: cir.call @_ZL9wrap_cbrtf
// FM: cir.for
// FM-NOT: cir.sqrt
// FM: cir.call @_ZL7fm_wrapff
// FM: cir.call @cbrtf
// FM: cir.call @_ZL9wrap_cbrtf
// FM: cir.return
void pos_fastmath_strip(const float *in, float *out, unsigned long n, float a,
                        float b) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = in[i] + sqrtf(a) + fm_wrap(a, b) + cbrtf(a) + wrap_cbrt(b);
}

// 3. NEGATIVE: `__builtin_clz` (`poison_zero`) and `lroundf` MUST stay inside
//    `cir.for` (0-trip UB/poison if `x == 0` or `a` overflows `long`)!
// CIR-LABEL: cir.func dso_local @_Z17neg_poison_zero_iPlmjfi
// CIR-NOT: cir.clz
// CIR-NOT: cir.lround
// CIR: cir.for
// CIR: cir.clz
// CIR: cir.lround
// CIR: cir.return
void neg_poison_zero_i(long *out, unsigned long n, unsigned x, float a, int k) {
  for (unsigned long i = 0; i < n; ++i)
    out[i] = static_cast<long>(__builtin_clz(x)) + lroundf(a) + k;
}

// OFF-LABEL: cir.func dso_local @_Z17pos_hoist_cir_ops
// OFF-NOT: cir.exp
// OFF: cir.for
// OFF: cir.exp

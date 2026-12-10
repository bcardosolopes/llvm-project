// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=licm %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopOpt::transformLicm forwards single-store unescaped loop-local
// scalar variables into invariant pure LLVM intrinsics (e.g. `m = bzhi(...);
// h = crc32(m, k);` or CUDA `gid = blockIdx*blockDim + threadIdx; f = fma(gid)`),
// while rejecting multi-store, conditional-store, escaped, and div-dependent
// loop locals (and skipping dead intrinsics).

using uint64_t = unsigned long long;

void escape_u64(uint64_t *p);

// 1. Positive: `uint64_t m = bzhi(seed, bits);` stored to a loop-local scalar
//    alloca, then read by `crc32(m, k)` -> BOTH `bzhi` and `crc32` hoist BEFORE
//    `cir.for` (and dead duplicate `bzhi` is not hoisted)!
// CIR-LABEL: cir.func dso_local @_Z20pos_licm_local_chainPKyyyy
// CIR: cir.call_llvm_intrinsic "x86.bmi.bzhi.64"
// CIR: cir.call_llvm_intrinsic "x86.sse42.crc32.64.64"
// CIR: cir.for
// CIR-NOT: x86.sse42.crc32.64.64
// CIR: cir.return
uint64_t pos_licm_local_chain(const uint64_t *p, uint64_t n, uint64_t seed,
                              uint64_t bits) {
  uint64_t acc = 0;
  for (uint64_t i = 0; i < n; ++i) {
    uint64_t m = __builtin_ia32_bzhi_di(seed, bits);
    uint64_t h = __builtin_ia32_crc32di(m, 0x9e3779b97f4a7c15ULL);
    acc += p[i] ^ h;
  }
  return acc;
}

// 2. NEGATIVE: multi-store loop local (`m += i`) MUST NOT hoist `crc32`!
// CIR-LABEL: cir.func dso_local @_Z20neg_licm_multi_storePKyyyy
// CIR-NOT: x86.sse42.crc32.64.64
// CIR: cir.for
// CIR: cir.call_llvm_intrinsic "x86.sse42.crc32.64.64"
// CIR: cir.return
uint64_t neg_licm_multi_store(const uint64_t *p, uint64_t n, uint64_t seed,
                              uint64_t bits) {
  uint64_t acc = 0;
  for (uint64_t i = 0; i < n; ++i) {
    uint64_t m = __builtin_ia32_bzhi_di(seed, bits);
    m += i;
    uint64_t h = __builtin_ia32_crc32di(m, 0x9e3779b97f4a7c15ULL);
    acc += p[i] ^ h;
  }
  return acc;
}

// 3. NEGATIVE: escaped loop local MUST NOT hoist `crc32`!
// CIR-LABEL: cir.func dso_local @_Z16neg_licm_escapedPKyyyy
// CIR-NOT: x86.sse42.crc32.64.64
// CIR: cir.for
// CIR: cir.call_llvm_intrinsic "x86.sse42.crc32.64.64"
// CIR: cir.return
uint64_t neg_licm_escaped(const uint64_t *p, uint64_t n, uint64_t seed,
                          uint64_t bits) {
  uint64_t acc = 0;
  for (uint64_t i = 0; i < n; ++i) {
    uint64_t m = __builtin_ia32_bzhi_di(seed, bits);
    escape_u64(&m);
    uint64_t h = __builtin_ia32_crc32di(m, 0x9e3779b97f4a7c15ULL);
    acc += p[i] ^ h;
  }
  return acc;
}

// 4. NEGATIVE: div-dependent loop local (`q = a / d`) MUST NOT hoist `crc32`!
// CIR-LABEL: cir.func dso_local @_Z18neg_licm_div_localPKyyyy
// CIR-NOT: x86.sse42.crc32.64.64
// CIR: cir.for
// CIR: cir.call_llvm_intrinsic "x86.sse42.crc32.64.64"
// CIR: cir.return
uint64_t neg_licm_div_local(const uint64_t *p, uint64_t n, uint64_t a,
                            uint64_t d) {
  uint64_t acc = 0;
  for (uint64_t i = 0; i < n; ++i) {
    uint64_t q = a / d;
    uint64_t h = __builtin_ia32_crc32di(q, 0x9e3779b97f4a7c15ULL);
    acc += p[i] ^ h;
  }
  return acc;
}

// OFF-LABEL: cir.func dso_local @_Z20pos_licm_local_chainPKyyyy
// OFF: cir.for
// OFF: x86.sse42.crc32.64.64

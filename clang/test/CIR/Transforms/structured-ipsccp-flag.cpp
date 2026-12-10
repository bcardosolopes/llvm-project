// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-ipsccp{erase-dead-tails=true evaluate-casts=true},cir-symbol-dce)' \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir.func(cir-structured-sccp{erase-dead-tails=true evaluate-casts=true}),cir-symbol-dce)' \
// RUN:   -o - | FileCheck %s --check-prefix=SCCP
//
// A flag that every caller of a local function passes as true decides its
// branch, so the call in the other branch goes and nothing in the unit
// names its callee any more. Per function, the branch stays.

bool encodeYUV(const unsigned char *data, int size);

namespace {
int resizeJpeg(const unsigned char *data, int size, bool preserveColorProfile) {
  if (preserveColorProfile)
    return size / 2;
  if (encodeYUV(data, size))
    return -1;
  return size;
}
} // namespace

int resize(const unsigned char *base, int baseSize, const unsigned char *gain,
           int gainSize) {
  int a = resizeJpeg(base, baseSize, /*preserveColorProfile=*/true);
  int b = resizeJpeg(gain, gainSize, /*preserveColorProfile=*/true);
  return a + b;
}

// CHECK-NOT: encodeYUV
// CHECK-LABEL: cir.func internal private dso_local @_ZN12_GLOBAL__N_110resizeJpegEPKhib(
// CHECK-NOT:     cir.if
// CHECK:         cir.return
// CHECK-NOT: encodeYUV

// SCCP: cir.call @_Z9encodeYUVPKhi(
// SCCP: cir.func private @_Z9encodeYUVPKhi(

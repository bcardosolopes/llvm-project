// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=all,callee-facts \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=all \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NOFACTS
//
// `callee-facts`, which `all` does not include, reads the bodies of small
// callees instead of copying them: a call to a callee that loads and stores
// only its own locals touches nothing of the caller's, and the pointer such
// a callee returns decomposes like the address it computes. The calls stay.

struct Mat {
  float m[16];
  float &at(int i) { return m[i]; }
};

// REMARK: remark: iterations touch disjoint memory: marked parallel
// NOFACTS: remark: not marked parallel: a call the analysis cannot see into
// CHECK-LABEL: cir.func {{.*}} @_Z5scaleR3Mat
// CHECK: cir.call @_ZN3Mat2atEi
// CHECK: parallel = true
void scale(Mat &a) {
  for (int i = 0; i < 16; ++i)
    a.at(i) *= 2.0f;
}

struct M8 {
  float v[8][8];
  float &at(int r, int c) { return v[r][c]; }
};

// The accessor's address is affine in both loops: the nest is interchanged
// with the calls in it.
// REMARK: remark: interchanged a loop nest
// NOFACTS: remark: not interchanged: a call the analysis cannot see into
// CHECK-LABEL: cir.func {{.*}} @_Z6scaleTR2M8
// CHECK: cir.call @_ZN2M82atEii
void scaleT(M8 &a) {
  for (int c = 0; c < 8; ++c)
    for (int r = 0; r < 8; ++r)
      a.at(r, c) *= 2.0f;
}

// A callee that writes through its argument is not memory-free.
void bump(int *p) { ++*p; }
// REMARK: remark: not marked parallel: a call the analysis cannot see into
void bumps(int *p) {
  for (int i = 0; i < 64; ++i)
    bump(p + i);
}

// A weak definition may be replaced at link time: its body is not read.
__attribute__((weak)) int *slot(int *p, int i) { return p + i; }
// REMARK: remark: not marked parallel: a call the analysis cannot see into
void weakfill(int *p) {
  for (int i = 0; i < 64; ++i)
    *slot(p, i) = i;
}

// A parameter the callee assigns does not forward to one value: the
// accessor's address is not decomposed and the loop is not marked parallel.
struct W {
  float v[64];
  float &at(int r, int c, int w) {
    w = 8;
    return v[r * w + c];
  }
};
// REMARK: remark: not marked parallel: a dependence between iterations
void scaleW(W &a, int w) {
  for (int i = 0; i < 8; ++i)
    a.at(i, 1, w) *= 2.0f;
}

// A volatile or atomic access is one the analysis cannot see into, even of
// the callee's own parameter: the callee is not memory-free.
struct AV {
  int v[64];
  int &at(_Atomic(int) i) { return v[i]; }
};
// REMARK: remark: not marked parallel: a call the analysis cannot see into
void atomicfill(AV &a) {
  for (int i = 0; i < 64; ++i)
    a.at(i) = i;
}

// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions \
// RUN:   -emit-cir -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-remarks \
// RUN:   -Rpass=cir-structured-inline %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions \
// RUN:   -emit-cir -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=loops \
// RUN:   -mllvm -clangir-loop-opt=parallel -mllvm -clangir-loop-opt-remarks \
// RUN:   -Rpass=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LOOP
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=parallel \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass-missed=cir-loop-opt %s \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=NOINLINE
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=loops %s -o - \
// RUN:   | FileCheck %s --check-prefix=LOOPSONLY
//
// The structured inliner clones small callees into their callers while the
// loops are still `cir.for`. Parameter and return-value slots are replaced
// by their values, so a loop over `m(i, i)` addresses the member array
// directly and the loop pass can mark it parallel.

struct Mat {
  float v[16];
  float &operator()(int r, int c) { return v[r * 4 + c]; }
};

// REMARK: remark: inlined _ZN3MatclEii
// LOOP: remark: iterations touch disjoint memory: marked parallel
// NOINLINE: remark: not marked parallel: a call the analysis cannot see into
// CHECK-LABEL: cir.func {{.*}} @_Z4diagR3Matf
// CHECK-NOT: cir.call {{(exception )?}}@
// CHECK-NOT: cir.alloca {{.*}}["this"
// CHECK: cir.get_member %{{.*}}[0] {name = "v"}
// CHECK-NEXT: cir.get_element
// CHECK: cir.return
void diag(Mat &m, float k) {
  for (int i = 0; i < 4; ++i)
    m(i, i) *= k;
}

// A small template inlines; the reference it returns becomes the address.
template <class T> const T &pick(const T &a, const T &b) {
  return a < b ? b : a;
}

// REMARK: remark: inlined _Z4pickIfERKT_S2_S2_
// CHECK-LABEL: cir.func {{.*}} @_Z4peakPKfi
// CHECK-NOT: cir.call {{(exception )?}}@
// CHECK: cir.return
float peak(const float *p, int n) {
  float m = 0;
  for (int i = 0; i < n; ++i)
    m = pick(m, p[i]);
  return m;
}

// A return inside a nested region keeps the callee a call.
int early(int x) {
  if (x < 0)
    return 0;
  return x * 2;
}

// CHECK-LABEL: cir.func {{.*}} @_Z10callsEarlyPii
// CHECK: cir.call {{.*}}@_Z5earlyi
void callsEarly(int *a, int n) {
  for (int i = 0; i < n; ++i)
    a[i] = early(a[i]);
}

// A noinline callee and a recursive one stay calls.
__attribute__((noinline)) int twice(int x) { return x * 2; }
int fact(int n) { return n < 2 ? 1 : n * fact(n - 1); }

// CHECK-LABEL: cir.func {{.*}} @_Z6callsNi
// CHECK: cir.call {{.*}}@_Z5twicei
// CHECK: cir.call {{.*}}@_Z4facti
int callsN(int x) { return twice(x) + fact(x); }

// A callee that may throw is not inlined into a `try`, and one inlines
// outside it.
int mayThrow(int);
int wrap(int x) { return mayThrow(x) + 1; }

// CHECK-LABEL: cir.func {{.*}} @_Z5guardi
// CHECK: cir.try
// CHECK: cir.call {{.*}}@_Z4wrapi
// CHECK-LABEL: cir.func {{.*}} @_Z7unguardi
// CHECK-NOT: cir.call {{.*}}@_Z4wrapi
// CHECK: cir.call {{.*}}@_Z8mayThrowi
int guard(int x) {
  try {
    return wrap(x);
  } catch (...) {
    return 0;
  }
}
int unguard(int x) { return wrap(x); }

namespace std {
inline namespace __ndk1 {
template <class T> struct vector {
  T *b, *e;
  unsigned long size() const { return e - b; }
};
} // namespace __ndk1
} // namespace std

// A member of a std container stays a call, which the loop pass reads.
// CHECK-LABEL: cir.func {{.*}} @_Z5countRKNSt6__ndk16vectorIiEE
// CHECK: cir.call {{.*}}@_ZNKSt6__ndk16vectorIiE4sizeEv
unsigned long count(const std::vector<int> &v) { return v.size(); }

// A constant argument makes the inlined `cir.select` constant: the pass
// folds it, since the lowering to the LLVM dialect cannot.
int pick(bool b) { return b ? 7 : 3; }

// With the `loops` policy only calls inside a loop are inlined: the inliner
// exists to show the loop pass what a call in a loop does.
// LOOPSONLY-LABEL: cir.func {{.*}} @_Z8use_pickv
// LOOPSONLY: cir.call {{(exception )?}}@_Z4pickb
// CHECK-LABEL: cir.func {{.*}} @_Z8use_pickv
// CHECK-NOT: cir.select
// CHECK: %[[THREE:.*]] = cir.const #cir.int<3> : !s32i
// CHECK-NOT: cir.select
// CHECK: cir.return
int use_pick() { return pick(false); }

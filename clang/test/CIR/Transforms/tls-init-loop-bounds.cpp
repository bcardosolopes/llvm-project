// RUN: split-file --leading-lines %s %t
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1000 \
// RUN:   -mllvm -clangir-loop-opt=bounds,interchange,array-bounds \
// RUN:   %t/nest.cpp -o - | FileCheck %s --check-prefix=NEST
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -I %S -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-loop-opt=all,census -mllvm -clangir-loop-opt-remarks \
// RUN:   -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt %t/range.cpp \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=RANGE

// The structured inliner copies the access in a thread_local's wrapper into
// the caller, marked `tls_init`: it stands for the initializer. The loop pass
// does not hoist it as a loop bound, and does not take a container as
// unchanged between `begin()` and `end()` when it is between them. A global
// without an initializer to run is a twin that is transformed.

//--- nest.cpp
extern "C" int printf(const char *, ...);
int g() {
  printf("tn init ran\n");
  return 32;
}
thread_local int tn = g();
int k = 7;

// The bound of the inner loop names `tn`, so it calls `_ZTH2tn` first. The
// nest runs nothing when `n` is 0, and then the initializer must not run.
// NEST-LABEL: cir.func {{.*}}@_Z5scaleRA32_A32_ffi
// NEST-NOT:     cir.call @_ZTH2tn
// NEST:         cir.for
// NEST-NOT:     cir.return
// NEST:         cir.for
// NEST-NOT:     cir.return
// NEST:         cir.call @_ZTH2tn()
// NEST:         cir.return
__attribute__((noinline)) void scale(float (&m)[32][32], float x, int n) {
  for (int j = 0; j < n; ++j)
    for (int i = 0; i < (int)((unsigned long)&tn & 31); ++i)
      m[i][j] *= x;
}

// NEST-LABEL: cir.func {{.*}}@_Z10scale_twinRA32_A32_ffi
// NEST:         cir.get_global @k
// NEST:         cir.for
// NEST:         cir.return
__attribute__((noinline)) void scale_twin(float (&m)[32][32], float x, int n) {
  for (int j = 0; j < n; ++j)
    for (int i = 0; i < (int)((unsigned long)&k & 31); ++i)
      m[i][j] *= x;
}

//--- range.cpp
#include "Inputs/loop-opt-std.h"
struct T {
  T();
  int v;
};
thread_local T t;
thread_local int c = 3;

// RANGE-DAG: "func":"_Z3sumRNSt3__16vectorIiNS_9allocatorIiEEEE"{{.*}}"entry_trip":"none"
__attribute__((noinline)) int sum(std::vector<int> &v) {
  int s = 0;
  for (auto it = v.begin(), e = ((void)t, v.end()); it != e; ++it)
    s += *it;
  return s;
}

// RANGE-DAG: "func":"_Z8sum_twinRNSt3__16vectorIiNS_9allocatorIiEEEE"{{.*}}"entry_trip":"container-size"
__attribute__((noinline)) int sum_twin(std::vector<int> &v) {
  int s = 0;
  for (auto it = v.begin(), e = ((void)c, v.end()); it != e; ++it)
    s += *it;
  return s;
}

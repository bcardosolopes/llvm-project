// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s \
// RUN:   -o /dev/null 2>&1 | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=census -Rpass-analysis=cir-loop-opt %s \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=EH
//
// cir-loop-opt recognizes the iteration space of counted loops and of
// pointer-like ranges, and says why it leaves the others alone.

#include "Inputs/loop-opt-std.h"

void ext(int) noexcept;

int counted(const int *a, int n) {
  int s = 0;
  // CHECK: remark: {{.*}}"raised":true,"kind":"counted"
  for (int i = 0; i < n; ++i)
    s += a[i];
  return s;
}

int range_vector(const std::vector<int> &v) {
  int s = 0;
  // CHECK: remark: {{.*}}"raised":true,"kind":"range-wrap","container":"vector"
  for (int x : v)
    s += x;
  return s;
}

int range_array(const std::array<int, 4> &a) {
  int s = 0;
  // CHECK: remark: {{.*}}"raised":true,"kind":"range-ptr","trip":4,"container":"array"
  for (int x : a)
    s += x;
  return s;
}

int range_carray() {
  int m[6] = {1, 2, 3, 4, 5, 6};
  int s = 0;
  // CHECK: remark: {{.*}}"raised":true,"kind":"range-ptr","trip":6
  for (int x : m)
    s += x;
  return s;
}

long mixed_sign(const std::vector<long> &v) {
  long s = 0;
  // `(size_t)i < v.size()` with a signed i.
  // CHECK: remark: {{.*}}"raised":true,"kind":"counted","container":"vector","bound_in_cond":true
  for (int i = 0; i < v.size(); ++i)
    s += v[i];
  return s;
}

int with_return(const int *a, int n) {
  // CHECK: remark: {{.*}}"raised":false,"reason":"return"
  for (int i = 0; i < n; ++i)
    if (a[i] == 0)
      return i;
  return -1;
}

int with_break(const int *a, int n) {
  int s = 0;
  // CHECK: remark: {{.*}}"raised":false,"reason":"break"
  for (int i = 0; i < n; ++i) {
    if (a[i] == 0)
      break;
    s += a[i];
  }
  return s;
}

void size_may_change(std::vector<int> &v) {
  // push_back may change the size, so the bound is not invariant.
  // CHECK: remark: {{.*}}"raised":false,"reason":"bound-container-may-change"
  for (size_t i = 0; i < v.size(); ++i)
    if (v[i] == 3)
      v.push_back(4);
}

void unknown_call(std::vector<int> &v) {
  // ext may reach v, which the caller owns.
  // CHECK: remark: {{.*}}"raised":false,"reason":"bound-container-may-change"
  for (size_t i = 0; i < v.size(); ++i)
    ext(v[i]);
}

int local_container(int n) {
  std::vector<int> v(n);
  int s = 0;
  // ext cannot reach a local vector whose address never escapes.
  // CHECK: remark: {{.*}}"raised":true,"kind":"counted","container":"vector"
  for (size_t i = 0; i < v.size(); ++i) {
    ext(i);
    s += v[i];
  }
  return s;
}

int iv_escapes(const int *a, int n) {
  int s = 0;
  int i;
  // CHECK: remark: {{.*}}"raised":false,"reason":"iv-used-after-loop","in_place":true
  for (i = 0; i < n; ++i)
    s += a[i];
  return s + i;
}

void count_down(int *a, int n) {
  // CHECK: remark: {{.*}}"raised":false,"reason":"count-down"
  for (int i = n - 1; i >= 0; --i)
    a[i] = 0;
}

void while_loop(int *a, int n) {
  int i = 0;
  // CHECK: remark: {{.*}}"op":"cir.while"{{.*}}"raised":false,"reason":"not-a-for"
  while (i < n)
    a[i++] = 0;
}

void macro_body(int *a) {
  // CHECK: remark: {{.*}}"op":"cir.do"{{.*}}"cond_const":false{{.*}}"reason":"not-a-for"
  do {
    a[0] = 1;
  } while (0);
}

// Exactly one push_back per iteration, on a vector the loop does not change:
// the export for capacity proofs. The trip count at entry is a constant.
void append_each(std::vector<int> &dst, const std::array<int, 4> &a) {
  // CHECK: remark: {{.*}}"entry_trip":"constant","appends_once":1,"raised":true
  for (int x : a)
    dst.push_back(x);
}

// `push_back(i)` reads the counter through a reference: only the in-place
// transforms take the loop, and the export still sees one append per
// iteration.
void append_counter(std::vector<int> &dst) {
  // CHECK: remark: {{.*}}"raised":false,"reason":"iv-escapes","in_place":true,"appends_once":1
  for (int i = 0; i < 8; ++i)
    dst.push_back(i);
}

// With exceptions, the push_back sits in the body of a cleanup scope for
// `g`, which runs in every iteration.
struct Guard {
  ~Guard();
};
void append_guarded(std::vector<int> &dst, const std::array<int, 4> &a) {
  // EH: remark: {{.*}}"entry_trip":"constant","appends_once":1,"raised":true
  for (int x : a) {
    Guard g;
    dst.push_back(x);
  }
}

// A push_back under an if does not run in every iteration.
void append_some(std::vector<int> &dst, const int *a, int n) {
  // CHECK: remark: {{.*}}"entry_trip":"value","raised":true
  for (int i = 0; i < n; ++i)
    if (a[i])
      dst.push_back(a[i]);
}

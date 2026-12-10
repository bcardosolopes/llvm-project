// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -I %S/Inputs %s -o - | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s --check-prefix=TAGS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF

// The stamps of the raised std-library layer: off by default, written by
// cir-std-raise, removed by cir-std-strip unless kept.

#include "std-containers.h"

size_t f(const char *p) {
  std::string s(p);
  std::vector<int> v;
  v.reserve(4);
  return s.size() + v.size();
}

// OFF-NOT: cir.std
// OFF-NOT: .spec.

// TAGS-DAG: cir.std_records = {{{.*}}family = "basic_string", sso_cap = 22 : i64
// TAGS-DAG: family = "vector"
// TAGS-DAG: @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv({{.*}}cir.std = "basic_string.size"
// TAGS-DAG: @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE9__is_longEv({{.*}}cir.std = "basic_string.rep_is_long"
// TAGS-DAG: @_ZNSt3__16vectorIiNS_9allocatorIiEEE7reserveEm({{.*}}cir.std = "vector.reserve"
// TAGS-DAG: @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED2Ev({{.*}}cir.std = "basic_string.dtor"

static size_t len(const std::string &s) { return s.size(); }
size_t g(std::vector<int> &v, std::string &str) {
  size_t s = 0;
  for (auto it = v.begin(); it != v.end(); ++it)
    s += *it;
  return s + len(std::move(str));
}

// libc++'s pointer wrapper iterator is classified, members and non-members
// (operator!= is checked with the summaries below).
// TAGS-DAG: @_ZNSt3__111__wrap_iterIPiEppEv({{.*}}cir.std = "seq_iter.iter_inc"
// TAGS-DAG: @_ZNKSt3__111__wrap_iterIPiEdeEv({{.*}}cir.std = "seq_iter.iter_deref"
// TAGS-DAG: @_ZNSt3__1eqIPiEEbRKNS_11__wrap_iterIT_EES6_({{.*}}cir.std = "seq_iter.iter_eq"
// TAGS-DAG: @_ZNSt3__16vectorIiNS_9allocatorIiEEE5beginEv({{.*}}cir.std = "vector.begin"

// Callee summaries, written from each body: len neither writes its argument
// nor keeps it, and writes no memory; operator* returns a pointer into the
// container, so its operand is not summarized.
// TAGS-DAG: @_ZL3lenRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE({{.*}}cir.std_readonly_nocapture = array<i32: 0>, cir.std_write_free
// TAGS-DAG: @_ZNSt3__1neIPiEEbRKNS_11__wrap_iterIT_EES6_({{.*}}cir.std = "seq_iter.iter_ne", cir.std_readonly_nocapture = array<i32: 0, 1>
// TAGS-NOT: @_ZNKSt3__111__wrap_iterIPiEdeEv({{.*}}cir.std_readonly_nocapture

// std::array's members are classified; its iterators are raw pointers.
int sum_array(std::array<int, 4> &a) {
  int s = 0;
  for (int *it = a.begin(); it != a.end(); ++it)
    s += *it;
  return s;
}
// TAGS-DAG: @_ZNSt3__15arrayIiLm4EE5beginEv({{.*}}cir.std = "array.begin"
// TAGS-DAG: @_ZNSt3__15arrayIiLm4EE3endEv({{.*}}cir.std = "array.end"

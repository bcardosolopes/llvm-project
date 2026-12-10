// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-test-model -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=TAGS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-test-model \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s --check-prefix=MASKED
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-test-model \
// RUN:   -mllvm -cir-std-models-audited=libc++,test -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=AUDITED
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-models-audited= -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=NONE
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-models-audited=libcxx -I %S/Inputs %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=TYPO
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-test-model \
// RUN:   -mllvm -cir-std-containers-stats -I %S/Inputs %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STATS-MASKED
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-test-model \
// RUN:   -mllvm -cir-std-models-audited=libc++,test -mllvm -cir-std-containers-stats \
// RUN:   -I %S/Inputs %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS-AUDITED
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-test-model -mllvm -cir-std-test-model-overlap \
// RUN:   -I %S/Inputs %s -o %t.overlap.cir
// RUN: FileCheck %s --check-prefix=OVERLAP --input-file=%t.overlap.cir
// RUN: FileCheck %s --check-prefix=NOVECTOR --input-file=%t.overlap.cir

// The std-library layer's library models. The libc++ model classifies the
// stand-in std::string and std::vector; a model for tests classifies
// testlib::vec as the family "test.vec". Both are stamped. Only the families
// of the models -cir-std-models-audited names (libc++ by default) give the
// passes facts: v.size() folds only when the test model is audited, and
// s.size() folds only when libc++ is. Both gates of the audit rule are seen
// in the statistics: classifyStdCall raises no call of an unaudited family,
// and the analysis tracks none of its objects. A record two models claim
// belongs to neither, and so do its members. An unknown name in
// -cir-std-models-audited gets a warning.

#include "std-containers.h"

namespace testlib {
template <class T> class vec {
  T *b = nullptr, *e = nullptr;

public:
  vec() noexcept {}
  ~vec() noexcept {}
  size_t size() const noexcept { return e - b; }
  void push_back(const T &x);
};
} // namespace testlib

size_t count() {
  testlib::vec<int> v;
  return v.size();
}

size_t length() {
  std::string s;
  return s.size();
}

size_t elements(std::vector<int> &v) { return v.size(); }

// TAGS-DAG: cir.std_records = {{{.*}}"testlib::vec<int>" = {family = "test.vec"}
// TAGS-DAG: @_ZNK7testlib3vecIiE4sizeEv({{.*}}cir.std = "test.vec.size"
// TAGS-DAG: @_ZN7testlib3vecIiEC2Ev({{.*}}cir.std = "test.vec.ctor_default"
// TAGS-DAG: @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv({{.*}}cir.std = "basic_string.size"
// TAGS-DAG: @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv({{.*}}cir.std = "vector.size"

// MASKED-LABEL: cir.func dso_local @_Z5countv()
// MASKED: cir.call @_ZNK7testlib3vecIiE4sizeEv(
// MASKED-LABEL: cir.func dso_local @_Z6lengthv()
// MASKED-NOT: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv(
// MASKED: cir.const #cir.int<0> : !u64i

// AUDITED-LABEL: cir.func dso_local @_Z5countv()
// AUDITED-NOT: cir.call @_ZNK7testlib3vecIiE4sizeEv(
// AUDITED: cir.const #cir.int<0> : !u64i
// AUDITED-LABEL: cir.func dso_local @_Z6lengthv()
// AUDITED-NOT: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv(
// AUDITED: cir.return

// TYPO: warning: -cir-std-models-audited: unknown library model 'libcxx'

// STATS-MASKED: CIR-STD-STATS {"clones"
// STATS-MASKED-NOT: "raised.test.vec
// STATS-MASKED-SAME: "tracked.basic_string":1
// STATS-MASKED-NOT: "tracked.vector"

// STATS-AUDITED: CIR-STD-STATS {"clones"
// STATS-AUDITED-SAME: "raised.test.vec.size":1
// STATS-AUDITED-SAME: "tracked.vector":1

// NONE-LABEL: cir.func dso_local @_Z6lengthv()
// NONE: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv(

// OVERLAP-DAG: @_ZNK7testlib3vecIiE4sizeEv({{.*}}cir.std = "test.vec.size"
// OVERLAP-DAG: @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv({{.*}}cir.std = "basic_string.size"
// NOVECTOR-NOT: @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv({{.*}}cir.std = "
// NOVECTOR-NOT: "std::__1::vector<int, std::__1::allocator<int>>" = {family

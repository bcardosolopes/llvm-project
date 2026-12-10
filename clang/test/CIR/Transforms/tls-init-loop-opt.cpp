// RUN: split-file --leading-lines %s %t
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -I %S -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1000 \
// RUN:   -mllvm -clangir-loop-opt=parallel,object-model \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt %t/parallel.cpp -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=PAR
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir -DDYNAMIC \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-analysis=cir-loop-opt -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %t/range.cpp -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=DYN
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-analysis=cir-loop-opt -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %t/range.cpp -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=CONST

// The structured inliner copies the access in a thread_local's wrapper into
// the caller, marked `tls_init`: it stands for the initializer, which can
// write any memory and throw. The loop pass counts it as such a call. A
// thread_local with a constant initializer runs nothing: its twin is
// transformed.

//--- parallel.cpp
#include "Inputs/loop-opt-std.h"
extern "C" int printf(const char *, ...);
struct A {
  int v;
  A() : v(7) { printf("A init\n"); }
};
thread_local A t;
thread_local int c = 3;

// PAR: remark: not marked parallel: a call the analysis cannot see into
void neg(const std::vector<float> &in, std::vector<float> &out) {
  unsigned long n = in.size();
  for (unsigned long i = 0; i < n; ++i) {
    (void)t;
    out[i] = in[i] * 2.0f;
  }
}

// PAR: remark: iterations touch disjoint memory: marked parallel
void twin(const std::vector<float> &in, std::vector<float> &out) {
  unsigned long n = in.size();
  for (unsigned long i = 0; i < n; ++i) {
    (void)c;
    out[i] = in[i] * 2.0f;
  }
}

//--- range.cpp
// A container method without `noexcept` whose body runs an initializer is
// not a call that cannot throw: its result is not hoisted as the bound.
using size_t = __SIZE_TYPE__;
extern "C" int printf(const char *, ...);
struct A {
  int v;
  A() : v(7) { printf("A init\n"); }
};
thread_local A dyn;
thread_local int cst = 3;
namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  size_t size() const {
#ifdef DYNAMIC
    (void)dyn;
#else
    (void)cst;
#endif
    return size_t(e_ - b_);
  }
  constexpr const char &operator[](size_t i) const { return b_[i]; }
};
using StringPiece = Range<const char *>;
} // namespace folly

// DYN: "func":"_Z9sum_rangeN5folly5RangeIPKcEE"{{.*}}"raised":false,"reason":"bound-not-invariant"
// DYN-NOT: moved the loop bound out of the condition
// CONST: "func":"_Z9sum_rangeN5folly5RangeIPKcEE"{{.*}}"raised":true
// CONST: moved the loop bound out of the condition
int sum_range(folly::StringPiece sp) {
  int s = 0;
  for (size_t i = 0; i < sp.size(); ++i)
    s += sp[i];
  return s;
}

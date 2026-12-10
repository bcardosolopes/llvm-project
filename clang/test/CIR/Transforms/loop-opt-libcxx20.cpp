// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -DLOOP_OPT_CXX20_ITER -DLOOP_OPT_ABI=__ndk2 -DLOOP_OPT_VECTOR_LAYOUT \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=census,bounds,fuse \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s
// With records named by their mangled names, the containers are the same.
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -DLOOP_OPT_CXX20_ITER -DLOOP_OPT_ABI=__ndk2 -DLOOP_OPT_VECTOR_LAYOUT \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=census,bounds,fuse \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-record-names-mangled %s -o /dev/null 2>&1 | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -DLOOP_OPT_CXX20_ITER -DLOOP_OPT_ABI=__ndk2 -DLOOP_OPT_VECTOR_LAYOUT \
// RUN:   -ftrivial-auto-var-init=zero \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=census,bounds,fuse \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s
//
// libc++ in C++20 gives its pointer wrapper iterator a defaulted operator==
// and no operator!=, so a range-for's condition is `!(it == end)`. Android
// builds of libc++ name the inline namespace __ndk1 or __ndk2, and newer
// libc++ keeps vector's members in a `__vector_layout`. All these forms are
// recognized: the range raises, its vector is classified, and the checked
// operator[] reads `__begin_` through the layout. The same holds with
// `-ftrivial-auto-var-init=zero`, which fills the iterators before their
// initializers run.

#include "Inputs/loop-opt-std.h"

// CHECK: remark: {{.*}}"range_for":true{{.*}}"raised":true,"kind":"range-wrap","container":"vector"
// CHECK: remark: {{.*}}"raised":true,"kind":"counted","container":"vector"
// CHECK: remark: replaced 1 checked operator[] call(s) by element addresses
// CHECK: remark: fused with the loop before
float scale_sum(std::vector<float> &v, float k) {
  for (auto &x : v)
    x *= k;
  float s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[i];
  return s;
}

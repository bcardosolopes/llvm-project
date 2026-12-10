// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LIBCXX
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds -DLOOP_OPT_VECTOR_DRIFT \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=DRIFT --allow-empty

// The loop pass takes vector's begin pointer from member 0. With the class at
// hand it checks that member 0 is __begin_, so a libc++ that put another
// pointer first gets no rewrite.

#include "Inputs/loop-opt-std.h"

// LIBCXX: remark: replaced 1 checked operator[] call(s) by element addresses
// DRIFT-NOT: replaced
void iota(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    v[i] = (int)i;
}

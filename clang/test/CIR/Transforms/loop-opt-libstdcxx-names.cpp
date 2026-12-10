// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LIBCXX
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds -DLOOP_OPT_NO_ABI_NAMESPACE \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OTHER --allow-empty
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds -DLOOP_OPT_ABI=__cxx11 \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OTHER --allow-empty
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags %s -o - \
// RUN:   | FileCheck %s --check-prefix=TAGS
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -DLOOP_OPT_NO_ABI_NAMESPACE %s -o - \
// RUN:   | FileCheck %s --check-prefix=NOTAGS
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -DLOOP_OPT_ABI=__cxx11 %s -o - \
// RUN:   | FileCheck %s --check-prefix=NOTAGS

// The loop pass's name rules are libc++'s, and libc++ puts its classes in an
// inline namespace such as __1, __ndk1 or __ndk2. A vector in plain std, as
// libstdc++ has it, or in std::__cxx11, where libstdc++ puts its strings, is
// not libc++'s and gets no rewrite. The libc++ model does not claim it
// either: its calls get no library tags.

// TAGS: cir.std = "vector.size"
// NOTAGS-NOT: cir.std = "vector.

#include "Inputs/loop-opt-std.h"

// LIBCXX: remark: replaced 1 checked operator[] call(s) by element addresses
// OTHER-NOT: replaced
void iota(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    v[i] = (int)i;
}

// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LIBCXX
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds \
// RUN:   -mllvm -cir-std-models-audited= \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NONE --allow-empty
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds \
// RUN:   -mllvm -cir-std-test-model -mllvm -cir-std-test-model-overlap \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NONE --allow-empty
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --cir-loop-opt='transforms=bounds' -o - \
// RUN:   | FileCheck %s --check-prefix=NOAST-LIBCXX
// RUN: cir-opt %t.cir --cir-loop-opt='transforms=bounds' -cir-std-test-model \
// RUN:   -o - | FileCheck %s --check-prefix=NOAST-NONE

// The loop pass recognizes libc++'s containers by their names. It does so
// only while the libc++ library model is audited (-cir-std-models-audited)
// and no other library model claims the record: here the test model claims
// std::vector too (-cir-std-test-model-overlap). CIR read back without its
// AST (the cir-opt runs) shows no declaration to ask, so there the name
// rules apply only while libc++ is the only registered model.

#include "Inputs/loop-opt-std.h"

// LIBCXX: remark: replaced 1 checked operator[] call(s) by element addresses
// NONE-NOT: replaced
// NONE-NOT: moved the loop bound
void iota(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    v[i] = (int)i;
}

// NOAST-LIBCXX-LABEL: cir.func {{.*}}@_Z4iotaRNSt3__16vectorIiNS_9allocatorIiEEEE
// NOAST-LIBCXX-NOT: cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// NOAST-LIBCXX: cir.return
// NOAST-NONE-LABEL: cir.func {{.*}}@_Z4iotaRNSt3__16vectorIiNS_9allocatorIiEEEE
// NOAST-NONE: cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm

// A C++20 module interface unit gets an initializer named after the module.
// Without the ASTContext, LoweringPrepare takes its name from the facts
// attribute, and the output is the same.

// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare %s -o %t.free.cir
// RUN: diff %t.cir %t.free.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-llvm %s -o %t.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-llvm -mllvm -cir-ast-free-lowering-prepare %s -o %t.free.ll
// RUN: diff %t.ll %t.free.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=FACTS

export module foo;

struct S { S(); };
S s;

export int get() { return 1; }

// FACTS: cir.lowering_prepare_facts = {module_initializer = "_ZGIW3foo"}

// CHECK-NOT: cir.lowering_prepare_facts
// CHECK: cir.global "private" internal @_ZGIW3foo__in_chrg = #cir.int<0> : !u8i
// CHECK: cir.func {{.*}}@_ZGIW3foo() section(".text.startup")

// Audit cases for cir-global-opt static-ctors against classic's pre-link
// GlobalOpt. Each input is compiled both ways; both must give classic's
// result.
//
// nsw.cpp: a signed add or multiply that overflows. LLVM's constant folder
// ignores nsw (ConstantFoldInstOperandsImpl, ConstantFoldBinaryOpOperands)
// and commits the wrapped value; the static-ctors evaluator makes it
// poison, and the lowering then rejects the poison initializer.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/nsw.cpp -o - | FileCheck %s --check-prefix=NSW
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/nsw.cpp -o %t/nsw.cir
// RUN: cir-opt %t/nsw.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/nsw.sc.cir
// RUN: cir-translate %t/nsw.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=NSW
//
// NSW-DAG: @h = {{.*}}global i32 -2147483648
// NSW-DAG: @m = {{.*}}global i32 -10

//--- nsw.cpp
static int seed = 0x7fffffff;
static int ten = 10;
int h = seed + 1;
int m = seed * ten;
int get() { return h + m; }

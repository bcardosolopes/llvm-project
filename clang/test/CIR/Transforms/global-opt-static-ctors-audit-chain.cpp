// Under the p3 rule (a fold a shape class decided writes only the variable
// whose initializer ran), the evaluation keeps this constructor, as classic
// does: it writes a variable other than the one it initializes.
//
// A call result that reaches a variable through a copy between two allocas:
// the slices stay on the first alloca, so the copy out of the second writes
// the record whole and folds. Classic keeps the constructor: SROA splits
// both copies at the [2 x i64] the AArch64 convention returns.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/chain.cpp -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/chain.cpp -o %t/chain.cir
// RUN: cir-opt %t/chain.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/chain.sc.cir
// RUN: cir-translate %t/chain.sc.cir --cir-to-llvmir -o - | FileCheck %s
//
// CHECK-DAG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// CHECK-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_chain.cpp


//--- chain.cpp
struct R4 { int a, b, c, d; };
static R4 make4() { R4 r; r.a = 1; r.b = 2; r.c = 3; r.d = 4; return r; }
R4 g4;
struct Init { Init() { R4 t = make4(); R4 u = t; g4 = u; } };
Init init_obj;
int get() { return g4.a; }

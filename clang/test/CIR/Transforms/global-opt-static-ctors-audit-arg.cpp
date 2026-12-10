// Under the p3 rule (a fold a shape class decided writes only the variable
// whose initializer ran), the evaluation keeps this constructor, as classic
// does: it writes a variable other than the one it initializes.
//
// A record passed by value and copied into a variable. Classic passes it as
// the [2 x i64] the AArch64 convention gives (the callee stores that into
// the parameter and copies it out), and the stores llvm::Evaluator sees are
// two i64 stores into the record's i32 fields, so the constructor stays. The
// evaluation copies the record whole and folds it.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/arg.cpp -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/arg.cpp -o %t/arg.cir
// RUN: cir-opt %t/arg.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/arg.sc.cir
// RUN: cir-translate %t/arg.sc.cir --cir-to-llvmir -o - | FileCheck %s
//
// CHECK-DAG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// CHECK-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_arg.cpp


//--- arg.cpp
struct R4 { int a, b, c, d; };
R4 g4;
static void set(R4 p) { g4 = p; }
struct Init { Init() { set(R4{1, 2, 3, 4}); } };
Init init_obj;
int get() { return g4.a; }

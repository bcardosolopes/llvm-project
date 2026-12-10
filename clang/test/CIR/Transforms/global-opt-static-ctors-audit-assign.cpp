// Under the p3 rule (a fold a shape class decided writes only the variable
// whose initializer ran), the evaluation keeps this constructor, as classic
// does: it writes a variable other than the one it initializes.
//
// A record a call returns, assigned to an existing variable: ClangIR stores
// the call result into a temporary and copies the temporary into the
// variable (cir.copy). Classic stores the [2 x i64] the AArch64 convention
// returns, which InstCombine splits into two i64 stores that llvm::Evaluator
// cannot write into the record's i32 fields, so the constructor stays. The
// evaluation copies the record whole and folds it.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/assign.cpp -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/assign.cpp -o %t/assign.cir
// RUN: cir-opt %t/assign.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/assign.sc.cir
// RUN: cir-translate %t/assign.sc.cir --cir-to-llvmir -o - | FileCheck %s
//
// CHECK-DAG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// CHECK-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_assign.cpp


//--- assign.cpp
struct R4 { int a, b, c, d; };
static R4 make4() { R4 r; r.a = 1; r.b = 2; r.c = 3; r.d = 4; return r; }
R4 g4;
struct Init { Init() { g4 = make4(); } };
Init init_obj;
int get() { return g4.a; }

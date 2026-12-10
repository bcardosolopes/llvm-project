// Under the p3 rule (a fold a shape class decided writes only the variable
// whose initializer ran), the evaluation keeps this constructor, as classic
// does: it writes a variable other than the one it initializes.
//
// SROA partitions an alloca by all its uses, whatever their order; the
// evaluation records a coerced record's slices on an alloca only when the
// store or copy runs. u is copied into g4 first, and only then receives
// make4()'s result through the temporary (cir.copy tmp to u). Classic's SROA
// still cuts u at the [2 x i64] it later receives, so g4 gets two i64 stores
// that llvm::Evaluator cannot write into i32 fields, and the constructor
// stays. The evaluation copies u whole into g4 and folds.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/late.cpp -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/late.cpp -o %t/late.cir
// RUN: cir-opt %t/late.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/late.sc.cir
// RUN: cir-translate %t/late.sc.cir --cir-to-llvmir -o - | FileCheck %s
//
// CHECK-DAG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// CHECK-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_late.cpp


//--- late.cpp
struct R4 { int a, b, c, d; };
static R4 make4() { R4 r; r.a = 1; r.b = 2; r.c = 3; r.d = 4; return r; }
R4 g4;
struct Init { Init() { R4 u{5, 6, 7, 8}; g4 = u; u = make4(); (void)u; } };
Init init_obj;
int get() { return g4.a; }

// A record the calling convention passes in a form not modeled (an HFA as
// [2 x float] on AArch64) is marked {-1, 0}; copied into a variable, the
// marker reaches storeABIInts, which makes a zero-width cir::IntType and
// asserts. The pass must not crash; classic folds.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/hfa.cpp -o %t/hfa.cir
// RUN: cir-opt %t/hfa.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/hfa.sc.cir
// RUN: cir-translate %t/hfa.sc.cir --cir-to-llvmir -o - | FileCheck %s
//
// CHECK: @gf = {{.*}}global %struct.F2

//--- hfa.cpp
struct F2 { float a, b; };
F2 gf;
static void set(F2 p) { gf = p; }
struct Init { Init() { set(F2{1.0f, 2.0f}); } };
Init init_obj;
float get() { return gf.a; }

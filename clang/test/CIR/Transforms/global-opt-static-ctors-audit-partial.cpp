// A record call result stored straight into a member of a larger alloca
// records its coerced slices (two i64 on AArch64) on the alloca; the copy of
// the whole alloca into a variable then writes only those slices, and the
// other member, x, never reaches the variable: g gets x = 0, where the
// program and classic give 5.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/part.cpp -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/part.cpp -o %t/part.cir
// RUN: cir-opt %t/part.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/part.sc.cir
// RUN: cir-translate %t/part.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=PASS
//
// CHECK: @g = {{.*}}global %struct.O { %struct.Q { i64 1, i64 2 }, i64 5 }

// The constructor writes another variable: classic folds it; the evaluation
// keeps it (a named p3 refusal).
// PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- part.cpp
struct Q { long a, b; };
static Q makeq() { Q q; q.a = 1; q.b = 2; return q; }
struct O { Q q; long x; };
O g;
struct Init { Init() { O o{makeq(), 5}; g = o; } };
Init init_obj;
long get() { return g.x; }

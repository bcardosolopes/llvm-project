// cir.global_init_order numbers a unit's dynamic initializers from 0, so
// after cir-link two units' numbers collide. Here tu1's init_obj (order 0)
// writes tu2's h (order 0) through a shape-class rule (a record store): the
// order match passes, though the write is to another object, and tu1's
// constructor folds. tu2's constructor stays and runs at load, after the
// folded one, so h ends {ext(), 0, 0, 0} where the program (tu2, then tu1)
// gives {5, 6, 7, 8}. The match must not pass across units.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/tu1.cpp -o %t/tu1.cir
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/tu2.cpp -o %t/tu2.cir
// RUN: cir-link %t/tu2.cir %t/tu1.cir -o %t/linked.cir
// RUN: cir-opt %t/linked.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o - | FileCheck %s
//
// CHECK: cir.global_ctors = [{{.*}}_GLOBAL__sub_I_tu2.cpp{{.*}}_GLOBAL__sub_I_tu1.cpp
// CHECK: cir.global external @h = #cir.zero

//--- tu1.cpp
struct R4 { int a, b, c, d; };
extern R4 h;
static R4 make4() { return R4{5, 6, 7, 8}; }
struct Init { Init() { h = make4(); } } init_obj;
int get1() { return h.a; }
//--- tu2.cpp
struct R4 { int a, b, c, d; };
int ext();
R4 h = R4{ext(), 0, 0, 0};
int get2() { return h.b; }

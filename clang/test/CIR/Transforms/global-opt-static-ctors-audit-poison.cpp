// Audit cases for cir-global-opt static-ctors against classic's pre-link
// GlobalOpt. Each input is compiled both ways; both must give classic's
// result.
//
// poison.cpp: division by zero and a shift by the width. Classic commits
// poison or undef. The evaluation refuses to put an undef or poison value
// into a variable (ClangIR has no poison initializer), so the unit's
// constructors stay: a named difference, in undefined behavior only.
//
// uninit.cpp: an uninitialized local read on one path. Classic's SROA folds
// the phi and commits 1; the evaluation reads undef and refuses it.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/poison.cpp -o - | FileCheck %s --check-prefix=POISON
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/poison.cpp -o %t/poison.cir
// RUN: cir-opt %t/poison.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/poison.sc.cir
// RUN: cir-translate %t/poison.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=REFUSED
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/uninit.cpp -o - | FileCheck %s --check-prefix=UNINIT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/uninit.cpp -o %t/uninit.cir
// RUN: cir-opt %t/uninit.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/uninit.sc.cir
// RUN: cir-translate %t/uninit.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=UNINITREFUSED
//
// POISON-DAG: @sh = {{.*}}global i32 {{poison|undef}}
// POISON-DAG: @dz = {{.*}}global i32 {{poison|undef}}
// REFUSED-DAG: @sh = {{.*}}global i32 0
// REFUSED-DAG: @dz = {{.*}}global i32 0
// REFUSED: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_poison.cpp
// UNINIT: @u = {{.*}}global i32 1
// UNINITREFUSED: @u = {{.*}}global i32 0
// UNINITREFUSED: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_uninit.cpp

//--- poison.cpp
static int zero = 0;
static int one = 1;
static int thirtytwo = 32;
int sh = one << thirtytwo;
int dz = one / zero;
int get() { return sh + dz; }

//--- uninit.cpp
static int pick(bool b) {
  int x;
  if (b)
    x = 1;
  return x;
}
static bool no = false;
int u = pick(no);
int get() { return u; }

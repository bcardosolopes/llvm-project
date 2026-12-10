// [basic.start.static]p3 lets an implementation initialize a variable
// statically only when its dynamic initialization changes no other object
// of static storage duration. A fold that classic does not make (shape
// classes A, B, C) must meet that: these constructors initialize init_obj
// and l, and write g4 and big, other objects. Classic keeps both
// constructors on AArch64; a reader at init_priority(101) in another unit
// must see zero. self.cpp initializes the variable it writes, which the
// classes may fold.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/a.cpp -o - | FileCheck %s --check-prefix=A
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/a.cpp -o %t/a.cir
// RUN: cir-opt %t/a.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/a.sc.cir
// RUN: cir-translate %t/a.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/c.cpp -o - | FileCheck %s --check-prefix=C
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/c.cpp -o %t/c.cir
// RUN: cir-opt %t/c.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/c.sc.cir
// RUN: cir-translate %t/c.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=C
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/self.cpp -o %t/self.cir
// RUN: cir-opt %t/self.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/self.sc.cir
// RUN: cir-translate %t/self.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=SELF
//
// A-DAG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// A-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_a.cpp
// C-DAG: @big = {{.*}}global [1000 x i32] zeroinitializer
// C-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_c.cpp
// SELF: @h4 = {{.*}}global %struct.R4 { i32 1, i32 2, i32 3, i32 4 }

//--- a.cpp
struct R4 { int a, b, c, d; };
R4 g4;
static R4 make4() { return R4{1, 2, 3, 4}; }
struct Init { Init() { g4 = make4(); } } init_obj;
int get() { return g4.a; }
//--- c.cpp
int big[1000];
struct L { L() { for (int i = 0; i < 1000; ++i) big[i] = i * 3; } } l;
int get(int i) { return big[i]; }
//--- self.cpp
struct R4 { int a, b, c, d; };
static R4 make4() { return R4{1, 2, 3, 4}; }
R4 h4 = make4();
int get() { return h4.a; }

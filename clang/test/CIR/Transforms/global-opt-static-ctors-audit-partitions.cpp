// Under the p3 rule (a fold a shape class decided writes only the variable
// whose initializer ran), the evaluation keeps this constructor, as classic
// does: it writes a variable other than the one it initializes.
//
// SROA cuts an alloca into partitions at the byte ranges of all its uses,
// in any order, and a copy out of it moves one piece per partition. A
// partition that spans several members and that only copies use stays a
// memcpy or becomes one wide integer (8 bytes here), which llvm::Evaluator
// cannot write into the members, so classic keeps the constructor. The
// evaluation copies by the record's members and folds.
//
// m1: a.b = 9 cuts a at [4,8): [8,16) spans c and d. No calling convention
// is involved; the same on AArch64 and armv7.
// rev: the copy a -> b, then b's coerced [2 x i64] (AArch64), cut a through
// the copy: the slices go back from the copy's destination to its source,
// which the evaluation does not model.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/m1.cpp -o - | FileCheck %s --check-prefix=M1
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/m1.cpp -o %t/m1.cir
// RUN: cir-opt %t/m1.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/m1.sc.cir
// RUN: cir-translate %t/m1.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=M1
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/m1.cpp -o - | FileCheck %s --check-prefix=M1
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/m1.cpp -o %t/m1.arm.cir
// RUN: cir-opt %t/m1.arm.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/m1.arm.sc.cir
// RUN: cir-translate %t/m1.arm.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=M1
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/rev.cpp -o - | FileCheck %s --check-prefix=REV
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/rev.cpp -o %t/rev.cir
// RUN: cir-opt %t/rev.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/rev.sc.cir
// RUN: cir-translate %t/rev.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=REV
//
// M1-DAG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// M1-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_m1.cpp
// REV-DAG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// REV-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_rev.cpp


//--- m1.cpp
struct R4 { int a, b, c, d; };
R4 g4;
struct Init { Init() { R4 a{5, 6, 7, 8}; a.b = 9; g4 = a; } };
Init init_obj;
int get() { return g4.a; }
//--- rev.cpp
struct R4 { int a, b, c, d; };
static R4 make4() { R4 r; r.a = 1; r.b = 2; r.c = 3; r.d = 4; return r; }
R4 g4; int gx;
struct Init { Init() { R4 a{5, 6, 7, 8}; g4 = a; R4 b = a; b = make4(); gx = b.a; } };
Init init_obj;
int get() { return g4.a + gx; }

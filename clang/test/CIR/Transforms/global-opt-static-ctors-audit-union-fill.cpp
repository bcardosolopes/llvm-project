// A memset of a whole union local with a non-zero byte, when the largest
// member is a record with internal padding that another member covers: fill
// builds #cir.const_union of the largest member filled field by field, so the
// padding bytes (raw[1..3] here) are not held and commit as zero. The program
// keeps 0x11 there, and a union's copy copies its object representation, so
// g1 holds 01 11 11 11 02 00 00 00 at run time (classic and the pass off on
// x86_64 print that; the pass on prints 01 00 00 00 02 00 00 00). Classic
// keeps the constructor on both targets.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/u.cpp -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/u.cpp -o %t/u.cir
// RUN: cir-opt %t/u.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/u.sc.cir
// RUN: cir-translate %t/u.sc.cir --cir-to-llvmir -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/u.cpp -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/u.cpp -o %t/u.arm.cir
// RUN: cir-opt %t/u.arm.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/u.arm.sc.cir
// RUN: cir-translate %t/u.arm.sc.cir --cir-to-llvmir -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/s.cpp -o - | FileCheck %s --check-prefix=REC
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/s.cpp -o %t/s.cir
// RUN: cir-opt %t/s.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/s.sc.cir
// RUN: cir-translate %t/s.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=REC
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/s.cpp -o - | FileCheck %s --check-prefix=REC
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/s.cpp -o %t/s.arm.cir
// RUN: cir-opt %t/s.arm.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/s.arm.sc.cir
// RUN: cir-translate %t/s.arm.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=REC
//
// The same fill of a record with internal padding: the evaluation refuses a
// non-zero fill of any type whose fields do not tile it, as classic keeps it.
// REC-DAG: @g2 = {{.*}}global %struct.S zeroinitializer
// REC-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_s.cpp
//
// CHECK-DAG: @g1 = {{.*}}global %union.U2 zeroinitializer
// CHECK-DAG: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_u.cpp

//--- u.cpp
union U2 { struct { char c; int i; } s; char raw[8]; };
static U2 mk() { U2 u; __builtin_memset(&u, 0x11, sizeof u); u.s.c = 1; u.s.i = 2; return u; }
U2 g1 = mk();

//--- s.cpp
struct S { char c; int i; };
static S mk() { S s; __builtin_memset(&s, 0x11, sizeof s); s.c = 1; s.i = 2; return s; }
S g2 = mk();

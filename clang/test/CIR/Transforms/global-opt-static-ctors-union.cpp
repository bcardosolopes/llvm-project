// Unions. CIR writes a union constant as #cir.const_union, which names its
// active member. The evaluation keeps a union's memory as its largest member,
// as LLVM's union type does: it commits #cir.const_union of that member with
// zero bytes past it, and it reads a union constant through the bytes of its
// active member, whichever member the read names. A memset of a whole union
// local (auto-initialization) leaves it zero.
// -PASS rows are where the evaluation and classic differ, each named.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/quat.cpp -o - | FileCheck %s --check-prefix=A64-QUAT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/quat.cpp -o %t/quat.A64.cir
// RUN: cir-opt %t/quat.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/quat.A64.sc.cir
// RUN: cir-translate %t/quat.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-QUAT
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/quat.cpp -o - | FileCheck %s --check-prefix=ARM-QUAT
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/quat.cpp -o %t/quat.ARM.cir
// RUN: cir-opt %t/quat.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/quat.ARM.sc.cir
// RUN: cir-translate %t/quat.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-QUAT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/largest.cpp -o - | FileCheck %s --check-prefix=A64-LARGEST
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/largest.cpp -o %t/largest.A64.cir
// RUN: cir-opt %t/largest.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/largest.A64.sc.cir
// RUN: cir-translate %t/largest.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LARGEST
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/largest.cpp -o - | FileCheck %s --check-prefix=ARM-LARGEST
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/largest.cpp -o %t/largest.ARM.cir
// RUN: cir-opt %t/largest.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/largest.ARM.sc.cir
// RUN: cir-translate %t/largest.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LARGEST
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/readu.cpp -o - | FileCheck %s --check-prefix=A64-READU
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/readu.cpp -o %t/readu.A64.cir
// RUN: cir-opt %t/readu.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/readu.A64.sc.cir
// RUN: cir-translate %t/readu.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-READU
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/readu.cpp -o - | FileCheck %s --check-prefix=ARM-READU
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/readu.cpp -o %t/readu.ARM.cir
// RUN: cir-opt %t/readu.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/readu.ARM.sc.cir
// RUN: cir-translate %t/readu.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-READU
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/inactive.cpp -o - | FileCheck %s --check-prefix=A64-INACTIVE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/inactive.cpp -o %t/inactive.A64.cir
// RUN: cir-opt %t/inactive.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/inactive.A64.sc.cir
// RUN: cir-translate %t/inactive.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-INACTIVE
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/inactive.cpp -o - | FileCheck %s --check-prefix=ARM-INACTIVE
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/inactive.cpp -o %t/inactive.ARM.cir
// RUN: cir-opt %t/inactive.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/inactive.ARM.sc.cir
// RUN: cir-translate %t/inactive.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-INACTIVE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/small.cpp -o - | FileCheck %s --check-prefix=A64-SMALL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/small.cpp -o %t/small.A64.cir
// RUN: cir-opt %t/small.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/small.A64.sc.cir
// RUN: cir-translate %t/small.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SMALL-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/small.cpp -o - | FileCheck %s --check-prefix=ARM-SMALL
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/small.cpp -o %t/small.ARM.cir
// RUN: cir-opt %t/small.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/small.ARM.sc.cir
// RUN: cir-translate %t/small.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SMALL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -ftrivial-auto-var-init=zero -emit-llvm %t/uai.cpp -o - | FileCheck %s --check-prefix=A64-UAI
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %t/uai.cpp -o %t/uai.A64.cir
// RUN: cir-opt %t/uai.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/uai.A64.sc.cir
// RUN: cir-translate %t/uai.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-UAI-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -flto=full \
// RUN:   -ftrivial-auto-var-init=zero -emit-llvm %t/uai.cpp -o - | FileCheck %s --check-prefix=ARM-UAI
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %t/uai.cpp -o %t/uai.ARM.cir
// RUN: cir-opt %t/uai.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/uai.ARM.sc.cir
// RUN: cir-translate %t/uai.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-UAI

// A64: a constructor writes the anonymous struct member of the union; the
// evaluation commits the bytes as the array member, the largest one.
// A64-QUAT: @_ZN10Quaternion8identityE = constant {{.*}}[4 x double] [double 0.000000e+00, double 0.000000e+00, double 0.000000e+00, double 1.000000e+00]
// A64-QUAT-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-LARGEST: @v1 = {{.*}}global {{.*}}{ double 1.500000e+00 }
// A64-LARGEST-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A read through the active member, and one through another member of the
// same size, which reads the active member's bytes.
// A64-READU: @r = {{.*}}global double 2.500000e+00
// A64-READU-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-INACTIVE: @r = {{.*}}global i32 1073741824
// A64-INACTIVE-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

// ARM: a constructor writes the anonymous struct member of the union; the
// evaluation commits the bytes as the array member, the largest one.
// ARM-QUAT: @_ZN10Quaternion8identityE = constant {{.*}}[4 x double] [double 0.000000e+00, double 0.000000e+00, double 0.000000e+00, double 1.000000e+00]
// ARM-QUAT-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LARGEST: @v1 = {{.*}}global {{.*}}{ double 1.500000e+00 }
// ARM-LARGEST-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A read through the active member, and one through another member of the
// same size, which reads the active member's bytes.
// ARM-READU: @r = {{.*}}global double 2.500000e+00
// ARM-READU-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-INACTIVE: @r = {{.*}}global i32 1073741824
// ARM-INACTIVE-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

// Unions returned by value are records the calling convention coerces
// (shape class A; each variable initializes itself): on AArch64 classic keeps
// the constructors, and the evaluation folds them. On armv7 both fold. In
// uai.cpp the locals start with the auto-init memset.
// A64-SMALL: @w1 = {{.*}}global %union.W zeroinitializer
// A64-SMALL: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_small.cpp
// A64-SMALL-PASS: @w1 = {{.*}}global { i32, [12 x i8] } { i32 7, [12 x i8] zeroinitializer }
// A64-SMALL-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-SMALL: @w1 = {{.*}}global {{.*}}{ i32 7, [12 x i8] zeroinitializer }
// ARM-SMALL-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-UAI: @gu = {{.*}}global %union.U zeroinitializer
// A64-UAI: @gs = {{.*}}global %struct.S zeroinitializer
// A64-UAI: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_uai.cpp
// A64-UAI-PASS: @gu = {{.*}}global {{.*}}{ i32 7, [12 x i8] zeroinitializer }
// A64-UAI-PASS: @gs = {{.*}}global {{.*}}{ i32 1, {{.*}}{ float 2.000000e+00 }, i32 3 }
// A64-UAI-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-UAI: @gu = {{.*}}global {{.*}}{ i32 7, [12 x i8] zeroinitializer }
// ARM-UAI: @gs = {{.*}}global {{.*}}{ i32 1, {{.*}}{ float 2.000000e+00 }, i32 3 }
// ARM-UAI-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- quat.cpp
struct Quaternion {
  union {
    double v[4];
    struct { double x, y, z, w; };
  };
  Quaternion(double x_, double y_, double z_, double w_)
      : x(x_), y(y_), z(z_), w(w_) {}
  static const Quaternion identity;
};
const Quaternion Quaternion::identity(0, 0, 0, 1);
const Quaternion *get() { return &Quaternion::identity; }

//--- largest.cpp
union V { double d; int i; };
static V make() { V v; v.d = 1.5; return v; }
V v1 = make();

//--- readu.cpp
union V { double d; int i; constexpr V(double x) : d(x) {} };
constexpr V v0(2.5);
static double rd() { return v0.d; }
double r = rd();

//--- inactive.cpp
union U { int i; float f; constexpr U(float x) : f(x) {} };
constexpr U u0(2.0f);
static int rd() { return u0.i; }
int r = rd();

//--- small.cpp
union W { char buf[16]; int i; };
static W make() { W w; w.i = 7; return w; }
W w1 = make();

//--- uai.cpp
union U { char buf[16]; int i; };
static U mk() { U u; u.i = 7; return u; }
U gu = mk();
struct S { int a; union { float f; int i; } u; int b; };
static S mks() { S s; s.a = 1; s.u.f = 2.0f; s.b = 3; return s; }
S gs = mks();

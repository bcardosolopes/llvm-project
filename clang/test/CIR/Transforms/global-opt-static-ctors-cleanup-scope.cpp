// Structors that C++ exceptions shape.
// cs.cpp: CIRGen wraps the throwing calls that follow the construction of an
// object with a destructor in cir.cleanup.scope. Its cleanup region runs only
// when an exception unwinds, which no evaluation reaches, so the evaluation
// runs the body and folds the constructor as classic does.
// base.cpp: the registered destructor only takes its base subobject's address
// and calls the base's empty destructor (on armv7 both return `this`), so the
// registration goes and the constructor folds, as classic's
// IsEmptyAtExitFunction finds after the pre-link inliner.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -flto=full -emit-llvm %t/cs.cpp -o - | FileCheck %s --check-prefix=CHECK
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir %t/cs.cpp -o %t/cs.A64.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t/cs.A64.cir
// RUN: cir-opt %t/cs.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/cs.A64.sc.cir
// RUN: cir-translate %t/cs.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=CHECK
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -flto=full -emit-llvm %t/cs.cpp -o - | FileCheck %s --check-prefix=CHECK
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir %t/cs.cpp -o %t/cs.ARM.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t/cs.ARM.cir
// RUN: cir-opt %t/cs.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/cs.ARM.sc.cir
// RUN: cir-translate %t/cs.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=CHECK
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -flto=full -emit-llvm %t/base.cpp -o - | FileCheck %s --check-prefix=BASE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir %t/base.cpp -o %t/base.A64.cir
// RUN: cir-opt %t/base.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/base.A64.sc.cir
// RUN: cir-translate %t/base.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=BASE
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -flto=full -emit-llvm %t/base.cpp -o - | FileCheck %s --check-prefix=BASE
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir %t/base.cpp -o %t/base.ARM.cir
// RUN: cir-opt %t/base.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/base.ARM.sc.cir
// RUN: cir-translate %t/base.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=BASE
//
// CIR: cir.cleanup.scope
// CHECK: @t = {{.*}}global %struct.T { i32 6 }
// CHECK-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// BASE: @d = {{.*}}global %struct.D { %struct.Base { i32 1 }, i32 5 }
// BASE-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// BASE-NOT: call {{.*}}@__cxa_atexit

//--- cs.cpp
struct Guard {
  int v;
  Guard() : v(1) {}
  ~Guard() {}
};
static int twice(int v) { return v * 2; }
struct T {
  int y;
  T() {
    Guard g;
    y = twice(g.v + 2);
  }
};
T t;

//--- base.cpp
struct Base {
  int x;
  Base() : x(1) {}
  ~Base() {}
};
void sink(int *);
struct D : Base {
  int y;
  void init(int v) { y = v; }
  D() { init(5); }
};
D d;

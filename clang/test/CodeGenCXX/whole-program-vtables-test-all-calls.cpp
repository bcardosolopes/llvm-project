// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -emit-llvm -o - %s | \
// RUN:   FileCheck --check-prefixes=CHECK,DEFAULT %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -mllvm -whole-program-vtables-test-all-calls \
// RUN:   -emit-llvm -o - %s | FileCheck --check-prefixes=CHECK,ALL %s

struct A {
  virtual int f();
  virtual int g();
};

struct [[clang::lto_visibility_public]] P {
  virtual int h();
};

// A virtual member function pointer call: the type test on the slot address
// feeds only CFI, so without the option nothing uses it.
// CHECK-LABEL: define {{.*}} @_Z3mfpP1AMS_FivE(
// CHECK: [[TEST:%.*]] = call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTSM1AFivE.virtual")
// DEFAULT-NOT: call void @llvm.assume(i1 [[TEST]])
// ALL: call void @llvm.assume(i1 [[TEST]])
int mfp(A *a, int (A::*m)()) { return (a->*m)(); }

// A class with forced public LTO visibility gets a type test only with the
// option.
// CHECK-LABEL: define {{.*}} @_Z6forcedP1P(
// DEFAULT-NOT: type.test
// ALL: call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTS1P")
int forced(P *p) { return p->h(); }

// DEFAULT-NOT: !"Virtual Calls Tested"
// ALL: !{i32 8, !"Virtual Calls Tested", i32 1}

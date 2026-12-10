// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -fclangir -emit-llvm -o - %s | \
// RUN:   FileCheck --check-prefixes=CHECK,DEFAULT %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -mllvm -whole-program-vtables-test-all-calls \
// RUN:   -fclangir -emit-llvm -o - %s | FileCheck --check-prefixes=CHECK,ALL %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -fclangir -emit-llvm -o - %s | FileCheck --check-prefixes=REL,RELDEFAULT %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -mllvm -whole-program-vtables-test-all-calls -fclangir -emit-llvm \
// RUN:   -o - %s | FileCheck --check-prefixes=REL,RELALL %s

// ClangIR follows classic codegen's -whole-program-vtables-test-all-calls
// (clang/test/CodeGenCXX/whole-program-vtables-test-all-calls.cpp): every
// virtual call keeps a type test, and the module says so.

struct A {
  virtual int f();
  virtual int g();
};

struct [[clang::lto_visibility_public]] P {
  virtual int h();
};

// An ordinary virtual call is tested with or without the option.
// CHECK-LABEL: define {{.*}} @_Z5plainP1A(
// CHECK: [[T:%.*]] = call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTS1A")
// CHECK: call void @llvm.assume(i1 [[T]])
// REL-LABEL: define {{.*}} @_Z5plainP1A(
// REL: [[T:%.*]] = call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTS1A")
// REL: call void @llvm.assume(i1 [[T]])
// REL: call ptr @llvm.load.relative.i32(
int plain(A *a) { return a->f(); }

// A virtual member function pointer call tests the slot address. Without the
// option nothing uses that test; with it an assume keeps it.
// CHECK-LABEL: define {{.*}} @_Z3mfpP1AMS_FivE(
// CHECK: [[TEST:%.*]] = call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTSM1AFivE.virtual")
// DEFAULT-NOT: call void @llvm.assume(i1 [[TEST]])
// ALL-NEXT: call void @llvm.assume(i1 [[TEST]])
// REL-LABEL: define {{.*}} @_Z3mfpP1AMS_FivE(
// RELDEFAULT-NOT: call i1 @llvm.public.type.test
// RELALL: [[TEST:%.*]] = call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTSM1AFivE.virtual")
// RELALL-NEXT: call void @llvm.assume(i1 [[TEST]])
// REL: call ptr @llvm.load.relative.i64(
int mfp(A *a, int (A::*m)()) { return (a->*m)(); }

// A class with forced public LTO visibility gets a type test only with the
// option.
// CHECK-LABEL: define {{.*}} @_Z6forcedP1P(
// DEFAULT-NOT: call i1 @llvm.public.type.test
// ALL: [[PT:%.*]] = call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTS1P")
// ALL: call void @llvm.assume(i1 [[PT]])
// CHECK: ret i32
// REL-LABEL: define {{.*}} @_Z6forcedP1P(
// RELDEFAULT-NOT: call i1 @llvm.public.type.test
// RELALL: [[PT:%.*]] = call i1 @llvm.public.type.test(ptr {{%.*}}, metadata !"_ZTS1P")
// RELALL: call void @llvm.assume(i1 [[PT]])
// REL: ret i32
int forced(P *p) { return p->h(); }

// DEFAULT-NOT: !"Virtual Calls Tested"
// RELDEFAULT-NOT: !"Virtual Calls Tested"
// ALL: !{i32 8, !"Virtual Calls Tested", i32 1}
// RELALL: !{i32 8, !"Virtual Calls Tested", i32 1}

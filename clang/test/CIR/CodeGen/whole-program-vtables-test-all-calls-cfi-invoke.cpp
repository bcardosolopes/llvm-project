// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -fsanitize=cfi-vcall -fsanitize-cfi-cross-dso \
// RUN:   -fsanitize-trap=cfi-vcall -fcxx-exceptions -fexceptions \
// RUN:   -mllvm -whole-program-vtables-test-all-calls -fclangir -emit-llvm \
// RUN:   -o - %s | FileCheck --check-prefixes=CHECK,TEST %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -fsanitize=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -fsanitize-trap=cfi-vcall -fcxx-exceptions \
// RUN:   -fexceptions -mllvm -whole-program-vtables-test-all-calls -fclangir \
// RUN:   -emit-llvm -o - %s | FileCheck --check-prefixes=CHECK,TEST %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall -fsanitize-cfi-cross-dso \
// RUN:   -fsanitize-trap=cfi-vcall -fcxx-exceptions -fexceptions \
// RUN:   -mllvm -whole-program-vtables-test-all-calls -fclangir -emit-llvm \
// RUN:   -o - %s | FileCheck --check-prefixes=CHECK,LOAD,RLOAD %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -flto=full -flto-unit \
// RUN:   -fwhole-program-vtables -fvisibility=hidden -fsanitize=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -fsanitize-trap=cfi-vcall -fcxx-exceptions \
// RUN:   -fexceptions -mllvm -whole-program-vtables-test-all-calls -fclangir \
// RUN:   -emit-llvm -o - %s | FileCheck --check-prefixes=CHECK,LOAD,ALOAD %s

// Under -whole-program-vtables-test-all-calls the module says every virtual
// call keeps a type test ("Virtual Calls Tested"), and the whole-app step's
// VFE takes a virtual call without one for no call at all. With cross-DSO
// CFI the test is the CFI check's, so every virtual call needs its check:
//
// - a call that is an invoke, as much as a plain call;
// - a call on a class with hidden LTO visibility in trap mode, which takes
//   the type-checked load form, llvm.type.checked.load.relative under the
//   relative vtable ABI. As in classic codegen, a failed check of that form
//   traps in this DSO; it does not take the cross-DSO slow path.
//
// An app's libc++ build lost the check on the invoke of `imbue` in the
// constructor of `__stdinbuf<wchar_t>`, a hidden class, for both reasons,
// and VFE nulled every slot of that vtable.

struct Guard {
  Guard();
  ~Guard();
};

struct A {
  virtual void f();
  virtual void g();
};

// Guard's destructor runs if f throws, so the call is an invoke.
// CHECK-LABEL: define {{.*}} @_Z7invokedP1A(
// TEST: [[T:%.*]] = call i1 @llvm.type.test(ptr [[VT:%.*]], metadata !"_ZTS1A")
// TEST: br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[SLOW:[a-z0-9._]+]]
// TEST: [[SLOW]]:
// TEST: call void @__cfi_slowpath(
// TEST: [[CONT]]:
// ALOAD: call { ptr, i1 } @llvm.type.checked.load(ptr {{%.*}}, i32 0, metadata !"_ZTS1A")
// RLOAD: call { ptr, i1 } @llvm.type.checked.load.relative(ptr {{%.*}}, i32 0, metadata !"_ZTS1A")
// LOAD: call void @llvm.ubsantrap(i8 2)
// CHECK: invoke void %{{.*}}(
void invoked(A *a) {
  Guard guard;
  a->f();
}

// A plain call is checked the same way.
// CHECK-LABEL: define {{.*}} @_Z6calledP1A(
// TEST: call i1 @llvm.type.test(ptr {{%.*}}, metadata !"_ZTS1A")
// TEST: call void @__cfi_slowpath(
// ALOAD: call { ptr, i1 } @llvm.type.checked.load(ptr {{%.*}}, i32 8, metadata !"_ZTS1A")
// RLOAD: call { ptr, i1 } @llvm.type.checked.load.relative(ptr {{%.*}}, i32 4, metadata !"_ZTS1A")
// LOAD: call void @llvm.ubsantrap(i8 2)
// CHECK: call void %{{.*}}(
void called(A *a) { a->g(); }

// CHECK: !{i32 8, !"Virtual Calls Tested", i32 1}

// RUN: %clang_cc1 -triple aarch64-linux-android28 \
// RUN:   -fexperimental-relative-c++-abi-vtables -fsanitize=cfi-vcall \
// RUN:   -fsanitize-trap=cfi-vcall -fsanitize-cfi-cross-dso -flto -flto-unit \
// RUN:   -O2 -fclangir -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android28 \
// RUN:   -fexperimental-relative-c++-abi-vtables -fsanitize=cfi-vcall \
// RUN:   -fsanitize-trap=cfi-vcall -fsanitize-cfi-cross-dso -flto -flto-unit \
// RUN:   -O2 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android28 -fsanitize=cfi-vcall \
// RUN:   -fsanitize-trap=cfi-vcall -fsanitize-cfi-cross-dso -flto -flto-unit \
// RUN:   -O2 -fclangir -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android28 -fsanitize=cfi-vcall \
// RUN:   -fsanitize-trap=cfi-vcall -fsanitize-cfi-cross-dso -flto -flto-unit \
// RUN:   -O2 -emit-llvm -o - %s | FileCheck %s

// The cfi-vcall type test checks the vtable pointer of the object the virtual
// call dispatches on. When the callee returns through an sret slot, the object
// pointer is the second argument, not the first.

struct S {
  S();
  ~S();
  int a[4];
};

struct B {
  virtual S get() const;
  virtual int n() const;
};

S callGet(const B &b) { return b.get(); }
int callN(const B &b) { return b.n(); }

// CHECK-LABEL: define{{.*}} @_Z7callGetRK1B(
// CHECK-SAME: sret(%{{[^)]*}}){{[^,]*}} %[[RET:[0-9a-z._]+]],
// CHECK-SAME: %[[THIS:[0-9a-z._]+]])
// CHECK-NOT: load ptr, ptr %[[RET]]
// CHECK: %[[VT:[0-9a-z._]+]] = load ptr, ptr %[[THIS]]
// CHECK-NOT: define
// CHECK: call i1 @llvm.type.test(ptr %[[VT]], metadata !"_ZTS1B")
// CHECK-NOT: define
// CHECK: call void @__cfi_slowpath(i64 {{-?[0-9]+}}, ptr %[[VT]])

// CHECK-LABEL: define{{.*}} @_Z5callNRK1B(
// CHECK-SAME: %[[THIS2:[0-9a-z._]+]])
// CHECK: %[[VT2:[0-9a-z._]+]] = load ptr, ptr %[[THIS2]]
// CHECK-NOT: define
// CHECK: call i1 @llvm.type.test(ptr %[[VT2]], metadata !"_ZTS1B")

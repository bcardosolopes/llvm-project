// With relative vtables, the virtual function is loaded with
// llvm.load.relative after the CFI check, on the success path only, as in
// classic codegen. A vtable pointer that fails the check is never used to
// load a slot.

// Single DSO, hidden visibility, trapping:
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fexperimental-relative-c++-abi-vtables -fvisibility=hidden \
// RUN:   -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ONE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fexperimental-relative-c++-abi-vtables -fvisibility=hidden \
// RUN:   -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fclangir -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ONE

// Cross-DSO, trapping (the Android configuration):
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fexperimental-relative-c++-abi-vtables \
// RUN:   -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,XDSO
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fexperimental-relative-c++-abi-vtables \
// RUN:   -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -fclangir -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,XDSO

struct S {
  virtual void f();
  virtual int g(int);
};

// CHECK-LABEL: define {{.*}} @_Z5firstP1S(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[VT:%[^,]+]], metadata !"_ZTS1S")
// CHECK-NOT:  llvm.load.relative
// CHECK:      br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[FAIL]]:
// ONE-NEXT:   call void @llvm.ubsantrap(i8 2)
// XDSO-NEXT:  call void @__cfi_slowpath(i64 -7568795971037593456, ptr [[VT]])
// CHECK:      [[CONT]]:
// CHECK-NEXT: [[FN:%.*]] = call ptr @llvm.load.relative.i32(ptr [[VT]], i32 0)
// CHECK-NEXT: call void [[FN]](ptr
void first(S *s) { s->f(); }

// The second slot is 4 bytes into the relative vtable.
// CHECK-LABEL: define {{.*}} @_Z6secondP1S(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[VT:%[^,]+]], metadata !"_ZTS1S")
// CHECK-NOT:  llvm.load.relative
// CHECK:      br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[CONT]]:
// CHECK-NEXT: [[FN:%.*]] = call ptr @llvm.load.relative.i32(ptr [[VT]], i32 4)
// CHECK-NEXT: call noundef i32 [[FN]](ptr {{.*}}, i32 noundef 7)
int second(S *s) { return s->g(7); }

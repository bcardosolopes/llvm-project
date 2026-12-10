// A virtual or indirect call that can throw while a destructor is pending,
// inside a try block or in a noexcept function is an invoke. It gets the same CFI check as a plain
// call: the type test before the invoke, the same type id, and the same
// slow path or trap.

// Cross-DSO, trapping (the Android configuration):
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fcxx-exceptions -fexceptions \
// RUN:   -fsanitize=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,XDSO \
// RUN:     --implicit-check-not=cir.cfi.
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fcxx-exceptions -fexceptions \
// RUN:   -fsanitize=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -fclangir -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,XDSO \
// RUN:     --implicit-check-not=cir.cfi.

// Single DSO, hidden visibility, trapping:
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fcxx-exceptions -fexceptions -fvisibility=hidden \
// RUN:   -fsanitize=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ONE --implicit-check-not=cir.cfi.
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fcxx-exceptions -fexceptions -fvisibility=hidden \
// RUN:   -fsanitize=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-icall \
// RUN:   -fclangir -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ONE --implicit-check-not=cir.cfi.

struct Guard {
  Guard();
  ~Guard();
};

struct A {
  virtual int f();
  int g();
};

// The destructor of `guard` runs if `f` throws.
// CHECK-LABEL: define {{.*}} @_Z10vcall_dtorP1A(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[VT:%[^,]+]], metadata !"_ZTS1A")
// CHECK-NEXT: br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[FAIL]]:
// XDSO-NEXT:  call void @__cfi_slowpath(i64 7004155349499253778, ptr [[VT]])
// XDSO-NEXT:  br label %[[CONT]]
// ONE-NEXT:   call void @llvm.ubsantrap(i8 2)
// ONE-NEXT:   unreachable
// CHECK:      [[CONT]]:
// CHECK:      invoke noundef i32 %{{.*}}(ptr
int vcall_dtor(A *a) {
  Guard guard;
  return a->f();
}

// CHECK-LABEL: define {{.*}} @_Z9vcall_tryP1A(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[VT:%[^,]+]], metadata !"_ZTS1A")
// CHECK-NEXT: br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[FAIL]]:
// XDSO-NEXT:  call void @__cfi_slowpath(i64 7004155349499253778, ptr [[VT]])
// ONE-NEXT:   call void @llvm.ubsantrap(i8 2)
// CHECK:      [[CONT]]:
// CHECK:      invoke noundef i32 %{{.*}}(ptr
int vcall_try(A *a) {
  try {
    return a->f();
  } catch (...) {
    return -1;
  }
}

// A non-virtual member call checks the dynamic type of the object.
// CHECK-LABEL: define {{.*}} @_Z11nvcall_dtorP1A(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[VT:%[^,]+]], metadata !"_ZTS1A")
// CHECK-NEXT: br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[FAIL]]:
// XDSO-NEXT:  call void @__cfi_slowpath(i64 7004155349499253778, ptr [[VT]])
// ONE-NEXT:   call void @llvm.ubsantrap(i8 2)
// CHECK:      [[CONT]]:
// CHECK:      invoke noundef i32 @_ZN1A1gEv(ptr
int nvcall_dtor(A *a) {
  Guard guard;
  return a->g();
}

// A destructor is noexcept, so a call in it that may throw is an invoke whose
// landing pad calls std::terminate.
struct Holder {
  A *a;
  ~Holder();
};

// CHECK-LABEL: define {{.*}} @_ZN6HolderD2Ev(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[VT:%[^,]+]], metadata !"_ZTS1A")
// CHECK-NEXT: br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[FAIL]]:
// XDSO-NEXT:  call void @__cfi_slowpath(i64 7004155349499253778, ptr [[VT]])
// ONE-NEXT:   call void @llvm.ubsantrap(i8 2)
// CHECK:      [[CONT]]:
// CHECK:      invoke noundef i32 %{{.*}}(ptr
Holder::~Holder() { a->f(); }

// CHECK-LABEL: define {{.*}} @_Z10icall_dtorPFiiE(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[FP:%[^,]+]], metadata !"_ZTSFiiE")
// CHECK-NEXT: br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[FAIL]]:
// XDSO-NEXT:  call void @__cfi_slowpath(i64 5174074510188755522, ptr [[FP]])
// XDSO-NEXT:  br label %[[CONT]]
// ONE-NEXT:   call void @llvm.ubsantrap(i8 2)
// ONE-NEXT:   unreachable
// CHECK:      [[CONT]]:
// CHECK-NEXT: invoke noundef i32 [[FP]](i32 noundef 1)
int icall_dtor(int (*fp)(int)) {
  Guard guard;
  return fp(1);
}

// CHECK-LABEL: define {{.*}} @_Z9icall_tryPFiiE(
// CHECK:      [[T:%.*]] = call i1 @llvm.type.test(ptr [[FP:%[^,]+]], metadata !"_ZTSFiiE")
// CHECK-NEXT: br i1 [[T]], label %[[CONT:[a-z0-9._]+]], label %[[FAIL:[a-z0-9._]+]]
// CHECK:      [[FAIL]]:
// XDSO-NEXT:  call void @__cfi_slowpath(i64 5174074510188755522, ptr [[FP]])
// ONE-NEXT:   call void @llvm.ubsantrap(i8 2)
// CHECK:      [[CONT]]:
// CHECK-NEXT: invoke noundef i32 [[FP]](i32 noundef 2)
int icall_try(int (*fp)(int)) {
  try {
    return fp(2);
  } catch (...) {
    return -1;
  }
}

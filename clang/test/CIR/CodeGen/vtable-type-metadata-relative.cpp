// RUN: %clang_cc1 -triple aarch64-linux-android28 \
// RUN:   -fexperimental-relative-c++-abi-vtables -fsanitize=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -flto -flto-unit -fclangir -emit-llvm \
// RUN:   -o - %s | FileCheck %s --check-prefix=RELATIVE
// RUN: %clang_cc1 -triple aarch64-linux-android28 \
// RUN:   -fexperimental-relative-c++-abi-vtables -fsanitize=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -flto -flto-unit -emit-llvm \
// RUN:   -o - %s | FileCheck %s --check-prefix=RELATIVE
// RUN: %clang_cc1 -triple aarch64-linux-android28 -fsanitize=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -flto -flto-unit -fclangir -emit-llvm \
// RUN:   -o - %s | FileCheck %s --check-prefix=ITANIUM
// RUN: %clang_cc1 -triple aarch64-linux-android28 -fsanitize=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -flto -flto-unit -emit-llvm \
// RUN:   -o - %s | FileCheck %s --check-prefix=ITANIUM

// Vtable type metadata offsets are in units of the vtable component: 4 bytes
// (i32) in the relative layout, 8 bytes (ptr) in the Itanium layout. Type tests
// and cross-DSO __cfi_check compare the vptr against these offsets, so they
// must match the address points the vtable is emitted with.

struct A {
  virtual void f();
  virtual void g();
};
struct B {
  virtual void h();
};
struct C : A, B {
  void f() override;
  void h() override;
};

void A::f() {}
void A::g() {}
void B::h() {}
void C::f() {}
void C::h() {}

// RELATIVE-DAG: !{i64 8, !"_ZTS1A"}
// RELATIVE-DAG: !{i64 8, i64 7004155349499253778}
// RELATIVE-DAG: !{i64 12, !"_ZTSM1AFvvE.virtual"}
// RELATIVE-DAG: !{i64 8, !"_ZTS1C"}
// RELATIVE-DAG: !{i64 28, !"_ZTS1B"}
// RELATIVE-DAG: !{i64 28, i64 6203814149063363976}
// RELATIVE-DAG: !{i64 28, !"_ZTSM1BFvvE.virtual"}

// ITANIUM-DAG: !{i64 16, !"_ZTS1A"}
// ITANIUM-DAG: !{i64 16, i64 7004155349499253778}
// ITANIUM-DAG: !{i64 24, !"_ZTSM1AFvvE.virtual"}
// ITANIUM-DAG: !{i64 16, !"_ZTS1C"}
// ITANIUM-DAG: !{i64 56, !"_ZTS1B"}
// ITANIUM-DAG: !{i64 56, i64 6203814149063363976}
// ITANIUM-DAG: !{i64 56, !"_ZTSM1BFvvE.virtual"}

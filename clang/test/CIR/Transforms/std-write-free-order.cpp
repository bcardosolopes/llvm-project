// The write-freedom query looks through calls to a fixed depth. Its answer
// for a function must not depend on which functions were asked about first.
// A chain of seven calls is too deep from its head and write-free from its
// second link, whether the head or the leaf comes first in the module. A
// cache keyed by function alone answered the head from its callee's deeper
// answer when the leaf came first.
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags %s -o - \
// RUN:   | FileCheck %s

// CHECK-DAG: cir.func {{.*}}@_ZN4head2a0Ev() {{[^{]*}}{
// CHECK-DAG: cir.func {{.*}}@_ZN4head2a1Ev() {{.*}}cir.std_write_free
// CHECK-DAG: cir.func {{.*}}@_ZN4leaf2a0Ev() {{[^{]*}}{
// CHECK-DAG: cir.func {{.*}}@_ZN4leaf2a1Ev() {{.*}}cir.std_write_free
// CHECK-NOT: @_ZN4{{head|leaf}}2a0Ev() {{.*}}cir.std_write_free

namespace head {
void a0();
void a1();
void a2();
void a3();
void a4();
void a5();
void a6();
void a0() { a1(); }
void a1() { a2(); }
void a2() { a3(); }
void a3() { a4(); }
void a4() { a5(); }
void a5() { a6(); }
void a6() {}
} // namespace head

namespace leaf {
void a0();
void a1();
void a2();
void a3();
void a4();
void a5();
void a6();
void a6() {}
void a5() { a6(); }
void a4() { a5(); }
void a3() { a4(); }
void a2() { a3(); }
void a1() { a2(); }
void a0() { a1(); }
} // namespace leaf

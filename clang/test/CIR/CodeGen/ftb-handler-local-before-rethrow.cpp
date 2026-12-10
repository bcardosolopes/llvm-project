// At the end of a handler of a destructor's function-try-block, the current
// exception is rethrown implicitly. The handler block's locals are destroyed
// before that rethrow, as in classic codegen; ClangIR emitted the rethrow
// while they were still in scope, and skipped their destructors.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s

struct D { ~D(); };
void thr();
void use();
struct S { ~S() noexcept(false); };
S::~S() noexcept(false) try { thr(); } catch (int) { D d; use(); }
struct C { C(); };
C::C() try { thr(); } catch (int) { D d; use(); }

// `d` is destroyed on the path to the rethrow and on the unwind path of
// `use()`; ClangIR had only the second.
// CHECK-LABEL: define {{.*}}@_ZN1SD2Ev(
// CHECK-COUNT-2: call void @_ZN1DD1Ev(
// CHECK-NOT: call void @_ZN1DD1Ev(
// CHECK-LABEL: define {{.*}}@_ZN1SD1Ev(

// The same in a constructor.
// CHECK-LABEL: define {{.*}}@_ZN1CC2Ev(
// CHECK-COUNT-2: call void @_ZN1DD1Ev(
// CHECK-NOT: call void @_ZN1DD1Ev(
// CHECK-LABEL: define {{.*}}@_ZN1CC1Ev(

// A forward goto to a label in the try block of a constructor's or
// destructor's function-try-block stays in the try block. The try block's
// scope had no source range, so the goto was taken as leaving it, and the
// locals and, in a destructor, the members were destroyed on the goto and
// again at the end.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s

struct D { ~D(); };
bool cond();

struct S { D m; ~S() noexcept(false); };
S::~S() noexcept(false) try {
  D a;
  if (cond())
    goto done;
  {
    D b;
  }
done:;
} catch (int) {
}

struct C { D m; C(); };
C::C() try {
  D a;
  if (cond())
    goto done;
  {
    D b;
  }
done:;
} catch (int) {
}

// `b` at the end of its block, `a` and `m` at the end, and `a` and `m` on
// the unwind path of `cond()`. The goto added `a` and `m` once more.
// CHECK-LABEL: define {{.*}}@_ZN1SD2Ev(
// CHECK-COUNT-5: call void @_ZN1DD1Ev(
// CHECK-NOT: call void @_ZN1DD1Ev(
// CHECK-LABEL: define {{.*}}@_ZN1SD1Ev(

// `b` at the end of its block, `a` at the end, and `a` and `m` on the
// unwind path of `cond()`. The goto added `a` once more.
// CHECK-LABEL: define {{.*}}@_ZN1CC2Ev(
// CHECK-COUNT-4: call void @_ZN1DD1Ev(
// CHECK-NOT: call void @_ZN1DD1Ev(
// CHECK-LABEL: define {{.*}}@_ZN1CC1Ev(

// -fclangir-classic-tail-merge keeps CIR tail merging to the copies of one
// source construct: the cleanup CIRGen emits once per exit edge, which
// classic CodeGen emits once. Two statements that only compute the same
// thing stay apart, as they do in classic CodeGen, which keeps the switch
// cases that lead to them and with it the function's IRPGO CFG hash.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -fclangir-classic-tail-merge -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEFAULT

int f(int, const void *);
int g(int);
struct Guard {
  Guard();
  ~Guard();
};

extern "C" int two_returns(int t, const void *p) {
  switch (t) {
  case 1:
    return g(1);
  case 0:
  case 7:
    return f(t, p);
  default:
    return f(t, p);
  }
}
// FIX-LABEL: define {{.*}} @two_returns(
// FIX-COUNT-2: call {{.*}}i32 @_Z1fiPKv(
// FIX-NOT:   call {{.*}}i32 @_Z1fiPKv(
// FIX:       ret i32
// DEFAULT-LABEL: define {{.*}} @two_returns(
// DEFAULT:   call {{.*}}i32 @_Z1fiPKv(
// DEFAULT-NOT: call {{.*}}i32 @_Z1fiPKv(
// DEFAULT:   ret i32

// The destructor copies on the three early returns still fold into one, laid
// out where classic CodeGen emits the scope's cleanup: after the code of all
// three returns, right before the return block.
extern "C" int guarded(int a) {
  Guard x;
  if (a == 1)
    return g(1);
  if (a == 2)
    return g(2);
  return g(a);
}
// FIX-LABEL: define {{.*}} @guarded(
// FIX:       call {{.*}}i32 @_Z1gi(i32 noundef 1)
// FIX:       call {{.*}}i32 @_Z1gi(i32 noundef 2)
// FIX:       call {{.*}}i32 @_Z1gi(i32 noundef %
// FIX:       call void @_ZN5GuardD1Ev(
// FIX-NOT:   call void @_ZN5GuardD1Ev(
// FIX:       ret i32

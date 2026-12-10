// -fclangir-classic-loop-layout also covers range-based for loops, whose
// __range, __begin and __end variables give classic CodeGen's for scope a
// cleanup and with it a "for.cond.cleanup" block after the condition.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -fclangir-classic-loop-layout -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEFAULT

int g(int);

extern "C" int sum(int n) {
  int a[8] = {1, 2, 3};
  int s = 0;
  for (int x : a)
    s += g(x);
  if (n)
    g(s);
  return s;
}
// FIX-LABEL: define {{.*}} @sum(
// FIX:       br i1 %{{.*}}, label %[[BODY:.*]], label %[[EXIT:.*]]
// FIX:       [[EXIT]]:
// FIX:       [[BODY]]:
// DEFAULT-LABEL: define {{.*}} @sum(
// DEFAULT:   br i1 %{{.*}}, label %[[BODY:.*]], label %[[EXIT:.*]]
// DEFAULT:   [[BODY]]:
// DEFAULT:   [[EXIT]]:

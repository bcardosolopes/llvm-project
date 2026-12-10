// -fclangir-classic-cleanups sends every exit from a scope through one shared
// cleanup block that switches on a destination index, as classic CodeGen
// does, instead of copying the scope's lifetime ends onto each exit.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-classic-cleanups -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=DEFAULT

int g(int *);

int exits(int n) {
  int a = 0;
  g(&a);
  for (int i = 0; i < n; i++) {
    int b = i;
    g(&b);
    if (b == 3)
      return 1;
    if (b == 4)
      break;
    if (b == 5)
      goto out;
  }
  g(&a);
out:
  return a;
}

// The four exits from the loop body share one lifetime end of `b`, which
// dispatches to the next iteration, to the loop exit, or on to the cleanup of
// `i`; that one dispatches to the code after the loop, to `out`, or on to the
// cleanup of `a`, which returns for both the fall-through and the early
// return.
// FIX-LABEL: define {{.*}} @exits(
// FIX:       store i32 3, ptr [[SLOT:%[0-9]+]]
// FIX:       store i32 1, ptr [[SLOT]]
// FIX:       store i32 2, ptr [[SLOT]]
// FIX:       store i32 0, ptr [[SLOT]]
// FIX:       call void @llvm.lifetime.end.p0(ptr [[B:%[0-9]+]])
// FIX-NEXT:  switch i32 {{%[0-9]+}}, label %[[I_CLEANUP:[0-9]+]] [
// FIX-NEXT:    i32 0, label
// FIX-NEXT:    i32 1, label
// FIX-NOT:   call void @llvm.lifetime.end.p0(ptr [[B]])
// FIX:       [[I_CLEANUP]]:
// FIX-NEXT:  load i32, ptr [[SLOT]]
// FIX-NEXT:  call void @llvm.lifetime.end.p0(
// FIX-NEXT:  switch i32 {{%[0-9]+}}, label %[[A_CLEANUP:[0-9]+]] [
// FIX-NEXT:    i32 0, label
// FIX-NEXT:    i32 2, label
// FIX:       [[A_CLEANUP]]:
// FIX-NEXT:  load i32, ptr [[SLOT]]
// FIX-NEXT:  call void @llvm.lifetime.end.p0(
// FIX-NEXT:  switch i32 {{%[0-9]+}}, label %[[UNREACHABLE:[0-9]+]] [
// FIX-NEXT:    i32 0, label %[[RET:[0-9]+]]
// FIX-NEXT:    i32 3, label %[[RET]]
// FIX:       [[UNREACHABLE]]:
// FIX-NEXT:  unreachable

// By default each exit carries its own copy of the lifetime ends it needs.
// DEFAULT-LABEL: define {{.*}} @exits(
// DEFAULT-NOT:   switch
// DEFAULT-COUNT-8: call void @llvm.lifetime.end.p0(
// DEFAULT-NOT:   switch
// DEFAULT:       ret i32

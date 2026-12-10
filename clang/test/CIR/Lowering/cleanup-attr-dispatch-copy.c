// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fclangir-mem2reg -O2 -disable-llvm-passes -emit-llvm %s -o - | FileCheck %s

// Which values the cleanup-dispatch rewrite computes again in the exits'
// common dominator. A label's address is a constant: @label_address sets
// `target` to `&&again` after the first exit and jumps through it after
// `out2`, and its exits share one `cleanup.dispatch`. The output of an
// inline asm statement has an identity of its own, as has a call: in
// @asm_value and @intrinsic_value the value set after the first exit is not
// computed again, and each exit keeps its own call.

void cln(unsigned *);
void use(int);

// CHECK-LABEL: define dso_local i32 @label_address(
// CHECK: br label %cleanup.dispatch
// CHECK: br label %cleanup.dispatch
// CHECK: br label %cleanup.dispatch
// CHECK: indirectbr ptr
// CHECK: cleanup.dispatch:
// CHECK-NEXT: call void @cln(
// CHECK-NOT: call void @cln(
// CHECK: }
int label_address(unsigned x) {
  void *target = &&done;
  {
    unsigned cv __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    target = &&again;
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  use(1);
  return 1;
out2:
  goto *target;
again:
  use(2);
done:
  return 2;
}

// CHECK-LABEL: define dso_local i32 @asm_value(
// CHECK-NOT: cleanup.dispatch
// CHECK: call void @cln(
// CHECK-NOT: cleanup.dispatch
// CHECK: call i32 asm "add
// CHECK-NOT: cleanup.dispatch
// CHECK: call void @cln(
// CHECK-NOT: cleanup.dispatch
// CHECK: call void @cln(
// CHECK-NOT: cleanup.dispatch
// CHECK: }
int asm_value(unsigned x) {
  int r = 0;
  {
    unsigned cv __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    __asm__("add %w0, %w1, #1" : "=r"(r) : "r"(x));
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  use(1);
  return 1;
out2:
  use(r);
  return 2;
}

// CHECK-LABEL: define dso_local i32 @intrinsic_value(
// CHECK-NOT: cleanup.dispatch
// CHECK: call void @cln(
// CHECK-NOT: cleanup.dispatch
// CHECK: call void @cln(
// CHECK-NOT: cleanup.dispatch
// CHECK: call void @cln(
// CHECK-NOT: cleanup.dispatch
// CHECK: }
int intrinsic_value(unsigned x) {
  int r = 0;
  {
    unsigned cv __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    r = __builtin_popcount(x);
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  use(1);
  return 1;
out2:
  use(r);
  return 2;
}

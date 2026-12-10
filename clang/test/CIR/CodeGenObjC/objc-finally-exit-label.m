// RUN: %clang_cc1 -triple x86_64-apple-darwin10 -fexceptions -fobjc-exceptions -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple x86_64-apple-darwin10 -fexceptions -fobjc-exceptions -emit-llvm %s -o %t.og.ll
// RUN: FileCheck --input-file=%t.og.ll %s

// A @finally body that ends in a block a label enters after a `return`: the
// path through the label calls `h()` and then returns the value of the
// `return` in the @try body. `previousBlockEndedWithExitLikeTerminator`
// decides whether the @finally body overrode that exit; the label's block
// has no predecessor at CIRGen time.

void h(void);

int finally_exit_label(int x) {
  @try {
    return 1;
  } @finally {
    if (x)
      goto M;
    return 2;
  M:
    h();
  }
}
// CHECK-LABEL: define {{.*}} @finally_exit_label(
// CHECK:         {{call|invoke}} void @h()
// CHECK:       ret i32

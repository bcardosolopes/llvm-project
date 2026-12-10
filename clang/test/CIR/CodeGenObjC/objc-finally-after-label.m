// RUN: %clang_cc1 -triple x86_64-apple-darwin10 -fexceptions -fobjc-exceptions -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple x86_64-apple-darwin10 -fexceptions -fobjc-exceptions -emit-llvm %s -o %t.og.ll
// RUN: FileCheck --input-file=%t.og.ll %s

// The block after the `return` in the @try body has no predecessor, but the
// label enters it. Its fallthrough runs the @finally body, as in classic
// CodeGen; before, CIRGen took the try body as not falling through and left
// `h()` out of the path through `L`.

void g(void);
void h(void);
void j(void);

void after_label(int x) {
  @try {
    if (x)
      goto L;
    return;
  L:
    g();
  } @finally {
    h();
  }
  j();
}
// CHECK-LABEL: define {{.*}} @after_label(
// CHECK:         invoke void @g()
// CHECK-NEXT:      to label %[[CONT:.*]] unwind label
// CHECK:       [[CONT]]:
// CHECK-NOT:     call void @j()
// CHECK:         {{call|invoke}} void @h()
// CHECK:         call void @j()

// -fclangir-classic-alloca-order lays the hoisted allocas out in declaration
// order, as classic CodeGen creates them, instead of putting a nested scope's
// allocas ahead of the function's own.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-classic-alloca-order -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=DEFAULT

int g(void *);

int ordered(int n) {
  char c = 0;
  {
    short s = 0;
    g(&s);
  }
  long l = 0;
  g(&c);
  g(&l);
  return n;
}

// FIX-LABEL: define {{.*}} @ordered(
// FIX:       alloca i8
// FIX-NEXT:  alloca i16
// FIX-NEXT:  alloca i64

// DEFAULT-LABEL: define {{.*}} @ordered(
// DEFAULT:       alloca i16
// DEFAULT:       alloca i8
// DEFAULT-NEXT:  alloca i64

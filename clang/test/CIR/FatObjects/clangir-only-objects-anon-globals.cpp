// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-only-objects -flto=full \
// RUN:   -ffat-lto-objects -fvisibility=hidden -fsanitize=cfi-vcall \
// RUN:   -fno-sanitize-trap=cfi-vcall -fno-sanitize-ignorelist -O2 \
// RUN:   -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.llvm.lto=%t.bc %t.o /dev/null
// RUN: llvm-dis %t.bc -o - | FileCheck %s

// -fclangir-only-objects writes the unoptimized module with a summary, which
// keys each global by its name. CFI's diagnostic data (a type descriptor and
// the check's data) are unnamed globals; they are named first, as the LTO
// pre-link pipelines name them, instead of sharing one summary key and
// failing the summary's one-entry-per-key check.

// CHECK: @anon.[[HASH:[0-9a-f]+]].0 = private unnamed_addr constant {{.*}}c"'A'\00"
// CHECK: @anon.[[HASH]].1 = private unnamed_addr global

struct A {
  virtual int f();
};
int call(A *a) { return a->f(); }

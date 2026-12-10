// C has no typeid, so a C module compiled with -fmark-polymorphic-typeid marks
// all of its polymorphic typeids.
// RUN: %clang_cc1 -triple aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=OFF

// CHECK: !{i32 8, !"Polymorphic Typeid Marked", i32 1}
// OFF-NOT: Polymorphic Typeid Marked
int f(void) { return 0; }

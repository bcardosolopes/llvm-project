// C has no typeid, so a C module that ClangIR compiles with
// -fmark-polymorphic-typeid marks all of its polymorphic typeids and says so,
// as classic CodeGen does.
// RUN: %clang_cc1 -triple aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -triple x86_64-windows-msvc -fmark-polymorphic-typeid \
// RUN:   -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF

// CIR: module {{.*}}cir.polymorphic_typeid_marked
// LLVM: !{i32 8, !"Polymorphic Typeid Marked", i32 1}
// OFF-NOT: typeid_marked
// OFF-NOT: Polymorphic Typeid Marked
int f(void) { return 0; }

// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -O2 -fclangir \
// RUN:   -emit-cir -debug-info-kind=line-tables-only -mmlir \
// RUN:   -mlir-print-debuginfo %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -O2 -fclangir \
// RUN:   -emit-llvm -debug-info-kind=line-tables-only %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s

// A member function called before its definition keeps the location of its
// declaration, in a header here, unless its definition moves it: debug info
// takes the function's file and scope line from that location. Classic
// CodeGen gives the subprogram the definition's line as its scope line.

#line 1 "decl.h"
struct S {
  int f(int);
  int g(int);
};
#line 20 "def.cpp"
int S::g(int x) { return f(x) + 1; }

int S::f(int x) { return x * 3; }

// The definition, not the declaration in decl.h, is the function's location.
// CIR-NOT: "decl.h"

// LLVM: distinct !DISubprogram(name: "f", {{.*}}line: 22, {{.*}}scopeLine: 22,

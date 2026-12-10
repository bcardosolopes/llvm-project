// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -mllvm -clangir-debug-info-from-allocas -O0 -g -S -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -mllvm -clangir-debug-info-from-allocas -O0 -g -S -emit-llvm -mllvm \
// RUN:   -cir-round-trip-parity %s -o - | FileCheck %s --check-prefix=PARITY
// RUN: %clang -target aarch64-none-linux-android21 -fclangir -O0 -g -S \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=PARITY
// RUN: %clang -target aarch64-none-linux-android21 -O0 -g -S -emit-llvm %s \
// RUN:   -o - | FileCheck %s --check-prefix=PARITY

// A method's definition gets a new subprogram after translation, and the
// lexical blocks in it are rebuilt under that subprogram. By default the
// rebuilt block is uniqued. With -cir-round-trip-parity it stays distinct,
// as classic clang makes every lexical block. The MLIR import and the moved
// pass translation write lexical blocks distinct, so only then does
// ClangIR's LLVM IR read back as it is: a uniqued block that two scopes
// share comes back as two blocks, with a variable copied for each. That
// is the lowering's rebuild, with -clangir-debug-info-from-allocas. Without
// it, CIRGen describes the blocks with classic CodeGen's builder: distinct.

// DEFAULT: = !DILexicalBlock(scope: {{.*}}, line: 29,
// PARITY: = distinct !DILexicalBlock(scope: {{.*}}, line: 29,

struct S {
  int f(int x);
};
int S::f(int x) {
  if (x > 1) {
    int y = x * 2;
    return y;
  }
  return x;
}

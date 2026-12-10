// The ids of llvm.blocktag, which stand for a label in the lowered LLVM
// dialect: the low 24 bits of xxh3 of the label's name, the same from every
// build, unless another label of the function has that id (see
// blocktag-collision.c). -cir-stable-block-tag-ids no longer changes them.

// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-mlir=llvm %s -o - | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-mlir=llvm -mllvm -cir-stable-block-tag-ids %s -o - \
// RUN:   | FileCheck %s --check-prefix=STABLE

int dispatch(int op) {
  static void *table[] = {&&add, &&sub};
  goto *table[op & 1];
add:
  return op + 1;
sub:
  return op - 1;
}

// DEFAULT: llvm.blockaddress <function = @dispatch, tag = <id = [[ADD:[0-9]+]]>>
// DEFAULT: llvm.blockaddress <function = @dispatch, tag = <id = [[SUB:[0-9]+]]>>
// DEFAULT: llvm.blocktag <id = [[ADD]]>
// DEFAULT: llvm.blocktag <id = [[SUB]]>

// STABLE: llvm.blockaddress <function = @dispatch, tag = <id = 13799040>>
// STABLE: llvm.blockaddress <function = @dispatch, tag = <id = 10456054>>
// STABLE: llvm.blocktag <id = 13799040>
// STABLE: llvm.blocktag <id = 10456054>

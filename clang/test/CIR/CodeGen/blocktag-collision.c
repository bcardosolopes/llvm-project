// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-mlir=llvm -mllvm -cir-lower-verify %s -o - \
// RUN:   | FileCheck %s --check-prefix=MLIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-mlir=llvm -mllvm -cir-lower-verify \
// RUN:   -mllvm -cir-stable-block-tag-ids %s -o - \
// RUN:   | FileCheck %s --check-prefix=MLIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
//
// The low 24 bits of xxh3 are the same for `op_872` and `op_2375`, 6183503.
// Two labels of one function must still get different llvm.blocktag ids:
// with the same id, the verifier rejects the function, and without the
// verifier translation maps both block addresses to the first label, so the
// computed goto to `op_2375` runs `op_872`'s code.

int run(const unsigned char *ip) {
  static void *dispatch[] = {&&op_872, &&op_2375, &&done};
  int acc = 0;
  goto *dispatch[*ip++];
op_872:
  acc += 1;
  goto *dispatch[*ip++];
op_2375:
  acc += 100;
  goto *dispatch[*ip++];
done:
  return acc;
}

// MLIR-DAG: llvm.blockaddress <function = @run, tag = <id = 6183503>>
// MLIR-DAG: llvm.blockaddress <function = @run, tag = <id = 6183504>>
// MLIR-DAG: llvm.blocktag <id = 6183503>
// MLIR-DAG: llvm.blocktag <id = 6183504>

// LLVM: @run.dispatch = internal global [3 x ptr] [ptr blockaddress(@run, %[[A:[0-9]+]]), ptr blockaddress(@run, %[[B:[0-9]+]]), ptr blockaddress(@run, %[[C:[0-9]+]])]
// LLVM: define {{.*}} @run(
// LLVM: [[A]]:
// LLVM: add nsw i32 {{.*}}, 1
// LLVM: [[B]]:
// LLVM: add nsw i32 {{.*}}, 100

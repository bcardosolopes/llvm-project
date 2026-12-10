// cir-release-debug-only-values on ClangIR without debug information: the
// module comes out byte-identical (the pass returns after one walk finds no
// debug op).
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -emit-obj %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir -o %t.a.cir \
// RUN:     --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg))'
// RUN: cir-opt %t.cir -o %t.b.cir \
// RUN:     --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg,cir-release-debug-only-values))'
// RUN: diff %t.a.cir %t.b.cir

struct Pair {
  int a, b;
};

static int sum(Pair p) { return p.a + p.b; }

int use(int x) {
  Pair p{x, x + 1};
  int unused = p.a * 3;
  (void)unused;
  return sum(p);
}

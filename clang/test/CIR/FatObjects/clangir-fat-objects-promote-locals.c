// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -c %s -o %t.o
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -mllvm -cir-fat-objects-promote-locals \
// RUN:   -c %s -o %t.p.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: llvm-objcopy --dump-section=.cir=%t.p.cir %t.p.o /dev/null
// RUN: cir-opt %t.cir | FileCheck %s --check-prefix=PLAIN
// RUN: cir-opt %t.p.cir | FileCheck %s --check-prefix=PROMOTED
//
// Only the object's ClangIR changes: its native code is the same.
// RUN: llvm-objcopy --remove-section=.cir --remove-section=.llvm.cir.bitcode \
// RUN:   %t.o %t.native.o
// RUN: llvm-objcopy --remove-section=.cir --remove-section=.llvm.cir.bitcode \
// RUN:   %t.p.o %t.p.native.o
// RUN: cmp %t.native.o %t.p.native.o
//
// Line tables are fine: promoted. Variable debug information lives on the
// allocas the promotion removes, so a compile with it is left as it is: its
// object is the same with the key and without.
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -gline-tables-only \
// RUN:   -mllvm -cir-fat-objects-promote-locals -c %s -o %t.lines.o
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -gline-tables-only -c %s -o %t.lines0.o
// RUN: not cmp -s %t.lines.o %t.lines0.o
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -g -mllvm -cir-fat-objects-promote-locals \
// RUN:   -c %s -o %t.g.o
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -g -c %s -o %t.g0.o
// RUN: cmp %t.g.o %t.g0.o

// Scalar locals become SSA values.
int scalar(int a) {
  int x = a * 2;
  x += 1;
  return x;
}
// PLAIN-LABEL: @scalar(
// PLAIN: ["a", init]
// PLAIN: ["x", init]
// PROMOTED-LABEL: @scalar(
// PROMOTED-NOT: cir.alloca
// PROMOTED: cir.return

// An aggregate keeps its slot, here its return slot: CallConvLowering has
// not lowered how it is returned yet.
struct Pair {
  long a, b;
};
struct Pair aggregate(long v) {
  struct Pair p = {v, v};
  return p;
}
// PROMOTED-LABEL: @aggregate(
// PROMOTED: !cir.ptr<!rec_Pair>, ["__retval", init, return_slot]

// So does a vector. A function with _BitInt arguments or result is left
// alone: CallConvLowering converts them through their slots, which hold them
// as wider integers.
typedef float v4f __attribute__((vector_size(16)));
v4f vector(v4f a) {
  v4f t = a + a;
  return t;
}
// PROMOTED-LABEL: @vector(
// PROMOTED: ["a", init]
// PROMOTED: ["t", init]
_BitInt(37) bitint(_BitInt(37) a) {
  _BitInt(37) t = a + 5;
  return t;
}
// PROMOTED-LABEL: @bitint(
// PROMOTED: ["a", init]
// PROMOTED: ["t", init]

// A function with a goto is left alone: until the goto solver runs, the
// label is not a successor of the goto.
int jumps(int a) {
  int x = a;
  if (a)
    goto out;
  x = 2;
out:
  return x;
}
// PROMOTED-LABEL: @jumps(
// PROMOTED: ["a", init]
// PROMOTED: ["x", init]

// A case label nested in a statement of its case: the code after it sits in
// a block with no predecessors until FlattenCFG, so the function is left
// alone.
int nested_case(int c) {
  switch (c) {
  case 1: {
    int x = 5;
    return x;
  case 2:;
    x = 7;
    return x;
  }
  }
  return -1;
}
// PROMOTED-LABEL: @nested_case(
// PROMOTED: ["c", init]
// PROMOTED: ["x", init]

// A local a case stores to and the code after the switch reads keeps its
// slot. mem2reg promotes only a slot whose loads and stores all sit in the
// slot's own region, so it never has to follow a case's `break` out of the
// switch, which region-successor dataflow does not see.
int case_break(int c) {
  int x = 0;
  switch (c) {
  case 1:
    x = 7;
    break;
  default:
    break;
  }
  return x;
}
// PROMOTED-LABEL: @case_break(
// PROMOTED: ["x", init]

// The same in a loop, leaving the case with `continue`.
int loop_continue(int n) {
  int x = 0;
  for (int i = 0; i < n; i++) {
    switch (i) {
    case 1:
      x = 7;
      continue;
    default:
      break;
    }
    x += 10;
  }
  return x;
}
// PROMOTED-LABEL: @loop_continue(
// PROMOTED: ["x", init]

// A pointer whose loaded value is the address of an aggregate that
// CallConvLowering coerces keeps its slot: CallConvLowering takes the
// coerced loads' alignment from the first alloca behind the address, which
// would otherwise be the over-aligned array rather than `p`.
struct Quad {
  int a, b, c, d;
};
int take(struct Quad q);
int coerced(int i) {
  int buf[16] __attribute__((aligned(16)));
  for (int k = 0; k < 16; k++)
    buf[k] = k;
  struct Quad *p = (struct Quad *)(buf + i);
  return take(*p);
}
// PROMOTED-LABEL: @coerced(
// PROMOTED-NOT: ["i", init]
// PROMOTED: !cir.ptr<!cir.ptr<!rec_Quad>>, ["p", init]

// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 \
// RUN:   -ftrivial-auto-var-init=zero -fclangir -fclangir-mem2reg \
// RUN:   -emit-llvm %s -o %t.g0.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 \
// RUN:   -debug-info-kind=constructor -ftrivial-auto-var-init=zero \
// RUN:   -fclangir -fclangir-mem2reg -emit-llvm %s -o %t.g.ll
// RUN: FileCheck --input-file=%t.g.ll %s
// RUN: FileCheck --input-file=%t.g0.ll %s
//
// The code, without debug records, debug attachments and metadata numbers.
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.g0.ll > %t.g0.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.g.ll > %t.g.code
// RUN: diff %t.g0.code %t.g.code

// Under auto-var-init a local's constant has explicit padding, so its global
// has another type than the local. With full debug information, the lowering
// promotes the locals after it makes the debug information. That promotion
// would read the local's type from the global, a load LLVM does not fold
// (it does not split a record with padding), so the code would depend on -g.
// It leaves such a local to LLVM, as CIR mem2reg does without -g: LLVM folds
// the copy, and the call takes the constant's value.

struct N {
  unsigned char is_null;
  int value;
};
struct L {
  unsigned char is_null;
  long long value;
};
extern "C" void take_n(N);
extern "C" void take_l(L);
extern "C" void opaque();

extern "C" void by_value_n() {
  N v = {1, 0};
  opaque();
  take_n(v);
}
// CHECK-LABEL: define {{.*}} @by_value_n(
// CHECK-NOT:     load %struct.N
// CHECK:         call void @take_n(i64 1)

extern "C" void by_value_l() {
  L v = {0, 5};
  opaque();
  take_l(v);
}
// CHECK-LABEL: define {{.*}} @by_value_l(
// CHECK-NOT:     load %struct.L
// CHECK:         call void @take_l([2 x i64] [i64 0, i64 5])

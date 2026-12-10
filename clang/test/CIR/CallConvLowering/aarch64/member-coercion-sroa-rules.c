// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -fclangir -fclangir-mem2reg -emit-llvm -disable-llvm-passes -mllvm -clangir-member-coercion %s -o - | FileCheck %s
//
// The lowering runs cir-sroa after member-wise coercion with the pass's
// rules off. A local copied from memory that stays whole, which the rules
// would keep whole, still splits there, and mem2reg promotes its members.

struct B { char b[12]; int n; };

// CHECK-LABEL: define {{.*}}i32 @copy_then_read(
// CHECK-NOT:     alloca
// CHECK-NOT:     @llvm.memcpy
// CHECK:         ret i32
int copy_then_read(struct B *p) {
  struct B t = *p;
  return t.n + t.b[3];
}

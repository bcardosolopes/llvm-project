// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=all,callee-facts -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -fexperimental-relative-c++-abi-vtables \
// RUN:   -mllvm -clangir-loop-opt=all,callee-facts -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all %s -o %t.rel.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.rel.cir %s --check-prefixes=CHECK,RELATIVE
//
// A virtual call is an indirect call: neither callee facts nor the
// structured inliner resolve its target, so a loop with one stays opaque
// whatever form the vtable load takes (a slot load, the relative-layout
// `load.relative` intrinsic, or the raised `cir.vtable.load_virtual_fn`).
// A call devirtualized by CIRGen, through a final class, is direct.

struct B {
  virtual int get(int i) const;
  virtual int &slot(int i);
};

// REMARK: remark: not marked parallel: a call the analysis cannot see into
// CHECK-LABEL: cir.func {{.*}} @_Z4fillR1Bi
// RELATIVE: cir.call_llvm_intrinsic "load.relative"
// CHECK: cir.call %{{[0-9]+}}(
void fill(B &b, int n) {
  for (int i = 0; i < n; ++i)
    b.slot(i) = i;
}

// REMARK: remark: not marked parallel: a call the analysis cannot see into
// CHECK-LABEL: cir.func {{.*}} @_Z5storeRK1BPii
// CHECK: cir.call %{{[0-9]+}}(
void store(const B &b, int *p, int n) {
  for (int i = 0; i < n; ++i)
    p[i] = b.get(i);
}

struct D final : B {
  int v[64];
  int get(int i) const override { return v[i]; }
  int &slot(int i) override { return v[i]; }
};

// REMARK: remark: iterations touch disjoint memory: marked parallel
// CHECK-LABEL: cir.func {{.*}} @_Z5fillDR1Di
void fillD(D &d, int n) {
  for (int i = 0; i < n; ++i)
    d.slot(i) = i;
}

// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - | FileCheck %s

// An NRVO variable lives in the caller's memory, which the sret pointer
// points to. When CIRGen describes the debug information, the lowering
// keeps the variable as it replaces its slot with that pointer: a debug
// value of the pointer with DW_OP_deref, as in classic CodeGen.

struct P { void *p; P(); ~P(); };
P make() {
  P ret;
  return ret;
}

// CHECK: define {{.*}} @_Z4makev(ptr {{.*}}sret(%struct.P) {{.*}}%[[SRET:[a-z.0-9]+]])
// CHECK: #dbg_value(ptr %[[SRET]], ![[RET:[0-9]+]], !DIExpression(DW_OP_deref),
// CHECK: ![[RET]] = !DILocalVariable(name: "ret",

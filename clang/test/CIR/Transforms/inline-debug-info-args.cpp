// A callee parameter's spill that the CIR inliner moves into the caller is
// stored from whatever the call passed -- here the caller's own sret
// argument. It must not be taken for a parameter of the caller: that gave the
// callee's subprogram a second "dst" with argument number 1 and the caller's
// type, and AsmPrinter asserts on two variables with one argument number.
// With -clangir-debug-info-from-allocas, the lowering numbers the arguments
// as the lowered function has them, the sret pointer first. Without it,
// CIRGen numbers them as the source has them, as classic CodeGen does.
//
// RUN: %clang_cc1 -triple aarch64-linux-android28 -fclangir \
// RUN:     -mllvm -clangir-debug-info-from-allocas -O2 -fclangir-mem2reg -fclangir-inline \
// RUN:     -fclangir-inline-threshold=16 -fcxx-exceptions -fexceptions \
// RUN:     -debug-info-kind=limited -dwarf-version=4 -emit-llvm %s -o - \
// RUN:     | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android28 -fclangir -O2 \
// RUN:     -fclangir-mem2reg -fclangir-inline -fclangir-inline-threshold=16 \
// RUN:     -fcxx-exceptions -fexceptions -debug-info-kind=limited \
// RUN:     -dwarf-version=4 -emit-llvm %s -o - | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang_cc1 -triple aarch64-linux-android28 -fclangir -O2 \
// RUN:     -fclangir-mem2reg -fclangir-inline -fclangir-inline-threshold=16 \
// RUN:     -fcxx-exceptions -fexceptions -debug-info-kind=limited \
// RUN:     -dwarf-version=4 -emit-obj %s -o /dev/null

typedef unsigned long size_t;
void *copy(void *const dst, const void *src, size_t n) {
  return __builtin_memcpy(dst, src, n);
}
struct P {
  void *p;
  P();
  ~P();
};
P extract(P &&ptr) {
  P ret;
  copy(&ret, &ptr, sizeof(P));
  return ret;
}

// CHECK: !DILocalVariable(name: "dst", arg: 1, scope: ![[COPY_SP:[0-9]+]]
// CHECK-NOT: !DILocalVariable(name: "dst", arg: 1,
// CHECK: !DILocalVariable(name: "ptr", arg: 2,

// DEFAULT: !DILocalVariable(name: "dst", arg: 1, scope: ![[COPY_SP:[0-9]+]]
// DEFAULT-NOT: !DILocalVariable(name: "dst", arg: 1,
// DEFAULT: !DILocalVariable(name: "ptr", arg: 1,

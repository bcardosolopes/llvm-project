// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O2 -fclangir -mllvm -clangir-loop-opt=licm -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O2 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// End-to-end `clang -cc1` test verifying `-clangir-loop-opt=licm` hoists
// loop-invariant signed/unsigned integer division and remainder by safe
// constants (never 0, never signed -1) while keeping runtime divisors and
// signed `-1` inside `cir.for`.

// ON-LABEL: cir.func dso_local @hoist_c_int_div_rem
// ON: cir.binop(div
// ON: cir.binop(rem
// ON: cir.for
// ON-NOT: cir.binop(div
// ON-NOT: cir.binop(rem
// ON: cir.return
//
// OFF-LABEL: cir.func dso_local @hoist_c_int_div_rem
// OFF: cir.for
// OFF: cir.binop(div
// OFF: cir.binop(rem
void hoist_c_int_div_rem(int k, unsigned u, int *o, int n) {
  for (int i = 0; i < n; ++i)
    o[i] = (k / 10) + (int)(u % 7u);
}

// ON-LABEL: cir.func dso_local @neg_c_runtime_and_neg1
// ON-NOT: cir.binop(div
// ON: cir.for
// ON: cir.binop(div
void neg_c_runtime_and_neg1(int k, int d, int *o, int n) {
  for (int i = 0; i < n; ++i)
    o[i] = (k / d) + (k / -1);
}

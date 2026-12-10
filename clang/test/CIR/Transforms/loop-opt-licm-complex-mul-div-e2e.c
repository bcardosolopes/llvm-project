// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O2 -complex-range=basic -fclangir -mllvm -clangir-loop-opt=licm -emit-cir %s -o - | FileCheck %s --check-prefix=BASIC
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O2 -complex-range=improved -fclangir -mllvm -clangir-loop-opt=licm -emit-cir %s -o - | FileCheck %s --check-prefix=IMPROVED
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O2 -complex-range=full -fclangir -mllvm -clangir-loop-opt=licm -emit-cir %s -o - | FileCheck %s --check-prefix=FULL
//
// End-to-end `clang -cc1` test pinning the `CIRPasses` ordering (`LoopOpt`
// before `LoweringPrepare`): inline complex mul/div hoist before `cir.for`
// under `-complex-range=basic` and `improved`, while `full` keeps FP complex
// mul/div inside `cir.for` and integer complex div never hoists.

// BASIC-LABEL: cir.func dso_local @e2e_fp_mul
// BASIC: cir.complex.create
// BASIC: cir.for
// BASIC-NOT: cir.complex.create
// BASIC: cir.return
//
// FULL-LABEL: cir.func dso_local @e2e_fp_mul
// FULL-NOT: __muldc3
// FULL: cir.for
// FULL: __muldc3
void e2e_fp_mul(_Complex double x, _Complex double y, _Complex double *o,
                int n) {
  for (int i = 0; i < n; ++i)
    o[i] = x * y;
}

// IMPROVED-LABEL: cir.func dso_local @e2e_fp_div
// IMPROVED: cir.complex.create
// IMPROVED: cir.for
// IMPROVED-NOT: cir.complex.create
// IMPROVED: cir.return
//
// FULL-LABEL: cir.func dso_local @e2e_fp_div
// FULL-NOT: __divdc3
// FULL: cir.for
// FULL: __divdc3
void e2e_fp_div(_Complex double x, _Complex double y, _Complex double *o,
                int n) {
  for (int i = 0; i < n; ++i)
    o[i] = x / y;
}

// BASIC-LABEL: cir.func dso_local @e2e_int_div_neg
// BASIC-NOT: cir.binop(div
// BASIC: cir.for
// BASIC: cir.binop(div
void e2e_int_div_neg(_Complex int x, _Complex int y, _Complex int *o, int n) {
  for (int i = 0; i < n; ++i)
    o[i] = x / y;
}

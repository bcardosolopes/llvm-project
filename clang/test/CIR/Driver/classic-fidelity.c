// The umbrella flag turns on every -fclangir-classic-* option on the -cc1
// line and leaves mem2reg to LLVM, each option is forwarded on its own, and
// none reaches a job that does not use ClangIR.

// RUN: %clang -### -target aarch64-linux-android30 -O2 -fclangir \
// RUN:   -fclangir-classic-fidelity -c %s 2>&1 | FileCheck %s --check-prefix=ALL
// ALL: "-cc1"
// ALL-NOT: "-fclangir-mem2reg"
// ALL-SAME: "-fclangir-classic-loop-layout"
// ALL-SAME: "-fclangir-classic-tail-merge"
// ALL-SAME: "-fclangir-classic-pointer-sub"
// ALL-SAME: "-fclangir-classic-branches"
// ALL-SAME: "-fclangir-classic-eval-order"
// ALL-SAME: "-fclangir-classic-returns"
// ALL-SAME: "-fclangir-classic-cleanups"
// ALL-SAME: "-fclangir-classic-alloca-order"

// An explicit -fclangir-mem2reg still wins.
// RUN: %clang -### -target aarch64-linux-android30 -O2 -fclangir \
// RUN:   -fclangir-classic-fidelity -fclangir-mem2reg -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=M2R
// M2R: "-cc1"
// M2R-SAME: "-fclangir-mem2reg"

// RUN: %clang -### -target aarch64-linux-android30 -O2 -fclangir \
// RUN:   -fclangir-classic-tail-merge -c %s 2>&1 | FileCheck %s --check-prefix=ONE
// ONE: "-cc1"
// ONE-NOT: "-fclangir-classic-loop-layout"
// ONE-SAME: "-fclangir-classic-tail-merge"
// ONE-NOT: "-fclangir-classic-

// RUN: %clang -### -target aarch64-linux-android30 -O2 \
// RUN:   -fclangir-classic-fidelity -c %s 2>&1 | FileCheck %s --check-prefix=OFF
// OFF: "-cc1"
// OFF-NOT: "-fclangir-classic-
// OFF-NOT: warning: argument unused

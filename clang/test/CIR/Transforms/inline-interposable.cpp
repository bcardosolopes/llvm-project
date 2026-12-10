// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -O2 \
// RUN:     -fclangir-mem2reg -fclangir-inline -disable-llvm-passes \
// RUN:     -pic-level 2 -emit-llvm %s -o - | FileCheck %s --check-prefix=PLAIN
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -O2 \
// RUN:     -fclangir-mem2reg -fclangir-inline -disable-llvm-passes \
// RUN:     -pic-level 2 -fsemantic-interposition -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=SI
//
// The flat inliner (-fclangir-inline) keeps a call of a definition the
// dynamic linker may replace, as LLVM's inliner and the structured inliner
// do: a weak definition always, and with -fsemantic-interposition one that
// is not `dso_local`. A static or hidden definition still inlines.

__attribute__((weak)) int weakfn() { return 1; }
int pubfn() { return 7; }
static int localfn() { return 8; }
__attribute__((visibility("hidden"))) int hiddenfn() { return 9; }

// PLAIN-LABEL: define {{.*}} @_Z7callAllv(
// PLAIN: call {{.*}} @_Z6weakfnv()
// PLAIN-NOT: call
// PLAIN: ret
// SI-LABEL: define {{.*}} @_Z7callAllv(
// SI-DAG: call {{.*}} @_Z6weakfnv()
// SI-DAG: call {{.*}} @_Z5pubfnv()
// SI-NOT: call {{.*}} @_ZL7localfnv
// SI-NOT: call {{.*}} @_Z8hiddenfnv
// SI: ret
int callAll() { return weakfn() + pubfn() + localfn() + hiddenfn(); }

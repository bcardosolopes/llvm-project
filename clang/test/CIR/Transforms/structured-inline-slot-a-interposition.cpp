// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 \
// RUN:   -pic-level 2 -fsemantic-interposition -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 \
// RUN:   -pic-level 2 -fclangir -emit-cir %s -o %t.nosi.cir
// RUN: cir-opt %t.nosi.cir -cir-structured-inline='policy=slot-a' -o - \
// RUN:   | FileCheck %s --check-prefix=NOSI
//
// With -fsemantic-interposition, a definition that is not `dso_local` may be
// replaced by another library's at load time, so its body is not the one
// that runs: LLVM's `GlobalValue::isInterposable` says so, and its inliner
// keeps the call. Policy `slot-a` keeps it too. A local or hidden definition
// is `dso_local` and still inlines, and without the option `pubfn` is
// `dso_local` and inlines.

int pubfn() { return 7; }
static int localfn() { return 8; }
__attribute__((visibility("hidden"))) int hiddenfn() { return 9; }

// REMARK-DAG: inlined _ZL7localfnv
// REMARK-DAG: inlined _Z8hiddenfnv
// REMARK-NOT: inlined _Z5pubfnv
// CHECK: module {{.*}}cir.semantic_interposition
// CHECK-LABEL: cir.func {{.*}}@_Z7callAllv(
// CHECK: cir.call @_Z5pubfnv()
// CHECK-NOT: cir.call
// CHECK: cir.return
// NOSI-LABEL: cir.func {{.*}}@_Z7callAllv(
// NOSI-NOT: cir.call
// NOSI: cir.return
int callAll() { return pubfn() + localfn() + hiddenfn(); }

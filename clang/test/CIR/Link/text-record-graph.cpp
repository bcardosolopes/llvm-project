// Records that point at each other print each definition once, in the type
// alias of the record. Inside an alias, a record whose own alias comes later
// is printed by name, and the parser resolves the name when it reads that
// alias. Printing the definition there instead repeated it inside every
// record that came first, which grew without bound in large record graphs.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-cir -O1 \
// RUN:   %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: cir-opt %t.cir -o %t-again.cir
// RUN: FileCheck --input-file=%t-again.cir %s --check-prefix=CIR
// RUN: cir-opt %t-again.cir -o %t-third.cir
// RUN: diff %t-again.cir %t-third.cir
// RUN: cir-opt %t.cir --mlir-print-local-scope -o - \
// RUN:   | FileCheck %s --check-prefix=LOCAL
// RUN: cir-link %t.cir --emit-llvm --emit-llvm-text -o %t-text.ll
// RUN: FileCheck --input-file=%t-text.ll %s --check-prefix=LLVM
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -c %s -o %t.o
// RUN: cir-link %t.o --emit-llvm --emit-llvm-text -o %t-fat.ll
// RUN: FileCheck --input-file=%t-fat.ll %s --check-prefix=LLVM

struct B;
struct C;
struct D;
struct A { B *b; C *c; D *d; int x; };
struct B { A *a; C *c; D *d; };
struct C { A *a; B *b; D *d; long y; };
struct D { A a; B *b; C *c; };

long use(D *d) { return d->a.x + d->c->y + (long)d->a.b->d; }

// Every record appears with members exactly once, in its own alias.
// CIR-DAG: !rec_A = !cir.record<struct "A" {!cir.ptr<{{!rec_B|!cir.record<struct "B">}}>, !cir.ptr<{{!rec_C|!cir.record<struct "C">}}>, !cir.ptr<{{!rec_D|!cir.record<struct "D">}}>, !s32i}>
// CIR-DAG: !rec_B = !cir.record<struct "B" {!cir.ptr<{{!rec_A|!cir.record<struct "A">}}>, !cir.ptr<{{!rec_C|!cir.record<struct "C">}}>, !cir.ptr<{{!rec_D|!cir.record<struct "D">}}>}>
// CIR-DAG: !rec_C = !cir.record<struct "C" {!cir.ptr<{{!rec_A|!cir.record<struct "A">}}>, !cir.ptr<{{!rec_B|!cir.record<struct "B">}}>, !cir.ptr<{{!rec_D|!cir.record<struct "D">}}>, !s64i}>
// CIR-DAG: !rec_D = !cir.record<struct "D" {{{!rec_A|!cir.record<struct "A">}}, !cir.ptr<{{!rec_B|!cir.record<struct "B">}}>, !cir.ptr<{{!rec_C|!cir.record<struct "C">}}>}>
// CIR-NOT: struct "{{[A-D]}}" {{{.*}}struct "{{[A-D]}}" {

// Without aliases, a record is printed in full where it is used.
// LOCAL: cir.func {{.*}}@_Z3useP1D(%arg0: !cir.ptr<!cir.record<struct "D" {!cir.record<struct "A" {

// LLVM-DAG: %struct.D = type { %struct.A, ptr, ptr }
// LLVM-DAG: %struct.A = type { ptr, ptr, ptr, i32 }
// LLVM-DAG: %struct.C = type { ptr, ptr, ptr, i64 }
// LLVM: define {{.*}}i64 @_Z3useP1D(

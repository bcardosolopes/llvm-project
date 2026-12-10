// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-cir \
// RUN:   -mllvm -cir-classic-function-order %s -o %t.classic.cir
// RUN: FileCheck --check-prefix=CLASSIC --input-file=%t.classic.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-llvm \
// RUN:   -mllvm -cir-classic-function-order %s -o %t.classic.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.classic.ll %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s

// -cir-classic-function-order places functions as classic CodeGen does: each
// at the end of the module when it is first created, and deferred
// definitions depth first. `top` refers to `mid1` and `mid2`; `mid1` to
// `leaf1`, `leaf1` to `deep1`, and `deep1` to the declaration `ext`; `mid2`
// to `leaf2`. Classic CodeGen emits `leaf1`'s callees before it emits `mid2`,
// so `deep1` and `ext` come before `leaf2`.

int ext(int);
inline int deep1(int x) { return ext(x) + 4; }
inline int leaf1(int x) { return deep1(x) * 3; }
inline int leaf2(int x) { return x + 2; }
inline int mid1(int x) { return leaf1(x) - 1; }
inline int mid2(int x) { return leaf2(x) * 5; }
int top(int x) { return mid1(x) + mid2(x); }

// Without the option, CIRGen puts a function with a body before the function
// whose body first refers to it, and emits the deferred definitions a batch
// at a time.
// CIR: cir.func {{.*}}@_Z5deep1i(
// CIR: cir.func {{.*}}@_Z3exti(
// CIR: cir.func {{.*}}@_Z5leaf1i(
// CIR: cir.func {{.*}}@_Z4mid1i(
// CIR: cir.func {{.*}}@_Z5leaf2i(
// CIR: cir.func {{.*}}@_Z4mid2i(
// CIR: cir.func {{.*}}@_Z3topi(

// CLASSIC: cir.func {{.*}}@_Z3topi(
// CLASSIC: cir.func {{.*}}@_Z4mid1i(
// CLASSIC: cir.func {{.*}}@_Z4mid2i(
// CLASSIC: cir.func {{.*}}@_Z5leaf1i(
// CLASSIC: cir.func {{.*}}@_Z5deep1i(
// CLASSIC: cir.func {{.*}}@_Z3exti(
// CLASSIC: cir.func {{.*}}@_Z5leaf2i(

// The same order in LLVM IR, from ClangIR with the option and from classic
// CodeGen.
// LLVM: define {{.*}}@_Z3topi(
// LLVM: define {{.*}}@_Z4mid1i(
// LLVM: define {{.*}}@_Z4mid2i(
// LLVM: define {{.*}}@_Z5leaf1i(
// LLVM: define {{.*}}@_Z5deep1i(
// LLVM: declare {{.*}}@_Z3exti(
// LLVM: define {{.*}}@_Z5leaf2i(

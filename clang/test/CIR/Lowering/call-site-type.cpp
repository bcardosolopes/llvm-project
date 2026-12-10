// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-mlir=llvm %s -o - | FileCheck %s --check-prefix=CHAIN
// RUN: %clang_cc1 -triple amdgcn-amd-amdhsa -std=c++17 -fclangir -emit-mlir=llvm -DGUARD %s -o - | FileCheck %s --check-prefix=GUARD

// The two shapes in which ClangIR's lowering gives a direct call the function
// type of its call site, which is not the callee's: the LLVM dialect's
// verifier, which -emit-mlir=llvm runs, accepts them.

#ifndef GUARD
// __builtin_call_with_static_chain passes a `nest` argument that the callee's
// declaration does not have.
extern "C" int f1(int, int);
int test(int a) { return __builtin_call_with_static_chain(f1(a, 2), f1); }
// CHAIN: llvm.call @f1(%{{.*}}, %{{.*}}, %{{.*}}) vararg(!llvm.func<i32 (ptr, i32, i32)>)
#else
// On amdgcn the guard variable is a global in address space 1, and
// `__cxa_guard_acquire` is declared with a generic pointer.
struct A { A(); ~A(); };
A &get() { static A a; return a; }
// GUARD: llvm.call @__cxa_guard_acquire(%{{.*}}) vararg(!llvm.func<i32 (ptr<1>)>)
#endif

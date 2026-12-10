// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -O1 -fclangir \
// RUN:   -emit-mlir=llvm %s -o - | FileCheck %s --check-prefix=MLIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -O1 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -O1 \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

// On AArch64 a 16-byte record passed through `...` is coerced to [2 x i64]
// and has no call-site attributes, so the call's `arg_attrs` come only from
// the callee's one parameter. The LLVM dialect needs one entry per argument:
// the variadic argument gets an empty one. Printing the call used to assert.

struct S { long a, b; };
int g(const char *, ...);
int h(S s) { return g("x", s); }

// MLIR: llvm.call @_Z1gPKcz(%{{.*}}, %{{.*}}) vararg(!llvm.func<i32 (ptr, ...)>) : (!llvm.ptr {llvm.noundef}, !llvm.array<2 x i64>) -> (i32 {llvm.noundef})
// LLVM: call noundef i32 (ptr, ...) @_Z1gPKcz(ptr noundef nonnull @.str, [2 x i64] %{{.*}})

// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -O1 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-mlir=llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=MLIR-EH
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -O1 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM-EH
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -O1 \
// RUN:   -fexceptions -fcxx-exceptions -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM-EH

// An invoke takes the same path. A record that holds one pointer is coerced
// to a pointer and has no call-site attributes either, so the variadic
// argument of the invoke gets an empty entry.

struct P { void *p; };
struct D { ~D(); };
int k(void *q) {
  D d;
  P p = {q};
  return g("y", p);
}

// MLIR-EH: llvm.invoke @_Z1gPKcz(%{{.*}}, %{{.*}}) to ^{{.*}} unwind ^{{.*}} vararg(!llvm.func<i32 (ptr, ...)>) : (!llvm.ptr {llvm.noundef}, !llvm.ptr) -> (i32 {llvm.noundef})
// LLVM-EH: invoke noundef i32 (ptr, ...) @_Z1gPKcz(ptr noundef nonnull @.str{{.*}}, ptr %{{.*}})

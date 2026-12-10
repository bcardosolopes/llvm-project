// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s -check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s -check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s -check-prefix=LLVM

// An alias with `__attribute__((used))` is in the used list, as every
// definition is: OGCG's EmitAliasDefinition calls SetCommonAttributes. On ELF
// that list is @llvm.compiler.used. The alias of a function, the alias of a
// variable, and an alias that replaces an earlier declaration all count.

// CIR: cir.llvm_compiler_used = [@used_fn_alias, @used_var_alias, @pre_declared]
// LLVM: @llvm.compiler.used = appending global [3 x ptr] [ptr @used_fn_alias, ptr @used_var_alias, ptr @pre_declared], section "llvm.metadata"

static int impl(int x) { return x; }
static int used_fn_alias(int) __attribute__((alias("impl"), used));

int var = 1;
extern int used_var_alias __attribute__((alias("var"), used));

int pre_impl(int x) { return x + 1; }
int pre_declared(int);
int use_pre(int x) { return pre_declared(x); }
int pre_declared(int) __attribute__((alias("pre_impl"), used));

// An alias without the attribute is in no list.
int plain_alias(int) __attribute__((alias("pre_impl")));

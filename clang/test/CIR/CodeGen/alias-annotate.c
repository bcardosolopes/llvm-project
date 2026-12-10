// An `annotate` attribute on a function alias lands on the aliasee when the
// alias is emitted before the aliasee, as in classic codegen: OGCG creates the
// aliasee with the alias's GlobalDecl, which defers the alias's annotations
// onto it, and a later annotated declaration of the aliasee replaces them.
// Only the first alias of an aliasee counts, because OGCG creates the aliasee
// there. An alias of an aliasee that already exists, and a variable alias,
// add no annotation. Each unit is checked the same way for ClangIR and
// classic.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir %t/order.c -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm %t/order.c -o - | FileCheck %s --check-prefix=ORDER --implicit-check-not=after_def --implicit-check-not=var_alias
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -emit-llvm %t/order.c -o - | FileCheck %s --check-prefix=ORDER --implicit-check-not=after_def --implicit-check-not=var_alias
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm %t/static.c -o - | FileCheck %s --check-prefix=STATIC
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -emit-llvm %t/static.c -o - | FileCheck %s --check-prefix=STATIC
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm %t/args.c -o - | FileCheck %s --check-prefix=ARGS
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -emit-llvm %t/args.c -o - | FileCheck %s --check-prefix=ARGS
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm %t/none.c -o - | FileCheck %s --check-prefix=NONE --implicit-check-not=llvm.global.annotations
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -emit-llvm %t/none.c -o - | FileCheck %s --check-prefix=NONE --implicit-check-not=llvm.global.annotations
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm %t/multi.c -o - | FileCheck %s --check-prefix=MULTI --implicit-check-not=second --implicit-check-not=late
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -emit-llvm %t/multi.c -o - | FileCheck %s --check-prefix=MULTI --implicit-check-not=second --implicit-check-not=late

//--- order.c
// The alias `a` comes after its aliasee: no annotation. The alias `b` comes
// before its aliasee: the aliasee gets the alias's annotation, at the alias's
// line. The alias `c` comes before an aliasee with its own annotation, which
// replaces the alias's.
// CIR: cir.global_annotations = #cir<global_annotations {{\[\[}}"impl2", #cir.annotation<name = "before_def", args = []{{.*}}>], {{\[}}"impl3", #cir.annotation<name = "own", args = []{{.*}}>{{\]\]}}>
// ORDER: @[[S1:\.str(\.annot)?]] = private unnamed_addr constant [11 x i8] c"before_def\00", section "llvm.metadata"
// ORDER: @llvm.global.annotations = appending global [2 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @impl2, ptr @[[S1]], ptr @[[F:\.str(\.annot)?\.1]], i32 10, ptr null }, { ptr, ptr, ptr, i32, ptr } { ptr @impl3, ptr @{{[.a-z0-9]+}}, ptr @[[F]], i32 13, ptr null }]
int impl(int x) { return x + 1; }
int a(int) __attribute__((alias("impl"), annotate("after_def")));
int b(int) __attribute__((alias("impl2"), annotate("before_def")));
int impl2(int x) { return x + 2; }
int c(int) __attribute__((alias("impl3"), annotate("before_def_annotated")));
__attribute__((annotate("own"))) int impl3(int x) { return x + 3; }
int v = 1;
extern int va __attribute__((alias("v"), annotate("var_alias")));
int use(void) { return a(1) + b(2) + c(3) + va; }

//--- static.c
// A static aliasee defined before the alias is still deferred when the alias
// is emitted, so it gets the annotation.
// STATIC: @llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @simpl, ptr @{{[.a-z0-9]+}}, ptr @{{[.a-z0-9]+}}, i32 5, ptr null }]
static int simpl(int x) { return x * 2; }
int d(int) __attribute__((alias("simpl"), annotate("static_before")));

//--- args.c
// Every annotation of the alias, arguments included.
// ARGS: c"args\00"
// ARGS: @llvm.global.annotations = appending global [2 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @impl5, ptr @{{[.a-z0-9]+}}, ptr @{{[.a-z0-9]+}}, i32 4, ptr null }, { ptr, ptr, ptr, i32, ptr } { ptr @impl5, ptr @{{[.a-z0-9]+}}, ptr @{{[.a-z0-9]+}}, i32 4, ptr @{{[.a-z0-9]+}} }]
int f(int) __attribute__((alias("impl5"), annotate("two"), annotate("args", 1, "s")));
int impl5(int x) { return x + 5; }

//--- none.c
// An alias of a function emitted before it: no annotation.
// NONE: define {{.*}} @impl4(
int impl4(int x) { return x; }
int e(int) __attribute__((alias("impl4"), annotate("used_before")));

//--- multi.c
// Two aliases before their aliasee: only the first alias's annotation goes to
// the aliasee. An unannotated first alias leaves its aliasee without one.
// MULTI: c"first\00"
// MULTI: @llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @mimpl, ptr @{{[.a-z0-9]+}}, ptr @{{[.a-z0-9]+}}, i32 5, ptr null }]
int m1(int) __attribute__((alias("mimpl"), annotate("first")));
int m2(int) __attribute__((alias("mimpl"), annotate("second")));
int n1(int) __attribute__((alias("nimpl")));
int n2(int) __attribute__((alias("nimpl"), annotate("late")));
int mimpl(int x) { return x; }
int nimpl(int x) { return x + 1; }

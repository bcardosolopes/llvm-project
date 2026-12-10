// A unit's reference to an external `foo` binds to an external `foo`, or stays
// a declaration. It never binds to another unit's `static foo`, in any link
// order, as lld and the IR mover link it.
//
// cir-link renames a local when an external symbol of its name arrives. CIRGen
// puts a function's declaration after its first caller, and the rename once
// ran as that declaration moved, so it also renamed the calls the unit had
// moved before it: with static.c first, `get_b` called static.c's `foo`.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O0 -c %t/static.c -o %t/static.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O0 -c %t/static2.c -o %t/static2.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O0 -c %t/use.c -o %t/use.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O0 -c %t/def.c -o %t/def.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O0 -c %t/alias.c -o %t/alias.o
//
// The static first, and after the reference.
// RUN: cir-link %t/static.o %t/use.o --emit-llvm --emit-llvm-text -o %t/1.ll
// RUN: FileCheck --input-file=%t/1.ll %s --check-prefixes=CHECK,DECL
// RUN: cir-link %t/use.o %t/static.o --emit-llvm --emit-llvm-text -o %t/2.ll
// RUN: FileCheck --input-file=%t/2.ll %s --check-prefixes=CHECK,DECL
//
// A third unit defines the external symbols, before or after the reference.
// RUN: cir-link %t/static.o %t/use.o %t/def.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/3.ll
// RUN: FileCheck --input-file=%t/3.ll %s --check-prefixes=CHECK,DEF
// RUN: cir-link %t/static.o %t/def.o %t/use.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/4.ll
// RUN: FileCheck --input-file=%t/4.ll %s --check-prefixes=CHECK,DEF
// RUN: cir-link %t/def.o %t/static.o %t/use.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/5.ll
// RUN: FileCheck --input-file=%t/5.ll %s --check-prefixes=CHECK,DEF
//
// Two statics of the name, then the reference and the definitions.
// RUN: cir-link %t/static.o %t/static2.o %t/use.o %t/def.o --emit-llvm \
// RUN:     --emit-llvm-text -o %t/6.ll
// RUN: FileCheck --input-file=%t/6.ll %s --check-prefixes=CHECK,DEF,TWO
// RUN: cir-link %t/static.o %t/use.o %t/static2.o %t/def.o --emit-llvm \
// RUN:     --emit-llvm-text -o %t/7.ll
// RUN: FileCheck --input-file=%t/7.ll %s --check-prefixes=CHECK,DEF,TWO
//
// Aliases define the external symbols.
// RUN: cir-link %t/static.o %t/use.o %t/alias.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/8.ll
// RUN: FileCheck --input-file=%t/8.ll %s --check-prefixes=CHECK,ALIAS
// RUN: cir-link %t/alias.o %t/static.o %t/use.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/9.ll
// RUN: FileCheck --input-file=%t/9.ll %s --check-prefixes=CHECK,ALIAS

// static.c keeps its own function and variable, under new names.
// CHECK-DAG: define internal {{.*}}i32 @[[FOO:foo\.cirlink\.[0-9]+]]()
// CHECK-DAG: @[[V:v\.cirlink\.[0-9]+]] = internal global i32 1
// CHECK-DAG: call i32 @[[FOO]]()
// CHECK-DAG: load i32, ptr @[[V]]

// use.c reaches the external symbols: nothing else calls `foo` or reads `v`.
// CHECK-DAG: call i32 @foo()
// CHECK-DAG: load i32, ptr @v,

// DECL-DAG: declare {{.*}}i32 @foo()
// DECL-DAG: @v = external global i32
// DEF-DAG: define {{.*}}i32 @foo()
// DEF-DAG: @v = {{.*}}global i32 100
// ALIAS-DAG: @foo = {{.*}}alias i32 (), ptr @foo_impl
// ALIAS-DAG: @v = {{.*}}alias i32, ptr @v_impl

// static2.c keeps its own too.
// TWO-DAG: define internal {{.*}}i64 @[[FOO2:foo\.cirlink\.[0-9]+]]()
// TWO-DAG: @[[V2:v\.cirlink\.[0-9]+]] = internal global i64 2
// TWO-DAG: call i64 @[[FOO2]]()
// TWO-DAG: load i64, ptr @[[V2]]

//--- static.c
static int v = 1;
static int foo(void) { return 10; }
int get_a(void) { return foo(); }
int read_a(void) { return v; }

//--- static2.c
static long v = 2;
static long foo(void) { return 20; }
long get_c(void) { return foo(); }
long read_c(void) { return v; }

//--- use.c
int foo(void);
extern int v;
int get_b(void) { return foo(); }
int read_b(void) { return v; }

//--- def.c
int v = 100;
int foo(void) { return 100; }

//--- alias.c
int v_impl = 7;
int foo_impl(void) { return 7; }
int foo(void) __attribute__((alias("foo_impl")));
extern int v __attribute__((alias("v_impl")));

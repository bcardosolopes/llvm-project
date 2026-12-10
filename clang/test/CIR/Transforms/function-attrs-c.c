// RUN: %clang_cc1 -triple aarch64-linux-android26 -O2 -fclangir -Wno-deprecated-non-prototype -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-function-attrs)' \
// RUN:   -o %t.out.cir
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -O2 -fclangir -Wno-deprecated-non-prototype -fno-builtin-strlen \
// RUN:   -emit-cir %s -o %t.nb.cir
// RUN: cir-opt %t.nb.cir -pass-pipeline='builtin.module(cir-function-attrs)' -o - \
// RUN:   | cir-translate --cir-to-llvmir -o - | FileCheck %s --check-prefix=NOBUILTIN
// RUN: %clang_cc1 -triple aarch64-linux-android26 -O2 -fclangir -Wno-deprecated-non-prototype -ffreestanding \
// RUN:   -emit-cir %s -o %t.fs.cir
// RUN: cir-opt %t.fs.cir -pass-pipeline='builtin.module(cir-function-attrs)' -o - \
// RUN:   | cir-translate --cir-to-llvmir -o - | FileCheck %s --check-prefix=NOBUILTIN

// A library function gets LLVM's attributes only when the unit may treat it
// as the library's: not under -fno-builtin-<name> or -ffreestanding.
unsigned long strlen(const char *);
unsigned long len(const char *s) { return strlen(s); }
// CHECK-DAG: declare {{.*}}i64 @strlen(ptr noundef captures(none)) #[[STRLEN:[0-9]+]]
// CHECK-DAG: attributes #[[STRLEN]] = { nocallback nofree nounwind willreturn memory(argmem: read)
// NOBUILTIN: declare {{.*}}i64 @strlen(ptr noundef){{( #[0-9]+)?$}}

// A pointer loaded from memory may point into an argument's object: the
// write through it is in argument memory too.
struct Ctx {
  int *dst;
  int add;
};
static void apply(struct Ctx *c) { *c->dst += c->add; }
void bump(int *p, int k) {
  struct Ctx c = {p, k};
  apply(&c);
}
// CHECK-DAG: define internal fastcc void @apply(ptr noundef readonly captures(none) %0) #[[APPLY:[0-9]+]]
// CHECK-DAG: attributes #[[APPLY]] = { nofree norecurse nosync nounwind willreturn memory(readwrite, inaccessiblemem: none

// So may a pointer made from an integer.
void put(int *p, int v) { *(int *)(unsigned long)p = v; }
// CHECK-DAG: define dso_local void @put(ptr noundef %0, i32 noundef %1) #[[PUT:[0-9]+]]
// CHECK-DAG: attributes #[[PUT]] = { nofree norecurse nosync nounwind willreturn memory(write, inaccessiblemem: none

// The argument kept outside a private slot may be read back before the
// write: no initializes.
int *G;
void init_escape(int *p) {
  G = p;
  int v = *G;
  *p = v + 1;
}
// CHECK-DAG: define dso_local void @init_escape(ptr noundef %0)

// A function making a musttail call keeps its calling convention.
int g(int);
static int tailer(int x) {
  if (x > 3)
    __attribute__((musttail)) return g(x - 1);
  return x;
}
int use_tailer(int x) { return tailer(x); }
// CHECK-DAG: define internal i32 @tailer(

// A call through a prototype that does not match keeps the C convention.
static int knr();
int use_knr(void) { return knr(); }
static int knr(unsigned a) { return 1; }
// CHECK-DAG: define internal i32 @knr(

// An assumption writes inaccessible memory, which keeps it in place.
int assumed(int x) {
  __builtin_assume(x > 0);
  return x;
}
// CHECK-DAG: define dso_local i32 @assumed(i32 noundef returned %0) #[[ASSUMED:[0-9]+]]
// CHECK-DAG: attributes #[[ASSUMED]] = { {{.*}}memory(inaccessiblemem: write)

// Under FENV_ACCESS a division reads and writes the floating-point
// environment.
#pragma STDC FENV_ACCESS ON
double third(double a) { return a / 3.0; }
// CHECK-DAG: define dso_local double @third(double noundef %0) #[[THIRD:[0-9]+]]
// CHECK-DAG: attributes #[[THIRD]] = { {{.*}}memory(inaccessiblemem: readwrite)

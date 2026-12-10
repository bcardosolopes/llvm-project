// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++17 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mrelocation-model pic -pic-level 2 \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-function-attrs)' \
// RUN:   -o %t.out.cir
// RUN: FileCheck --input-file=%t.out.cir %s --check-prefix=CIR
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM
//
// cir-function-attrs gives exact definitions what LLVM's function-attrs
// would, and nothing to a body another unit's copy may replace.

extern "C" void abort();
extern "C" int opaque(int *);

static int add(int a, int b) { return a + b; }
// CIR: cir.func internal private dso_local @_ZL3addii({{.*}}) -> !s32i cc(fastcc)
// LLVM-DAG: define internal fastcc noundef i32 @_ZL3addii(i32 noundef %0, i32 noundef %1) #[[ADD_L:[0-9]+]]

static int sum(const int *p, int n) {
  int s = 0;
  for (int i = 0; i < n; ++i)
    s += p[i];
  return s;
}
// LLVM-DAG: define internal fastcc noundef i32 @_ZL3sumPKii(ptr noundef readonly captures(none) %0, i32 noundef %1) #[[SUM_L:[0-9]+]]

struct Pair {
  int a, b;
};
static void init(Pair *p, int x) {
  p->a = x;
  p->b = x + 1;
}
// LLVM-DAG: define internal fastcc void @_ZL4initP4Pairi(ptr noundef writeonly captures(none) initializes((0, 8)) %0, i32 noundef %1) #[[INIT_L:[0-9]+]]

static int *ident(int *p) { return p; }
// LLVM-DAG: define internal fastcc noundef ptr @_ZL5identPi(ptr noundef returned %0)

static int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
// LLVM-DAG: define internal fastcc noundef i32 @_ZL4facti(i32 noundef %0) #[[FACT_L:[0-9]+]]

// Calls abort, whose effects LLVM does not bound: no memory effects, no
// willreturn.
static void dies() { abort(); }
// LLVM-DAG: define internal fastcc void @_ZL4diesv() #[[DIES_L:[0-9]+]]

// A pointer it gives to a function that may keep it is captured.
static int escapes(int *p) { return opaque(p); }
// LLVM-DAG: define internal fastcc noundef i32 @_ZL7escapesPi(ptr noundef %0)

// A volatile access orders memory and makes the address observable: no
// memory effects, no nosync, no captures(none).
static int vload(volatile int *p) { return *p; }
// LLVM-DAG: define internal fastcc noundef i32 @_ZL5vloadPVi(ptr noundef %0) #[[VLOAD_L:[0-9]+]]

// Converting a pointer to a base at an offset compares it with null: the
// address escapes that far, so no captures(none), but it is only read.
struct BaseA {
  int a;
};
struct BaseB {
  int b;
};
struct Both : BaseA, BaseB {};
static int getb(Both *p) {
  BaseB *q = p;
  return q->b;
}
// LLVM-DAG: define internal fastcc noundef i32 @_ZL4getbP4Both(ptr noundef readonly %0)

// Its address is taken: no fastcc.
static int taken(int x) { return x; }
int (*fp)(int) = taken;
// LLVM-DAG: define internal noundef i32 @_ZL5takeni(i32 noundef returned %0)

// A copy another unit may provide instead: nothing is inferred.
inline int odr(int *p) { return *p; }
// LLVM-DAG: define linkonce_odr noundef i32 @_Z3odrPi(ptr noundef %0) #[[ODR_L:[0-9]+]]
__attribute__((weak)) int weak_fn(int *p) { return *p; }
// LLVM-DAG: define weak noundef i32 @_Z7weak_fnPi(ptr noundef %0) #[[WEAK_L:[0-9]+]]
// The ABI returns it through memory: what ClangIR found (no memory touched)
// widens to argument memory.
struct Big {
  int a[8];
};
static Big make(int x) {
  Big b = {};
  b.a[0] = x;
  return b;
}
// LLVM-DAG: define internal fastcc void @_ZL4makei(ptr {{.*}}sret(%struct.Big){{.*}} %0, i32 noundef %1) #[[MAKE_L:[0-9]+]]
// A hidden one is the code its calls run.
__attribute__((visibility("hidden"))) int hidden_fn(const int *p) {
  return *p;
}
// LLVM-DAG: define hidden noundef i32 @_Z9hidden_fnPKi(ptr noundef readonly captures(none) %0) #[[SUM_L]]

int api(int *q, int n) {
  int x[4] = {1, 2, 3, 4};
  Pair pr;
  init(&pr, n);
  if (n > 100)
    dies();
  return add(1, 2) + sum(x, 4) + fact(n) + *ident(q) + escapes(q) +
         vload(q) + odr(q) + weak_fn(q) + hidden_fn(q) + make(n).a[1] +
         getb(nullptr) + pr.a;
}
// LLVM-DAG: call fastcc void @_ZL4initP4Pairi(
// LLVM-DAG: call fastcc void @_ZL4diesv()
// LLVM-DAG: call fastcc noundef i32 @_ZL3addii(

// LLVM-DAG: attributes #[[ADD_L]] = { mustprogress nofree norecurse nosync nounwind willreturn memory(none)
// LLVM-DAG: attributes #[[SUM_L]] = { mustprogress nofree norecurse nosync nounwind willreturn memory(argmem: read)
// LLVM-DAG: attributes #[[INIT_L]] = { mustprogress nofree norecurse nosync nounwind willreturn memory(argmem: write)
// LLVM-DAG: attributes #[[FACT_L]] = { mustprogress nofree nosync willreturn memory(none)
// LLVM-DAG: attributes #[[DIES_L]] = { mustprogress nofree "
// LLVM-DAG: attributes #[[VLOAD_L]] = { mustprogress nofree norecurse nounwind "
// LLVM-DAG: attributes #[[ODR_L]] = { inlinehint mustprogress nounwind "
// LLVM-DAG: attributes #[[WEAK_L]] = { mustprogress "
// LLVM-DAG: attributes #[[MAKE_L]] = { mustprogress nofree norecurse nosync nounwind willreturn memory(argmem: readwrite)

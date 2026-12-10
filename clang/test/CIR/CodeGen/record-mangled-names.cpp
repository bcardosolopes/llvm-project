// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -cir-record-mangled-names %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++98 -fclangir \
// RUN:   -emit-cir -mllvm -cir-record-mangled-names -DCXX98 %s -o - \
// RUN:   | FileCheck %s --check-prefix=CXX98
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF

// -cir-record-mangled-names gives every record CIRGen makes from a
// declaration the Itanium mangling of its type, as in its type-info name: the
// same string in every unit for one C++ type visible outside its unit,
// whatever CIRGen prints for the record there. A type only its unit can name
// is `local`. Without the option, no record has one.

// OFF-NOT: cir.record<{{.*}} mangled

template <class T> struct Box2 { T t; };

#ifdef CXX98
// The printed name splits the closers; the mangled name does not.
// CXX98-DAG: !cir.record<struct "Box2<Box2<int> >" mangled "4Box2IS_IiEE" {!rec_Box23Cint3E}>
int cxx98(Box2<Box2<int> > *b) { return b->t.t; }
#else
namespace ns {
class Foo {
public:
  virtual ~Foo();
  int a;
};
} // namespace ns
// CHECK-DAG: !cir.record<class "ns::Foo" mangled "N2ns3FooE" packed padded {!cir.vptr, !s32i, !cir.array<!u8i x 4>}>
// The base-subobject layout of a class takes its name and `.base`.
struct Base {
  virtual ~Base();
  int b;
  char c;
};
struct Derived : Base {
  char d;
};
// CHECK-DAG: !cir.record<struct "Base.base" mangled "4Base.base" packed {!cir.vptr, !s32i, !s8i}>
// CHECK-DAG: !cir.record<struct "Derived" mangled "7Derived" padded {!rec_Base2Ebase, !s8i, !cir.array<!u8i x 2>}>

// CHECK-DAG: !cir.record<struct "Box2<Box2<int>>" mangled "4Box2IS_IiEE" {!rec_Box23Cint3E}>
// CHECK-DAG: !cir.record<struct "Box2<int>" mangled "4Box2IiE" {!s32i}>

// A class declared `struct` and defined `class` has one mangled name.
struct Mixed;
class Mixed {
public:
  int m;
};
// CHECK-DAG: !cir.record<class "Mixed" mangled "5Mixed" {!s32i}>

namespace {
struct Hidden {
  long x;
};
} // namespace
// CHECK-DAG: !cir.record<struct "(anonymous namespace)::Hidden" mangled local "N12_GLOBAL__N_16HiddenE" {!s64i}>

// An unnamed member type has Itanium's unnamed-type name; an unnamed type at
// namespace scope is local; a typedef name for linkage names the type.
struct Outer {
  struct {
    int z;
  } inner;
  union {
    int i;
    float f;
  };
};
// CHECK-DAG: !cir.record<struct "anon.{{[0-9]+}}" mangled "N5OuterUt_E" {!s32i}>
// CHECK-DAG: !cir.record<union "anon.{{[0-9]+}}" mangled "N5OuterUt0_E" {!s32i, !cir.float}>
struct {
  int q;
} unnamedGlobal;
// CHECK-DAG: !cir.record<struct "anon.{{[0-9]+}}" mangled local "3$_0" {!s32i}>
typedef struct {
  char c;
} Typedefed;
// CHECK-DAG: !cir.record<struct "Typedefed" mangled "9Typedefed" {!s8i}>

// Local classes and lambdas: of an inline function, visible outside the unit;
// of an internal function, local.
inline int inlineFn() {
  struct Loc {
    int v;
  } l{1};
  auto lam = [&] { return l.v; };
  return lam();
}
static int staticFn() {
  struct SLoc {
    int w;
  } s{2};
  auto lam = [&] { return s.w; };
  return lam();
}
// CHECK-DAG: !cir.record<struct "Loc" mangled "Z8inlineFnvE3Loc" {!s32i}>
// CHECK-DAG: !cir.record<class "anon.{{[0-9]+}}" mangled "Z8inlineFnvEUlvE_" {!cir.ptr<!rec_Loc>}>
// CHECK-DAG: !cir.record<struct "SLoc" mangled local "ZL8staticFnvE4SLoc" {!s32i}>
// CHECK-DAG: !cir.record<class "anon.{{[0-9]+}}" mangled local "ZL8staticFnvE3$_0" {!cir.ptr<!rec_SLoc>}>

int use(ns::Foo *p, Box2<Box2<int>> *b, Hidden *h, Outer *o, Typedefed *t,
        Derived *d, Mixed *m) {
  return p->a + b->t.t + h->x + o->inner.z + o->i + unnamedGlobal.q + t->c +
         d->d + m->m + inlineFn() + staticFn();
}
// use() takes a type of an anonymous namespace, so it is internal: keep it.
void *keepUse = (void *)&use;
#endif

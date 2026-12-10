// The points-to analysis reads a callee's body only when a call of it runs that
// body. Under -fsemantic-interposition another library can preempt an external
// definition that is not dso_local, and one the linker keeps a single copy of
// (a template instance), with code that keeps an address the body here does
// not. A target without local aliases (-fhalf-no-semantic-interposition, 32-bit
// ARM's default) leaves external definitions without dso_local too. A
// constructor that hands `this` to such a function then may keep the object's
// address, and the moved-from object keeps its destructor. Hidden, static and
// dso_local callees are read as before; a weak one never is.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -Oz -fclangir-dead-moved-from-dtor -pic-level 2 \
// RUN:   -fvisibility-inlines-hidden -emit-cir %s -o %t.local.cir
// RUN: FileCheck --input-file=%t.local.cir %s --check-prefixes=CHECK,LOCAL
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -Oz -fclangir-dead-moved-from-dtor -pic-level 2 \
// RUN:   -fvisibility-inlines-hidden -fsemantic-interposition -emit-cir %s \
// RUN:   -o %t.interp.cir
// RUN: FileCheck --input-file=%t.interp.cir %s --check-prefixes=CHECK,INTERP
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -Oz -fclangir-dead-moved-from-dtor -pic-level 2 \
// RUN:   -fvisibility-inlines-hidden -fhalf-no-semantic-interposition \
// RUN:   -emit-cir %s -o %t.half.cir
// RUN: FileCheck --input-file=%t.half.cir %s --check-prefixes=CHECK,HALF

int count;

#define HOLDER(Name, note)                                                     \
  int *p;                                                                      \
  Name() : p(nullptr) { note(this); }                                          \
  Name(Name &&o) : p(o.p) { o.p = nullptr; }                                   \
  ~Name() {                                                                    \
    if (p)                                                                     \
      ++*p;                                                                    \
  }

#define MOVE_TWICE(Name)                                                       \
  Name a;                                                                      \
  a.p = &count;                                                                \
  Name b(static_cast<Name &&>(a));

// Each `note` keeps nothing here.
struct E;
void noteExternal(E *) {}
struct E {
  HOLDER(E, noteExternal)
};

struct H;
__attribute__((visibility("hidden"))) void noteHidden(H *) {}
struct H {
  HOLDER(H, noteHidden)
};

struct S;
static void noteStatic(S *) {}
struct S {
  HOLDER(S, noteStatic)
};

template <class T> void noteTemplate(T *) {}
struct T {
  HOLDER(T, noteTemplate)
};

struct W;
__attribute__((weak)) void noteWeak(W *) {}
struct W {
  HOLDER(W, noteWeak)
};

// An external definition: dso_local, and read, unless the target or
// -fsemantic-interposition leaves it preemptible.
// CHECK-LABEL: cir.func {{.*}}@_Z8external
// LOCAL-COUNT-1: cir.call @_ZN1ED1Ev(
// INTERP-COUNT-2: cir.call @_ZN1ED1Ev(
// HALF-COUNT-2: cir.call @_ZN1ED1Ev(
// CHECK-NOT: cir.call @_ZN1ED1Ev(
// CHECK: cir.return
void external() { MOVE_TWICE(E) }

// Hidden and static callees bind here: the moved-from destructor goes.
// CHECK-LABEL: cir.func {{.*}}@_Z6hidden
// CHECK-COUNT-1: cir.call @_ZN1HD1Ev(
// CHECK-NOT: cir.call @_ZN1HD1Ev(
// CHECK: cir.return
void hidden() { MOVE_TWICE(H) }
// CHECK-LABEL: cir.func {{.*}}@_Z5local
// CHECK-COUNT-1: cir.call @_ZN1SD1Ev(
// CHECK-NOT: cir.call @_ZN1SD1Ev(
// CHECK: cir.return
void local() { MOVE_TWICE(S) }

// A template instance: one copy is kept, and any copy is this one unless
// -fsemantic-interposition lets another library replace it.
// CHECK-LABEL: cir.func {{.*}}@_Z8instance
// LOCAL-COUNT-1: cir.call @_ZN1TD1Ev(
// INTERP-COUNT-2: cir.call @_ZN1TD1Ev(
// HALF-COUNT-1: cir.call @_ZN1TD1Ev(
// CHECK-NOT: cir.call @_ZN1TD1Ev(
// CHECK: cir.return
void instance() { MOVE_TWICE(T) }

// A weak definition can be replaced at link time: never read.
// CHECK-LABEL: cir.func {{.*}}@_Z4weak
// CHECK-COUNT-2: cir.call @_ZN1WD1Ev(
// CHECK-NOT: cir.call @_ZN1WD1Ev(
// CHECK: cir.return
void weak() { MOVE_TWICE(W) }

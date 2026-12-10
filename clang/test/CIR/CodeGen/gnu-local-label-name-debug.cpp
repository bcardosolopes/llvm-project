// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -emit-cir %s -o %t.cir
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -debug-info-kind=constructor -dwarf-version=5 \
// RUN:   -fclangir-debug-info-at-cirgen -emit-cir %s -o %t.g.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --input-file=%t.g.cir
//
// A label is named after itself; another label of the same name in the same
// function gets `.<n>` in the order they are first named, so the names are
// the same with and without -g (the declaration's ID, used before, is an
// offset in the AST allocator, which the debug information of the code
// before it moves), and no label a source can spell takes another's name.

struct T {
  unsigned v;
  T(unsigned v);
  ~T();
};

unsigned before(unsigned p) {
  unsigned v0 = p;
  v0 = (T(57u).v ? 1u : 7u) + ({ goto O; 0u; });
O:
  return v0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z5afterj(
// CHECK:         cir.goto "h"
// CHECK:         cir.label "h"
unsigned after(unsigned p) {
  __label__ h;
  unsigned v = 0;
  v = T(1u).v + ({ if (p) goto h; h: 2u; });
  return v;
}

// A label the source spells `h$0` keeps its name beside the local label `h`.
// CHECK-LABEL: cir.func {{.*}}@_Z7collidei(
// CHECK-DAG:     cir.goto "h"
// CHECK-DAG:     cir.goto "h$0"
// CHECK-DAG:     cir.label "h"
// CHECK-DAG:     cir.label "h$0"
int collide(int x) {
  int r = ({ __label__ h; int s = 0; if (x) goto h; s = 1000; h: s; });
  if (x > 1)
    goto h$0;
  r += 1;
h$0:
  return r + x;
}

// A local label in an inner scope beside a function label of its name.
// CHECK-LABEL: cir.func {{.*}}@_Z6shadowi(
// CHECK-DAG:     cir.goto "h"
// CHECK-DAG:     cir.goto "h.1"
// CHECK-DAG:     cir.label "h"
// CHECK-DAG:     cir.label "h.1"
int shadow(int x) {
  int r = ({ __label__ h; int s = 1; if (x) goto h; s = 2; h: s; });
  if (x > 1)
    goto h;
  r += 10;
h:
  return r;
}

// A template instantiation copies two local labels of one name without their
// GNU-local flag; they still get two names.
// CHECK-LABEL: cir.func {{.*}}@_Z5twiceIiEiT_(
// CHECK-DAG:     cir.label "out"
// CHECK-DAG:     cir.label "out.1"
template <typename U> int twice(U x) {
  int a = ({ __label__ out; int s = 1; if (x) goto out; s = 2; out: s; });
  int b = ({ __label__ out; int s = 3; if (!x) goto out; s = 4; out: s; });
  return a + b;
}
int useTwice(int x) { return twice(x); }

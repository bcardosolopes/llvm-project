// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a \
// RUN:   minsize-threshold=4' -o - | FileCheck %s
//
// MLIR's call graph has no edge for a call in a call's cleanup region. `f1`
// destroys `g` only in the cleanup of the call to `die`, so `~G` can come in
// a later SCC than `f1`. Slot-a sees `~G` from `f1` before `~G` inlines its
// own callees; `run` must judge `~G` from its body after that inlining, which
// is too large for its `minsize` threshold, not from what `f1` saw.

static unsigned trace;
static void tr(unsigned v) { trace = trace * 31u + v; }
struct G {
  unsigned id;
  G(unsigned i) : id(i) {}
  ~G() { tr(2000 + id); }
};
[[noreturn]] void die(unsigned);
inline unsigned f1() {
  G g(4);
  die(6);
}

// CHECK-LABEL: cir.func {{.*}} @_Z3runj(
// CHECK: cir.call @_ZN1GD1Ev(
// CHECK: cir.return
__attribute__((minsize)) unsigned run(unsigned x) {
  unsigned a = f1();
  G h(x);
  return a;
}

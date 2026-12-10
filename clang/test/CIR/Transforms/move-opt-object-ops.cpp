// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=off \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefixes=CHECK,OPS
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// move-opt runs on the object operations and makes the same copies moves
// as on the calls. A copy it turns into a move becomes a move operation.

struct S {
  S();
  // Defined: a copy or move with no body here could keep its source's
  // address, and the source would escape.
  S(const S &o) : p(o.p) {}
  S(S &&o) noexcept : p(o.p) { o.p = nullptr; }
  ~S();
  char *p;
};
void sink(S &&);

// The copy is the last use of `a`. Inside the cir.obj.init, `a` is not live
// after the copy: leaving the operation's body goes on with what follows it.
// CHECK-LABEL: cir.func {{.*}} @_Z7lastUse1S(
// OPS: cir.obj.init %{{.*}} : !cir.ptr<!rec_S> class(custom) kind(move) from(%{{.*}} : !cir.ptr<!rec_S>) ctor(@_ZN1SC1EOS_) {
// CHECK: cir.call @_ZN1SC1EOS_(
void lastUse(S a) {
  S b = a;
  sink(static_cast<S &&>(b));
}

// `a` is used after the copy, so it stays a copy.
// CHECK-LABEL: cir.func {{.*}} @_Z9usedAfter1S(
// OPS: cir.obj.init %{{.*}} : !cir.ptr<!rec_S> class(custom) kind(copy) from(%{{.*}} : !cir.ptr<!rec_S>) ctor(@_ZN1SC1ERKS_) {
// CHECK: cir.call @_ZN1SC1ERKS_(
void usedAfter(S a) {
  S b = a;
  sink(static_cast<S &&>(b));
  sink(static_cast<S &&>(a));
}

// Makes the move constructor known to the module.
S keep(S &&s) { return static_cast<S &&>(s); }

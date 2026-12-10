// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=off \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefixes=CHECK,OPS
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// An aggregate operation holds the code that builds an object member by
// member, here the copy that builds the base `S` from `s`. That copy is not
// the operation's constructor call. move-opt turns it into a move, as it
// does without the operations, and the operation stays an aggregate.

struct S {
  S();
  S(const S &);
  S(S &&) noexcept;
  ~S();
  char *p;
};
struct D : S {
  int b;
};
void sink(D &&);

// CHECK-LABEL: cir.func {{.*}} @_Z5build1S(
// OPS: cir.obj.init %{{.*}} : !cir.ptr<!rec_D> class(custom) kind(aggregate) {
// CHECK: cir.call @_ZN1SC1EOS_(
// CHECK-NOT: @_ZN1SC{{[12]}}ERKS_
// CHECK: cir.return
void build(S s) {
  D d{s, 1};
  sink(static_cast<D &&>(d));
}

// Makes the move constructor known to the module.
S keep(S &&s) { return static_cast<S &&>(s); }

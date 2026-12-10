// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a' -o %t.out.cir
// RUN: FileCheck --input-file=%t.out.cir %s --check-prefix=CIR
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o - | FileCheck %s
//
// A record returned or passed by value moves as one value in CIRGen: a load
// of the callee's return slot, or of the caller's temporary, and a store.
// Inlined, that load and store would lower to a first-class aggregate, which
// LLVM's InstCombine splits into one store per element. The inlined body
// copies the record instead, as clang's EmitAggregateCopy does.

#define AI __attribute__((always_inline)) inline

struct Big {
  float v[1000];
};

// A record that is not trivial for calls, so that the module has
// `cir.record_abi` facts and `Big` passes as a value.
struct NonTrivial {
  NonTrivial(const NonTrivial &);
  int x;
};
int takeNonTrivial(NonTrivial n) { return n.x; }

void fill(float *, int);
AI Big make() {
  Big b;
  fill(b.v, 1000);
  return b;
}
AI float first(Big b) { return b.v[0] + b.v[999]; }

// CIR-LABEL: cir.func {{.*}} @_Z9staticBigv(
// CIR: cir.copy %{{.*}} to %{{.*}} {{.*}}: !cir.ptr<!rec_Big>
// CIR-NOT: cir.store {{.*}} : !rec_Big, !cir.ptr<!rec_Big>
// CIR: cir.return
// CHECK-LABEL: define {{.*}} @_Z9staticBigv(
// CHECK-NOT: load %struct.Big
// CHECK: call void @llvm.memcpy
// CHECK-NOT: store %struct.Big
// CHECK: ret
const Big &staticBig() {
  static Big b = make();
  return b;
}

// CIR-LABEL: cir.func {{.*}} @_Z6useArgPK3Big(
// CIR: cir.copy %{{.*}} to %{{.*}} {{.*}}: !cir.ptr<!rec_Big>
// CIR-NOT: cir.store {{.*}} : !rec_Big, !cir.ptr<!rec_Big>
// CIR: cir.return
// CHECK-LABEL: define {{.*}} @_Z6useArgPK3Big(
// CHECK-NOT: load %struct.Big
// CHECK: call void @llvm.memcpy
// CHECK-NOT: store %struct.Big
// CHECK: ret
float useArg(const Big *p) { return first(*p); }

AI float both(Big a, Big b) { return a.v[1] + b.v[2]; }

// Each of two record arguments is copied from its source into its
// parameter's slot.
// CIR-LABEL: cir.func {{.*}} @_Z7useBothRK3BigS1_(
// CIR: cir.copy %{{.*}} to %{{.*}} {{.*}}: !cir.ptr<!rec_Big>
// CIR: cir.copy %{{.*}} to %{{.*}} {{.*}}: !cir.ptr<!rec_Big>
// CIR-NOT: cir.store {{.*}} : !rec_Big, !cir.ptr<!rec_Big>
// CIR: cir.return
// CHECK-LABEL: define {{.*}} @_Z7useBothRK3BigS1_(
// CHECK-NOT: load %struct.Big
// CHECK: call void @llvm.memcpy
// CHECK: call void @llvm.memcpy
// CHECK-NOT: store %struct.Big
// CHECK: ret
float useBoth(const Big &x, const Big &y) { return both(x, y); }

struct Guard {
  Guard(int);
  ~Guard();
};
int mayThrow(int);
AI Big bump(Big b, int t) {
  b.v[0] = mayThrow(t);
  return b;
}

// A call that can unwind to the caller's handler, under a cleanup: the
// inlined body runs in a synthetic `cir.try`, and the argument is still
// copied into its slot.
// CIR-LABEL: cir.func {{.*}} @_Z9useUnwindR3Bigi(
// CIR: cir.try synthetic cleanup {
// CIR-NEXT: cir.copy %{{.*}} to %{{.*}} {{.*}}: !cir.ptr<!rec_Big>
// CIR-NOT: cir.store {{.*}} : !rec_Big, !cir.ptr<!rec_Big>
// CIR: cir.return
void useUnwind(Big &x, int t) {
  try {
    Guard g(1);
    x = bump(x, t);
  } catch (...) {
  }
}

AI float pick(Big b, int t) {
  if (mayThrow(t) > 2)
    return b.v[0];
  return b.v[2];
}

// CIRGen loads the argument before the synthetic `cir.try` of a call that
// may unwind under a cleanup, and the inlined body lands inside that try.
// CIR-LABEL: cir.func {{.*}} @_Z7usePickR3Bigi(
// CIR: cir.copy %{{.*}} to %{{.*}} {{.*}}: !cir.ptr<!rec_Big>
// CIR-NOT: cir.store {{.*}} : !rec_Big, !cir.ptr<!rec_Big>
// CIR: cir.return
float usePick(Big &x, int t) {
  Guard g(1);
  return pick(x, t);
}

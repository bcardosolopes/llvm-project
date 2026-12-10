// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
//
// Exception handling. At a call that may unwind to a handler of the caller,
// each call of the inlined body that may throw unwinds there too. Under the
// call's cleanup, the inlined body runs in a synthetic `cir.try` whose unwind
// handler runs that cleanup once and resumes, as CIRGen emits code under
// active cleanups. Shapes FlattenCFG does not route stay calls.

#define AI __attribute__((always_inline)) inline

int ext(int);
struct G {
  G();
  ~G();
};
struct NT {
  int v;
  NT(int);
  NT(const NT &);
  ~NT();
};

AI int plain(int x) { return ext(x) + 1; }

// CHECK-LABEL: cir.func {{.*}} @_Z7callerAi(
// CHECK: %[[G:.*]] = cir.alloca !rec_G, !cir.ptr<!rec_G>, ["g", init]
// CHECK-NOT: cir.call {{.*}}@_Z5plaini
// CHECK: cir.try synthetic cleanup {
// CHECK: cir.call exception @_Z3exti(%{{.*}}) : (!s32i) -> !s32i
// CHECK-NOT: cleanup {
// CHECK: } unwind {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(%[[G]])
// CHECK-NEXT: cir.resume
int callerA(int x) {
  G g;
  return plain(x);
}

AI int raii(int x) {
  G inner;
  return ext(x);
}

// The callee's own synthetic `cir.try` nests inside the one that runs the
// caller's cleanup: an exception runs the callee's cleanup, then the
// caller's.
// CHECK-LABEL: cir.func {{.*}} @_Z7callerBi(
// CHECK: %[[OUTER:.*]] = cir.alloca !rec_G, !cir.ptr<!rec_G>, ["g", init]
// CHECK-NOT: cir.call {{.*}}@_Z4raiii
// CHECK: %[[INNER:.*]] = cir.alloca !rec_G, !cir.ptr<!rec_G>, ["inner", init]
// CHECK: cir.try synthetic cleanup {
// CHECK: cir.call exception @_ZN1GC1Ev(%[[INNER]]) : (!cir.ptr<!rec_G>) -> (){{$}}
// CHECK: cir.call exception @_Z3exti({{.*}}) : (!s32i) -> !s32i cleanup {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(%[[INNER]])
// CHECK: } unwind {
// CHECK-NEXT: cir.resume
// CHECK: } unwind {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(%[[OUTER]])
// CHECK-NEXT: cir.resume
int callerB(int x) {
  G g;
  return raii(x);
}

AI int catcher(int x) {
  try {
    return ext(x);
  } catch (...) {
  }
  return -1;
}

// Outside any handler the callee's `cir.try` nests as it was, and the caller
// takes the callee's personality.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z7catcheri (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z7callerCi({{.*}} personality(@__gxx_personality_v0)
// CHECK-NOT: cir.call {{.*}}@_Z7catcheri
// CHECK: cir.try {
// CHECK: } catch all {
int callerC(int x) { return catcher(x); }

int takeNT(NT, NT);

// A callee's `cir.try` would land in the caller's cleanup scope, which
// FlattenCFG does not route to the scope's cleanup.
// REMARK-DAG: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _Z7catcheri: exception handling
// CHECK-LABEL: cir.func {{.*}} @_Z7callerDi(
// CHECK: cir.cleanup.scope
// CHECK: cir.call exception @_Z7catcheri
int callerD(int x) { return takeNT(NT(x), NT(catcher(x))); }

AI int thrower(int x) {
  if (x < 0)
    throw x;
  return x;
}

// A `cir.throw` under the call's cleanup unwinds through the synthetic
// `cir.try` too.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z7throweri (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z7callerEi(
// CHECK: %[[G:.*]] = cir.alloca !rec_G, !cir.ptr<!rec_G>, ["g", init]
// CHECK: cir.try synthetic cleanup {
// CHECK: cir.throw
// CHECK: } unwind {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(%[[G]])
// CHECK-NEXT: cir.resume
int callerE(int x) {
  G g;
  return thrower(x);
}

struct D {
  int id;
  D(int i) : id(i) {}
  ~D();
};

AI void tryInner(int x) {
  try {
    ext(x);
  } catch (double) {
  }
}

// FlattenCFG gives the calls of a handler their own landing pads, without
// the handler call's cleanup: a body that can throw stays a call there.
// REMARK-DAG: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _Z8tryInneri: call in a handler
// CHECK-LABEL: cir.func {{.*}} @_Z7callerFi(
// CHECK: cir.catch_param
// CHECK: cir.call exception @_Z8tryInneri
void callerF(int x) {
  try {
    ext(1);
  } catch (int) {
    D b(2);
    tryInner(x);
  }
}

struct E {
  int id;
  E(int i) : id(i) { ext(i); }
  ~E();
};

// The calls of an array initializer share the landing pad of the try's
// first call with the partial-array cleanup: none of them is inlined.
// CHECK-LABEL: cir.func {{.*}} @_Z7callerGv(
// CHECK-COUNT-3: cir.call exception @_ZN1EC1Ei
void callerG() { E arr[3] = {E(1), E(2), E(3)}; }

AI int nestedRet(int p) {
  if (p % 2)
    return p + 7;
  return ext(p);
}

// A `cir.try` nested in a handler gets landing pads without the handler's
// own cleanup in FlattenCFG too: a body that can throw stays a call anywhere
// inside a handler.
// REMARK-DAG: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _Z8tryInneri: call in a handler
// REMARK-DAG: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _Z9nestedReti: call in a handler
// CHECK-LABEL: cir.func {{.*}} @_Z7callerHi(
// CHECK: cir.catch_param
// CHECK: cir.call exception @_Z8tryInneri
// CHECK: cir.call exception @_Z9nestedReti
void callerH(int x) {
  try {
    ext(1);
  } catch (int) {
    D b(2);
    try {
      tryInner(x);
    } catch (long) {
    }
    try {
      nestedRet(x);
    } catch (long) {
    }
  }
}

static int pure(int x) { return x * 3; }

// Inlining a body that cannot throw in place of the only call of a
// `cir.try` that may throw leaves the try without one. CIRGen never emits
// such a try, and FlattenCFG does not lower it: it becomes a `cir.scope`.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _ZL4purei (size)
// CHECK-LABEL: cir.func {{.*}} @_Z7callerIi(
// CHECK-NOT: cir.try
// CHECK: cir.binop(mul
// CHECK-NOT: cir.try
int callerI(int x) {
  try {
    return pure(x);
  } catch (...) {
    return -1;
  }
}

// Under a call-site cleanup, a body that cannot throw needs no synthetic
// `cir.try` either.
// CHECK-LABEL: cir.func {{.*}} @_Z7callerKi(
// CHECK-NOT: cir.try
// CHECK: cir.binop(mul
// CHECK-NOT: cir.try
// CHECK: cir.call @_ZN1GD1Ev
int callerK(int x) {
  G g;
  return pure(x);
}

struct K {
  int id;
  K(int i) : id(i) { ext(i); }
  ~K() { id = 0; }
};

// A cleanup runs on every path FlattenCFG copies it to: the destructor in
// the partial-array cleanup stays a call.
// CHECK-LABEL: cir.func {{.*}} @_Z7callerJv(
// CHECK: cir.call exception @_ZN1KC1Ei({{.*}}) : (!cir.ptr<!rec_K>, !s32i) -> () cleanup {
// CHECK: cir.call @_ZN1KD1Ev
void callerJ() { K arr[2] = {K(1), K(2)}; }

AI int catchLong(int x) {
  try {
    ext(x);
  } catch (long) {
  }
  return x;
}

// The callee's `cir.try` takes `cleanup` under the caller's destructor: an
// exception it does not catch has to stop in this frame to run `~G`.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z9catchLongi (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z7callerLi(
// CHECK: cir.try synthetic cleanup {
// CHECK: cir.try cleanup {
// CHECK: cir.call exception @_Z3exti
int callerL(int x) {
  G g;
  return catchLong(x);
}

struct H2 {
  unsigned id;
  H2(unsigned i);
  ~H2();
};

AI unsigned constReturn(unsigned v) {
  try {
    if (5 % 2)
      return 2;
    ext(v);
  } catch (int) {
    try {
      H2 a[2] = {H2(11), H2(0)};
    } catch (int) {
    }
  }
  return 0;
}

// The nested-return rewrite erases the block left dead after the constant
// return, and with it the only call of the callee's `cir.try` that could
// throw. That try becomes a scope too.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z11constReturnj (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z7callerMj(
// CHECK-NOT: cir.try
// CHECK: cir.func
unsigned callerM(unsigned v) { return constReturn(v); }

AI int rethrowsNoexcept(int x) noexcept {
  int r = 0;
  try {
    r = ext(x);
  } catch (...) {
    throw;
  }
  return r;
}

// An exception that leaves a noexcept callee terminates; inlined, the
// rethrow would reach the caller's handler instead.
// REMARK-DAG: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _Z16rethrowsNoexcepti: nothrow callee that throws
int callerO(int x) {
  try {
    return rethrowsNoexcept(x);
  } catch (int) {
    return -1;
  }
}

AI int catchesAll(int x) {
  int r = 0;
  try {
    r = ext(x);
  } catch (...) {
    r = 1;
  }
  return r;
}

// Every exception from the inlined body stops at its catch-all, so none
// reaches the caller's handler: the caller's `cir.try` becomes a scope.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z10catchesAlli (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z7callerNi(
// CHECK: cir.try
// CHECK: } catch all {
// CHECK-NOT: cir.try
// CHECK-NOT: @_ZTIi
// CHECK: cir.func
int callerN(int x) {
  try {
    return catchesAll(x);
  } catch (int) {
    return -1;
  }
}

AI int callsNoexcept(int x) noexcept {
  int r = ext(x);
  return r;
}

// CIRGen gives a noexcept callee's throwing call a catch-all try that
// terminates; inlined, that try comes along, so nothing the callee throws
// reaches the caller's handler, and the callee is inlined.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z13callsNoexcepti (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z7callerQi(
// CHECK: cir.try synthetic {
// CHECK: cir.call exception @_Z3exti(
// CHECK: } catch all {
// CHECK: cir.call @_ZSt9terminatev()
int callerQ(int x) {
  try {
    return callsNoexcept(x);
  } catch (int) {
    return -1;
  }
}

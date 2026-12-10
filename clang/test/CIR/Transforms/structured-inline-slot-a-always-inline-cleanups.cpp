// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   remarks=true})' -o %t.off.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF-REMARK
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefixes=CHECK,OFF
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   always-inline-cleanups=true remarks=true})' -o %t.on.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ON-REMARK
// RUN: FileCheck --input-file=%t.on.cir %s --check-prefixes=CHECK,ON
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi26 -std=c++20 -Oz \
// RUN:   -fclangir -fcxx-exceptions -fexceptions -emit-cir %s -o %t.arm.cir
// RUN: cir-opt %t.arm.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   always-inline-cleanups=true})' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ON

// An always_inline callee called in a cleanup stays a call, since
// FlattenCFG copies a cleanup to each of its exits. With
// `always-inline-cleanups` it is inlined there too, whatever its size or
// shape, as clang's AlwaysInliner inlines it into a landing pad, unless its
// body may throw or handles exceptions. On armv7 a destructor returns
// `this`.

typedef const void *OrbTypeRef;
extern "C" void OrbRelease(OrbTypeRef cf) noexcept;
void mayThrow(int);

// The shape of a refcounted handle's destructor.
template <typename T> struct OrbRef {
  T reference;
  OrbRef(T r) noexcept : reference(r) {}
  __attribute__((always_inline)) ~OrbRef() noexcept { OrbRelease(reference); }
};

int use(OrbTypeRef a) {
  OrbRef<OrbTypeRef> ra(a);
  mayThrow(1);
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z3usePKv(
// CHECK:         cir.call exception @_Z8mayThrowi({{.*}} cleanup {
// OFF-NEXT:        cir.call @_ZN6OrbRefIPKvED1Ev(
// ON-NOT:          cir.call @_ZN6OrbRefIPKvED
// ON:              cir.call @OrbRelease(
// CHECK-NEXT:      cir.yield

// A branch: still inlined with the option.
struct Guarded {
  OrbTypeRef ref;
  __attribute__((always_inline)) ~Guarded() noexcept {
    if (ref)
      OrbRelease(ref);
  }
};

void guarded(OrbTypeRef a) {
  Guarded g{a};
  mayThrow(2);
}

// CHECK-LABEL: cir.func {{.*}}@_Z7guardedPKv(
// CHECK:         } cleanup {
// OFF-NEXT:        cir.call @_ZN7GuardedD1Ev(
// ON-NOT:          cir.call @_ZN7GuardedD
// ON:              cir.if
// ON:                cir.call @OrbRelease(

// A noexcept body with a call that may throw holds the terminating
// `cir.try` CIRGen gives it: it stays a call.
struct Terminating {
  int v;
  __attribute__((always_inline)) ~Terminating() noexcept { mayThrow(v); }
};

void terminating(int v) {
  Terminating t{v};
  mayThrow(3);
}

// CHECK-LABEL: cir.func {{.*}}@_Z11terminatingi(
// CHECK:         } cleanup {
// CHECK-NEXT:      cir.call @_ZN11TerminatingD1Ev(

// A destructor that may throw: an exception it throws while the cleanup
// runs on the unwind path must terminate, which the cleanup's call carries
// as `cir.terminate_on_throw`. It stays a call.
void release(int v);
struct Throwing {
  int v;
  __attribute__((always_inline)) ~Throwing() noexcept(false) { release(v); }
};

void throwing(int v) {
  Throwing t{v};
  mayThrow(4);
}

// CHECK-LABEL: cir.func {{.*}}@_Z8throwingi(
// CHECK:         cleanup {
// CHECK-NEXT:      cir.call @_ZN8ThrowingD1Ev({{.*}}cir.terminate_on_throw

// OFF-REMARK-DAG: kept _ZN6OrbRefIPKvED1Ev: call in a cleanup
// OFF-REMARK-DAG: kept _ZN7GuardedD1Ev: call in a cleanup
// ON-REMARK-NOT:  kept _ZN6OrbRefIPKvED1Ev
// ON-REMARK-DAG:  kept _ZN11TerminatingD1Ev: always_inline call in a cleanup that may throw
// ON-REMARK-DAG:  kept _ZN8ThrowingD1Ev: always_inline call in a cleanup that may throw

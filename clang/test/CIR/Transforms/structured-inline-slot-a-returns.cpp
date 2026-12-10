// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
//
// Returns from nested regions of an always_inline callee. Each return
// stores its value in the callee's return slot, sets a flag and leaves its
// region: a `cir.yield` leaves an `if` or a scope, a `cir.break` leaves a
// loop or a switch. After a region that holds one, `if (done) break;` leaves
// the enclosing loop or switch, and elsewhere the rest of the block runs
// under `if (!done)`. A callee that is not always_inline stays a call.

#define AI __attribute__((always_inline)) inline

AI int early(int x) {
  if (x < 0)
    return 0;
  for (int i = 0; i < x; ++i)
    if (i * i > x)
      return i;
  return x;
}

// REMARK: [[@LINE+15]]:26: remark: [CIR-PASS:cir-structured-inline] inlined _Z5earlyi (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z4use1i(
// CHECK-NOT: cir.call {{.*}}@_Z5earlyi
// CHECK: %[[DONE:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["__inline_done"]
// CHECK: cir.store %{{.*}}, %[[DONE]]
// CHECK: %[[RET:.*]] = cir.alloca !s32i, !cir.ptr<!s32i>, ["__retval"]
// CHECK: cir.if
// CHECK: cir.store %{{.*}}, %[[DONE]]
// CHECK: cir.for
// CHECK: cir.load %[[DONE]]
// CHECK-NEXT: cir.if %{{.*}} {
// CHECK-NEXT: cir.break
// CHECK: cir.unary(not,
// CHECK: %[[V:.*]] = cir.load %[[RET]]
// CHECK-NEXT: cir.yield %[[V]] : !s32i
int use1(int x) { return early(x); }

AI int sw(int x) {
  switch (x) {
  case 0:
    return 10;
  case 1:
    x += 5;
    [[fallthrough]];
  case 2:
    x *= 2;
    break;
  default:
    break;
  }
  return x;
}

// A return in a case leaves the switch.
// CHECK-LABEL: cir.func {{.*}} @_Z4use2i(
// CHECK-NOT: cir.call {{.*}}@_Z2swi
// CHECK: cir.switch
// CHECK: cir.case(equal, [#cir.int<0> : !s32i]) {
// CHECK: cir.store %{{.*}}, %{{.*}} : !cir.bool, !cir.ptr<!cir.bool>
// CHECK-NEXT: cir.break
int use2(int x) { return sw(x); }

// CIRGen leaves the code after an unconditional return in a block no branch
// reaches; once the return is an exit, that block is erased.
AI int first(int n) {
  for (int i = 0; i < n; ++i) {
    if (true)
      return i;
    n += 3;
  }
  return -1;
}

// CHECK-LABEL: cir.func {{.*}} @_Z4use3i(
// CHECK-NOT: cir.call {{.*}}@_Z5firsti
// CHECK-NOT: ^bb1:
// CHECK: cir.return
int use3(int n) { return first(n); }

inline int notAlways(int x) {
  if (x < 0)
    return 0;
  return x * 3 + 1;
}

// REMARK-NOT: inlined _Z9notAlwaysi
// CHECK-LABEL: cir.func {{.*}} @_Z4use4i(
// CHECK: cir.call @_Z9notAlwaysi
int use4(int x) { return notAlways(x); }

int ext(int);

AI int unreach(int p) {
  if (p > 0) {
    if (ext(p))
      return 1;
    __builtin_unreachable();
  }
  return 2;
}

// After a throw or `__builtin_unreachable()` a region ends with
// `cir.unreachable`. Once a nested return was taken, the region leaves with
// `cir.yield` instead: the `cir.unreachable` runs only under `if (!done)`.
// CHECK-LABEL: cir.func {{.*}} @_Z11callUnreachi(
// CHECK: %[[DONE:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["__inline_done"]
// CHECK: cir.call @_Z3exti
// CHECK: %[[T:.*]] = cir.load %[[DONE]]
// CHECK-NEXT: %[[N:.*]] = cir.unary(not, %[[T]])
// CHECK-NEXT: cir.if %[[N]] {
// CHECK-NEXT: cir.unreachable
// CHECK-NEXT: }
// CHECK-NEXT: }
int callUnreach(int p) { return unreach(p); }

AI int throwAfterReturn(int p) {
  try {
    if (ext(p) % 2)
      return p;
    if (true)
      throw 6;
    ext(p + 1);
  } catch (int) {
  }
  return p + 50;
}

// The guard ends the try body's first block with a `cir.yield` where the
// throw ended it; the block CIRGen put after the throw goes, as no branch
// reaches it.
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z16throwAfterReturni (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z14callThrowAfteri(
// CHECK-NOT: no predecessors
// CHECK: cir.return
int callThrowAfter(int p) { return throwAfterReturn(p); }

AI int constSwitch(int a) {
  switch (0) {
  case 0: {
    if (a)
      return a;
    {
      if (true)
        return 2;
    }
    return ext(a);
  }
  }
  return 0;
}

// CIRGen gives a constant `switch` a scope whose blocks branch to a shared
// return block: a region with no single end to guard.
// REMARK-DAG: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _Z11constSwitchi: return in a region the inlined body cannot leave
// CHECK-LABEL: cir.func {{.*}} @_Z15callConstSwitchi(
// CHECK: cir.call @_Z11constSwitchi(
int callConstSwitch(int a) { return constSwitch(a); }

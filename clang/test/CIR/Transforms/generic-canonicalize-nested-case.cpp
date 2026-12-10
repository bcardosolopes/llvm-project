// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi26 -std=c++17 -O1 \
// RUN:   -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir \
// RUN:   -pass-pipeline='builtin.module(cir.func(cir-generic-canonicalize))' \
// RUN:   --verify-each -o - | FileCheck %s
//
// A case label inside an earlier case's compound statement, after a
// `break`, a `return` or a call that does not return, as in Duff's device.
// CIRGen puts that `cir.case` in a block that no block successor reaches;
// only the switch enters it. MLIR's greedy driver would erase that block and
// the case with it.

extern "C" [[noreturn]] void die();

// CHECK-LABEL: cir.func {{.*}} @afterBreak(
// CHECK: cir.case(equal, [#cir.int<1> : !s32i])
// CHECK: cir.const #cir.int<5>
extern "C" int afterBreak(int k, int *p) {
  int r = -1;
  switch (k) {
  case 0: {
    r = *p;
    break;
  case 1:
    r = 5;
  }
  }
  return r;
}

// CHECK-LABEL: cir.func {{.*}} @afterReturn(
// CHECK: cir.case(equal, [#cir.int<1> : !s32i])
// CHECK: cir.const #cir.int<6>
extern "C" int afterReturn(int k) {
  int r = -1;
  switch (k) {
  case 0: {
    return 7;
  case 1:
    r = 6;
  }
  }
  return r;
}

// CHECK-LABEL: cir.func {{.*}} @afterNoreturn(
// CHECK: cir.case(equal, [#cir.int<1> : !s32i])
// CHECK: cir.const #cir.int<8>
extern "C" int afterNoreturn(int k) {
  int r = -1;
  switch (k) {
  case 0: {
    die();
  case 1:
    r = 8;
  }
  }
  return r;
}

// A case after a `break` inside nested scopes, which an audit of
// forward-members found too: for k % 5 == 4 the function returns 38.
// CHECK-LABEL: cir.func {{.*}} @nestedScopes(
// CHECK: cir.case(equal, [#cir.int<4> : !u32i])
// CHECK: cir.const #cir.int<38>
struct S7 {
  short b;
  long c;
};
extern "C" int nestedScopes(int k) {
  S7 s;
  s.b = 3;
  switch ((unsigned)k % 5) {
  case 1: {
  case 3: {
  case 0: {
    break;
  case 4:
    s.c = k;
    s.b = 38;
  }
  }
  }
  }
  return s.b;
}

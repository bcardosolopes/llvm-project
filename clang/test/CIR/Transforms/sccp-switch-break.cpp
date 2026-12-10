// RUN: %clang_cc1 -triple aarch64-linux-android -O1 -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-hoist-allocas -cir-flatten-cfg -mem2reg -cir-sccp \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.cir -cir-test-region-successors -o /dev/null \
// RUN:   | FileCheck %s --check-prefix=DCA

// cir-sccp runs on the flat CFG, where a case that ends in break is a branch
// to the block after the switch: the value after the switch joins the case
// path and the path that skips it, and must not fold to either constant.
// mem2reg promotes `r`, so the switch itself forwards the value of the path
// that skips the case. On the structured form, dead code analysis must find
// the point after the switch live.

// CHECK-LABEL: cir.func dso_local @_Z4picki
// CHECK: cir.switch.flat %arg0 : !s32i, ^[[JOIN:bb[0-9]+]](%{{.*}} : !s32i)
// CHECK: ^[[JOIN]](%[[R:.*]]: !s32i):
// CHECK: cir.return %[[R]] : !s32i
// DCA-LABEL: func @_Z4picki unmodeled=0
// DCA:      cir.switch#1 from parent: region0 after
// DCA-NEXT:   cir.yield in region0: after
// DCA-NEXT:   after is live
// DCA-NEXT: cir.case#2 from parent: region0 after
// DCA-NEXT:   cir.break in region0: after
// DCA-NEXT:   after is live
int pick(int x) {
  int r = 1;
  switch (x) {
  case 0:
    r = 2;
    break;
  }
  return r;
}

// Every case ends in break.
// CHECK-LABEL: cir.func dso_local @_Z10only_breaki
// CHECK: ^bb{{[0-9]+}}(%[[R:.*]]: !s32i):
// CHECK: cir.binop(add, %[[R]],
// CHECK: cir.return
// DCA-LABEL: func @_Z10only_breaki unmodeled=0
// DCA:      cir.switch#1 from parent: region0 after
// DCA-NEXT:   cir.yield in region0: after
// DCA-NEXT:   after is live
int only_break(int x) {
  int r = 1;
  switch (x) {
  case 0:
    r = 2;
    break;
  default:
    r = 3;
    break;
  }
  return r + 10;
}

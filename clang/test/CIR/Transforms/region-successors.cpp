// RUN: %clang_cc1 -triple aarch64-linux-android -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-test-region-successors -o /dev/null | FileCheck %s

// The region successors ClangIR's ops name for switches, cases, loops and
// the break and continue that leave them, and which functions hold control
// flow the interfaces do not describe. Dead code analysis must find the code
// after a switch live when every case ends in break.

// A flat switch: a case can be skipped, and a break directly in a case goes
// to the end of the case, from which the later cases can be skipped.
// CHECK-LABEL: func @_Z4flati unmodeled=0
// CHECK:      cir.switch#1 from parent: region0 after
// CHECK-NEXT:   cir.yield in region0: after
// CHECK-NEXT:   after is live
// CHECK-NEXT: cir.case#2 from parent: region0 after
// CHECK-NEXT:   cir.break in region0: after
// CHECK-NEXT:   after is live
// CHECK-NEXT: cir.case#3 from parent: region0 after
// CHECK-NEXT:   cir.yield in region0: after
// CHECK:      cir.case#4 from parent: region0 after
// CHECK-NEXT:   cir.break in region0: after
int flat(int x) {
  int r = 0;
  switch (x) {
  case 0:
    r = 1;
    break;
  case 1:
    r = 2;
  case 2:
    r += 3;
    break;
  default:
    r = 4;
  }
  return r;
}

// Every case ends in break, and nothing else leaves the switch.
// CHECK-LABEL: func @_Z9all_breaki unmodeled=0
// CHECK:      cir.switch#1 from parent: region0 after
// CHECK-NEXT:   cir.yield in region0: after
// CHECK-NEXT:   after is live
// CHECK:      cir.break in region0: after
// CHECK:      cir.break in region0: after
int all_break(int x) {
  int r = 0;
  switch (x) {
  case 0:
    r = 1;
    break;
  default:
    r = 2;
    break;
  }
  return r;
}

// CIRGen puts a loop body in a cir.scope, so a break or continue in a loop
// is nested: no successor, and the function holds unmodeled control flow.
// CHECK-LABEL: func @_Z11loop_directi unmodeled=1
// CHECK:      cir.while#1 from parent: region0
// CHECK-NEXT:   cir.condition in region0: region1 after
// CHECK-NEXT:   cir.yield in region1: region0
// CHECK-NEXT:   after is live
// CHECK-NEXT: cir.scope#2 from parent: region0
// CHECK-NEXT:   cir.break in region0: none
// CHECK:      cir.for#4 from parent: region0
// CHECK-NEXT:   cir.condition in region0: region1 after
// CHECK-NEXT:   cir.yield in region1: region2
// CHECK-NEXT:   cir.yield in region2: region0
// CHECK:      cir.scope#5 from parent: region0
// CHECK-NEXT:   cir.continue in region0: none
int loop_direct(int n) {
  int i = 0;
  while (1)
    break;
  for (;;)
    continue;
  return i;
}

// CHECK-LABEL: func @_Z12nested_breaki unmodeled=1
// CHECK:      cir.if#3 from parent: region0 after
// CHECK-NEXT:   cir.break in region0: none
int nested_break(int n) {
  int r = 0;
  for (int i = 0; i < n; ++i) {
    if (i == 3)
      break;
    r += i;
  }
  return r;
}

// A continue in a case leaves the switch and the rest of the loop body.
// CHECK-LABEL: func @_Z18continue_in_switchi unmodeled=1
// CHECK:      cir.case#5 from parent: region0 after
// CHECK-NEXT:   cir.continue in region0: none
int continue_in_switch(int n) {
  int r = 0;
  for (int i = 0; i < n; ++i) {
    switch (i) {
    case 1:
      continue;
    default:
      r += i;
    }
  }
  return r;
}

// Cases nested in a loop in another case: the dispatch enters the middle of
// a region, which the interfaces cannot say.
// CHECK-LABEL: func @_Z4duffPcPKci unmodeled=1
void duff(char *to, const char *from, int count) {
  int n = (count + 3) / 4;
  switch (count % 4) {
  case 0: do { *to++ = *from++;
  case 3:      *to++ = *from++;
  case 2:      *to++ = *from++;
  case 1:      *to++ = *from++;
          } while (--n > 0);
  }
}

// CHECK-LABEL: func @_Z9with_gotoi unmodeled=1
int with_goto(int x) {
  if (x)
    goto out;
  x = 3;
out:
  return x;
}

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: cir-opt %t.cir -o /dev/null

// A captured statement is emitted as its own function, which does not end in
// finishFunction. The address of a static local that is the statement of a
// nested `case` label still moves to the start of that function, and no
// marker attribute is left behind.

unsigned initv(unsigned x);

unsigned captured(unsigned k) {
  unsigned r = 1;
#pragma clang __debug captured
  {
    switch (k) {
    case 0: {
      r = 2;
      break;
    case 1:
      static unsigned s = initv(3);
      r += s;
    }
    }
  }
  return r;
}
// CHECK-NOT: cir.hoist_to_isolated_entry
// CHECK-LABEL: cir.func {{.*}} @__captured_stmt(
// CHECK-NEXT:    %[[S:.*]] = cir.get_global @_ZZ8capturedjE1s : !cir.ptr<!u32i>
// CHECK:         cir.case(equal, [#cir.int<1> : !u32i])
// CHECK:         cir.load align(4) %[[S]] : !cir.ptr<!u32i>, !u32i
// CHECK-NOT: cir.hoist_to_isolated_entry

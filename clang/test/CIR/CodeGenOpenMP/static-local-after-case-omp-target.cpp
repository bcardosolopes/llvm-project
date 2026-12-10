// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fopenmp -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fopenmp \
// RUN:   -fopenmp-targets=x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.host.cir
// RUN: FileCheck --input-file=%t.host.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fopenmp \
// RUN:   -fopenmp-is-target-device -fclangir -emit-cir %s -o %t.device.cir
// RUN: FileCheck --input-file=%t.device.cir %s --check-prefix=DEVICE

// A static local that is the statement of a nested `case` label has its
// address taken at the start of the entry block of the enclosing region that
// is isolated from above. In an `omp.target` region that is the region's own
// entry, not the function's: a value of the function cannot be used in it.
// A static of the same shape outside the region takes its address at the
// start of the function.

unsigned initv(unsigned x);

unsigned in_target(unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 0: {
    r = 2;
    break;
  case 1:
    static unsigned outer = initv(5);
    r += outer;
  }
  }
#pragma omp target map(tofrom: r)
  {
    switch (k) {
    case 0: {
      r = 2;
      break;
    case 1:
      static unsigned inner = 40u;
      inner += 1;
      r += inner;
    }
    }
  }
  return r;
}
// CHECK-LABEL: cir.func {{.*}} @_Z9in_targetj(
// CHECK-NEXT:    %[[OUTER:.*]] = cir.get_global @_ZZ9in_targetjE5outer : !cir.ptr<!u32i>
// CHECK:         cir.load align(4) %[[OUTER]] : !cir.ptr<!u32i>, !u32i
// CHECK:         omp.target
// CHECK-NEXT:      %[[INNER:.*]] = cir.get_global @_ZZ9in_targetjE5inner : !cir.ptr<!u32i>
// CHECK:           cir.case(equal, [#cir.int<1> : !u32i])
// CHECK:           cir.load align(4) %[[INNER]] : !cir.ptr<!u32i>, !u32i

// The device compile emits the target region as a captured statement.
// DEVICE-NOT: cir.hoist_to_isolated_entry
// DEVICE: cir.get_global @_ZZ9in_targetjE5inner
// DEVICE-NOT: cir.hoist_to_isolated_entry

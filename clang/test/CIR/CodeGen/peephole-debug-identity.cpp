// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -debug-info-kind=constructor -dwarf-version=5 \
// RUN:   -fclangir-debug-info-at-cirgen %s -o %t.g.cir
// RUN: cir-opt %t.cir -o %t.out.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir-structured-ipsccp{erase-dead-tails=true evaluate-casts=true},cir.func(cir-peephole),cir.func(cir-generic-canonicalize),cir-symbol-dce)'
// RUN: cir-opt %t.g.cir -o %t.g.out.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir-structured-ipsccp{erase-dead-tails=true evaluate-casts=true},cir.func(cir-peephole),cir.func(cir-generic-canonicalize),cir-symbol-dce)'
// RUN: FileCheck %s --input-file=%t.out.cir
// RUN: FileCheck %s --input-file=%t.g.out.cir
// RUN: FileCheck %s --input-file=%t.g.out.cir --check-prefix=DEBUG
//
// The structured pipeline makes the same code with and without -g. Once `small` is inlined, the region of `c && small(n)` holds the
// compare and, with -g, the debug value of the inlined parameter `n`.
// cir-peephole makes a select of it either way, and the select drops that
// debug value. The variables of `pick` keep theirs.

static inline bool small(unsigned long n) { return n < 23; }

unsigned long pick(bool c, unsigned long n, unsigned long a, unsigned long b) {
  return (c && small(n)) ? a : b;
}

// CHECK-LABEL: cir.func {{.*}}@_Z4pickbmmm(
// CHECK-NOT:     cir.ternary
// CHECK:         %[[LT:.*]] = cir.cmp(lt, %arg1, %{{.*}}) : !u64i, !cir.bool
// CHECK-NOT:     cir.ternary
// CHECK:         %[[AND:.*]] = cir.select if %arg0 then %[[LT]] else %{{.*}}
// CHECK-NOT:     cir.ternary
// CHECK:         %[[R:.*]] = cir.select if %[[AND]] then %arg2 else %arg3
// CHECK-NEXT:    cir.return %[[R]]

// DEBUG-LABEL: cir.func {{.*}}@_Z4pickbmmm(
// DEBUG-COUNT-4: cir.debug.value %arg
// DEBUG-NOT:     cir.debug.value
// DEBUG:         cir.return

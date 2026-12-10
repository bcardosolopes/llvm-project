// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -debug-info-kind=line-tables-only -dwarf-version=5 -gkey-instructions \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a drop-unused=true' \
// RUN:   --emit-bytecode -o %t.inlined.bc
// RUN: cir-opt %t.inlined.bc --mlir-print-debuginfo --mlir-print-local-scope \
// RUN:   | FileCheck %s --check-prefix=CIR
// RUN: cir-link %t.inlined.bc -o %t.linked.bc
// RUN: cir-translate --cir-to-llvmir %t.linked.bc -o - | FileCheck %s
//
// A compile's key instructions are a property of its module. cir-link moves
// them onto each function it defines and drops the module's, so the inline
// frame must carry them: once linked, the subprogram lowering makes for a
// callee that is gone comes from the frame, and the inlined instructions
// keep their atom groups.

#define AI __attribute__((always_inline)) inline

AI int addOne(int x) {
  if (x < 0)
    return 0;
  return x + 1;
}

int twice(int y) { return addOne(y) * 2; }

// CIR: #cir.inlined_function<@_Z6addOnei, {{.*}}, key_instructions = true>

// CHECK: !DILocation({{.*}}scope: ![[ADDONE:[0-9]+]], inlinedAt: {{.*}}atomGroup:
// CHECK: ![[ADDONE]] = distinct !DISubprogram(name: "addOne",{{.*}} keyInstructions: true)

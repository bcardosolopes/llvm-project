// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -debug-info-kind=line-tables-only -dwarf-version=5 -emit-cir %s \
// RUN:   -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a' \
// RUN:   --mlir-print-debuginfo --mlir-print-local-scope -o %t.out.cir
// RUN: FileCheck --input-file=%t.out.cir %s --check-prefix=CIR
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o - | FileCheck %s
//
// Inlined code keeps its callee's frame, as the flat-CIR inliner's does: each
// location becomes a call site whose callee frame names the callee in a
// #cir.inlined_function, and the module says it holds such frames, so
// lowering scopes them. The inlined instructions are in the callee's
// subprogram, inlined at the call.

#define AI __attribute__((always_inline)) inline

AI int addOne(int x) {
  if (x < 0)
    return 0;
  return x + 1;
}

int twice(int y) { return addOne(y) * 2; }

// CIR: module {{.*}}cir.inlined_frames
// CIR: loc(callsite(fused<#cir.inlined_function<@_Z6addOnei, {{.*}}>>[{{.*}}] at

// CHECK: define {{.*}} @_Z5twicei({{.*}} !dbg ![[TWICE:[0-9]+]]
// CHECK-NOT: call {{.*}}@_Z6addOnei
// CHECK: ret i32
// CHECK-DAG: ![[ADD:[0-9]+]] = distinct !DISubprogram(name: "addOne"
// CHECK-DAG: ![[TWICE]] = distinct !DISubprogram(name: "twice"
// CHECK-DAG: !DILocation(line: {{18|19}}, {{.*}}scope: ![[ADD]], inlinedAt: ![[AT:[0-9]+]])
// CHECK-DAG: ![[AT]] = !DILocation(line: 23, column: 27, scope: ![[TWICE]])

// The same policy in the compile's own ClangIR pipeline, from the command
// line.
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -debug-info-kind=line-tables-only -dwarf-version=5 -emit-llvm \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=slot-a %s -o - \
// RUN:   | FileCheck %s

// A fat object compiled with -fclangir-debug-info-at-cirgen carries the debug
// information classic CodeGen would emit for the unit. cir-link lowers the
// ClangIR without the AST into LLVM IR that carries it: the subprograms of
// the functions CIRGen made and of the global initialization functions the
// lowering preparation made, the variables in their lexical blocks, the
// string literal's variable, and the enumeration in the compile unit's
// list. The IR verifies.
//
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-debug-info-at-cirgen -O0 -g \
// RUN:     -c %s -o %t.o
// RUN: cir-link -cir-record-layout-facts-check=off %t.o \
// RUN:     --compile-unit-per-input --emit-llvm --emit-llvm-text -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -O0 -emit-obj %t.ll \
// RUN:     -o /dev/null 2>&1 | FileCheck --allow-empty %s --check-prefix=VALID

// CHECK: define internal void @__cxx_global_var_init() {{.*}}!dbg ![[INIT:[0-9]+]] {
// CHECK: define internal void @__captured_stmt(ptr noundef %0) {{.*}}!dbg ![[CAPTURED:[0-9]+]] {
// CHECK: define dso_local {{.*}}@_Z3runR5Shape5Color({{.*}}!dbg ![[FN:[0-9]+]] {

// CHECK-DAG: !DICompileUnit({{.*}}enums: ![[ENUMS:[0-9]+]],
// CHECK-DAG: ![[ENUMS]] = !{![[COLOR:[0-9]+]]}
// CHECK-DAG: ![[COLOR]] = !DICompositeType(tag: DW_TAG_enumeration_type, name: "Color",
// CHECK-DAG: !DIGlobalVariable(name: "global_shape", {{.*}}line: 45,
// CHECK-DAG: !DIGlobalVariable(scope: null, {{.*}}line: 47, {{.*}}isLocal: true, isDefinition: true)
// CHECK-DAG: ![[INIT]] = distinct !DISubprogram(name: "__cxx_global_var_init", {{.*}}flags: DIFlagArtificial, spFlags: DISPFlagLocalToUnit | DISPFlagDefinition,
// CHECK-DAG: ![[FN]] = distinct !DISubprogram(name: "run", linkageName: "_Z3runR5Shape5Color", {{.*}}line: 49,
// CHECK-DAG: !DILocalVariable(name: "s", arg: 1, scope: ![[FN]],
// CHECK-DAG: !DILocalVariable(name: "c", arg: 2, scope: ![[FN]], {{.*}}type: ![[COLOR]])
// CHECK-DAG: !DILocalVariable(name: "result", scope: ![[FN]],
// CHECK-DAG: ![[CAPTURED]] = distinct !DISubprogram(name: "__captured_stmt", {{.*}}flags: DIFlagArtificial | DIFlagPrototyped,
// CHECK-DAG: !DILocalVariable(name: "__context", arg: 1, scope: ![[CAPTURED]], {{.*}}flags: DIFlagArtificial)
// CHECK-DAG: !DILocalVariable(name: "inner", scope: ![[BLOCK:[0-9]+]],
// CHECK-DAG: ![[BLOCK]] = distinct !DILexicalBlock(scope: ![[CAPTURED]],

// VALID-NOT: invalid debug info

enum Color { Red, Green };
struct Shape {
  int sides;
  Shape();
  virtual int area() { return sides; }
};
Shape global_shape;

const char *name() { return "hi"; }

int run(Shape &s, Color c) {
  int result = s.area();
  switch (c) {
  case Green:
    result += 1;
    break;
  default:
    break;
  }
  #pragma clang __debug captured
  {
    int inner = result;
    result = inner * 2;
  }
  return result;
}

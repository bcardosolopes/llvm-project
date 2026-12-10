// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen -debug-info-kind=limited -emit-llvm \
// RUN:   %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - | FileCheck %s

// With -fclangir-debug-info-at-cirgen, the compile unit's imports come from
// CIRGen. The lowering's own collection of the using-declarations in function
// bodies, which reaches the namespace-level ones through the dynamic
// initializer, does not add them again: each import is listed once, as in
// classic CodeGen.

int compute(int);
namespace n1 { int x = 1; }
using n1::x;
namespace n2 { int y = 2; }
using namespace n2;
namespace al = n2;
int dyn = compute(3);
int use() { return dyn + x + y; }

// CHECK: !DICompileUnit({{.*}}imports: ![[IMPORTS:[0-9]+]]
// CHECK: ![[IMPORTS]] = !{![[I1:[0-9]+]], ![[I2:[0-9]+]], ![[I3:[0-9]+]]}
// CHECK-DAG: ![[I1]] = !DIImportedEntity(tag: DW_TAG_imported_declaration, {{.*}}line: 15)
// CHECK-DAG: ![[I2]] = !DIImportedEntity(tag: DW_TAG_imported_module, {{.*}}line: 17)
// CHECK-DAG: ![[I3]] = !DIImportedEntity(tag: DW_TAG_imported_declaration, name: "al", {{.*}}line: 18)

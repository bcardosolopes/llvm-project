// RUN: %clang_cc1 -triple x86_64-unknown-linux -std=c++17 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen -debug-info-kind=limited -emit-llvm \
// RUN:   %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux -std=c++17 \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - | FileCheck %s

// With -fclangir-debug-info-at-cirgen and without fat objects, the object's
// own lowering takes the compile unit CIRGen described, with its lists: the
// imported entities and the enumeration types, as classic CodeGen emits
// them.

namespace ns {
int v;
}
using namespace ns;
namespace alias = ns;

enum Flags { FLAG_A = 1, FLAG_B = 2 };
Flags flags = FLAG_A;

int use() { return v; }

// CHECK-DAG: !DICompileUnit({{.*}}enums: ![[ENUMS:[0-9]+]]{{.*}}imports: ![[IMPORTS:[0-9]+]]
// CHECK-DAG: ![[ENUMS]] = !{![[FLAGS:[0-9]+]]}
// CHECK-DAG: ![[FLAGS]] = !DICompositeType(tag: DW_TAG_enumeration_type, name: "Flags"
// CHECK-DAG: !DIEnumerator(name: "FLAG_A", value: 1
// CHECK-DAG: !DIImportedEntity(tag: DW_TAG_imported_module, {{.*}}entity: ![[NS:[0-9]+]]
// CHECK-DAG: !DIImportedEntity(tag: DW_TAG_imported_declaration, name: "alias", {{.*}}entity: ![[NS]]
// CHECK-DAG: ![[NS]] = !DINamespace(name: "ns"

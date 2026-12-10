// RUN: %clang -target aarch64-none-linux-android21 -fclangir -O0 -g -S \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=CLASSIC
// RUN: %clang -target aarch64-none-linux-android21 -fclangir -O0 -g -S \
// RUN:   -emit-llvm -mllvm -cir-classic-debug-types %s -o - \
// RUN:   | FileCheck %s --check-prefix=CLASSIC
// RUN: %clang -target aarch64-none-linux-android21 -O0 -g -S -emit-llvm %s \
// RUN:   -o - | FileCheck %s --check-prefix=CLASSIC

// A global whose type is a pointer to a typedef of a record. The repair
// after translation that names the typedef used the whole pointer type as
// the typedef's base, so the global read as a pointer to a typedef of a
// pointer, and the record was a bare forward declaration. With
// -cir-classic-debug-types the typedef's base is the record, described as
// classic clang describes it (identifier, file, line), and a record's
// forward declaration is uniqued, so the parameter's typedef shares it.
// Without the option, CIRGen describes the debug information with classic
// CodeGen's builder, and the lowering takes it, with the same result.

// CLASSIC: !DIGlobalVariable(name: "head", {{.*}}type: ![[PTR:[0-9]+]]
// CLASSIC: ![[PTR]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[TD:[0-9]+]]
// CLASSIC: ![[TD]] = !DIDerivedType(tag: DW_TAG_typedef, name: "Node", {{.*}}baseType: ![[REC:[0-9]+]])
// CLASSIC: ![[REC]] = !DICompositeType(tag: DW_TAG_structure_type, name: "node", {{.*}}flags: DIFlagFwdDecl | DIFlagNonTrivial, identifier: "_ZTS4node")
// CLASSIC-NOT: distinct !DICompositeType(tag: DW_TAG_structure_type, name: "node"

typedef struct node Node;
Node *head;
int count(Node *n) { return n == head; }

// RUN: %clang_cc1 -fclangir -mllvm -clangir-debug-info-from-allocas -triple x86_64-unknown-linux -emit-llvm -debug-info-kind=limited -o - %s | FileCheck %s
// RUN: %clang_cc1 -fclangir -mllvm -clangir-debug-info-from-allocas -triple x86_64-unknown-linux -emit-llvm -debug-info-kind=limited -o - %s | llvm-as -o /dev/null
// RUN: %clang_cc1 -fclangir -triple x86_64-unknown-linux -emit-llvm -debug-info-kind=limited -o - %s | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang_cc1 -triple x86_64-unknown-linux -emit-llvm -debug-info-kind=limited -o - %s | FileCheck %s --check-prefix=DEFAULT

// Verify that enum types are emitted as retained types on the compile unit
// when only their constants are referenced (not the enum type itself).
// This matches OGCG behavior where DW_TAG_enumeration_type is created
// whenever an EnumConstantDecl is referenced, even if the enum type
// never appears as a variable type.
//
// With -clangir-debug-info-from-allocas the object's lowering builds this
// debug information and lists the enum as a retained type. Without it CIRGen
// describes it with classic CodeGen's builder, which lists it in the compile
// unit's enums.

enum Flags { FLAG_A = 0x1, FLAG_B = 0x2, FLAG_C = 0x4 };

int check_flag(int val) {
  return val & FLAG_B;
}

// The compile unit should have retained types containing the enum.
// CHECK: !DICompileUnit({{.*}}retainedTypes: ![[RETAINED:[0-9]+]]

// CHECK: !DICompositeType(tag: DW_TAG_enumeration_type, name: "Flags", file: ![[FILE:[0-9]+]], line: {{[0-9]+}}, baseType: ![[BASE:[0-9]+]], size: 32, elements: ![[ELEMS:[0-9]+]])
// CHECK: !DIEnumerator(name: "FLAG_A", value: 1)
// CHECK: !DIEnumerator(name: "FLAG_B", value: 2)
// CHECK: !DIEnumerator(name: "FLAG_C", value: 4)

// DEFAULT: !DICompileUnit({{.*}}enums: ![[ENUMS:[0-9]+]]
// DEFAULT: ![[ENUMS]] = !{![[FLAGS:[0-9]+]]}
// DEFAULT: ![[FLAGS]] = !DICompositeType(tag: DW_TAG_enumeration_type, name: "Flags"
// DEFAULT: !DIEnumerator(name: "FLAG_A", value: 1)
// DEFAULT: !DIEnumerator(name: "FLAG_B", value: 2)
// DEFAULT: !DIEnumerator(name: "FLAG_C", value: 4)

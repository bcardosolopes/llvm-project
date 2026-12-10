// RUN: %clang_cc1 -triple aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ABS
// RUN: %clang_cc1 -triple aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -fexperimental-relative-c++-abi-vtables -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,REL
// RUN: %clang_cc1 -triple aarch64-linux-android -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -triple x86_64-windows-msvc -fmark-polymorphic-typeid \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=OFF
// ClangIR marks them too (more in clang/test/CIR/CodeGen/typeid-marked.cpp):
// RUN: %if cir-support %{ %clang_cc1 -triple aarch64-linux-android -fclangir \
// RUN:   -fmark-polymorphic-typeid -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=CIR %}

// -fmark-polymorphic-typeid emits the RTTI read of a typeid of a polymorphic
// object as llvm.typeid.load, naming the operand's static type, and records in
// a module flag that the module does so.

namespace std { class type_info; }

struct A { virtual ~A(); };
namespace { struct Local { virtual ~Local() {} }; }

// CHECK-LABEL: define {{.*}} @_Z9dynamicOfP1A(
// ABS:         call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 false)
// REL:         call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 true)
// CHECK-NOT:   load ptr, ptr %{{.*}}, align 8
// CHECK:       ret ptr
const std::type_info &dynamicOf(A *a) { return typeid(*a); }

// A type with internal linkage is named by its mangled type name too.
// CHECK-LABEL: define {{.*}} @_Z14dynamicOfLocalPv(
// CHECK:       call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTSN12_GLOBAL__N_15LocalE", i1 {{false|true}})
const std::type_info &dynamicOfLocal(void *p) {
  return typeid(*static_cast<Local *>(p));
}

// A typeid of a type reads no vtable.
// CHECK-LABEL: define {{.*}} @_Z8staticOfv(
// CHECK-NOT:   llvm.typeid.load
// CHECK:       ret ptr @_ZTI1A
const std::type_info &staticOf() { return typeid(A); }

// CHECK: !{i32 8, !"Polymorphic Typeid Marked", i32 1}

// CIR: call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 false)
// CIR: call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTSN12_GLOBAL__N_15LocalE", i1 false)
// CIR-NOT: call ptr @llvm.typeid.load
// CIR: !{i32 8, !"Polymorphic Typeid Marked", i32 1}

// OFF-NOT: llvm.typeid.load
// OFF-NOT: Polymorphic Typeid Marked

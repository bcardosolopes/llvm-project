// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -fclangir -mllvm -clangir-debug-info-from-allocas \
// RUN:   -emit-llvm -std=gnu++20 -debug-info-kind=limited %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -fclangir -emit-llvm \
// RUN:   -std=gnu++20 -debug-info-kind=limited %s -o %t.default.ll
// RUN: FileCheck --input-file=%t.default.ll %s --check-prefix=DEFAULT
// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -emit-llvm -std=gnu++20 \
// RUN:   -debug-info-kind=limited %s -o %t.classic.ll
// RUN: FileCheck --input-file=%t.classic.ll %s --check-prefix=DEFAULT
// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -fclangir -emit-obj \
// RUN:   -std=gnu++20 -debug-info-kind=limited %s -o /dev/null
//
// Verify that debug info for function pointer members in classes with base
// classes produces correct DISubroutineType entries (no null parameter types).
// CIR's lowered struct includes base subobject members that don't appear in
// RecordDecl::fields(), so the DI member matching must account for the offset
// difference. That matching serves -clangir-debug-info-from-allocas and the
// fat objects whose ClangIR records the lowering's debug information.

typedef const struct __OrbType *OrbTypeRef;
typedef const struct __OrbDictionary *OrbDictionaryRef;
typedef int EventType;

typedef void (*TraceHandler)(
    OrbTypeRef ctx, EventType type,
    long long start, long long end, OrbDictionaryRef dict);

struct Base {
  virtual ~Base();
  int base_field;
};

struct Derived : Base {
  OrbTypeRef context;
  TraceHandler traceHandler;
};

void f(Derived *s) {
  s->traceHandler(s->context, 0, 0, 0, 0);
}

// Verify the Derived struct has correct field names and types.
// CHECK: !DICompositeType(tag: DW_TAG_structure_type, name: "Derived",
// CHECK-SAME: elements: ![[ELEMS:[0-9]+]])
// CHECK: ![[ELEMS]] = !{![[CTX:[0-9]+]], ![[TH:[0-9]+]]}
// CHECK: ![[CTX]] = !DIDerivedType(tag: DW_TAG_member, name: "context",
// CHECK: ![[TH]] = !DIDerivedType(tag: DW_TAG_member, name: "traceHandler",
// CHECK-SAME: baseType: ![[TH_TYPEDEF:[0-9]+]]
// CHECK: ![[TH_TYPEDEF]] = !DIDerivedType(tag: DW_TAG_typedef, name: "TraceHandler",
// CHECK-SAME: baseType: ![[TH_PTR:[0-9]+]]
// CHECK: ![[TH_PTR]] = !DIDerivedType(tag: DW_TAG_pointer_type,
// CHECK-SAME: baseType: ![[TH_SUBR:[0-9]+]]

// The TraceHandler subroutine type: void(OrbTypeRef, EventType, long long,
// long long, OrbDictionaryRef) — all 5 param types must be non-null.
// CHECK: ![[TH_SUBR]] = !DISubroutineType(types: ![[TH_TYPES:[0-9]+]])
// CHECK: ![[TH_TYPES]] = !{null, !{{[0-9]+}}, !{{[0-9]+}}, !{{[0-9]+}}, !{{[0-9]+}}, !{{[0-9]+}}}

// Without that option, CIRGen describes the types with classic CodeGen's
// builder, which declares `Derived` only: its vtable is not in this unit.
// DEFAULT-NOT: "TraceHandler"
// DEFAULT: !DICompositeType(tag: DW_TAG_structure_type, name: "Derived", {{.*}}flags: DIFlagFwdDecl | DIFlagNonTrivial, identifier: "_ZTS7Derived")
// DEFAULT-NOT: "TraceHandler"

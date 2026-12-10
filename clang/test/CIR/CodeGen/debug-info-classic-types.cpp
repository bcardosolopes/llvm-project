// RUN: %clang_cc1 -std=c++17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-classic-debug-types -emit-llvm -O2 \
// RUN:   -debug-info-kind=constructor -dwarf-version=5 %s -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-classic-debug-types -emit-llvm -O0 \
// RUN:   -debug-info-kind=constructor -dwarf-version=5 %s -o - \
// RUN:   | FileCheck %s --check-prefix=TPARAM \
// RUN:       --implicit-check-not=@_ZN4scanL7localFnEv

// With -fclangir-classic-debug-types, the record types in the debug info come
// from CGDebugInfo, so they carry the members, template parameters and
// identifiers that classic CodeGen gives them, and they are complete in the
// compile units where classic CodeGen makes them complete.

namespace scan {
struct Auto {};
template <typename T, typename A> struct Indexer {
  static volatile unsigned s_index;
  A m_action;
};
template <typename T, typename A>
volatile unsigned Indexer<T, A>::s_index = 0xffffffff;

struct Holder {
  int *p;
  int x;
};

template <typename T> unsigned getIndex() {
  Indexer<T, Auto> temp;
  return temp.s_index;
}

// Constructor homing: complete here, where its constructor is defined.
struct Homed {
  Homed();
  int h;
};
Homed::Homed() : h(1) {}

// Constructor homing: its constructor is defined elsewhere.
struct HomedElsewhere {
  HomedElsewhere();
  int e;
};

// Complete here, where its vtable is emitted.
struct Dynamic {
  virtual ~Dynamic();
  int d;
};
Dynamic::~Dynamic() {}

// Its vtable is emitted elsewhere.
struct DynamicElsewhere {
  virtual ~DynamicElsewhere();
  int de;
};

// Template arguments that name functions.
struct WithMethod {
  void method();
};
template <void (WithMethod::*)()> struct MethodTag {};
static void localFn() {}
template <void (*)()> struct FnTag {};
MethodTag<&WithMethod::method> methodTag;
FnTag<&localFn> fnTag;

// Two instantiations give two classes named Impl at the same line. The
// field that holds each one tells them apart.
template <typename T> struct Vec {
  struct Impl {
    T *begin;
    T *end;
  };
  Impl impl;
};
} // namespace scan

unsigned f(scan::HomedElsewhere *he, scan::DynamicElsewhere *de,
           scan::Vec<int> *vi, scan::Vec<double> *vd) {
  return scan::getIndex<scan::Holder>() + he->e + de->de +
         (vi->impl.end - vi->impl.begin) + (vd->impl.end - vd->impl.begin);
}

void *fnTagAddr() { return &scan::fnTag; }

// The definition of the static data member refers to its declaration in the
// class.
// CHECK-DAG: distinct !DIGlobalVariable(name: "s_index", {{.*}}declaration: ![[DECL:[0-9]+]]
// CHECK-DAG: ![[DECL]] = !DIDerivedType(tag: DW_TAG_variable, name: "s_index", scope: ![[INDEXER:[0-9]+]],{{.*}} flags: DIFlagStaticMember)

// The class has its static data member and its field, its two template
// parameters, and the identifier classic CodeGen gives it.
// CHECK-DAG: ![[INDEXER]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "Indexer<scan::Holder, scan::Auto>", {{.*}}elements: ![[IELTS:[0-9]+]], templateParams: ![[ITPARAMS:[0-9]+]], identifier: "_ZTSN4scan7IndexerINS_6HolderENS_4AutoEEE")
// CHECK-DAG: ![[IELTS]] = !{![[DECL]], ![[ACTION:[0-9]+]]}
// CHECK-DAG: ![[ACTION]] = !DIDerivedType(tag: DW_TAG_member, name: "m_action", scope: ![[INDEXER]], {{.*}}baseType: ![[AUTO:[0-9]+]], size: 8)
// CHECK-DAG: ![[AUTO]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "Auto", {{.*}}identifier: "_ZTSN4scan4AutoE")
// CHECK-DAG: ![[ITPARAMS]] = !{![[T:[0-9]+]], ![[A:[0-9]+]]}
// CHECK-DAG: ![[T]] = !DITemplateTypeParameter(name: "T", type: ![[HOLDER:[0-9]+]])

// A record named only as a template argument is a declaration, since nothing
// here requires it to be complete.
// CHECK-DAG: ![[HOLDER]] = !DICompositeType(tag: DW_TAG_structure_type, name: "Holder", {{.*}}flags: DIFlagFwdDecl, identifier: "_ZTSN4scan6HolderE")
// CHECK-DAG: ![[A]] = !DITemplateTypeParameter(name: "A", type: ![[AUTO]])

// The vtable symbol and the class whose vtable is emitted here.
// CHECK-DAG: !DIGlobalVariable(name: "_vtable$", linkageName: "_ZTVN4scan7DynamicE", {{.*}}declaration: ![[VTDECL:[0-9]+]]
// CHECK-DAG: ![[VTDECL]] = !DIDerivedType(tag: DW_TAG_variable, name: "_vtable$", scope: ![[DYNAMIC:[0-9]+]],
// CHECK-DAG: ![[DYNAMIC]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "Dynamic", {{.*}}elements: !{{[0-9]+}}, vtableHolder: ![[DYNAMIC]])

// The constructor's definition refers to its declaration in the class, which
// is complete here.
// CHECK-DAG: distinct !DISubprogram(name: "Homed", linkageName: "_ZN4scan5HomedC2Ev", {{.*}}declaration: ![[CTORDECL:[0-9]+]]
// CHECK-DAG: ![[CTORDECL]] = !DISubprogram(name: "Homed", {{.*}}scope: ![[HOMED:[0-9]+]],
// CHECK-DAG: ![[HOMED]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "Homed", {{.*}}elements: {{.*}}identifier: "_ZTSN4scan5HomedE")

// The classes homed in other compile units are declarations.
// CHECK-DAG: !DICompositeType(tag: DW_TAG_structure_type, name: "HomedElsewhere", {{.*}}flags: DIFlagFwdDecl{{.*}}, identifier: "_ZTSN4scan14HomedElsewhereE")
// CHECK-DAG: !DICompositeType(tag: DW_TAG_structure_type, name: "DynamicElsewhere", {{.*}}flags: DIFlagFwdDecl{{.*}}, identifier: "_ZTSN4scan16DynamicElsewhereE")

// A template argument that names a function through a constant names the
// function in this module. A function local to this translation unit that
// this module does not define gets no declaration, so the template argument
// has no value.
// TPARAM-DAG: declare void @_ZN4scan10WithMethod6methodEv(ptr)
// TPARAM-DAG: !DITemplateValueParameter(type: !{{[0-9]+}}, value: { i64, i64 } { i64 ptrtoint (ptr @_ZN4scan10WithMethod6methodEv to i64), i64 0 })
// TPARAM-DAG: !DITemplateValueParameter(type: !{{[0-9]+}}, value: null)

// Each Impl has the members of its own instantiation.
// CHECK-DAG: ![[IMPLI:[0-9]+]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "Impl", {{.*}}elements: ![[IMPLIELTS:[0-9]+]], identifier: "_ZTSN4scan3VecIiE4ImplE")
// CHECK-DAG: ![[IMPLIELTS]] = !{![[IBEGIN:[0-9]+]], ![[IEND:[0-9]+]]}
// CHECK-DAG: ![[IBEGIN]] = !DIDerivedType(tag: DW_TAG_member, name: "begin", scope: ![[IMPLI]], {{.*}}baseType: ![[INTPTR:[0-9]+]], size: 64)
// CHECK-DAG: ![[INTPTR]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[INT:[0-9]+]], size: 64)
// CHECK-DAG: ![[INT]] = !DIBasicType(name: "int",
// CHECK-DAG: ![[IMPLD:[0-9]+]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "Impl", {{.*}}elements: ![[IMPLDELTS:[0-9]+]], identifier: "_ZTSN4scan3VecIdE4ImplE")
// CHECK-DAG: ![[IMPLDELTS]] = !{![[DBEGIN:[0-9]+]], ![[DEND:[0-9]+]]}
// CHECK-DAG: ![[DBEGIN]] = !DIDerivedType(tag: DW_TAG_member, name: "begin", scope: ![[IMPLD]], {{.*}}baseType: ![[DBLPTR:[0-9]+]], size: 64)
// CHECK-DAG: ![[DBLPTR]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[DBL:[0-9]+]], size: 64)
// CHECK-DAG: ![[DBL]] = !DIBasicType(name: "double",

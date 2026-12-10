// RUN: %clang_cc1 -std=c++17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-classic-debug-types -emit-llvm -O2 \
// RUN:   -debug-info-kind=constructor -dwarf-version=5 %s -o - | FileCheck %s

// A member variable template of a class template, defined outside the class,
// is instantiated with its template arguments as written. With
// -fclangir-classic-debug-types, the walk that collects the records of the
// translation unit reaches that implicit instantiation and still finds the
// record type of its value.

struct Value {
  int *p;
  long n;
};

template <class T> struct Holder {
  template <class U> static const Value v;
};
template <class T> template <class U> const Value Holder<T>::v = {nullptr, 1};

long use() { return Holder<int>::v<char>.n + Holder<long>::v<short>.n; }

// CHECK-DAG: !DICompositeType(tag: DW_TAG_structure_type, name: "Value", {{.*}}elements: ![[ELTS:[0-9]+]], identifier: "_ZTS5Value")
// CHECK-DAG: ![[ELTS]] = !{![[P:[0-9]+]], ![[N:[0-9]+]]}
// CHECK-DAG: ![[P]] = !DIDerivedType(tag: DW_TAG_member, name: "p",
// CHECK-DAG: ![[N]] = !DIDerivedType(tag: DW_TAG_member, name: "n",

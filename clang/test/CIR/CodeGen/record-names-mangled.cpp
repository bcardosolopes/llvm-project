// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android -fclangir \
// RUN:   -emit-cir -mllvm -cir-record-names-mangled %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: cir-opt %t.cir -emit-bytecode -o %t.bc
// RUN: cir-opt %t.bc -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android -fclangir \
// RUN:   -emit-llvm -mllvm -cir-record-names-mangled %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM

// With -cir-record-names-mangled, a record's name is its mangled name, and
// `mangled` without a string says so: the record carries one identity
// string. Scopes and `.base` are as with -cir-record-mangled-names alone.
// The LLVM struct types take the demangled names, which is what LLVM shows
// people (coroutine frames' debug info is built from them).

namespace std {
inline namespace __ndk2 {
template <class T> struct allocator {};
template <class T, class A = allocator<T>> struct vector {
  T *b, *e, *c;
  unsigned long size() const { return e - b; }
};
} // namespace __ndk2
} // namespace std

namespace ns {
struct Foo {
  int a;
  struct {
    int b;
  } u;
};
} // namespace ns
namespace {
struct Hidden {
  long x;
};
} // namespace
Hidden *gh;
static struct {
  int z;
} uv;
inline int f() {
  struct S {
    int a;
  };
  static S s;
  return s.a;
}
template <class T> struct W {
  T t;
};
struct B {
  B();
  int q;
  char c;
};
struct D : B {
  char k;
};

int use(ns::Foo *p, W<int> *w, D *d, std::vector<int> *v) {
  return gh->x + w->t + f() + uv.z + d->k + (int)v->size() + p->u.b + p->a;
}

// CHECK-DAG: !cir.record<struct "N2ns3FooE" mangled {
// CHECK-DAG: !cir.record<struct "N2ns3FooUt_E" mangled {
// CHECK-DAG: !cir.record<struct "N12_GLOBAL__N_16HiddenE" mangled local {
// CHECK-DAG: !cir.record<struct "3$_0" mangled local {
// CHECK-DAG: !cir.record<struct "Z1fvE1S" mangled {
// CHECK-DAG: !cir.record<struct "1WIiE" mangled {
// CHECK-DAG: !cir.record<struct "1B.base" mangled packed {
// CHECK-DAG: !cir.record<struct "1D" mangled padded {
// CHECK-DAG: !cir.record<struct "NSt6__ndk26vectorIiNS_9allocatorIiEEEE" mangled {

// LLVM-DAG: %"struct.ns::Foo" = type { i32, %"struct.ns::Foo::'unnamed'" }
// LLVM-DAG: %"struct.(anonymous namespace)::Hidden" = type { i64 }
// LLVM-DAG: %"struct.f()::S" = type { i32 }
// LLVM-DAG: %"struct.W<int>" = type { i32 }
// LLVM-DAG: %struct.B.base = type <{ i32, i8 }>
// LLVM-DAG: %"struct.std::__ndk2::vector<int, std::__ndk2::allocator<int>>" = type { ptr, ptr, ptr }

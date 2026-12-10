// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=off -emit-cir -clangir-disable-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=off -emit-cir %s -o %t.on.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -emit-cir %s -o %t.off.cir
// RUN: diff %t.on.cir %t.off.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=off -emit-llvm %s -o %t.on.ll
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -emit-llvm %s -o %t.off.ll
// RUN: diff %t.on.ll %t.off.ll
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=error -mllvm -cir-object-lifetime-check-each -emit-llvm %s -o /dev/null

// Under -cir-object-ops, CIRGen wraps each compiler-managed destruction in a
// cir.obj.destroy and each complete-object constructor call in a cir.obj.init;
// both name the object and its type's ownership class. The CIR pipeline
// expands the operations back, so the output is byte-identical, and every
// slot below passes the lifetime check after every pass.

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class C, class Tr = char_traits<C>, class A = allocator<C>>
struct basic_string {
  basic_string();
  basic_string(const char *);
  basic_string(const basic_string &);
  ~basic_string();
};
using string = basic_string<char>;
template <class T> struct shared_ptr {
  shared_ptr();
  shared_ptr(const shared_ptr &);
  ~shared_ptr();
};
template <class T> struct default_delete {};
template <class T, class D = default_delete<T>> struct unique_ptr {
  unique_ptr();
  unique_ptr(unique_ptr &&);
  ~unique_ptr();
};
} // namespace std

struct Custom {
  Custom();
  Custom(int);
  Custom(const Custom &);
  Custom(Custom &&);
  ~Custom();
};
// Only implicit special members over value parts: a value.
struct Named {
  std::string name;
  int id;
};
struct Owner {
  std::unique_ptr<int> p;
};

void use(const Custom &);
void take(const Named &);
void touch();

// CHECK-LABEL: cir.func{{.*}} @_Z7classesv()
// CHECK-DAG: cir.obj.destroy %{{.*}} : !cir.ptr<!rec_Owner> class(move_only)
// CHECK-DAG: cir.obj.destroy %{{.*}} : !cir.ptr<!rec_std3A3Ashared_ptr3Cint3E> class(refcounted) dtor(@_ZNSt10shared_ptrIiED1Ev)
// CHECK-DAG: cir.obj.destroy %{{.*}} : !cir.ptr<!rec_Named> class(value) dtor(@_ZN5NamedD1Ev)
// CHECK-DAG: cir.obj.destroy %{{.*}} : !cir.ptr<!rec_std3A3Abasic_string{{.*}}> class(value) dtor(@_ZNSsD1Ev)
// CHECK-DAG: cir.obj.destroy %{{.*}} : !cir.ptr<!rec_Custom> class(custom) dtor(@_ZN6CustomD1Ev)
// CHECK: cir.return
void classes() {
  Custom c;
  std::string s("x");
  Named n;
  std::shared_ptr<int> sp;
  Owner o;
}

// The exception path has its own operation, marked `eh`.
// CHECK-LABEL: cir.func{{.*}} @_Z10exceptionsv()
// CHECK: cir.cleanup.scope {
// CHECK: } cleanup {
// CHECK:   cir.obj.destroy %[[C:.*]] : !cir.ptr<!rec_Custom> class(custom) dtor(@_ZN6CustomD1Ev) eh {
// CHECK:     cir.call @_ZN6CustomD1Ev(%[[C]])
// CHECK:     cir.yield
// CHECK:   }
// CHECK: }
// CHECK: cir.obj.destroy %[[C]] : !cir.ptr<!rec_Custom> class(custom) dtor(@_ZN6CustomD1Ev) {
void exceptions() {
  Custom c;
  touch();
}

// A temporary.
// CHECK-LABEL: cir.func{{.*}} @_Z9temporaryv()
// CHECK: cir.obj.destroy %{{.*}} : !cir.ptr<!rec_Custom> class(custom) dtor(@_ZN6CustomD1Ev)
void temporary() { use(Custom()); }

// A named return value is destroyed only when the return did not happen.
// CHECK-LABEL: cir.func{{.*}} @_Z4nrvob(
// CHECK: cir.if %{{.*}} {
// CHECK:   cir.obj.destroy %{{.*}} : !cir.ptr<!rec_Custom> class(custom) dtor(@_ZN6CustomD1Ev) {
Custom nrvo(bool b) {
  Custom r;
  if (b)
    touch();
  return r;
}

// An array: the body is the element loop.
// CHECK-LABEL: cir.func{{.*}} @_Z5arrayv()
// CHECK: cir.obj.destroy %{{.*}} : !cir.ptr<!cir.array<!rec_Custom x 2>> class(custom) array {
void array() { Custom a[2]; }

// Constructions: the kind, the source of a copy or a move, and the
// constructor. A trivial default constructor emits nothing to wrap.
// CHECK-LABEL: cir.func{{.*}} @_Z13constructionsi(
// CHECK: cir.obj.init %[[A:.*]] : !cir.ptr<!rec_Custom> class(custom) kind(default) ctor(@_ZN6CustomC1Ev) {
// CHECK-NEXT: cir.call @_ZN6CustomC1Ev(%[[A]])
// CHECK-NEXT: cir.yield
// CHECK: cir.obj.init %[[B:.*]] : !cir.ptr<!rec_Custom> class(custom) kind(copy) from(%[[A]] : !cir.ptr<!rec_Custom>) ctor(@_ZN6CustomC1ERKS_) {
// CHECK: cir.obj.init %{{.*}} : !cir.ptr<!rec_Custom> class(custom) kind(move) from(%[[B]] : !cir.ptr<!rec_Custom>) ctor(@_ZN6CustomC1EOS_) {
// CHECK: cir.obj.init %{{.*}} : !cir.ptr<!rec_Custom> class(custom) kind(other) ctor(@_ZN6CustomC1Ei) {
void constructions(int k) {
  Custom a;
  Custom b(a);
  Custom c(static_cast<Custom &&>(b));
  Custom d(k);
}

// Without the copy, the code between it and its destructor runs with one
// owner fewer. cir-refcount-opt keeps the copy when a call there can reach an
// owner observer (`use_count`, `unique`, `HasOneRef`, ...), and also when the
// call reaches code the pass cannot see: a virtual call, in either vtable
// layout, a call through a function pointer, or a declared function. The
// source being private does not help: the count can be read through another
// owner of the same object. A call to a defined function that observes
// nothing does not keep the copy.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -fexperimental-relative-c++-abi-vtables -emit-cir %s -o %t.rel.cir
// RUN: FileCheck --input-file=%t.rel.cir %s

namespace std {
inline namespace __1 {
template <class T> class shared_ptr {
  T *__ptr_;
  long *__cntrl_;

public:
  shared_ptr() noexcept : __ptr_(nullptr), __cntrl_(nullptr) {}
  shared_ptr(const shared_ptr &o) noexcept
      : __ptr_(o.__ptr_), __cntrl_(o.__cntrl_) {
    if (__cntrl_)
      ++*__cntrl_;
  }
  shared_ptr(shared_ptr &&o) noexcept : __ptr_(o.__ptr_), __cntrl_(o.__cntrl_) {
    o.__ptr_ = nullptr;
    o.__cntrl_ = nullptr;
  }
  ~shared_ptr();
  long use_count() const noexcept { return __cntrl_ ? *__cntrl_ : 0; }
  T *operator->() const noexcept { return __ptr_; }
};
} // namespace __1
} // namespace std

struct Obj {
  int v;
};
std::shared_ptr<Obj> g;
std::shared_ptr<Obj> make();

__attribute__((noinline)) int observeDefined() { return (int)g.use_count(); }
__attribute__((noinline)) int quietDefined() { return 3; }
int unknownDeclared();
struct Base {
  virtual int check();
};
using Fn = int (*)();

// CHECK-LABEL: cir.func {{.*}}@_Z14observedDirectv(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int observedDirect() {
  std::shared_ptr<Obj> local = make();
  std::shared_ptr<Obj> c = local;
  int r = observeDefined();
  return c->v + r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z12declaredCallv(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int declaredCall() {
  std::shared_ptr<Obj> local = make();
  std::shared_ptr<Obj> c = local;
  int r = unknownDeclared();
  return c->v + r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z11virtualCallP4Base(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int virtualCall(Base *b) {
  std::shared_ptr<Obj> local = make();
  std::shared_ptr<Obj> c = local;
  int r = b->check();
  return c->v + r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z15functionPointerPFivE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int functionPointer(Fn f) {
  std::shared_ptr<Obj> local = make();
  std::shared_ptr<Obj> c = local;
  int r = f();
  return c->v + r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z11quietDirectv(
// CHECK-NOT: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int quietDirect() {
  std::shared_ptr<Obj> local = make();
  std::shared_ptr<Obj> c = local;
  int r = quietDefined();
  return c->v + r;
}

// The declared call before the copy runs with every owner in place.
// CHECK-LABEL: cir.func {{.*}}@_Z6noCallv(
// CHECK-NOT: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int noCall() {
  std::shared_ptr<Obj> local = make();
  std::shared_ptr<Obj> c = local;
  return c->v;
}

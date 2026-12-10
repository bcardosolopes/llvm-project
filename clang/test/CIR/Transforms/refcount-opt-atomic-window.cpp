// An ordered or volatile access or an atomic operation between a copy and
// its destructor synchronizes with other threads: a write there, such as one
// that releases the source's owner, happens inside the window.
// cir-refcount-opt counts the access as a write when the source is not
// private, whether it sits in the window itself or in a callee whose body the
// pass reads. A plain read does not count.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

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
  void reset() noexcept;
  T *operator->() const noexcept { return __ptr_; }
  T &operator*() const noexcept { return *__ptr_; }
};
template <class T> T &&move(T &t) noexcept { return static_cast<T &&>(t); }
} // namespace __1
} // namespace std

struct Obj {
  int v;
};
int ready;
int plain;

// CHECK-LABEL: cir.func {{.*}}@_Z12waitThenReadRKNSt3__110shared_ptrI3ObjEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int waitThenRead(const std::shared_ptr<Obj> &src) {
  std::shared_ptr<Obj> c = src;
  while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) {
  }
  return c->v;
}

// CHECK-LABEL: cir.func {{.*}}@_Z12volatileReadRKNSt3__110shared_ptrI3ObjEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int volatileRead(const std::shared_ptr<Obj> &src) {
  std::shared_ptr<Obj> c = src;
  int r = *(volatile int *)&ready;
  return c->v + r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z9fenceReadRKNSt3__110shared_ptrI3ObjEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int fenceRead(const std::shared_ptr<Obj> &src) {
  std::shared_ptr<Obj> c = src;
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  return c->v;
}

__attribute__((noinline)) static int peek() {
  return __atomic_load_n(&ready, __ATOMIC_ACQUIRE);
}

// CHECK-LABEL: cir.func {{.*}}@_Z8callPeekRKNSt3__110shared_ptrI3ObjEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int callPeek(const std::shared_ptr<Obj> &src) {
  std::shared_ptr<Obj> c = src;
  int r = peek();
  return c->v + r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z9plainReadRKNSt3__110shared_ptrI3ObjEE(
// CHECK-NOT: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int plainRead(const std::shared_ptr<Obj> &src) {
  std::shared_ptr<Obj> c = src;
  int r = plain;
  return c->v + r;
}

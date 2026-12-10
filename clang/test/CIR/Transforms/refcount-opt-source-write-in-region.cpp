// cir-refcount-opt must not remove a shared_ptr copy when its source is
// written between the copy and the copy's destructor. The write can sit in
// a region nested in an operation between the two: the cir.cleanup.scope
// that a later call which may throw opens, or a cir.if. Classic CodeGen
// keeps every copy, so after `b = a; a.reset();` the program must still
// see the object through `b`.
//
// The shared_ptr below mirrors libc++'s layout and member names.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

namespace std {
inline namespace __1 {
struct __shared_weak_count {
  long __shared_owners_;
};
template <class T> class shared_ptr {
  T *__ptr_;
  __shared_weak_count *__cntrl_;

public:
  shared_ptr(shared_ptr &&o) noexcept : __ptr_(o.__ptr_), __cntrl_(o.__cntrl_) {
    o.__ptr_ = nullptr;
    o.__cntrl_ = nullptr;
  }
  shared_ptr(const shared_ptr &o) noexcept
      : __ptr_(o.__ptr_), __cntrl_(o.__cntrl_) {
    if (__cntrl_)
      __atomic_fetch_add(&__cntrl_->__shared_owners_, 1, __ATOMIC_RELAXED);
  }
  ~shared_ptr();
  void reset() noexcept;
  T *get() const noexcept { return __ptr_; }
};
} // namespace __1
} // namespace std

struct Foo {
  int v;
};

std::shared_ptr<Foo> make();
void mayThrow(const Foo *);
void noThrow(const Foo *) noexcept;

// The reset is in the cir.cleanup.scope of the call to mayThrow(), which
// runs between the copy and both of its destructors.
void resetInCleanupScope() {
  std::shared_ptr<Foo> a = make();
  std::shared_ptr<Foo> b = a;
  a.reset();
  mayThrow(b.get());
}

// CHECK-LABEL: cir.func {{.*}} @_Z19resetInCleanupScopev()
// CHECK:         %[[A:.*]] = cir.alloca {{.*}} ["a", init]
// CHECK:         %[[B:.*]] = cir.alloca {{.*}} ["b", init]
// CHECK:         cir.call @_ZNSt3__110shared_ptrI3FooEC1ERKS2_(%[[B]], %[[A]])
// CHECK:         cir.call @_ZNSt3__110shared_ptrI3FooE5resetEv(%[[A]])
// CHECK:         cir.call @_ZNKSt3__110shared_ptrI3FooE3getEv(%[[B]])
// CHECK:       }

// The reset is in a cir.if between the copy and its destructor.
void resetInIf(bool c) {
  std::shared_ptr<Foo> a = make();
  std::shared_ptr<Foo> b = a;
  if (c)
    a.reset();
  noThrow(b.get());
}

// CHECK-LABEL: cir.func {{.*}} @_Z9resetInIfb(
// CHECK:         %[[A:.*]] = cir.alloca {{.*}} ["a", init]
// CHECK:         %[[B:.*]] = cir.alloca {{.*}} ["b", init]
// CHECK:         cir.call @_ZNSt3__110shared_ptrI3FooEC1ERKS2_(%[[B]], %[[A]])
// CHECK:         cir.if
// CHECK:           cir.call @_ZNSt3__110shared_ptrI3FooE5resetEv(%[[A]])
// CHECK:         cir.call @_ZNKSt3__110shared_ptrI3FooE3getEv(%[[B]])
// CHECK:       }

// Without a write to the source, the pass still removes the copy and reads
// through the source. The callee is defined, so the pass sees that it
// observes no owner count.
int seen;
__attribute__((noinline)) void mayThrowDefined(const Foo *) { ++seen; }
void readsOnly() {
  std::shared_ptr<Foo> a = make();
  std::shared_ptr<Foo> b = a;
  mayThrowDefined(b.get());
}

// CHECK-LABEL: cir.func {{.*}} @_Z9readsOnlyv()
// CHECK:         %[[A:.*]] = cir.alloca {{.*}} ["a", init]
// CHECK-NOT:     ["b", init]
// CHECK-NOT:     cir.call @_ZNSt3__110shared_ptrI3FooEC1ERKS2_
// CHECK:         cir.call @_ZNKSt3__110shared_ptrI3FooE3getEv(%[[A]])
// CHECK:       }

// A declared callee may read the owner count of the object, and would see
// one owner fewer without the copy, so the copy stays.
void readsOnlyUnseenCallee() {
  std::shared_ptr<Foo> a = make();
  std::shared_ptr<Foo> b = a;
  mayThrow(b.get());
}

// CHECK-LABEL: cir.func {{.*}} @_Z21readsOnlyUnseenCalleev()
// CHECK:         cir.call @_ZNSt3__110shared_ptrI3FooEC1ERKS2_
// CHECK:       }

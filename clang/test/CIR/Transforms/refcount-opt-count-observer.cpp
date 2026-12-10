// cir-refcount-opt must not remove a shared_ptr copy whose owner count is
// read: use_count(), unique() and expired() return the number of owners, and
// the copy is one of them. Classic CodeGen keeps every copy, so the program
// must behave as without the pass.
//
// The shared_ptr below mirrors libc++'s layout and member names. It is not
// trivial_abi, so the caller destroys a by-value argument.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o %t.pair.cir
// RUN: FileCheck --input-file=%t.pair.cir %s --check-prefixes=CHECK,PAIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -fclangir-refcount-opt-xfunc-clone -emit-cir %s -o %t.xfunc.cir
// RUN: FileCheck --input-file=%t.xfunc.cir %s --check-prefixes=CHECK,XFUNC
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt-agg \
// RUN:   -emit-cir %s -o %t.agg.cir
// RUN: FileCheck --input-file=%t.agg.cir %s --check-prefix=AGG

namespace std {
inline namespace __1 {
struct __shared_weak_count {
  long __shared_owners_;
  long use_count() const noexcept { return __shared_owners_ + 1; }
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
  T *get() const noexcept { return __ptr_; }
  T &operator*() const noexcept { return *__ptr_; }
  T *operator->() const noexcept { return __ptr_; }
  long use_count() const noexcept {
    return __cntrl_ ? __cntrl_->use_count() : 0;
  }
  bool unique() const noexcept { return use_count() == 1; }
};
template <class T> class weak_ptr {
  T *__ptr_;
  __shared_weak_count *__cntrl_;

public:
  weak_ptr(const shared_ptr<T> &s) noexcept;
  bool expired() const noexcept;
};
} // namespace __1
} // namespace std

// Reads only the pointee: the copy passed to it can still be removed.
static __attribute__((noinline)) int readIt(std::shared_ptr<int> p) {
  return *p + 1;
}
// Reads the owner count of its parameter.
static __attribute__((noinline)) bool isShared(std::shared_ptr<int> p) {
  return p.use_count() != 1;
}
static __attribute__((noinline)) bool isUnique(std::shared_ptr<int> p) {
  return p.unique();
}

// Reads the owner count of another shared_ptr, which may share the
// parameter's control block.
extern std::shared_ptr<int> gAlias;
static __attribute__((noinline)) long viaAlias(std::shared_ptr<int> p) {
  return *p + gAlias.use_count();
}
// Registers a weak reference to the parameter's object.
static __attribute__((noinline)) bool makesWeak(std::shared_ptr<int> p) {
  std::weak_ptr<int> w(p);
  return w.expired();
}

int c1(const std::shared_ptr<int> &s) {
  return readIt(s) * 10 + isShared(s) + isUnique(s);
}
int c2(const std::shared_ptr<int> &s, const std::shared_ptr<int> &t) {
  return readIt(s) + readIt(t);
}
int c3(const std::shared_ptr<int> &s) { return viaAlias(s) + makesWeak(s); }

// The owner counters keep their own copies.
// CHECK-LABEL: cir.func {{.*}}@_Z2c1RKNSt3__110shared_ptrIiEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrIiEC1ERKS1_(
// CHECK: cir.call {{.*}}@_ZL8isSharedNSt3__110shared_ptrIiEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrIiEC1ERKS1_(
// CHECK: cir.call {{.*}}@_ZL8isUniqueNSt3__110shared_ptrIiEE(
// CHECK-NOT: @_ZL8isSharedNSt3__110shared_ptrIiEE_guaranteed
// CHECK-NOT: @_ZL8isUniqueNSt3__110shared_ptrIiEE_guaranteed
// CHECK: cir.return

// A caller that observes no owners still passes the source itself to the
// pointee reader: the pass still fires there.
// PAIR-LABEL: cir.func {{.*}}@_Z2c2RKNSt3__110shared_ptrIiEES3_(
// XFUNC-LABEL: cir.func {{.*}}@_Z2c2RKNSt3__110shared_ptrIiEES3_(
// XFUNC: cir.call {{.*}}@_ZL6readItNSt3__110shared_ptrIiEE_guaranteed_0(
// XFUNC: cir.call {{.*}}@_ZL6readItNSt3__110shared_ptrIiEE_guaranteed_0(
// CHECK-NOT: isShared{{.*}}_guaranteed
// CHECK: cir.return

// CHECK-LABEL: cir.func {{.*}}@_Z2c3RKNSt3__110shared_ptrIiEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrIiEC1ERKS1_(
// CHECK: cir.call {{.*}}@_ZL8viaAliasNSt3__110shared_ptrIiEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrIiEC1ERKS1_(
// CHECK: cir.call {{.*}}@_ZL9makesWeakNSt3__110shared_ptrIiEE(
// CHECK: cir.return

// The aggregate phase: a member that borrows its source must own its
// reference again before its owner count is read. A copy-on-write test that
// reads one owner fewer would write to an object another owner still sees.
struct Doc {
  std::shared_ptr<int> data;
  explicit Doc(const std::shared_ptr<int> &d) : data(d) {}
  bool shared() const { return data.use_count() != 1; }
  int value() const { return *data; }
};
bool mustCopy(const std::shared_ptr<int> &g) {
  Doc d(g);
  return d.shared();
}
int peek(const std::shared_ptr<int> &g) {
  Doc d(g);
  return d.value();
}

// The aggregate is left alone: its constructor still copies the member.
// AGG-LABEL: cir.func {{.*}}@_Z8mustCopyRKNSt3__110shared_ptrIiEE(
// AGG: cir.call @_ZN3DocC1ERKNSt3__110shared_ptrIiEE(
// AGG: cir.return
// Reading only the pointee, the member still borrows: the constructor is
// inlined and no copy is left.
// AGG-LABEL: cir.func {{.*}}@_Z4peekRKNSt3__110shared_ptrIiEE(
// AGG-NOT: @_ZN3DocC1ERKNSt3__110shared_ptrIiEE(
// AGG-NOT: @_ZNSt3__110shared_ptrIiEC{{[12]}}ERKS1_(
// AGG: cir.return

// An intrusive count read through the pointee, as in WebRTC's copy-on-write
// buffer: `HasOneRef()` is false while the source also holds a reference, so
// the copy stays. The function that reads only a field still loses its copy.
namespace webrtc {
struct RefCountedBuffer {
  int size;
  // Defined: refcount-opt removes a pair only when the count updates are
  // proven to change only the count.
  void AddRef() const { ++refs; }
  void Release() const {
    if (--refs == 0)
      delete this;
  }
  bool HasOneRef() const;
  mutable int refs;
};
template <class T> class scoped_refptr {
  T *ptr_;

public:
  scoped_refptr(const scoped_refptr &o) : ptr_(o.ptr_) {
    if (ptr_)
      ptr_->AddRef();
  }
  ~scoped_refptr() {
    if (ptr_)
      ptr_->Release();
  }
  T *operator->() const { return ptr_; }
  T *get() const { return ptr_; }
};
} // namespace webrtc

bool cowCheck(const webrtc::scoped_refptr<webrtc::RefCountedBuffer> &b) {
  webrtc::scoped_refptr<webrtc::RefCountedBuffer> c = b;
  return c->HasOneRef();
}
int sizeOnly(const webrtc::scoped_refptr<webrtc::RefCountedBuffer> &b) {
  webrtc::scoped_refptr<webrtc::RefCountedBuffer> c = b;
  return c->size;
}

// CHECK-LABEL: cir.func {{.*}}@_Z8cowCheckRKN6webrtc13scoped_refptrINS_16RefCountedBufferEEE(
// CHECK: cir.call @_ZN6webrtc13scoped_refptrINS_16RefCountedBufferEEC1ERKS2_(
// CHECK: cir.return
// CHECK-LABEL: cir.func {{.*}}@_Z8sizeOnlyRKN6webrtc13scoped_refptrINS_16RefCountedBufferEEE(
// PAIR-NOT: @_ZN6webrtc13scoped_refptrINS_16RefCountedBufferEEC1ERKS2_(
// CHECK: cir.return

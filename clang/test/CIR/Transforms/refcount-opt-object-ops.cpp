// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -mllvm -cir-object-ops -emit-cir \
// RUN:   -mmlir --mlir-print-ir-after=cir-refcount-opt %s -o %t.cir \
// RUN:   2> %t.after.cir
// RUN: FileCheck --input-file=%t.after.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o %t.noops.cir
// RUN: diff %t.cir %t.noops.cir
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -mllvm -cir-object-ops -emit-cir \
// RUN:   -mmlir --mlir-print-ir-before=cir-refcount-opt %s -o /dev/null \
// RUN:   2> %t.before.cir
// RUN: FileCheck --check-prefix=BEFORE --input-file=%t.before.cir %s

// cir-refcount-opt reads the object operations: the copy is a cir.obj.init
// of kind copy and class refcounted, the copy's destruction a
// cir.obj.destroy of class refcounted, and the pass removes both whole. The
// owner class of every refcounted family the pass knows is of class
// refcounted, here std::shared_ptr and a scoped_refptr. The operations are
// expanded after the pass, and the result is the same as without them.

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
std::shared_ptr<Obj> make();

int readCopy() {
  std::shared_ptr<Obj> a = make();
  std::shared_ptr<Obj> b = a;
  return b->v;
}

namespace rtc {
template <class P> class scoped_refptr {
  P *p_;

public:
  explicit scoped_refptr(P *p) : p_(p) { p_->AddRef(); }
  scoped_refptr(const scoped_refptr &o) : p_(o.p_) { p_->AddRef(); }
  ~scoped_refptr() { p_->Release(); }
  P *operator->() const { return p_; }
};
} // namespace rtc

struct R {
  int v;
  int n;
  // Defined: refcount-opt removes a pair only when the count updates are
  // proven to change only the count.
  void AddRef() { ++n; }
  void Release() {
    if (--n == 0)
      delete this;
  }
};
R *makeR();

int readIntrusiveCopy() {
  rtc::scoped_refptr<R> a(makeR());
  rtc::scoped_refptr<R> b = a;
  return b->v;
}

// BEFORE-LABEL: cir.func {{.*}} @_Z8readCopyv()
// BEFORE: cir.obj.init {{.*}} class(refcounted) kind(copy)
// BEFORE: cir.obj.destroy {{.*}} class(refcounted)
// BEFORE-LABEL: cir.func {{.*}} @_Z17readIntrusiveCopyv()
// BEFORE: cir.obj.init {{.*}} class(refcounted) kind(copy)
// BEFORE: cir.obj.destroy {{.*}} class(refcounted)

// CHECK-LABEL: cir.func {{.*}} @_Z8readCopyv()
// CHECK: %[[A:.*]] = cir.alloca {{.*}} ["a", init]
// CHECK-NOT: cir.obj.init {{.*}} kind(copy)
// CHECK-NOT: ["b", init]
// CHECK: cir.obj.destroy %[[A]]
// CHECK-NOT: cir.obj.destroy
// CHECK: cir.return

// CHECK-LABEL: cir.func {{.*}} @_Z17readIntrusiveCopyv()
// CHECK-NOT: ["b", init]
// CHECK-NOT: kind(copy)
// CHECK: cir.return

// cir-refcount-opt treats a call to the global `operator new` or `operator
// delete` whose definition is not in the unit like any other call to a
// declaration: it may observe owner counts, since a replacement defined
// elsewhere in the program can do anything, and the omission rule of
// [expr.new] covers new-expressions, not direct calls. Only a whole-program
// view can show that there is no replacement. A replacement defined in the
// unit is read like any other body: one that reads an owner count keeps the
// copy, one that does not lets it go.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o %t.declared.cir
// RUN: FileCheck --input-file=%t.declared.cir %s --check-prefix=KEPT
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt -DQUIET_NEW \
// RUN:   -emit-cir %s -o %t.quiet.cir
// RUN: FileCheck --input-file=%t.quiet.cir %s --check-prefix=REMOVED
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt \
// RUN:   -DOBSERVING_NEW -emit-cir %s -o %t.observing.cir
// RUN: FileCheck --input-file=%t.observing.cir %s --check-prefix=KEPT

namespace std {
typedef decltype(sizeof(0)) size_t;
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
alignas(16) char arena[64];
long seen;

#if defined(QUIET_NEW)
void *operator new(std::size_t) { return arena; }
#elif defined(OBSERVING_NEW)
void *operator new(std::size_t) {
  seen = g.use_count();
  return arena;
}
#endif

// REMOVED-LABEL: cir.func {{.*}}@_Z13allocInWindowv(
// REMOVED-NOT: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// REMOVED: cir.return
// KEPT-LABEL: cir.func {{.*}}@_Z13allocInWindowv(
// KEPT: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// KEPT: cir.return
int allocInWindow() {
  std::shared_ptr<Obj> local = make();
  std::shared_ptr<Obj> c = local;
  int *p = new int(1);
  return c->v + *p;
}

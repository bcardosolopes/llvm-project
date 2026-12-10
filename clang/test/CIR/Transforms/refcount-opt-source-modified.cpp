// cir-refcount-opt removes a copy and its destructor and makes every read of
// the copy read the source. That is right only if the source holds the same
// pointer until the copy's destructor. The pass used to check only writes
// that name the source as `this` or as a store address in the top-level ops
// between the two. It missed:
//   - a call that reaches the object a reference parameter names (the copy
//     is what keeps it alive across that call);
//   - a call that reaches a local whose address was handed out earlier;
//   - the source passed to a call in another position, such as the source
//     of a move or a reference argument;
//   - a write nested in a region between the copy and its destructor.
// Each of these programs crashed or returned the wrong value with the pass.
// A callee whose body writes no memory does not change the source, but only
// if that body is the one that runs: a weak definition can be replaced.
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
struct Holder {
  std::shared_ptr<Obj> p;
  void drop();
};
std::shared_ptr<Obj> make();
void replace(int, std::shared_ptr<Obj> &);
void consume(std::shared_ptr<Obj>);
void publish(std::shared_ptr<Obj> *);
void clobber();

// The copy keeps the object `ref` names alive while `drop()` may release the
// owner `ref` refers to.
// CHECK-LABEL: cir.func {{.*}}@_Z9keepAliveR6HolderRKNSt3__110shared_ptrI3ObjEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int keepAlive(Holder &h, const std::shared_ptr<Obj> &ref) {
  std::shared_ptr<Obj> keep = ref;
  h.drop();
  return keep->v;
}

// The source is reassigned through a reference argument.
// CHECK-LABEL: cir.func {{.*}}@_Z6refArgv(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int refArg() {
  std::shared_ptr<Obj> src = make();
  std::shared_ptr<Obj> c = src;
  replace(0, src);
  return c->v;
}

// The source is moved from.
// CHECK-LABEL: cir.func {{.*}}@_Z9movedFromv(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int movedFrom() {
  std::shared_ptr<Obj> src = make();
  std::shared_ptr<Obj> c = src;
  consume(std::move(src));
  return c->v;
}

// The source's address was handed out before the copy; `clobber()` may
// reset it through that address.
// CHECK-LABEL: cir.func {{.*}}@_Z7escapedv(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int escaped() {
  std::shared_ptr<Obj> src = make();
  publish(&src);
  std::shared_ptr<Obj> c = src;
  clobber();
  return c->v;
}

// The source is reset under a condition.
// CHECK-LABEL: cir.func {{.*}}@_Z11nestedResetb(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int nestedReset(bool cond) {
  std::shared_ptr<Obj> src = make();
  std::shared_ptr<Obj> c = src;
  if (cond)
    src.reset();
  return c->v;
}

// Positive control: no other code can name `src`, so the call in between
// cannot change it, and the call observes no owner count, so the copy still
// goes away.
int touched;
__attribute__((noinline)) void touch() { ++touched; }
// CHECK-LABEL: cir.func {{.*}}@_Z12privateLocalv(
// CHECK-NOT: @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int privateLocal() {
  std::shared_ptr<Obj> src = make();
  std::shared_ptr<Obj> c = src;
  touch();
  return c->v;
}

// The same with a declared call: it cannot change `src` either, but it may
// read the owner count through another owner of the same object, and would
// see one owner fewer without the copy.
// CHECK-LABEL: cir.func {{.*}}@_Z22privateLocalUnseenCallv(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int privateLocalUnseenCall() {
  std::shared_ptr<Obj> src = make();
  std::shared_ptr<Obj> c = src;
  clobber();
  return c->v;
}

// Positive control: nothing between the copy and its destructor writes
// memory, so the object `ref` names cannot be released there.
// CHECK-LABEL: cir.func {{.*}}@_Z8readOnlyRKNSt3__110shared_ptrI3ObjEE(
// CHECK-NOT: @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int readOnly(const std::shared_ptr<Obj> &ref) {
  std::shared_ptr<Obj> c = ref;
  return c->v + (*c).v;
}

int noWrites(int x) { return x + 1; }
__attribute__((weak)) int weakNoWrites(int x) { return x + 1; }

// Positive control: the callee in between writes no memory.
// CHECK-LABEL: cir.func {{.*}}@_Z12callNoWritesRKNSt3__110shared_ptrI3ObjEE(
// CHECK-NOT: @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int callNoWrites(const std::shared_ptr<Obj> &ref) {
  std::shared_ptr<Obj> c = ref;
  int r = noWrites(1);
  return c->v + r;
}

// The same callee with a weak definition: the linker may pick another body
// that releases the object `ref` names.
// CHECK-LABEL: cir.func {{.*}}@_Z8callWeakRKNSt3__110shared_ptrI3ObjEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int callWeak(const std::shared_ptr<Obj> &ref) {
  std::shared_ptr<Obj> c = ref;
  int r = weakNoWrites(1);
  return c->v + r;
}

// An inline-assembly statement declares no memory effects, so it may write
// anything, including the owner `ref` refers to.
// CHECK-LABEL: cir.func {{.*}}@_Z10asmBarrierRKNSt3__110shared_ptrI3ObjEE(
// CHECK: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int asmBarrier(const std::shared_ptr<Obj> &ref) {
  std::shared_ptr<Obj> c = ref;
  __asm__ volatile("" ::: "memory");
  return c->v;
}

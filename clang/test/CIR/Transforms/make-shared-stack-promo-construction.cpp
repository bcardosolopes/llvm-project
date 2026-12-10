// make-shared-stack-promo writes the bytes of the promoted object instead of
// running make_shared, so it takes only what it can prove: the shared_ptr and
// the object's address never leave the function, and writing the bytes is the
// whole construction (a scalar, or an aggregate of scalars, zeroed or copied
// from references of exactly its fields' types), within 128 bytes, outside
// recursion and above -O0. Everything else keeps make_shared.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++20 -fclangir \
// RUN:   -O1 -fclangir-make-shared-stack-promo -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++20 -fclangir \
// RUN:   -fclangir-make-shared-stack-promo -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=KEPT
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++20 -fclangir \
// RUN:   -O1 -fno-inline -fclangir-make-shared-stack-promo -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=KEPT
// At -O0, and with -fno-inline, the slot stays on the stack: nothing is
// promoted.
// KEPT-NOT: __make_shared_promoted

namespace std {
inline namespace __1 {
struct __shared_weak_count;
template <class T> class shared_ptr {
public:
  shared_ptr() noexcept : ptr_(nullptr), cntrl_(nullptr) {}
  shared_ptr(const shared_ptr &o) noexcept : ptr_(o.ptr_), cntrl_(o.cntrl_) {}
  template <class U>
  shared_ptr(shared_ptr<U> &&o) noexcept : ptr_(o.ptr_), cntrl_(o.cntrl_) {}
  ~shared_ptr() {}
  T *get() const noexcept { return ptr_; }
  T &operator*() const noexcept { return *ptr_; }
  T *operator->() const noexcept { return ptr_; }
  long use_count() const noexcept;
  explicit operator bool() const noexcept { return ptr_ != nullptr; }
  T *ptr_;
  __shared_weak_count *cntrl_;
};
// Not inlined, so that the pass sees the call above -O0.
template <class T, class... Args>
__attribute__((noinline)) shared_ptr<T> make_shared(Args &&...) {
  return shared_ptr<T>();
}
} // namespace __1
} // namespace std

struct Pod {
  int a;
  long b;
};

// Promoted: value-initialized scalar, zero.
// CHECK-LABEL: cir.func {{.*}}@_Z10zeroScalarv(
// CHECK: cir.alloca !s32i, !cir.ptr<!s32i>, ["__make_shared_promoted"]
// CHECK: %[[ZERO:.*]] = cir.const #cir.int<0> : !s32i
// CHECK: cir.store {{.*}}%[[ZERO]]
// CHECK-NOT: make_shared
// CHECK: cir.return
int zeroScalar() {
  auto p = std::make_shared<int>();
  return *p;
}

// Promoted: a scalar copied from a reference to an int.
// CHECK-LABEL: cir.func {{.*}}@_Z10copyScalari(
// CHECK: ["__make_shared_promoted"]
// CHECK-NOT: make_shared
// CHECK: cir.return
int copyScalar(int x) {
  auto p = std::make_shared<int>(x);
  return *p + (p ? 1 : 0);
}

// Promoted: an aggregate zeroed, and one copied member by member.
// CHECK-LABEL: cir.func {{.*}}@_Z7zeroPodv(
// CHECK: ["__make_shared_promoted"]
// CHECK: #cir.zero : !rec_Pod
// CHECK-NOT: make_shared
// CHECK: cir.return
long zeroPod() {
  auto p = std::make_shared<Pod>();
  return p->a + p->b;
}
// CHECK-LABEL: cir.func {{.*}}@_Z7copyPodil(
// CHECK: ["__make_shared_promoted"]
// CHECK-NOT: make_shared
// CHECK: cir.return
long copyPod(int a, long b) {
  auto p = std::make_shared<Pod>(a, b);
  (*p).a += 1;
  return p.get()->b;
}

// Kept: a user constructor, which the transform cannot run.
struct Doubled {
  int v;
  explicit Doubled(int x) : v(2 * x) {}
};
// CHECK-LABEL: cir.func {{.*}}@_Z11userCtorArgi(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
int userCtorArg(int x) {
  auto p = std::make_shared<Doubled>(x);
  return p->v;
}

// Kept: an argument that converts (int to long) and a missing field.
// CHECK-LABEL: cir.func {{.*}}@_Z10convertingi(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long converting(int x) {
  auto p = std::make_shared<long>(x);
  auto q = std::make_shared<Pod>(x);
  return *p + q->b;
}

// Kept: the object's address leaves the function, through a global, a call or
// the returned shared_ptr, or the shared_ptr is converted to another one.
Pod *global;
void consume(Pod *);
std::shared_ptr<Pod> keep(const std::shared_ptr<Pod> &);
// CHECK-LABEL: cir.func {{.*}}@_Z15addressToGlobalv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
void addressToGlobal() {
  auto p = std::make_shared<Pod>();
  global = p.get();
}
// CHECK-LABEL: cir.func {{.*}}@_Z13addressToCallv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
void addressToCall() {
  auto p = std::make_shared<Pod>();
  consume(p.operator->());
}
// CHECK-LABEL: cir.func {{.*}}@_Z8returnedv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
std::shared_ptr<Pod> returned() { return std::make_shared<Pod>(); }
// CHECK-LABEL: cir.func {{.*}}@_Z9convertedv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
std::shared_ptr<const Pod> converted() {
  std::shared_ptr<const Pod> q = std::make_shared<Pod>();
  return q;
}
// CHECK-LABEL: cir.func {{.*}}@_Z11passedByRefv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
void passedByRef() {
  auto p = std::make_shared<Pod>();
  keep(p);
}

// Kept: use_count() reads the control block, which a promoted shared_ptr does
// not have.
// CHECK-LABEL: cir.func {{.*}}@_Z8useCountv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long useCount() {
  auto p = std::make_shared<int>();
  return p.use_count();
}

// Kept, and no longer a crash: a lambda inside a destructor puts "D1Ev" into
// the mangled name of every function whose template arguments mention it,
// make_shared and the converting constructor included, which the pass used to
// take for shared_ptr destructors. It then erased make_shared<WithFlag<...>>
// as the destructor of `flag` while its result was still stored ('cir.call' op
// operation destroyed but still has uses), and took the conversion to
// shared_ptr<const Tagged<...>> as a destructor too, which would have returned
// a stack object.
template <class Tag> struct Tagged {
  int v;
};
template <class Tag> struct WithFlag {
  std::shared_ptr<int> flag;
};
void consumeAny(const void *);
struct Owner {
  ~Owner();
};
// CHECK-LABEL: cir.func {{.*}}@_ZN5OwnerD2Ev(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_sharedIiJEEENS_10shared_ptrIT_EEDpOT0_()
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_sharedI8WithFlagIZN5OwnerD1Ev
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_sharedI6TaggedIZN5OwnerD1Ev
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.return
Owner::~Owner() {
  auto f = [] {};
  auto flag = std::make_shared<int>();
  auto task = std::make_shared<WithFlag<decltype(f)>>(flag);
  std::shared_ptr<const Tagged<decltype(f)>> q =
      std::make_shared<Tagged<decltype(f)>>();
  consumeAny(q.get());
}

// Kept: recursion, directly or through another function, through a function
// pointer, a virtual call, a callable object or a function whose body is
// not here, which would put a promoted object in every active call.
// CHECK-LABEL: cir.func {{.*}}@_Z9recursivei(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long recursive(int n) {
  auto p = std::make_shared<Pod>();
  return n ? recursive(n - 1) + p->b : p->b;
}
long mutualB(int n);
// CHECK-LABEL: cir.func {{.*}}@_Z7mutualAi(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long mutualA(int n) {
  auto p = std::make_shared<Pod>();
  return n ? mutualB(n - 1) + p->b : p->b;
}
long mutualB(int n) { return mutualA(n); }

// Kept: an object over 128 bytes.
struct Big {
  long f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15,
      f16;
};
// CHECK-LABEL: cir.func {{.*}}@_Z3bigv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long big() {
  auto p = std::make_shared<Big>();
  return p->f16;
}

// Kept: make_shared reads a volatile object, which plain loads could merge.
extern volatile int reg;
// CHECK-LABEL: cir.func {{.*}}@_Z11volatileArgv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
int volatileArg() {
  auto a = std::make_shared<int>(reg);
  auto b = std::make_shared<int>(reg);
  return *a + *b;
}

// Promoted with T's own alignment, 16 for __int128, which the pass used to
// give 8 like every scalar.
// CHECK-LABEL: cir.func {{.*}}@_Z7alignedv(
// CHECK: cir.alloca !s128i, !cir.ptr<!s128i>, ["__make_shared_promoted"] {alignment = 16 : i64}
// CHECK: cir.return
long aligned() {
  auto p = std::make_shared<__int128>();
  return (long)*p;
}

// Kept: an array, which the element pointer's type does not describe.
// CHECK-LABEL: cir.func {{.*}}@_Z5arrayv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
int array() {
  auto p = std::make_shared<int[4]>();
  return (*p)[0];
}

long (*volatile functionPointer)(int);
// CHECK-LABEL: cir.func {{.*}}@_Z14viaFunctionPtri(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long viaFunctionPtr(int n) {
  auto p = std::make_shared<Pod>();
  return n ? functionPointer(n - 1) + p->b : p->b;
}
struct Node {
  virtual long go(int n);
};
Node *volatile node;
// CHECK-LABEL: cir.func {{.*}}@_ZN4Node2goEi(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long Node::go(int n) {
  auto p = std::make_shared<Pod>();
  return n ? node->go(n - 1) + p->b : p->b;
}
struct Callable {
  long (*target)(int);
  long operator()(int n) const { return target(n); }
};
Callable callable;
// CHECK-LABEL: cir.func {{.*}}@_Z11viaCallablei(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long viaCallable(int n) {
  auto p = std::make_shared<Pod>();
  return n ? callable(n - 1) + p->b : p->b;
}
long elsewhere(int n);
// CHECK-LABEL: cir.func {{.*}}@_Z11viaExternali(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long viaExternal(int n) {
  auto p = std::make_shared<Pod>();
  return n ? elsewhere(n - 1) + p->b : p->b;
}

// Kept: a builtin can run user code too; resuming or destroying another
// coroutine runs its body, which may be this function's.
void *volatile coroutine;
// CHECK-LABEL: cir.func {{.*}}@_Z14resumesAnotherv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long resumesAnother() {
  auto p = std::make_shared<Pod>();
  __builtin_coro_resume(coroutine);
  return p->b;
}
// CHECK-LABEL: cir.func {{.*}}@_Z15destroysAnotherv(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
long destroysAnother() {
  auto p = std::make_shared<Pod>();
  __builtin_coro_destroy(coroutine);
  return p->b;
}

// Kept: an optnone function, whose slot LLVM never removes.
// CHECK-LABEL: cir.func {{.*}}@_Z9inOptnonev(
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_shared
__attribute__((optnone, noinline)) long inOptnone() {
  auto p = std::make_shared<Pod>();
  return p->b;
}

// One budget per function: two 48-byte objects are promoted, the third is
// not.
struct B48 {
  long f0, f1, f2, f3, f4, f5;
};
// CHECK-LABEL: cir.func {{.*}}@_Z6budgetv(
// CHECK-COUNT-2: cir.alloca !rec_B48, !cir.ptr<!rec_B48>, ["__make_shared_promoted"]
// CHECK-NOT: __make_shared_promoted
// CHECK: cir.call @_ZNSt3__111make_sharedI3B48JEEENS_10shared_ptrIT_EEDpOT0_()
// CHECK: cir.return
long budget() {
  auto p = std::make_shared<B48>();
  auto q = std::make_shared<B48>();
  auto r = std::make_shared<B48>();
  return p->f0 + q->f1 + r->f2;
}

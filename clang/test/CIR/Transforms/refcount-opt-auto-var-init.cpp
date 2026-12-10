// cir-refcount-opt under -ftrivial-auto-var-init=zero. The copy's alloca
// gets a `cir.libc.memset` before its copy constructor runs; the constructor
// overwrites it, so it cannot observe anything about the pair, but by default
// it counts as an intervening use and every candidate is rejected.
// -cir-refcount-opt-allow-init-memset (opt-in, default off) ignores a memset
// of the copy's alloca that runs before the copy constructor.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -ftrivial-auto-var-init=zero -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,OFF
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -ftrivial-auto-var-init=zero \
// RUN:   -mllvm -cir-refcount-opt-allow-init-memset -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ON
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ON

namespace std {
template <typename T> class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}
  shared_ptr(const shared_ptr &o) : ptr(o.ptr), refcount(o.refcount) {
    if (refcount)
      ++(*refcount);
  }
  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
  }
  T &operator*() const { return *ptr; }
};
} // namespace std

void use(int);
void clobber(std::shared_ptr<int> *);

// The copy only reads through operator*: the pair goes away with the option,
// and the copy's initialization memset with it. Redirecting that memset to
// the source along with the copy's other uses would zero the live original.
// No call runs while the copy lives: one could release the object `p` names.
// CHECK-LABEL: cir.func{{.*}} @_Z4readRKSt10shared_ptrIiE(
// OFF: cir.call @_ZNSt10shared_ptrIiEC1ERKS0_(
// ON-NOT: @_ZNSt10shared_ptrIiEC1ERKS0_(
// ON-NOT: cir.libc.memset
// CHECK: cir.return
int read(const std::shared_ptr<int> &p) {
  std::shared_ptr<int> q = p;
  return *q;
}

// A memset AFTER the copy constructor is a real write to the copy and still
// blocks the pair.
// CHECK-LABEL: cir.func{{.*}} @_Z9overwriteRKSt10shared_ptrIiE(
// CHECK: cir.call @_ZNSt10shared_ptrIiEC1ERKS0_(
void overwrite(const std::shared_ptr<int> &p) {
  std::shared_ptr<int> q = p;
  __builtin_memset(static_cast<void *>(&q), 0, sizeof(q));
  use(*q);
}

// The copy's address escaping is still an intervening use.
// CHECK-LABEL: cir.func{{.*}} @_Z7escapesRKSt10shared_ptrIiE(
// CHECK: cir.call @_ZNSt10shared_ptrIiEC1ERKS0_(
void escapes(const std::shared_ptr<int> &p) {
  std::shared_ptr<int> q = p;
  clobber(&q);
}

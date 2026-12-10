// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=DEFAULT --input-file=%t.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -emit-cir -mllvm -cir-classic-function-order \
// RUN:   %s -o %t.classic.cir
// RUN: FileCheck --check-prefix=CLASSIC --input-file=%t.classic.cir %s

// cir-refcount-opt summarizes a callee the first time a caller needs it and
// keeps that summary. In CIRGen's default order `deep_middle` comes before
// `test_transitive_2deep`, so its own copy/destroy pair is gone when the pass
// summarizes it, and the caller's pair goes too (Test 19 of refcount-opt.cpp).
// -cir-classic-function-order puts the caller first: the pass summarizes
// `deep_middle` while its pair is still there, and the caller keeps its copy
// and its destructor. This test pins that difference.

namespace std {

template <typename T>
class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}

  // Copy constructor (non-trivial, generates a CallOp with CXXCtorAttr::Copy).
  shared_ptr(const shared_ptr &other) : ptr(other.ptr), refcount(other.refcount) {
    if (refcount)
      ++(*refcount);
  }

  // Move constructor.
  shared_ptr(shared_ptr &&other) : ptr(other.ptr), refcount(other.refcount) {
    other.ptr = nullptr;
    other.refcount = nullptr;
  }

  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
  }

  shared_ptr &operator=(const shared_ptr &other) {
    if (this != &other) {
      if (refcount && --(*refcount) == 0) {
        delete ptr;
        delete refcount;
      }
      ptr = other.ptr;
      refcount = other.refcount;
      if (refcount)
        ++(*refcount);
    }
    return *this;
  }

  T &operator*() const { return *ptr; }
  T *operator->() const { return ptr; }
  T *get() const { return ptr; }

  // Extended read-only accessors recognized by the conservativeness patch
  // (Tier-2: extend escape analysis in RefcountOpt). Pre-patch these would
  // have caused "copy has intervening use" rejections.
  long use_count() const { return refcount ? *refcount : 0; }
  bool unique() const { return refcount && *refcount == 1; }
  explicit operator bool() const { return ptr != nullptr; }
};

} // namespace std


namespace {
static int deep_leaf(std::shared_ptr<int> ptr) {
  return *ptr;
}
static int deep_middle(std::shared_ptr<int> ptr) {
  return deep_leaf(ptr);
}
} // namespace

int test_transitive_2deep(const std::shared_ptr<int> &p) {
  auto copy = p;
  return deep_middle(copy);
}

// DEFAULT-LABEL: cir.func {{.*}}@_Z21test_transitive_2deepRKSt10shared_ptrIiE(
// DEFAULT-NOT: @_ZNSt10shared_ptrIiEC1ERKS0_
// DEFAULT: cir.call @_ZN12_GLOBAL__N_111deep_middleESt10shared_ptrIiE(
// DEFAULT-NOT: @_ZNSt10shared_ptrIiED1Ev
// DEFAULT: cir.return

// CLASSIC-LABEL: cir.func {{.*}}@_Z21test_transitive_2deepRKSt10shared_ptrIiE(
// CLASSIC: cir.call @_ZNSt10shared_ptrIiEC1ERKS0_(
// CLASSIC: cir.call @_ZN12_GLOBAL__N_111deep_middleESt10shared_ptrIiE(
// CLASSIC: cir.call @_ZNSt10shared_ptrIiED1Ev(
// CLASSIC: cir.return

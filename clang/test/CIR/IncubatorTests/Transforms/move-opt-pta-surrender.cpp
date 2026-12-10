// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:     -fclangir-move-opt -emit-cir -clangir-verify-diagnostics \
// RUN:     -clangir-verify-diagnostics-only-expected \
// RUN:     -fclangir-emit-pass-remarks %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// When PointsToAnalysis surrenders on a function (over MaxFunctionOperations)
// the values in it are absent from valPointsTo, and `valPointsTo[v]` hands the
// consumer an EMPTY set. Every MoveOpt gate passes vacuously on an empty set --
// no unknown pointee, no self-assignment, no escape, and no live pointee, so
// LiveObjectAnalysis reports a last use. The copy below then became a move even
// though the source is read afterwards.
//
// The two functions are the same shape. `big` is over the budget, `small` is
// not, and neither may be moved.

namespace std {
template <typename T>
class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}
  shared_ptr(const shared_ptr &other) : ptr(other.ptr), refcount(other.refcount) {
    if (refcount)
      ++(*refcount);
  }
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
  T &operator*() const { return *ptr; }
};
} // namespace std

int observe(const std::shared_ptr<int> &s);

// ~8k statements: enough to put `big` over MaxFunctionOperations (5000).
#define S1(a) acc += a;
#define S2(a) S1(a) S1(a)
#define S4(a) S2(a) S2(a)
#define S8(a) S4(a) S4(a)
#define S64(a) S8(S8(a))
#define S512(a) S64(S8(a))
#define S4096(a) S512(S8(a))
#define MANY S4096(1) S4096(1)

int big(std::shared_ptr<int> src, int seed) {
  int acc = seed;
  MANY
  // expected-remark@+1 {{[CIR-PASS-MISSED:cir-move-opt] points-to analysis produced no evidence for the copied object}}
  std::shared_ptr<int> copy = src;
  acc += observe(copy);
  acc += observe(src); // the source is read after the copy
  return acc;
}

int small(std::shared_ptr<int> src) {
  // expected-remark@+1 {{[CIR-PASS-MISSED:cir-move-opt] copied object may have escaped}}
  std::shared_ptr<int> copy = src;
  int a = observe(copy);
  return a + observe(src);
}

// Force the move constructor to be emitted so a copy-to-move rewrite is
// actually available; otherwise the test passes for the wrong reason.
std::shared_ptr<int> force_move(std::shared_ptr<int> x) {
  return std::shared_ptr<int>(static_cast<std::shared_ptr<int> &&>(x));
}

// Neither copy may become a move: both calls must still be the COPY ctor
// (C1ERKS0_), and the only move ctor (C1EOS0_) call is the one in force_move.
// CHECK-COUNT-2: cir.call @_ZNSt10shared_ptrIiEC1ERKS0_
// CHECK-NOT:     cir.call @_ZNSt10shared_ptrIiEC1ERKS0_

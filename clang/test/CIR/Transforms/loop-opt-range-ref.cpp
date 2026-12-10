// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   -mllvm -clangir-loop-opt=parallel \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o - 2>&1 \
// RUN:   | FileCheck %s

// Verifies that `LoopAnalysis::decompose` resolves per-iteration reference
// locals bound to a raw-pointer range-for iterator (`for (auto &x : c)` on C
// arrays, `std::array`, `std::span`, and `folly::fbvector`), while still
// rejecting rewritten base pointers and pointers saved outside the loop.

using size_t = decltype(sizeof(0));

namespace std {
inline namespace __1 {
template <class T, size_t N> struct array {
  T __elems_[N];
  T *begin() noexcept { return __elems_; }
  T *end() noexcept { return __elems_ + N; }
};
template <class T> class span {
  T *data_;
  size_t size_;

public:
  T *begin() const noexcept { return data_; }
  T *end() const noexcept { return data_ + size_; }
};
template <class T> struct allocator {
  using value_type = T;
};
} // namespace __1
} // namespace std

namespace folly {
template <class T, class Alloc = std::allocator<T>> class fbvector {
  struct Impl : public Alloc {
    T *b_ = nullptr;
    T *e_ = nullptr;
    T *z_ = nullptr;
  };
  Impl impl_;

public:
  T *begin() noexcept;
  T *end() noexcept;
};
} // namespace folly

void par_c_array(int (&a)[64], int k) {
  for (int &x : a)
    x += k;
}

void par_std_array(std::array<int, 64> &a, int k) {
  for (int &x : a)
    x += k;
}

void par_ptr_range(int *a, size_t n, int k) {
  for (int *p = a, *e = a + n; p != e; ++p) {
    int &x = *p;
    x += k;
  }
}

void par_fbvector(folly::fbvector<int> &v, int k) {
  for (int &x : v)
    x += k;
}

// Negative control 1: rewritten pointer captured before rewrite inside loop.
void neg_rewritten_base(int *small, int *big, size_t n) {
  int *cur = small;
  for (int *p = cur, *e = cur + n; p != e; ++p) {
    int &x = *p;
    cur = big;
    x += cur[0];
  }
}

// Negative control 2: pointer local declared outside the loop.
void neg_saved_outside(int *a, int *b, int k) {
  int *saved = a;
  for (int *p = a, *e = b; p != e; ++p) {
    saved = p;
    *saved += k;
  }
}

// CHECK: remark: iterations touch disjoint memory: marked parallel
// CHECK: remark: iterations touch disjoint memory: marked parallel
// CHECK: remark: iterations touch disjoint memory: marked parallel
// CHECK: remark: iterations touch disjoint memory: marked parallel
// CHECK-NOT: iterations touch disjoint memory: marked parallel

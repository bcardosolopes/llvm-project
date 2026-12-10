// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   %s -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   %s -o - | FileCheck %s --check-prefix=ITER

// Edge cases of the stamps of the raised std-library layer, on a stand-in
// for libc++ that declares the overloads they need.

namespace std {
inline namespace __1 {
template <class _Tp> class allocator {};

template <class _Iter> class __wrap_iter {
  _Iter __i_;

public:
  explicit __wrap_iter(_Iter __x) noexcept : __i_(__x) {}
  __wrap_iter &operator++() noexcept {
    ++__i_;
    return *this;
  }
  _Iter base() const noexcept { return __i_; }
};

template <class _Tp, class _Allocator = allocator<_Tp>> class vector {
  _Tp *__begin_ = nullptr;
  _Tp *__end_ = nullptr;
  _Tp *__end_cap_ = nullptr;

public:
  vector(unsigned long __n, const _Tp &__x);
  vector(unsigned long __n, const _Allocator &__a);
  ~vector();
  typedef __wrap_iter<_Tp *> iterator;
};
} // namespace __1
} // namespace std

// vector(size_type, const allocator_type &) has the shape of the fill
// constructor, vector(size_type, const value_type &), but is not one.
void ctors(unsigned long n, const std::allocator<int> &a) {
  std::vector<int> fill(n, 7);
  std::vector<int> alloc(n, a);
}
// CHECK-DAG: @_ZNSt3__16vectorIiNS_9allocatorIiEEEC1EmRKi({{.*}}cir.std = "vector.ctor_fill"
// CHECK-DAG: @_ZNSt3__16vectorIiNS_9allocatorIiEEEC1EmRKS2_({{.*}}cir.std = "vector.ctor_other"

// ++ through a reference writes the caller's iterator, so the operand is not
// read-only. ++ on a local copy moves only the copy.
void bump(std::vector<int>::iterator &it) { ++it; }
bool bump_copy(const std::vector<int>::iterator &it, int *p) {
  std::vector<int>::iterator copy = it;
  ++copy;
  return copy.base() == p;
}
// ITER: cir.func dso_local @_Z4bumpRNSt3__111__wrap_iterIPiEE(
// ITER-NOT: cir.std_readonly_nocapture
// ITER: cir.return
// ITER: @_Z9bump_copyRKNSt3__111__wrap_iterIPiEES1_({{.*}}cir.std_readonly_nocapture = array<i32: 0, 1>

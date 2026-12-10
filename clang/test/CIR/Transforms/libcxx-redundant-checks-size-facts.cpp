// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android26 -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-libcxx-redundant-checks \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=COPY --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android26 -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// cir-libcxx-redundant-checks removes the element-access checks of
// operator[], front() and back() at calls where the container layer's size
// facts prove them: a local vector that holds more than k elements right
// before `v[k]`, or at least one before front() and back(). Such a call goes
// to a private copy of the accessor without the check; every other call
// keeps the checked accessor. The vector below is shaped like libc++ 19's.

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(expression, message)               \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : __builtin_verbose_trap("libc++", "assertion " #expression             \
                                          " failed: " message "\n"))

typedef __SIZE_TYPE__ size_t;

namespace std {
inline namespace __1 {

template <class _Tp> struct allocator {};

template <class _Tp, class _Allocator = allocator<_Tp>> class vector {
  _Tp *__begin_ = nullptr;
  _Tp *__end_ = nullptr;
  _Tp *__end_cap_ = nullptr;
  _Tp *__push_back_slow_path(const _Tp &__x);

public:
  vector() noexcept {}
  ~vector();
  size_t size() const noexcept { return __end_ - __begin_; }
  void push_back(const _Tp &__x) {
    _Tp *__end = __end_;
    if (__end < __end_cap_) {
      *__end = __x;
      ++__end;
    } else {
      __end = __push_back_slow_path(__x);
    }
    __end_ = __end;
  }
  void clear() noexcept { __end_ = __begin_; }
  const _Tp &operator[](size_t __n) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(__n < size(),
                                        "vector[] index out of bounds");
    return __begin_[__n];
  }
  const _Tp &front() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!(size() == 0),
                                        "front() called on an empty vector");
    return *__begin_;
  }
  const _Tp &back() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!(size() == 0),
                                        "back() called on an empty vector");
    return *(__end_ - 1);
  }
};

} // namespace __1
} // namespace std

void use(const std::vector<int> &);

// Proven: two push_backs leave two elements, so v[1], front() and back() are
// in bounds.
int two() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  return v[1] + v.front() + v.back();
}
// CHECK-LABEL: cir.func {{.*}}@_Z3twov(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5frontEv.nochk(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4backEv.nochk(
// CHECK:         cir.return

// Kept: one element does not make index 1 valid.
int pastTheEnd() {
  std::vector<int> v;
  v.push_back(1);
  return v[1];
}
// CHECK-LABEL: cir.func {{.*}}@_Z10pastTheEndv(
// CHECK-NOT:     .nochk
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: clear() empties the vector.
int cleared() {
  std::vector<int> v;
  v.push_back(1);
  v.clear();
  return v.back();
}
// CHECK-LABEL: cir.func {{.*}}@_Z7clearedv(
// CHECK-NOT:     .nochk
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4backEv(
// CHECK:         cir.return

// Kept: a call that receives the vector may change it.
int escaped() {
  std::vector<int> v;
  v.push_back(1);
  use(v);
  return v.front();
}
// CHECK-LABEL: cir.func {{.*}}@_Z7escapedv(
// CHECK-NOT:     .nochk
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5frontEv(
// CHECK:         cir.return

// Kept: nothing is known about a vector the caller passes.
int parameter(const std::vector<int> &v) { return v[0]; }
// CHECK-LABEL: cir.func {{.*}}@_Z9parameterRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK-NOT:     .nochk
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: an index that is not a constant.
int variable(size_t i) {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  return v[i];
}
// CHECK-LABEL: cir.func {{.*}}@_Z8variablem(
// CHECK-NOT:     .nochk
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// The checked accessors keep their checks; the private copies have none.
// COPY-LABEL: cir.func {{.*}}@_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// COPY:         "trap"
// COPY-LABEL: cir.func {{.*}}internal private {{.*}}@_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// COPY-NOT:     "trap"
// COPY:         cir.return

// Without the option every trap stays.
// OFF-NOT: nochk

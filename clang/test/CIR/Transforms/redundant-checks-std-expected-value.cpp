// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxRedundantChecks` eliminates proven `std::expected<T, E>` and
// `std::expected<void, E>` `value()` throw checks (`__throw_bad_expected_access`,
// including non-`[[noreturn]]` libc++ declarations ending in `cir.yield`), while
// keeping unguarded, wrong-polarity, mutated, and explicit-specialization calls
// checked.

namespace std {
inline namespace __1 {
template <class T> constexpr T &&move(T &x) noexcept {
  return static_cast<T &&>(x);
}
template <class T> constexpr const T &as_const(T &x) noexcept { return x; }

template <class Err, class Arg>
void __throw_bad_expected_access(Arg &&arg);

template <class T, class E> class expected {
  union {
    T __val_;
    E __unex_;
  } __union_;
  bool __has_val_;

public:
  bool has_value() const noexcept { return __has_val_; }
  explicit operator bool() const noexcept { return __has_val_; }
  const E &error() const & noexcept { return __union_.__unex_; }
  E &error() & noexcept { return __union_.__unex_; }

  const T &value() const & {
    if (!__has_val_) {
      std::__throw_bad_expected_access<E>(std::as_const(error()));
    }
    return __union_.__val_;
  }
  T &value() & {
    if (!__has_val_) {
      std::__throw_bad_expected_access<E>(std::as_const(error()));
    }
    return __union_.__val_;
  }
  T &&value() && {
    if (!__has_val_) {
      std::__throw_bad_expected_access<E>(std::move(error()));
    }
    return std::move(__union_.__val_);
  }
};

template <class T, class E>
  requires(__is_same(T, void))
class expected<T, E> {
  union {
    char __empty_;
    E __unex_;
  } __union_;
  bool __has_val_;

public:
  bool has_value() const noexcept { return __has_val_; }
  explicit operator bool() const noexcept { return __has_val_; }

  void value() const & {
    if (!__has_val_) {
      std::__throw_bad_expected_access<E>(__union_.__unex_);
    }
  }
  void value() && {
    if (!__has_val_) {
      std::__throw_bad_expected_access<E>(std::move(__union_.__unex_));
    }
  }
};
} // namespace __1
} // namespace std

struct CustomTag {};
namespace std {
inline namespace __1 {
template <> class expected<CustomTag, int> {
  int __val_;
  int __unex_;
  bool __has_val_;

public:
  bool has_value() const noexcept { return __has_val_; }
  const int &value() const & {
    if (!__has_val_) {
      std::__throw_bad_expected_access<int>(__unex_);
    }
    return __val_;
  }
};
} // namespace __1
} // namespace std

extern void mutate(std::expected<int, int> &);

// 1. Positive: `if (e.has_value()) return e.value();` -> `.nochk`
// CHECK-LABEL: cir.func {{.*}}@_Z12pos_if_has_vRKNSt3__18expectedIiiEE
// CHECK: cir.call @_ZNKRSt3__18expectedIiiE5valueEv.nochk(
// CHECK-LABEL: cir.func internal private @_ZNKRSt3__18expectedIiiE5valueEv.nochk(
// CHECK-NOT: __throw_bad_expected_access
// CHECK-NOT: 5errorEv
// CHECK: cir.return
// OFF-LABEL: cir.func {{.*}}@_Z12pos_if_has_vRKNSt3__18expectedIiiEE
// OFF: cir.call @_ZNKRSt3__18expectedIiiE5valueEv(
int pos_if_has_v(const std::expected<int, int> &e) {
  if (e.has_value())
    return e.value();
  return -1;
}

// 2. Positive: early-exit `if (!e) return -1;` + non-const `e.value()` -> `.nochk`
// CHECK-LABEL: cir.func {{.*}}@_Z14pos_early_exitRNSt3__18expectedIiiEE
// CHECK: cir.call @_ZNRSt3__18expectedIiiE5valueEv.nochk(
int pos_early_exit(std::expected<int, int> &e) {
  if (!e)
    return -1;
  return e.value();
}

// 3. Positive: ternary `e ? std::move(e).value() : -1` -> `.nochk`
// CHECK-LABEL: cir.func {{.*}}@_Z15pos_rref_branchRNSt3__18expectedIiiEE
// CHECK: cir.call @_ZNOSt3__18expectedIiiE5valueEv.nochk(
int pos_rref_branch(std::expected<int, int> &e) {
  return e ? std::move(e).value() : -1;
}

// 4. Positive: constrained `std::expected<void, int>::value()` (`const&` and `&&`)
// CHECK-LABEL: cir.func {{.*}}@_Z12pos_void_valRKNSt3__18expectedIviEE
// CHECK: cir.call @_ZNKRSt3__18expectedIviE5valueEv.nochk(
// CHECK-LABEL: cir.func internal private @_ZNKRSt3__18expectedIviE5valueEv.nochk(
// CHECK-NOT: __throw_bad_expected_access
// CHECK: cir.return
int pos_void_val(const std::expected<void, int> &e) {
  if (!e.has_value())
    return -1;
  e.value();
  return 1;
}

// CHECK-LABEL: cir.func {{.*}}@_Z15pos_void_rref_vRNSt3__18expectedIviEE
// CHECK: cir.call @_ZNOSt3__18expectedIviE5valueEv.nochk(
int pos_void_rref_v(std::expected<void, int> &e) {
  if (e) {
    std::move(e).value();
    return 1;
  }
  return -1;
}

// 5. Negative: unguarded `e.value()` stays checked.
// CHECK-LABEL: cir.func {{.*}}@_Z13neg_unguardedRKNSt3__18expectedIiiEE
// CHECK: cir.call @_ZNKRSt3__18expectedIiiE5valueEv(
int neg_unguarded(const std::expected<int, int> &e) { return e.value(); }

// 6. Negative: wrong-polarity guard `if (!e.has_value())` stays checked.
// CHECK-LABEL: cir.func {{.*}}@_Z13neg_wrong_polRKNSt3__18expectedIiiEE
// CHECK: cir.call @_ZNKRSt3__18expectedIiiE5valueEv(
int neg_wrong_pol(const std::expected<int, int> &e) {
  if (!e.has_value())
    return e.value();
  return 0;
}

// 7. Negative: mutated between guard and `value()` stays checked.
// CHECK-LABEL: cir.func {{.*}}@_Z11neg_mutatedRNSt3__18expectedIiiEE
// CHECK: cir.call @_ZNRSt3__18expectedIiiE5valueEv(
int neg_mutated(std::expected<int, int> &e) {
  if (e.has_value()) {
    mutate(e);
    return e.value();
  }
  return -1;
}

// 8. Negative: explicit specialization `std::expected<CustomTag, int>` stays checked.
// CHECK-LABEL: cir.func {{.*}}@_Z17neg_explicit_specRKNSt3__18expectedI9CustomTagiEE
// CHECK: cir.call @_ZNKRSt3__18expectedI9CustomTagiE5valueEv(
int neg_explicit_spec(const std::expected<CustomTag, int> &e) {
  if (e.has_value())
    return e.value();
  return -1;
}

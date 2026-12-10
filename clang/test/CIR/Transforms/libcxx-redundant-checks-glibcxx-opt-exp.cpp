// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o - | FileCheck %s --check-prefix=CLONE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies Wave 25 GCC `libstdc++` inverted early-return throw-check shapes in
// `-mllvm -cir-libcxx-redundant-checks`:
// 1. `std::optional<T>::value()`: `if (this->_M_is_engaged()) return _M_get();
//    __throw_bad_optional_access();` -> `.nochk` drops the branch and throw.
// 2. `std::expected<T, E>::value()` (both trivial `E` -> `cir.throw` and
//    non-trivial `E` -> `cir.call @__cxa_throw`) and `std::expected<void, E>::
//    value()` (`if (_M_has_value) return; throw bad_expected_access(_M_unex);`)
//    -> `.nochk` drops the entire exception allocation, cleanup, and throw.
// 3. Unguarded, mutated, negated (`!has_value()`), and explicit `optnone` stay
//    checked.

namespace std {
[[noreturn]] void __throw_bad_optional_access();

template <class E> class bad_expected_access {
  E val_;

public:
  explicit bad_expected_access(E e) : val_(static_cast<E &&>(e)) {}
  ~bad_expected_access() {}
};

template <class T, class Dp> struct _Optional_base_impl {
  constexpr bool _M_is_engaged() const noexcept {
    return static_cast<const Dp *>(this)->_M_engaged;
  }
  constexpr const T &_M_get() const noexcept {
    return static_cast<const Dp *>(this)->_M_val;
  }
};

template <class T>
struct _Optional_base : _Optional_base_impl<T, _Optional_base<T>> {
  bool _M_engaged = false;
  T _M_val{};
};

template <class T> class optional : private _Optional_base<T> {
  using _Base = _Optional_base<T>;

public:
  constexpr bool has_value() const noexcept { return this->_M_is_engaged(); }
  constexpr explicit operator bool() const noexcept {
    return this->_M_is_engaged();
  }
  const T &value() const & {
    if (this->_M_is_engaged())
      return this->_M_get();
    __throw_bad_optional_access();
  }
  void reset() noexcept;
};

template <class T, class E> class expected {
  union {
    T _M_val;
    E _M_unex;
  };
  bool _M_has_value = false;

public:
  constexpr bool has_value() const noexcept { return _M_has_value; }
  const T &value() const & {
    if (_M_has_value) [[likely]]
      return _M_val;
    throw bad_expected_access<E>(_M_unex);
  }
};

template <class E> class expected<void, E> {
  union {
    char _M_dummy;
    E _M_unex;
  };
  bool _M_has_value = false;

public:
  constexpr bool has_value() const noexcept { return _M_has_value; }
  void value() const & {
    if (_M_has_value) [[likely]]
      return;
    throw bad_expected_access<E>(_M_unex);
  }
};
} // namespace std

struct NonTrivialErr {
  int code = 0;
  NonTrivialErr(const NonTrivialErr &);
  ~NonTrivialErr();
};

// 1. Positive: libstdc++ `std::optional<int>::value()` -> `.nochk`!
// ON-LABEL: cir.func dso_local @_Z15opt_early_value
// ON: cir.call @_ZNKRSt8optionalIiE5valueEv.nochk
// OFF-LABEL: cir.func dso_local @_Z15opt_early_value
// OFF: cir.call @_ZNKRSt8optionalIiE5valueEv(
int opt_early_value(const std::optional<int> &o) {
  if (o.has_value())
    return o.value();
  return -1;
}

// 2. Positive: libstdc++ `std::expected<int, int>::value()` (trivial `E` ->
//    `cir.throw`) -> `.nochk`!
// ON-LABEL: cir.func dso_local @_Z14exp_triv_value
// ON: cir.call @_ZNKRSt8expectedIiiE5valueEv.nochk
// OFF-LABEL: cir.func dso_local @_Z14exp_triv_value
// OFF: cir.call @_ZNKRSt8expectedIiiE5valueEv(
int exp_triv_value(const std::expected<int, int> &e) {
  if (e.has_value())
    return e.value();
  return -1;
}

// 3. Positive: libstdc++ `std::expected<int, NonTrivialErr>::value()`
//    (non-trivial `E` -> `cir.call @__cxa_throw`) -> `.nochk`!
// ON-LABEL: cir.func dso_local @_Z17exp_nontriv_value
// ON: cir.call @_ZNKRSt8expectedIi13NonTrivialErrE5valueEv.nochk
int exp_nontriv_value(const std::expected<int, NonTrivialErr> &e) {
  if (e.has_value())
    return e.value();
  return -1;
}

// 4. Positive: libstdc++ `std::expected<void, NonTrivialErr>::value()` -> `.nochk`!
// ON-LABEL: cir.func dso_local @_Z14exp_void_value
// ON: cir.call @_ZNKRSt8expectedIv13NonTrivialErrE5valueEv.nochk
int exp_void_value(const std::expected<void, NonTrivialErr> &e) {
  if (e.has_value()) {
    e.value();
    return 1;
  }
  return 0;
}

// 5. Negative: negated `!has_value()` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z16opt_negated_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNKRSt8optionalIiE5valueEv(
int opt_negated_kept(const std::optional<int> &o) {
  if (!o.has_value())
    return o.value();
  return -1;
}

// 6. Negative: mutation between `has_value()` and `value()` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z16opt_mutated_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNKRSt8optionalIiE5valueEv(
int opt_mutated_kept(std::optional<int> &o) {
  if (o.has_value()) {
    o.reset();
    return o.value();
  }
  return -1;
}

// 7. Negative: explicit `optnone` MUST stay checked!
// ON-LABEL: cir.func no_inline optnone dso_local @_Z16exp_optnone_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNKRSt8expectedIiiE5valueEv(
__attribute__((optnone)) int exp_optnone_kept(const std::expected<int, int> &e) {
  if (e.has_value())
    return e.value();
  return -1;
}

// Verify `.nochk` clone bodies dropped branches and throw tails completely!
// CLONE-LABEL: cir.func{{.*}}@_ZNKRSt8optionalIiE5valueEv.nochk
// CLONE-NOT: __throw_bad_optional_access
// CLONE-NOT: cir.if
// CLONE: cir.return
// CLONE-LABEL: cir.func{{.*}}@_ZNKRSt8expectedIiiE5valueEv.nochk
// CLONE-NOT: cir.throw
// CLONE-NOT: cir.alloc.exception
// CLONE-NOT: cir.if
// CLONE: cir.return
// CLONE-LABEL: cir.func{{.*}}@_ZNKRSt8expectedIi13NonTrivialErrE5valueEv.nochk
// CLONE-NOT: __cxa_throw
// CLONE-NOT: cir.alloc.exception
// CLONE-NOT: cir.if
// CLONE: cir.return
// CLONE-LABEL: cir.func{{.*}}@_ZNKRSt8expectedIv13NonTrivialErrE5valueEv.nochk
// CLONE-NOT: __cxa_throw
// CLONE-NOT: cir.alloc.exception
// CLONE-NOT: cir.if
// CLONE: cir.return

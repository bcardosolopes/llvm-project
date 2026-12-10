// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o %t.on.cir
// RUN: FileCheck %s --check-prefix=ON < %t.on.cir
// RUN: FileCheck %s --check-prefix=CLONE < %t.on.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies Wave 34 LLVM 22 libc++ `std::expected<T, E>::value()` and
// `std::expected<void, E>::value()` support in `-mllvm
// -cir-libcxx-redundant-checks`, where `value()` checks engagement through
// `std::__1::__expected_base::__has_val()` or
// `std::__1::__expected_void_base::__has_val()` (via `cir.base_class_addr`)
// and `expected<void, E>::value()` reads the error via
// `__expected_void_base::__unex()` before `__throw_bad_expected_access`.

namespace std {
inline namespace __1 {

template <class E, class U>
[[noreturn]] void __throw_bad_expected_access(U &&);

template <class T, class E> struct __expected_base {
  union {
    T __val_;
    E __unex_;
  };
  bool __has_val_;
  constexpr bool __has_val() const noexcept { return __has_val_; }
  constexpr const T &__val() const noexcept { return __val_; }
  constexpr T &__val() noexcept { return __val_; }
  constexpr const E &__unex() const noexcept { return __unex_; }
};

template <class T, class E> class expected : private __expected_base<T, E> {
public:
  constexpr bool has_value() const noexcept { return this->__has_val(); }
  constexpr const E &error() const & noexcept { return this->__unex(); }
  constexpr const T &value() const & {
    if (!this->__has_val())
      __throw_bad_expected_access<E>(error());
    return this->__val();
  }
  constexpr T &value() & {
    if (!this->__has_val())
      __throw_bad_expected_access<E>(error());
    return this->__val();
  }
};

template <class E> struct __expected_void_base {
  union {
    E __unex_;
  };
  bool __has_val_;
  constexpr bool __has_val() const noexcept { return __has_val_; }
  constexpr const E &__unex() const noexcept { return __unex_; }
};

template <class E>
class expected<void, E> : private __expected_void_base<E> {
public:
  constexpr bool has_value() const noexcept { return this->__has_val(); }
  constexpr void value() const & {
    if (!this->__has_val())
      __throw_bad_expected_access<E>(this->__unex());
  }
};

struct __unrelated_base {
  bool __has_val() const noexcept { return false; }
};

} // namespace __1
} // namespace std

// Verify generated `.nochk` clones exist and have zero
// `__throw_bad_expected_access` (ordered by emission in the module).
// ON-LABEL: cir.func dso_local @_Z19guarded_exp_val_int
// ON: cir.call @_ZNKRSt3__18expectedIiiE5valueEv.nochk(
// OFF-LABEL: cir.func dso_local @_Z19guarded_exp_val_int
// OFF-NOT: .nochk
int guarded_exp_val_int(const std::expected<int, int> &e) {
  return e.has_value() ? e.value() : -1;
}

// 2. Positive: guarded mutable `std::expected<int, int>&::value()` calls `.nochk`.
// ON-LABEL: cir.func dso_local @_Z19guarded_exp_mut_int
// ON: cir.call @_ZNRSt3__18expectedIiiE5valueEv.nochk(
int guarded_exp_mut_int(std::expected<int, int> &e) {
  return e.has_value() ? e.value() : -1;
}

// 3. Positive: guarded `std::expected<void, int>::value()` (throwing via
//    `__expected_void_base::__unex()`) calls `.nochk`.
// ON-LABEL: cir.func dso_local @_Z20guarded_exp_val_void
// ON: cir.call @_ZNKRSt3__18expectedIviE5valueEv.nochk(
int guarded_exp_val_void(const std::expected<void, int> &e) {
  if (e.has_value()) {
    e.value();
    return 1;
  }
  return 0;
}

// 4. Negative: unguarded `value()` MUST call the checked original!
// ON-LABEL: cir.func dso_local @_Z17unguarded_exp_val
// ON: cir.call @_ZNKRSt3__18expectedIiiE5valueEv(
// ON-NOT: .nochk
int unguarded_exp_val(const std::expected<int, int> &e) {
  return e.value();
}

// 5. Negative: inverted guard (`!e.has_value()`) MUST NOT call `.nochk`!
// ON-LABEL: cir.func dso_local @_Z16inverted_exp_val
// ON: cir.call @_ZNKRSt3__18expectedIiiE5valueEv(
// ON-NOT: .nochk
int inverted_exp_val(const std::expected<int, int> &e) {
  if (!e.has_value())
    return e.value();
  return 0;
}

// 6. Negative: `optnone` caller MUST NOT call `.nochk`!
// ON-LABEL: cir.func no_inline optnone dso_local @_Z15optnone_exp_val
// ON: cir.call @_ZNKRSt3__18expectedIiiE5valueEv(
// ON-NOT: .nochk
__attribute__((optnone)) int optnone_exp_val(const std::expected<int, int> &e) {
  return e.has_value() ? e.value() : -1;
}

// CLONE-LABEL: cir.func internal private @_ZNKRSt3__18expectedIiiE5valueEv.nochk
// CLONE-NOT: __throw_bad_expected_access
// CLONE: cir.return
// CLONE-LABEL: cir.func internal private @_ZNRSt3__18expectedIiiE5valueEv.nochk
// CLONE-NOT: __throw_bad_expected_access
// CLONE: cir.return
// CLONE-LABEL: cir.func internal private @_ZNKRSt3__18expectedIviE5valueEv.nochk
// CLONE-NOT: __throw_bad_expected_access
// CLONE: cir.return

// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecks handles:
// 1. 0-arg member `requireValueMove()` / `const` wrappers delegating to static
//    `requireValueMove(Self &)` for rvalue `value() &&` / `value() const&&` /
//    `operator*() &&`.
// 2. `folly::Expected<V, E>::error()` (`&`, `const &`, `&&`, `const &&`)
//    guarded strictly by positive `e.hasError()`, erasing `requireError()`.
// 3. Negatives: `!e.hasValue()` / `!bool(e)` MUST NOT unlock `error()` (can
//    still be `eEmpty`); `e.hasError()` MUST NOT unlock `value()`;
//    `e.hasValue()` MUST NOT unlock `error()`; post-mutation MUST stay throwing.

namespace std {
template <class T> struct remove_reference { using type = T; };
template <class T> struct remove_reference<T &> { using type = T; };
template <class T> struct remove_reference<T &&> { using type = T; };
template <class T>
constexpr typename remove_reference<T>::type &&move(T &&t) noexcept {
  return static_cast<typename remove_reference<T>::type &&>(t);
}
} // namespace std

namespace folly {
template <class Ex, class... Args> [[noreturn]] void throw_exception(Args &&...);
template <class E> class BadExpectedAccess {};

namespace expected_detail {
enum class Which : unsigned char { eEmpty, eValue, eError };
template <class Value, class Error> struct ExpectedStorage {
  Which which_;
  Value value_;
  Error error_;
  const Value &value() const & { return value_; }
  Value &value() & { return value_; }
  Value &&value() && { return std::move(value_); }
  const Value &&value() const && { return std::move(value_); }
  const Error &error() const & { return error_; }
  Error &error() & { return error_; }
  Error &&error() && { return std::move(error_); }
  const Error &&error() const && { return std::move(error_); }
};
} // namespace expected_detail

template <class Value, class Error>
class Expected : expected_detail::ExpectedStorage<Value, Error> {
  using Base = expected_detail::ExpectedStorage<Value, Error>;
  void requireValue() const {
    if (!hasValue()) [[unlikely]] {
      if (hasError()) [[likely]]
        throw_exception<BadExpectedAccess<Error>>(this->error_);
      throw_exception<BadExpectedAccess<void>>();
    }
  }
  template <class Self> static void requireValueMove(Self &self) {
    if (!self.hasValue()) [[unlikely]] {
      if (self.hasError()) [[likely]]
        throw_exception<BadExpectedAccess<Error>>(std::move(self.error_));
      throw_exception<BadExpectedAccess<void>>();
    }
  }
  void requireValueMove() { return requireValueMove(*this); }
  void requireValueMove() const { return requireValueMove(*this); }
  void requireError() const {
    if (!hasError()) [[unlikely]]
      throw_exception<BadExpectedAccess<void>>();
  }

public:
  constexpr bool hasValue() const noexcept {
    return this->which_ == expected_detail::Which::eValue;
  }
  constexpr bool hasError() const noexcept {
    return this->which_ == expected_detail::Which::eError;
  }
  explicit constexpr operator bool() const noexcept { return hasValue(); }
  const Value &value() const & { requireValue(); return this->Base::value(); }
  Value &&value() && { requireValueMove(); return std::move(this->Base::value()); }
  const Value &&value() const && { requireValueMove(); return std::move(this->Base::value()); }
  Value &&operator*() && { return std::move(std::move(*this).value()); }
  const Error &error() const & { requireError(); return this->Base::error(); }
  Error &&error() && { requireError(); return std::move(this->Base::error()); }
  void clear() noexcept { this->which_ = expected_detail::Which::eEmpty; }
};
} // namespace folly

// 1. Positive: 0-arg `requireValueMove()` wrapper (`value() &&`, `const &&`, `*std::move`).
// CIR-LABEL: cir.func dso_local @_Z13pos_move_wrapN5folly8ExpectedIilEE
// CIR: _ZNO5folly8ExpectedIilE5valueEv.nochk(
// CIR: cir.return
int pos_move_wrap(folly::Expected<int, long> e) {
  return e ? std::move(e).value() : -1;
}

// CIR-LABEL: cir.func dso_local @_Z19pos_const_move_wrapRKN5folly8ExpectedIilEE
// CIR: _ZNKO5folly8ExpectedIilE5valueEv.nochk(
// CIR: cir.return
int pos_const_move_wrap(const folly::Expected<int, long> &e) {
  return e.hasValue() ? std::move(e).value() : -1;
}

// CIR-LABEL: cir.func dso_local @_Z13pos_star_rvalN5folly8ExpectedIilEE
// CIR: _ZNO5folly8ExpectedIilEdeEv.nochk(
// CIR: cir.return
int pos_star_rval(folly::Expected<int, long> e) {
  return e ? *std::move(e) : -1;
}

// 2. Positive: `error()` guarded by positive `hasError()`.
// CIR-LABEL: cir.func dso_local @_Z12pos_err_crefRKN5folly8ExpectedIilEE
// CIR: _ZNKR5folly8ExpectedIilE5errorEv.nochk(
// CIR: cir.return
long pos_err_cref(const folly::Expected<int, long> &e) {
  return e.hasError() ? e.error() : 0;
}

// CIR-LABEL: cir.func dso_local @_Z12pos_err_rvalN5folly8ExpectedIilEE
// CIR: _ZNO5folly8ExpectedIilE5errorEv.nochk(
// CIR: cir.return
long pos_err_rval(folly::Expected<int, long> e) {
  if (!e.hasError())
    return 0;
  return std::move(e).error();
}

// 3. NEGATIVES: `!hasValue()` / `!bool(e)` MUST NOT prove `hasError()` (eEmpty)!
// CIR-LABEL: cir.func dso_local @_Z17neg_err_not_valueRKN5folly8ExpectedIilEE
// CIR: cir.call @_ZNKR5folly8ExpectedIilE5errorEv(
// CIR-NOT: .nochk(
// CIR: cir.return
long neg_err_not_value(const folly::Expected<int, long> &e) {
  return !e.hasValue() ? e.error() : 0;
}

// CIR-LABEL: cir.func dso_local @_Z16neg_err_not_boolRKN5folly8ExpectedIilEE
// CIR: cir.call @_ZNKR5folly8ExpectedIilE5errorEv(
// CIR-NOT: .nochk(
// CIR: cir.return
long neg_err_not_bool(const folly::Expected<int, long> &e) {
  if (!e)
    return e.error();
  return 0;
}

// Cross-fact NEGATIVES: `hasError()` MUST NOT unlock `value()`; `hasValue()`
// MUST NOT unlock `error()`; post-clear MUST stay throwing!
// CIR-LABEL: cir.func dso_local @_Z17neg_val_on_haserrRKN5folly8ExpectedIilEE
// CIR: cir.call @_ZNKR5folly8ExpectedIilE5valueEv(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_val_on_haserr(const folly::Expected<int, long> &e) {
  return e.hasError() ? e.value() : -1;
}

// CIR-LABEL: cir.func dso_local @_Z17neg_err_on_hasvalRKN5folly8ExpectedIilEE
// CIR: cir.call @_ZNKR5folly8ExpectedIilE5errorEv(
// CIR-NOT: .nochk(
// CIR: cir.return
long neg_err_on_hasval(const folly::Expected<int, long> &e) {
  return e.hasValue() ? e.error() : 0;
}

// CIR-LABEL: cir.func dso_local @_Z13neg_err_clearRN5folly8ExpectedIilEE
// CIR: cir.call @_ZNKR5folly8ExpectedIilE5errorEv(
// CIR-NOT: .nochk(
// CIR: cir.return
long neg_err_clear(folly::Expected<int, long> &e) {
  if (e.hasError()) {
    e.clear();
    return e.error();
  }
  return 0;
}

// CLONE-LABEL: cir.func internal private @_ZNO5folly8ExpectedIilE5valueEv.nochk
// CLONE-NOT: requireValueMove
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKO5folly8ExpectedIilE5valueEv.nochk
// CLONE-NOT: requireValueMove
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKR5folly8ExpectedIilE5errorEv.nochk
// CLONE-NOT: requireError
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNO5folly8ExpectedIilE5errorEv.nochk
// CLONE-NOT: requireError
// CLONE: cir.return

// OFF-NOT: .nochk

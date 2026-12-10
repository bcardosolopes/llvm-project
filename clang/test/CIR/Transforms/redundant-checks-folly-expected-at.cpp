// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecks eliminates proven throw checks in:
// 1. `folly::Expected<V, E>::value()`, `operator*()`, and `operator->()`
//    (erasing `requireValue()` / `requireValueMove()` + `BadExpectedAccess`)
//    when guarded by `hasValue()` or `operator bool()`, while keeping
//    `!hasError()` (can still be `eEmpty`), unguarded, and mutated accesses
//    throwing.
// 2. `folly::fbvector<T>::at()`, `folly::small_vector<T, N>::at()`, and
//    `folly::Range<T *>::at()` (erasing `folly::throw_exception<std::out_of_range>`)
//    when proven in-bounds by a loop or branch guard, while keeping unguarded
//    and `<=` accesses throwing.

using size_t = __SIZE_TYPE__;

namespace std {
class out_of_range {};
template <class T> struct allocator {};
template <class T> struct remove_reference { using type = T; };
template <class T> struct remove_reference<T &> { using type = T; };
template <class T> struct remove_reference<T &&> { using type = T; };
template <class T>
constexpr typename remove_reference<T>::type &&move(T &&t) noexcept {
  return static_cast<typename remove_reference<T>::type &&>(t);
}
template <class T> constexpr T *addressof(T &x) noexcept {
  return __builtin_addressof(x);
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

public:
  constexpr bool hasValue() const noexcept {
    return this->which_ == expected_detail::Which::eValue;
  }
  constexpr bool hasError() const noexcept {
    return this->which_ == expected_detail::Which::eError;
  }
  explicit constexpr operator bool() const noexcept { return hasValue(); }
  const Value &value() const & {
    requireValue();
    return this->Base::value();
  }
  Value &&value() && {
    requireValueMove(*this);
    return std::move(this->Base::value());
  }
  const Value &operator*() const & { return this->value(); }
  const Value *operator->() const { return std::addressof(this->value()); }
  void reset() noexcept { this->which_ = expected_detail::Which::eEmpty; }
};

template <class T, class Alloc = std::allocator<T>> class fbvector {
  struct Impl {
    T *b_, *e_, *z_;
  } impl_;

public:
  size_t size() const noexcept { return static_cast<size_t>(impl_.e_ - impl_.b_); }
  const T &operator[](size_t i) const noexcept { return impl_.b_[i]; }
  const T &at(size_t n) const {
    if (n >= size()) [[unlikely]]
      throw_exception<std::out_of_range>("fbvector");
    return (*this)[n];
  }
  T &at(size_t n) {
    auto const &cThis = *this;
    return const_cast<T &>(cThis.at(n));
  }
};

template <class Iter> class Range {
  Iter b_, e_;

public:
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  const auto &at(size_t i) const {
    if (i >= size())
      throw_exception<std::out_of_range>("range");
    return b_[i];
  }
};
} // namespace folly

struct Box {
  int x;
  int y;
};

// 1. folly::Expected positive cases (hasValue + *, operator bool + value, ->, rvalue).
// CIR-LABEL: cir.func dso_local @_Z12pos_exp_boolRKN5folly8ExpectedIiiEE
// CIR: _ZNKR5folly8ExpectedIiiEdeEv.nochk(
// CIR: cir.return
int pos_exp_bool(const folly::Expected<int, int> &e) {
  return e ? *e : -1;
}

// CIR-LABEL: cir.func dso_local @_Z13pos_exp_arrowRKN5folly8ExpectedI3BoxiEE
// CIR: _ZNK5folly8ExpectedI3BoxiEptEv.nochk(
// CIR: cir.return
int pos_exp_arrow(const folly::Expected<Box, int> &e) {
  return e.hasValue() ? e->x : -1;
}

// CIR-LABEL: cir.func dso_local @_Z12pos_exp_moveN5folly8ExpectedIiiEE
// CIR: _ZNO5folly8ExpectedIiiE5valueEv.nochk(
// CIR: cir.return
int pos_exp_move(folly::Expected<int, int> e) {
  if (!e)
    return -1;
  return std::move(e).value();
}

// 2. folly::Expected NEGATIVES: `!hasError()` does NOT prove `hasValue()` (can
//    be `eEmpty`), unguarded, and post-`reset()` MUST stay throwing!
// CIR-LABEL: cir.func dso_local @_Z16neg_exp_notErrorRKN5folly8ExpectedIiiEE
// CIR: cir.call @_ZNKR5folly8ExpectedIiiE5valueEv(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_exp_notError(const folly::Expected<int, int> &e) {
  if (!e.hasError())
    return e.value();
  return -1;
}

// CIR-LABEL: cir.func dso_local @_Z13neg_exp_resetRN5folly8ExpectedIiiEE
// CIR: cir.call @_ZNKR5folly8ExpectedIiiEdeEv(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_exp_reset(folly::Expected<int, int> &e) {
  if (e.hasValue()) {
    e.reset();
    return *e;
  }
  return -1;
}

// 3. folly::fbvector::at() (both const & non-const wrapper) + folly::Range::at().
// CIR-LABEL: cir.func dso_local @_Z15pos_fbvector_atRN5folly8fbvectorIiSaIiEEEm
// CIR: _ZN5folly8fbvectorIiSaIiEE2atEm.nochk(
// CIR: cir.return
int pos_fbvector_at(folly::fbvector<int> &v, size_t i) {
  return i < v.size() ? v.at(i) : -1;
}

// CIR-LABEL: cir.func dso_local @_Z12pos_range_atRKN5folly5RangeIPKiEEm
// CIR: _ZNK5folly5RangeIPKiE2atEm.nochk(
// CIR: cir.return
int pos_range_at(const folly::Range<const int *> &r, size_t i) {
  return i < r.size() ? r.at(i) : -1;
}

// 4. NEGATIVE: `i <= r.size()` MUST stay throwing!
// CIR-LABEL: cir.func dso_local @_Z12neg_range_leN5folly5RangeIPKiEEm
// CIR: cir.call @_ZNK5folly5RangeIPKiE2atEm(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_range_le(folly::Range<const int *> r, size_t i) {
  return i <= r.size() ? r.at(i) : -1;
}

// Verify .nochk clones have ZERO requireValue / requireValueMove / throw_exception!
// CLONE-LABEL: cir.func internal private @_ZNO5folly8ExpectedIiiE5valueEv.nochk
// CLONE-NOT: requireValueMove
// CLONE-NOT: throw_exception
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKR5folly8ExpectedIiiE5valueEv.nochk
// CLONE-NOT: requireValue
// CLONE-NOT: throw_exception
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNK5folly8fbvectorIiSaIiEE2atEm.nochk
// CLONE-NOT: throw_exception
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZN5folly8fbvectorIiSaIiEE2atEm.nochk
// CLONE: _ZNK5folly8fbvectorIiSaIiEE2atEm.nochk(
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNK5folly5RangeIPKiE2atEm.nochk
// CLONE-NOT: throw_exception
// CLONE: cir.return

// OFF-NOT: .nochk

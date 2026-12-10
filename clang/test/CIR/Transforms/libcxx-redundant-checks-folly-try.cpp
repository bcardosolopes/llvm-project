// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o - | FileCheck %s --check-prefix=CLONE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O0 -fclangir -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o - | FileCheck %s --check-prefix=O0
//
// Verifies `-mllvm -cir-libcxx-redundant-checks` on `folly::Try<T>` (3-state:
// VALUE, EXCEPTION, NOTHING):
// 1. `if (t.hasValue())` redirects `value()`, `operator*()`, `operator->()` to
//    `.nochk` clones whose body drops `throwUnlessValue()`.
// 2. `if (t.hasException())` redirects `exception()` to `.nochk` whose body
//    drops `throw_exception<TryException>`.
// 3. 3-state soundness: `!t.hasException()` MUST NOT rewrite `t.value()`
//    (could be `Contains::NOTHING`), and `!t.hasValue()` MUST NOT rewrite
//    `t.exception()`.
// 4. Mutation/opaque call invalidation, explicit specialization (`Try<void>`),
//    and `optnone` stay untouched.

namespace folly {
class exception_wrapper {
public:
  [[noreturn]] void throw_exception() const;
  int tag = 0;
};
class TryException {};
class UsingUninitializedTry {};
template <class Ex, class... Args>
[[noreturn]] void throw_exception(Args &&...);

namespace detail {
template <class T> struct TryBase {
  enum class Contains { VALUE, EXCEPTION, NOTHING };
  Contains contains_ = Contains::NOTHING;
  union {
    T value_;
    exception_wrapper e_;
  };
};
} // namespace detail

template <class T> class Try : detail::TryBase<T> {
  using typename detail::TryBase<T>::Contains;

public:
  bool hasValue() const noexcept { return this->contains_ == Contains::VALUE; }
  bool hasException() const noexcept {
    return this->contains_ == Contains::EXCEPTION;
  }
  template <class Ex> bool hasException() const noexcept {
    return hasException();
  }
  void throwUnlessValue() const {
    switch (this->contains_) {
    case Contains::VALUE:
      return;
    case Contains::EXCEPTION:
      this->e_.throw_exception();
    case Contains::NOTHING:
    default:
      throw_exception<UsingUninitializedTry>();
    }
  }
  const T &value() const & {
    throwUnlessValue();
    return this->value_;
  }
  T &value() & {
    throwUnlessValue();
    return this->value_;
  }
  const T &operator*() const & { return value(); }
  const T *operator->() const { return &value(); }
  const exception_wrapper &exception() const & {
    if (!hasException()) {
      throw_exception<TryException>("Try does not contain an exception");
    }
    return this->e_;
  }
  void emplaceException();
};

// Explicit specialization (like `Try<void>`): MUST NOT be recognized.
template <> class Try<void> {
  bool hasValue_ = false;
  exception_wrapper e_;

public:
  bool hasValue() const noexcept { return hasValue_; }
  bool hasException() const noexcept { return !hasValue_; }
  const exception_wrapper &exception() const & {
    if (!hasException())
      throw_exception<TryException>("void Try has no exception");
    return e_;
  }
};
} // namespace folly

struct Box {
  int x;
};

void opaque_mutate(folly::Try<int> &t);

// 1. Positive: `hasValue()` -> `value()` uses `.nochk` clone.
// ON-LABEL: cir.func dso_local @_Z13try_has_value
// ON: cir.call @_ZNKR5folly3TryIiE5valueEv.nochk
// O0-LABEL: cir.func{{.*}}@_Z13try_has_value
// O0: cir.call @_ZNKR5folly3TryIiE5valueEv.nochk
// OFF-LABEL: cir.func dso_local @_Z13try_has_value
// OFF: cir.call @_ZNKR5folly3TryIiE5valueEv(
int try_has_value(const folly::Try<int> &t) {
  if (t.hasValue())
    return t.value();
  return -1;
}

// 2. Positive: `hasValue()` -> `operator*()` and `operator->()` use `.nochk`.
// ON-LABEL: cir.func dso_local @_Z14try_star_arrow
// ON: cir.call @_ZNKR5folly3TryI3BoxEdeEv.nochk
// ON: cir.call @_ZNK5folly3TryI3BoxEptEv.nochk
int try_star_arrow(const folly::Try<Box> &t) {
  if (t.hasValue())
    return (*t).x + t->x;
  return -1;
}

// 3. Positive: `hasException()` -> `exception()` uses `.nochk` clone.
// ON-LABEL: cir.func dso_local @_Z17try_has_exception
// ON: cir.call @_ZNKR5folly3TryIiE9exceptionEv.nochk
// OFF-LABEL: cir.func dso_local @_Z17try_has_exception
// OFF: cir.call @_ZNKR5folly3TryIiE9exceptionEv(
int try_has_exception(const folly::Try<int> &t) {
  if (t.hasException())
    return t.exception().tag;
  return -1;
}

// 4. Negative (3-state soundness!): `!hasException()` MUST NOT rewrite `value()`
//    (a `Contains::NOTHING` Try has `hasException() == false` and throws!).
// ON-LABEL: cir.func dso_local @_Z22try_not_exception_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNKR5folly3TryIiE5valueEv(
int try_not_exception_kept(const folly::Try<int> &t) {
  if (!t.hasException())
    return t.value();
  return -1;
}

// 5. Negative (3-state soundness!): `!hasValue()` MUST NOT rewrite `exception()`.
// ON-LABEL: cir.func dso_local @_Z18try_not_value_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNKR5folly3TryIiE9exceptionEv(
int try_not_value_kept(const folly::Try<int> &t) {
  if (!t.hasValue())
    return t.exception().tag;
  return -1;
}

// 6. Negative: mutation between `hasValue()` and `value()` MUST stay checked.
// ON-LABEL: cir.func dso_local @_Z16try_mutated_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNR5folly3TryIiE5valueEv(
int try_mutated_kept(folly::Try<int> &t) {
  if (t.hasValue()) {
    t.emplaceException();
    return t.value();
  }
  return -1;
}

// 7. Negative: opaque call between guard and access MUST stay checked.
// ON-LABEL: cir.func dso_local @_Z15try_opaque_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNR5folly3TryIiE5valueEv(
int try_opaque_kept(folly::Try<int> &t) {
  if (t.hasValue()) {
    opaque_mutate(t);
    return t.value();
  }
  return -1;
}

// 8. Negative: explicit specialization `Try<void>` MUST stay checked.
// ON-LABEL: cir.func dso_local @_Z13try_void_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNKR5folly3TryIvE9exceptionEv(
int try_void_kept(const folly::Try<void> &t) {
  if (t.hasException())
    return t.exception().tag;
  return -1;
}

// 9. Negative: `optnone` function MUST stay checked.
// ON-LABEL: cir.func{{.*}}@_Z16try_optnone_kept
// ON-NOT: .nochk
// ON: cir.call @_ZNKR5folly3TryIiE5valueEv(
__attribute__((optnone)) int try_optnone_kept(const folly::Try<int> &t) {
  if (t.hasValue())
    return t.value();
  return -1;
}

// Verify `.nochk` clone bodies actually dropped the throw checks!
// CLONE-LABEL: cir.func{{.*}}@_ZNKR5folly3TryIiE5valueEv.nochk
// CLONE-NOT: throwUnlessValue
// CLONE: cir.return
// CLONE-LABEL: cir.func{{.*}}@_ZNKR5folly3TryIiE9exceptionEv.nochk
// CLONE-NOT: throw_exception
// CLONE-NOT: cir.if
// CLONE: cir.return

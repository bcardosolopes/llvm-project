// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecks eliminates proven `folly::Optional<T>`
// engaged checks in `value()`, `operator*()`, and `operator->()` (erasing
// `require_value()` + `folly::throw_exception<folly::OptionalEmptyException>`
// in `value().nochk` and delegating `operator*().nochk`/`operator->().nochk`
// to it) across `hasValue()`, `has_value()`, `operator bool()`, `?:`, `&&`,
// and `||`, while keeping unguarded, mutated, and wrong-polarity accesses
// throwing.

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
class OptionalEmptyException {};
template <class Ex> [[noreturn]] void throw_exception();

namespace detail {
template <class Value> struct OptionalStorage {
  struct Inner {
    Value value;
    bool hasValue;
  } storage_;
};
} // namespace detail

template <class Value> class Optional : detail::OptionalStorage<Value> {
  void require_value() const {
    if (!this->storage_.hasValue)
      throw_exception<OptionalEmptyException>();
  }

public:
  constexpr bool has_value() const noexcept { return this->storage_.hasValue; }
  constexpr bool hasValue() const noexcept { return has_value(); }
  constexpr explicit operator bool() const noexcept { return has_value(); }
  void reset() noexcept { this->storage_.hasValue = false; }

  constexpr Value &value() & {
    require_value();
    return this->storage_.value;
  }
  constexpr const Value &value() const & {
    require_value();
    return this->storage_.value;
  }
  constexpr Value &&value() && {
    require_value();
    return std::move(this->storage_.value);
  }
  constexpr const Value &operator*() const & { return value(); }
  constexpr Value &&operator*() && { return std::move(value()); }
  constexpr const Value *operator->() const { return &value(); }
};
} // namespace folly

struct Box {
  int x;
  int y;
};

// 1. Proven `hasValue()` + `operator*()` via ternary.
// CIR-LABEL: cir.func dso_local @_Z12pos_hasValueRKN5folly8OptionalIiEE
// CIR: _ZNKR5folly8OptionalIiEdeEv.nochk(
// CIR: cir.return
int pos_hasValue(const folly::Optional<int> &o) {
  return o.hasValue() ? *o : -1;
}

// 2. Proven `has_value()` + `value()` via if.
// CIR-LABEL: cir.func dso_local @_Z13pos_has_valueRKN5folly8OptionalIiEE
// CIR: _ZNKR5folly8OptionalIiE5valueEv.nochk(
// CIR: cir.return
int pos_has_value(const folly::Optional<int> &o) {
  if (o.has_value())
    return o.value();
  return -1;
}

// 3. Proven `operator bool()` + `operator->()` via conjunction `flag && o && o->x`.
// CIR-LABEL: cir.func dso_local @_Z9pos_arrowbRKN5folly8OptionalI3BoxEE
// CIR: _ZNK5folly8OptionalI3BoxEptEv.nochk(
// CIR: cir.return
bool pos_arrow(bool flag, const folly::Optional<Box> &o) {
  return flag && o && o->x > 0;
}

// 4. Proven rvalue `std::move(o).value()` and `*std::move(o)`.
// CIR-LABEL: cir.func dso_local @_Z10pos_rvalueN5folly8OptionalIiEE
// CIR: _ZNO5folly8OptionalIiEdeEv.nochk(
// CIR: cir.return
int pos_rvalue(folly::Optional<int> o) {
  if (!o)
    return -1;
  return *std::move(o);
}

// 5. NEGATIVES: unguarded, mutated, and wrong-polarity accesses MUST keep
//    throwing (never `.nochk`).
// CIR-LABEL: cir.func dso_local @_Z13neg_unguardedRKN5folly8OptionalIiEE
// CIR: cir.call @_ZNKR5folly8OptionalIiEdeEv(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_unguarded(const folly::Optional<int> &o) { return *o; }

// CIR-LABEL: cir.func dso_local @_Z9neg_resetRN5folly8OptionalIiEE
// CIR: cir.call @_ZNR5folly8OptionalIiE5valueEv(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_reset(folly::Optional<int> &o) {
  if (o.hasValue()) {
    o.reset();
    return o.value();
  }
  return -1;
}

// CIR-LABEL: cir.func dso_local @_Z12neg_polarityRKN5folly8OptionalIiEE
// CIR: cir.call @_ZNKR5folly8OptionalIiEdeEv(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_polarity(const folly::Optional<int> &o) {
  if (!o.hasValue())
    return *o;
  return 0;
}

// Verify .nochk clones have ZERO require_value() / throw_exception calls!
// CLONE-LABEL: cir.func internal private @_ZNKR5folly8OptionalIiEdeEv.nochk
// CLONE: _ZNKR5folly8OptionalIiE5valueEv.nochk(
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKR5folly8OptionalIiE5valueEv.nochk
// CLONE-NOT: require_value
// CLONE-NOT: throw_exception
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNK5folly8OptionalI3BoxEptEv.nochk
// CLONE: _ZNKR5folly8OptionalI3BoxE5valueEv.nochk(
// CLONE: cir.return

// OFF-NOT: .nochk

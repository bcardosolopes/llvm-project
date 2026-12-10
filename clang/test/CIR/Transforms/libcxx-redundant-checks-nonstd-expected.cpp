// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -mllvm -cir-libcxx-redundant-checks \
// RUN:   -emit-cir %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-libcxx-redundant-checks` eliminates redundant `value()` checks
// on `nonstd::expected_lite::expected<T, E>` and `expected<void, E>` when
// dominated by `has_value()`, `operator bool()`, or `!hasError()` with no
// intervening mutation, while keeping unguarded, mutated, and explicit
// specialization cases checked.

namespace nonstd::expected_lite {

template <typename Error>
struct error_traits {
  static void rethrow(Error const& e);
};

namespace detail {

template <typename T, typename E>
struct storage_t_impl {
  T val;
  E err;
  bool has;
  bool has_value() const noexcept { return has; }
  T const& value() const& { return val; }
  T& value() & { return val; }
  E const& error() const& { return err; }
  E& error() & { return err; }
};

template <typename E>
struct storage_t_impl<void, E> {
  E err;
  bool has;
  bool has_value() const noexcept { return has; }
  E const& error() const& { return err; }
  E& error() & { return err; }
};

template <typename T, typename E>
struct storage_t : storage_t_impl<T, E> {};

} // namespace detail

template <typename T, typename E>
class expected {
  detail::storage_t<T, E> contained;

 public:
  bool has_value() const noexcept { return contained.has_value(); }
  explicit operator bool() const noexcept { return has_value(); }
  bool hasError() const noexcept { return !has_value(); }

  T const& value() const& {
    return has_value()
               ? (contained.value())
               : (error_traits<E>::rethrow(contained.error()), contained.value());
  }
  T& value() & {
    return has_value()
               ? (contained.value())
               : (error_traits<E>::rethrow(contained.error()), contained.value());
  }
  void clear() { contained.has = false; }
};

template <typename E>
class expected<void, E> {
  detail::storage_t<void, E> contained;

 public:
  bool has_value() const noexcept { return contained.has_value(); }
  explicit operator bool() const noexcept { return has_value(); }
  bool hasError() const noexcept { return !has_value(); }

  void value() const {
    if (!has_value())
      error_traits<E>::rethrow(contained.error());
  }
};

struct CustomErr {};
template <>
struct error_traits<CustomErr> {
  static void rethrow(CustomErr const&);
};

struct CustomVal {};
template <>
class expected<CustomVal, int> {
  CustomVal v;
  int e;
  bool h;

 public:
  bool has_value() const noexcept { return h; }
  CustomVal const& value() const& {
    return has_value() ? v : (error_traits<int>::rethrow(e), v);
  }
};

} // namespace nonstd::expected_lite

void opaque_call();

// --- Positive tests ---

// CHECK-LABEL: cir.func dso_local @_Z18nonstd_exp_has_val
// CHECK: cir.call @_ZNKR6nonstd13expected_lite8expectedIiiE5valueEv.nochk(
// OFF-LABEL: cir.func dso_local @_Z18nonstd_exp_has_val
// OFF-NOT: .nochk(
int nonstd_exp_has_val(const nonstd::expected_lite::expected<int, int>& r) {
  if (r.has_value())
    return r.value();
  return 0;
}

// Verify `.nochk` clone body drops `rethrow` and returns the true-arm value:
// CHECK-LABEL: cir.func internal private @_ZNKR6nonstd13expected_lite8expectedIiiE5valueEv.nochk(
// CHECK-NOT: rethrow
// CHECK-NOT: cir.ternary
// CHECK: cir.call @_ZNKR6nonstd13expected_lite6detail14storage_t_implIiiE5valueEv(
// CHECK: cir.return %{{.*}} : !cir.ptr<!s32i>

// CHECK-LABEL: cir.func dso_local @_Z21nonstd_exp_not_haserr
// CHECK: cir.call @_ZNR6nonstd13expected_lite8expectedIiiE5valueEv.nochk(
int nonstd_exp_not_haserr(nonstd::expected_lite::expected<int, int>& r) {
  if (r.hasError())
    return -1;
  return r.value();
}

// CHECK-LABEL: cir.func dso_local @_Z18nonstd_exp_void_op
// CHECK: cir.call @_ZNK6nonstd13expected_lite8expectedIviE5valueEv.nochk(
void nonstd_exp_void_op(const nonstd::expected_lite::expected<void, int>& r) {
  if (r)
    r.value();
}

// --- Negative / soundness tests ---

// CHECK-LABEL: cir.func dso_local @_Z20nonstd_exp_unguarded
// CHECK-NOT: .nochk(
int nonstd_exp_unguarded(const nonstd::expected_lite::expected<int, int>& r) {
  return r.value();
}

// CHECK-LABEL: cir.func dso_local @_Z22nonstd_exp_after_clear
// CHECK-NOT: .nochk(
int nonstd_exp_after_clear(nonstd::expected_lite::expected<int, int>& r) {
  if (r.has_value()) {
    r.clear();
    return r.value();
  }
  return 0;
}

// CHECK-LABEL: cir.func dso_local @_Z23nonstd_exp_after_opaque
// CHECK-NOT: .nochk(
int nonstd_exp_after_opaque(const nonstd::expected_lite::expected<int, int>& r) {
  if (r.has_value()) {
    opaque_call();
    return r.value();
  }
  return 0;
}

// Custom user `error_traits<CustomErr>` specialization MUST be refused!
// CHECK-LABEL: cir.func dso_local @_Z21nonstd_exp_custom_err
// CHECK-NOT: .nochk(
int nonstd_exp_custom_err(
    const nonstd::expected_lite::expected<int, nonstd::expected_lite::CustomErr>& r) {
  if (r.has_value())
    return r.value();
  return 0;
}

// Explicit specialization `expected<CustomVal, int>` MUST be refused!
// CHECK-LABEL: cir.func dso_local @_Z24nonstd_exp_explicit_spec
// CHECK-NOT: .nochk(
const nonstd::expected_lite::CustomVal& nonstd_exp_explicit_spec(
    const nonstd::expected_lite::expected<nonstd::expected_lite::CustomVal, int>& r) {
  if (r.has_value())
    return r.value();
  return r.value();
}

// RUN: %clang_cc1 -std=c++23 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=NOCHK --input-file=%t.cir
// RUN: %clang_cc1 -std=c++23 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `-cir-libcxx-redundant-checks` proves hardened `libc++` C++23
// `std::expected<T, E>` and `std::expected<void, E>` checks:
// - `if (ex)` / `if (ex.has_value())` proves `operator*` and `operator->`.
// - `if (!ex)` / `if (!ex.has_value())` / `else` of `if (ex)` proves `error()`.
// - Wrong polarity (`if (ex) ex.error()`, `if (!ex) *ex`), unguarded access,
//   and post-mutation access stay checked.

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  ((cond) ? (void)0 : __builtin_verbose_trap("libc++", msg))

struct Pair {
  int a;
  int b;
};

namespace std {
inline namespace __1 {
template <class T, class E> class expected {
  union {
    T val_;
    E err_;
  };
  bool has_val_;

public:
  bool has_value() const noexcept { return has_val_; }
  explicit operator bool() const noexcept { return has_val_; }
  void reset_to_err(E e) noexcept {
    has_val_ = false;
    err_ = e;
  }
  void reset_to_val(T v) noexcept {
    has_val_ = true;
    val_ = v;
  }
  const T &operator*() const & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        has_val_, "expected::operator* requires the expected to contain a value");
    return val_;
  }
  const T *operator->() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        has_val_,
        "expected::operator-> requires the expected to contain a value");
    return &val_;
  }
  const E &error() const & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !has_val_, "expected::error requires the expected to contain an error");
    return err_;
  }
};

template <class T, class E>
  requires(__is_same(T, void))
class expected<T, E> {
  E err_;
  bool has_val_;

public:
  bool has_value() const noexcept { return has_val_; }
  explicit operator bool() const noexcept { return has_val_; }
  void operator*() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        has_val_, "expected::operator* requires the expected to contain a value");
  }
  const E &error() const & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !has_val_, "expected::error requires the expected to contain an error");
    return err_;
  }
};
} // namespace __1
} // namespace std

// 1. Positive: `if (ex)` proves `*ex` and `ex->a`, `else` proves `ex.error()`.
// NOCHK-LABEL: cir.func dso_local @_Z16pos_expected_val
// NOCHK: cir.call {{.*}}expected{{.*}}deEv.nochk
// NOCHK: cir.call {{.*}}expected{{.*}}ptEv.nochk
// NOCHK: cir.call {{.*}}expected{{.*}}5errorEv.nochk
// NOCHK: cir.return
int pos_expected_val(const std::expected<Pair, int> &ex) {
  if (ex)
    return (*ex).a + ex->b;
  else
    return ex.error();
}

// NOCHK-LABEL: cir.func dso_local @_Z17pos_expected_void
// NOCHK: cir.call {{.*}}expectedIv{{.*}}5errorEv.nochk
// NOCHK: cir.call {{.*}}expectedIv{{.*}}deEv.nochk
// NOCHK: cir.return
int pos_expected_void(const std::expected<void, int> &ex) {
  if (!ex.has_value())
    return ex.error();
  *ex;
  return 1;
}

// 2. NEGATIVES: wrong polarity and post-mutation access MUST stay checked!
// NOCHK-LABEL: cir.func dso_local @_Z18neg_wrong_polarity
// NOCHK-NOT: .nochk
// NOCHK: cir.return
int neg_wrong_polarity(const std::expected<Pair, int> &ex) {
  if (ex)
    return ex.error();
  return (*ex).a;
}

// NOCHK-LABEL: cir.func dso_local @_Z15neg_post_mutate
// NOCHK-NOT: .nochk
// NOCHK: cir.return
int neg_post_mutate(std::expected<Pair, int> &ex) {
  if (ex) {
    ex.reset_to_err(-1);
    return (*ex).a;
  }
  ex.reset_to_val(Pair{1, 2});
  return ex.error();
}

// OFF-LABEL: cir.func dso_local @_Z16pos_expected_val
// OFF-NOT: .nochk
// OFF: cir.return

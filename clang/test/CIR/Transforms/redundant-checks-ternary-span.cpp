// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies -cir-libcxx-redundant-checks proofs for:
// 1. Short-circuit `cir.ternary` guards (`&&`, `||`, `?:`) on vector and
//    std::optional, including left-associative chained `&&` and early-return
//    disjunctions (`if (!flag || !o) return;`, `if (!(flag && i < v.size()))`).
// 2. Fixed-extent `std::span<T, N>` (N > 0, N != dynamic_extent), while
//    rejecting `std::span<T, 0>` and `std::span<T, dynamic_extent>`.
// 3. Adversarial negatives: mutating RHS inside `&&`/`||` and wrong polarity
//    `(i < v.size() && v[i] == 1) || v[i] == 2` stay checked.

using size_t = __SIZE_TYPE__;

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  (__builtin_expect(bool(cond), 1)                                             \
       ? (void)0                                                               \
       : __builtin_verbose_trap("valid-element-access", msg))

namespace std {
inline namespace __1 {

inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T> struct allocator {};

template <class T, class Alloc = allocator<T>> class vector {
  T *b_;
  T *e_;

public:
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  bool empty() const noexcept { return b_ == e_; }
  const T &operator[](size_t i) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(i < size(),
                                        "vector[] index out of bounds");
    return b_[i];
  }
  const T &front() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(),
                                        "front() called on an empty vector");
    return *b_;
  }
};

template <class T, size_t Extent = dynamic_extent> class span {
  T *p_;
  size_t n_;

public:
  size_t size() const noexcept { return Extent == dynamic_extent ? n_ : Extent; }
  bool empty() const noexcept { return size() == 0; }
  T &operator[](size_t i) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(i < size(),
                                        "span::operator[](index): index out of range");
    return p_[i];
  }
  T &front() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "span::front() on empty span");
    return *p_;
  }
  T &back() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "span::back() on empty span");
    return p_[size() - 1];
  }
};

template <class T, bool Trivial = true> struct __optional_storage_base {
  T __val_;
  bool __engaged_;
  bool has_value() const noexcept { return __engaged_; }
  const T &__get() const & noexcept { return __val_; }
};

template <class T> class optional : private __optional_storage_base<T> {
public:
  using __optional_storage_base<T>::has_value;
  explicit operator bool() const noexcept { return this->has_value(); }
  void reset() noexcept { this->__engaged_ = false; }
  const T &operator*() const & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        this->has_value(), "optional operator* called on a disengaged value");
    return this->__get();
  }
};

} // namespace __1
} // namespace std

bool mutate_vec(std::vector<int> &v);
bool mutate_opt(std::optional<int> &o);

// 1. Short-circuit `&&` and `||` enclosing `cir.ternary`.
// CIR-LABEL: cir.func dso_local @_Z11and_vec_idxRKNSt3__16vectorIiNS_9allocatorIiEEEEm
// CIR: _ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CIR: cir.return
bool and_vec_idx(const std::vector<int> &v, size_t i) {
  return i < v.size() && v[i] == 42;
}

// CIR-LABEL: cir.func dso_local @_Z12or_vec_frontRKNSt3__16vectorIiNS_9allocatorIiEEEE
// CIR: _ZNKSt3__16vectorIiNS_9allocatorIiEEE5frontEv.nochk(
// CIR: cir.return
bool or_vec_front(const std::vector<int> &v) {
  return v.empty() || v.front() == 7;
}

// CIR-LABEL: cir.func dso_local @_Z8cond_optRKNSt3__18optionalIiEE
// CIR: _ZNKRSt3__18optionalIiEdeEv.nochk(
// CIR: cir.return
int cond_opt(const std::optional<int> &o) { return o ? *o : -1; }

// CIR-LABEL: cir.func dso_local @_Z7and_optRKNSt3__18optionalIiEE
// CIR: _ZNKRSt3__18optionalIiEdeEv.nochk(
// CIR: cir.return
bool and_opt(const std::optional<int> &o) { return o && *o == 5; }

// CIR-LABEL: cir.func dso_local @_Z6or_optRKNSt3__18optionalIiEE
// CIR: _ZNKRSt3__18optionalIiEdeEv.nochk(
// CIR: cir.return
bool or_opt(const std::optional<int> &o) { return !o || *o == 5; }

// 2. Chained `&&` and early-return disjunction / De Morgan `!(a && b)`.
// CIR-LABEL: cir.func dso_local @_Z13chain_and_vecbRKNSt3__16vectorIiNS_9allocatorIiEEEEm
// CIR: _ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CIR: cir.return
bool chain_and_vec(bool flag, const std::vector<int> &v, size_t i) {
  return flag && i < v.size() && v[i] == 9;
}

// CIR-LABEL: cir.func dso_local @_Z12early_or_optbRKNSt3__18optionalIiEE
// CIR: _ZNKRSt3__18optionalIiEdeEv.nochk(
// CIR: cir.return
int early_or_opt(bool flag, const std::optional<int> &o) {
  if (!flag || !o)
    return -1;
  return *o;
}

// CIR-LABEL: cir.func dso_local @_Z16early_demorgan_vbRKNSt3__16vectorIiNS_9allocatorIiEEEEm
// CIR: _ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CIR: cir.return
int early_demorgan_v(bool flag, const std::vector<int> &v, size_t i) {
  if (!(flag && i < v.size()))
    return -1;
  return v[i];
}

// 3. Fixed-extent std::span<int, 4>: front(), [2], back() proven; [4] stays
//    checked.
// CIR-LABEL: cir.func dso_local @_Z11static_spanNSt3__14spanIiLm4EEE
// CIR: _ZNKSt3__14spanIiLm4EE5frontEv.nochk(
// CIR: _ZNKSt3__14spanIiLm4EEixEm.nochk(
// CIR: _ZNKSt3__14spanIiLm4EE4backEv.nochk(
// CIR: _ZNKSt3__14spanIiLm4EEixEm(
// CIR: cir.return
int static_span(std::span<int, 4> sp) {
  return sp.front() + sp[2] + sp.back() + sp[4];
}

// 4. NEGATIVE: std::span<int, 0> and dynamic std::span<int> stay checked.
// CIR-LABEL: cir.func dso_local @_Z13neg_zero_spanNSt3__14spanIiLm0EEE
// CIR-NOT: .nochk
// CIR: _ZNKSt3__14spanIiLm0EE5frontEv(
// CIR: cir.return
int neg_zero_span(std::span<int, 0> sp) { return sp.front(); }

// CIR-LABEL: cir.func dso_local @_Z12neg_dyn_spanNSt3__14spanIiLm18446744073709551615EEE
// CIR-NOT: .nochk
// CIR: _ZNKSt3__14spanIiLm18446744073709551615EEixEm(
// CIR: cir.return
int neg_dyn_span(std::span<int> sp) { return sp[0]; }

// 5. NEGATIVE: mutating RHS inside `&&` / `||` keeps post-guard deref checked.
// CIR-LABEL: cir.func dso_local @_Z14neg_mutate_andRNSt3__18optionalIiEE
// CIR-NOT: .nochk
// CIR: _ZNKRSt3__18optionalIiEdeEv(
// CIR: cir.return
int neg_mutate_and(std::optional<int> &o) {
  if (o && mutate_opt(o))
    return *o;
  return 0;
}

// CIR-LABEL: cir.func dso_local @_Z13neg_mutate_orRNSt3__18optionalIiEE
// CIR-NOT: .nochk
// CIR: _ZNKRSt3__18optionalIiEdeEv(
// CIR: cir.return
int neg_mutate_or(std::optional<int> &o) {
  if (!o || mutate_opt(o))
    return -1;
  return *o;
}

// 6. NEGATIVE: wrong polarity `(i < v.size() && v[i] == 1) || v[i] == 2` proves
//    the first v[i] but keeps the second v[i] checked!
// CIR-LABEL: cir.func dso_local @_Z12neg_polarityRKNSt3__16vectorIiNS_9allocatorIiEEEEm
// CIR: _ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CIR: _ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CIR: cir.return
bool neg_polarity(const std::vector<int> &v, size_t i) {
  return (i < v.size() && v[i] == 1) || v[i] == 2;
}

// OFF-NOT: .nochk

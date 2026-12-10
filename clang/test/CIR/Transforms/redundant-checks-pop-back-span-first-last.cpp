// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `-cir-libcxx-redundant-checks` for:
// 1. Mutating `std::vector::pop_back()` and `std::basic_string::pop_back()`
//    (proven by `if (!c.empty())` and `while (!c.empty())`, NEVER proven twice
//    under one `!empty()` guard, NEVER proven by a `for (i < v.size())` loop).
// 2. `std::span::first(count)` and `std::span::last(count)` (`Accessor::SlicePos`,
//    proven by `count == 0`, `count <= sp.size()`, and fixed-extent `N >= k`,
//    while `k > N` and unguarded dynamic counts stay checked).

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  do {                                                                         \
    if (!(cond))                                                               \
      __builtin_verbose_trap("elem", msg);                                     \
  } while (0)

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {

inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T> struct allocator {};
template <class C> struct char_traits {};

template <class T, class Alloc = allocator<T>> class vector {
  T *b_, *e_, *c_;
public:
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  bool empty() const noexcept { return b_ == e_; }
  void pop_back() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "vector::pop_back called on an empty vector");
    --e_;
  }
};

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *d_;
  size_t n_;
public:
  size_t size() const noexcept { return n_; }
  bool empty() const noexcept { return n_ == 0; }
  void pop_back() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "string::pop_back(): string is already empty");
    --n_;
  }
};

template <class T, size_t Extent = dynamic_extent> class span {
  T *p_;
  size_t n_;
public:
  span(T *p, size_t n) noexcept : p_(p), n_(n) {}
  size_t size() const noexcept {
    return Extent == dynamic_extent ? n_ : Extent;
  }
  bool empty() const noexcept { return size() == 0; }
  span<T, dynamic_extent> first(size_t count) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        count <= size(), "span<T>::first(count): count out of range");
    return {p_, count};
  }
  span<T, dynamic_extent> last(size_t count) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        count <= size(), "span<T>::last(count): count out of range");
    return {p_ + (size() - count), count};
  }
};

} // namespace __1
} // namespace std

// 1. Positive: `while (!v.empty()) v.pop_back()` & `while (!s.empty()) s.pop_back()`.
// CIR-LABEL: cir.func dso_local @_Z13pos_while_pop
// CIR: 8pop_backEv.nochk
// CIR: 8pop_backEv.nochk
// CIR: cir.return
void pos_while_pop(std::vector<int> &v, std::basic_string<char> &s) {
  while (!v.empty())
    v.pop_back();
  while (!s.empty())
    s.pop_back();
}

// 2. Positive: `span::first(0)`, `if (n <= sp.size())`, fixed-extent `span<int, 4>`.
// CIR-LABEL: cir.func dso_local @_Z14pos_span_slice
// CIR: 5firstEm.nochk
// CIR: 5firstEm.nochk
// CIR: 4lastEm.nochk
// CIR: 5firstEm.nochk
// CIR: 4lastEm.nochk
// CIR: cir.return
size_t pos_span_slice(std::span<int> sp, size_t n, std::span<int, 4> fix) {
  size_t sum = sp.first(0).size();
  if (n <= sp.size())
    sum += sp.first(n).size();
  if (n <= sp.size())
    sum += sp.last(n).size();
  sum += fix.first(4).size() + fix.last(2).size();
  return sum;
}

// 3. NEGATIVE: double `pop_back()` under single `!v.empty()` — 1st `.nochk`,
//    2nd MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z14neg_double_pop
// CIR: 8pop_backEv.nochk
// CIR: 8pop_backEv(
// CIR-NOT: 8pop_backEv.nochk
// CIR: cir.return
void neg_double_pop(std::vector<int> &v) {
  if (!v.empty()) {
    v.pop_back();
    v.pop_back();
  }
}

// 4. NEGATIVE: `pop_back()` inside counted `for (i < v.size())` mutates size
//    -> MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z12neg_loop_pop
// CIR-NOT: .nochk
// CIR: 8pop_backEv(
// CIR: cir.return
void neg_loop_pop(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    v.pop_back();
}

// 5. NEGATIVE: fixed-extent `span<int, 4>::first(5)` (`5 > 4`) & unguarded
//    `sp.last(n)` MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z14neg_span_slice
// CIR-NOT: .nochk
// CIR: 5firstEm(
// CIR: 4lastEm(
// CIR: cir.return
size_t neg_span_slice(std::span<int> sp, size_t n, std::span<int, 4> fix) {
  return fix.first(5).size() + sp.last(n).size();
}

// OFF-LABEL: cir.func dso_local @_Z13pos_while_pop
// OFF-NOT: .nochk
// OFF: 8pop_backEv(

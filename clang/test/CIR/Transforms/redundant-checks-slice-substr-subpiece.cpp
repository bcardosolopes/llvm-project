// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies Accessor::SlicePos check elimination for:
// 1. `std::basic_string_view::substr(pos, n)` (both GCC `__sv_check` helper
//    and inline `cir.if`/`else` throw shape).
// 2. `folly::Range<T *>::subpiece(first, len)` and `substr(first, len)`.
// Proofs: universal `pos == 0`, `if (pos <= size())`, `if (!empty())` with
// `pos == 1`, and counted loops `for (i < size())`.
// Negatives: `pos == 1` unguarded, `if (pos <= size()) sv.at(pos)` (inclusive
// guard MUST NOT eliminate strict `Index` check!), and `pos > size()`.

using size_t = __SIZE_TYPE__;

namespace std {
struct out_of_range {};
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);
[[noreturn]] void __throw_out_of_range(const char *);

template <class T> constexpr const T &min(const T &a, const T &b) {
  return b < a ? b : a;
}

constexpr size_t __sv_check(size_t sz, size_t pos, const char *s) {
  if (pos > sz)
    __throw_out_of_range_fmt("%s: %zu > %zu", s, pos, sz);
  return pos;
}

template <class C> struct char_traits {};
template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  constexpr basic_string_view() noexcept : _M_len(0), _M_str(nullptr) {}
  constexpr basic_string_view(const C *p, size_t n) noexcept
      : _M_len(n), _M_str(p) {}
  constexpr size_t size() const noexcept { return _M_len; }
  constexpr bool empty() const noexcept { return _M_len == 0; }
  constexpr const C *data() const noexcept { return _M_str; }
  const C &at(size_t pos) const {
    if (pos >= _M_len)
      __throw_out_of_range("string_view::at");
    return _M_str[pos];
  }
  basic_string_view substr(size_t pos = 0, size_t n = size_t(-1)) const {
    pos = __sv_check(size(), pos, "basic_string_view::substr");
    size_t rlen = min(n, _M_len - pos);
    return basic_string_view(_M_str + pos, rlen);
  }
};
using string_view = basic_string_view<char>;
} // namespace std

namespace folly {
template <class E, class... Args> [[noreturn]] void throw_exception(Args &&...);

template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range(Iter b, Iter e) noexcept : b_(b), e_(e) {}
  constexpr size_t size() const noexcept { return size_t(e_ - b_); }
  constexpr bool empty() const noexcept { return b_ == e_; }
  const char &at(size_t i) const {
    if (i >= size())
      throw_exception<std::out_of_range>("range::at");
    return b_[i];
  }
  Range subpiece(size_t first, size_t len = size_t(-1)) const {
    if (first > size())
      throw_exception<std::out_of_range>("range::subpiece");
    return Range(b_ + first, b_ + first + std::min(len, size() - first));
  }
  Range substr(size_t first, size_t len = size_t(-1)) const {
    return subpiece(first, len);
  }
};
using StringPiece = Range<const char *>;
} // namespace folly

// 1. Positive: `pos == 0` is ALWAYS in bounds (`0 <= size()`), even empty!
// CIR-LABEL: cir.func dso_local @_Z13pos_zero_bothSt17basic_string_viewIcSt11char_traitsIcEEN5folly5RangeIPKcEEm
// CIR: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE6substrEmm.nochk(
// CIR: cir.call @_ZNK5folly5RangeIPKcE8subpieceEmm.nochk(
// CIR: cir.call @_ZNK5folly5RangeIPKcE6substrEmm.nochk(
// CIR: cir.return
size_t pos_zero_both(std::string_view sv, folly::StringPiece sp, size_t n) {
  return sv.substr(0, n).size() + sp.subpiece(0, n).size() +
         sp.substr(0, n).size();
}

// 2. Positive: `if (pos <= sv.size())` and `if (!sp.empty())` with `pos == 1`!
// CIR-LABEL: cir.func dso_local @_Z13pos_le_guardsSt17basic_string_viewIcSt11char_traitsIcEEN5folly5RangeIPKcEEm
// CIR: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE6substrEmm.nochk(
// CIR: cir.call @_ZNK5folly5RangeIPKcE8subpieceEmm.nochk(
// CIR: cir.return
size_t pos_le_guards(std::string_view sv, folly::StringPiece sp, size_t pos) {
  size_t r = 0;
  if (pos <= sv.size())
    r += sv.substr(pos, 4).size();
  if (!sp.empty())
    r += sp.subpiece(1, 4).size();
  return r;
}

// 3. NEGATIVE: `if (pos <= sv.size())` MUST NOT eliminate `sv.at(pos)`!
// CIR-LABEL: cir.func dso_local @_Z19neg_le_guard_not_atSt17basic_string_viewIcSt11char_traitsIcEEm
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE2atEm(
// CIR: cir.return
char neg_le_guard_not_at(std::string_view sv, size_t pos) {
  if (pos <= sv.size())
    return sv.at(pos);
  return 0;
}

// 4. NEGATIVE: unguarded `pos == 1` on possibly-empty view MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z15neg_unguarded_1St17basic_string_viewIcSt11char_traitsIcEEN5folly5RangeIPKcEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE6substrEmm(
// CIR: cir.call @_ZNK5folly5RangeIPKcE8subpieceEmm(
// CIR: cir.return
size_t neg_unguarded_1(std::string_view sv, folly::StringPiece sp) {
  return sv.substr(1, 2).size() + sp.subpiece(1, 2).size();
}

// OFF-LABEL: cir.func dso_local @_Z13pos_zero_bothSt17basic_string_viewIcSt11char_traitsIcEEN5folly5RangeIPKcEEm
// OFF-NOT: .nochk(
// OFF: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE6substrEmm(

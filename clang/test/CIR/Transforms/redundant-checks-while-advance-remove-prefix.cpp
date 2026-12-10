// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies:
// 1. `Accessor::SlicePos` for mutating `folly::Range<T *>::{advance, subtract}`
//    and `std::basic_string_view::{remove_prefix, remove_suffix}` (`libc++`
//    `_LIBCPP_ASSERT_VALID_ELEMENT_ACCESS` & `libstdc++` `__glibcxx_assert`).
// 2. Enclosing `cir.while` and `cir.for` condition guards:
//    `while (!sp.empty()) { ... sp.advance(1); }` eliminates BOTH `front()`
//    and `advance(1)`, while a SECOND `sp.advance(1)` after the first mutating
//    call MUST stay checked, `do { sp.advance(1); } while (!sp.empty());` MUST
//    stay checked, and `while (!sp.empty()) sp.advance(2);` MUST stay checked!

using size_t = __SIZE_TYPE__;

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  (__builtin_expect(bool(cond), 1)                                             \
       ? (void)0                                                               \
       : __builtin_verbose_trap("valid-element-access", msg))

namespace std {
struct out_of_range {};
inline namespace __1 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...);
template <class C> struct char_traits {};
template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;

public:
  constexpr basic_string_view(const C *p, size_t n) noexcept
      : __data_(p), __size_(n) {}
  constexpr size_t size() const noexcept { return __size_; }
  constexpr bool empty() const noexcept { return __size_ == 0; }
  constexpr const C &front() const {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "string_view::front(): string is empty");
    return __data_[0];
  }
  constexpr void remove_prefix(size_t __n) noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        __n <= size(), "remove_prefix() can't remove more than size()");
    __data_ += __n;
    __size_ -= __n;
  }
  constexpr void remove_suffix(size_t __n) noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        __n <= size(), "remove_suffix() can't remove more than size()");
    __size_ -= __n;
  }
};
using string_view = basic_string_view<char>;
} // namespace __1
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
  void advance(size_t n) {
    if (n > size())
      throw_exception<std::out_of_range>("index out of range");
    b_ += n;
  }
  void subtract(size_t n) {
    if (n > size())
      throw_exception<std::out_of_range>("index out of range");
    e_ -= n;
  }
};
using StringPiece = Range<const char *>;
} // namespace folly

// 1. Positive: `while (!sv.empty())` proves BOTH `sv.front()` AND
//    `sv.remove_prefix(1)`; `while (sp.size() >= 2)` proves `sp.advance(2)`!
// CIR-LABEL: cir.func dso_local @_Z16pos_while_parserNSt3__117basic_string_viewIcNS_11char_traitsIcEEEEN5folly5RangeIPKcEE
// CIR: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE5frontEv.nochk(
// CIR: cir.call @_ZNSt3__117basic_string_viewIcNS_11char_traitsIcEEE13remove_prefixEm.nochk(
// CIR: cir.call @_ZN5folly5RangeIPKcE7advanceEm.nochk(
// CIR: cir.call @_ZN5folly5RangeIPKcE8subtractEm.nochk(
// CIR: cir.return
size_t pos_while_parser(std::string_view sv, folly::StringPiece sp) {
  size_t acc = 0;
  while (!sv.empty()) {
    acc += size_t(sv.front());
    sv.remove_prefix(1);
  }
  while (sp.size() >= 2) {
    sp.advance(2);
    ++acc;
  }
  sp.subtract(0);
  return acc;
}

// 2. Positive: `if (n <= sv.size()) sv.remove_suffix(n)`!
// CIR-LABEL: cir.func dso_local @_Z16pos_le_rm_suffixNSt3__117basic_string_viewIcNS_11char_traitsIcEEEEm
// CIR: cir.call @_ZNSt3__117basic_string_viewIcNS_11char_traitsIcEEE13remove_suffixEm.nochk(
// CIR: cir.return
size_t pos_le_rm_suffix(std::string_view sv, size_t n) {
  if (n <= sv.size())
    sv.remove_suffix(n);
  return sv.size();
}

// 3. NEGATIVE: SECOND `sp.advance(1)` after mutating first MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z18neg_double_advanceN5folly5RangeIPKcEE
// CIR: cir.call @_ZN5folly5RangeIPKcE7advanceEm.nochk(
// CIR: cir.call @_ZN5folly5RangeIPKcE7advanceEm(
// CIR: cir.return
void neg_double_advance(folly::StringPiece sp) {
  while (!sp.empty()) {
    sp.advance(1);
    sp.advance(1);
  }
}

// 4. NEGATIVE: `do { sp.advance(1); } while (!sp.empty());` MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z12neg_do_whileN5folly5RangeIPKcEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZN5folly5RangeIPKcE7advanceEm(
// CIR: cir.return
void neg_do_while(folly::StringPiece sp) {
  do {
    sp.advance(1);
  } while (!sp.empty());
}

// 5. NEGATIVE: `while (!sp.empty()) sp.advance(2);` (`2 > 1`) MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z18neg_while_too_muchN5folly5RangeIPKcEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZN5folly5RangeIPKcE7advanceEm(
// CIR: cir.return
void neg_while_too_much(folly::StringPiece sp) {
  while (!sp.empty())
    sp.advance(2);
}

// 6. NEGATIVE: outer `if (!sp.empty())` guard MUST NOT leak into an inner
//    `while (cond)` loop that shrinks `sp` on every iteration!
// CIR-LABEL: cir.func dso_local @_Z18neg_outer_if_whileN5folly5RangeIPKcEEb
// CIR-NOT: .nochk(
// CIR: cir.call @_ZN5folly5RangeIPKcE7advanceEm(
// CIR: cir.return
void neg_outer_if_while(folly::StringPiece sp, bool go) {
  if (!sp.empty()) {
    while (go)
      sp.advance(1);
  }
}

// OFF-LABEL: cir.func dso_local @_Z16pos_while_parser
// OFF-NOT: .nochk(
// OFF: cir.call @_ZN5folly5RangeIPKcE7advanceEm(

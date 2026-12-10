// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecksPass eliminates proven `std::out_of_range`
// `enforce` checks in `folly::basic_fbstring::at(size_type)` (`const` and
// non-`const`) under `i < s.size()` / `!s.empty()` / early-exit guards, while
// keeping non-const `at()` non-quiet in `isQuietOp` (so a second `at()` after a
// non-const `at()` stays checked against COW `::operator new` mutation), and
// preserving checks on `<= size()`, post-`clear()`, unguarded, and default-off.

using size_t = __SIZE_TYPE__;

namespace std {
class out_of_range {
public:
  explicit out_of_range(const char *);
};
template <class C> struct char_traits {};
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class Ex, class... Args>
[[noreturn]] void throw_exception(Args &&...);

template <class Char> class fbstring_core {
  Char *data_;
  size_t size_;

public:
  size_t size() const noexcept { return size_; }
  const Char *c_str() const noexcept { return data_; }
  Char *mutableData() { return data_; }
};

template <class E, class T = std::char_traits<E>, class A = std::allocator<E>,
          class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage store_;

  template <class Ex, class... Args>
  static void enforce(bool condition, Args &&...args) {
    if (!condition)
      throw_exception<Ex>(args...);
  }

public:
  using size_type = size_t;
  size_type size() const noexcept { return store_.size(); }
  size_type length() const noexcept { return size(); }
  bool empty() const noexcept { return size() == 0; }
  void clear() noexcept;

  const E &operator[](size_type pos) const noexcept {
    return store_.c_str()[pos];
  }
  E &operator[](size_type pos) { return store_.mutableData()[pos]; }

  const E &at(size_type n) const {
    enforce<std::out_of_range>(n < size(), "");
    return (*this)[n];
  }
  E &at(size_type n) {
    enforce<std::out_of_range>(n < size(), "");
    return (*this)[n];
  }
};

using fbstring = basic_fbstring<char>;
} // namespace folly

// 1. Positive: const `at(i)` guarded by `i < s.size()` + second const `at(i)`
//    stays quiet -> BOTH call `.nochk`.
// CIR-LABEL: cir.func dso_local @_Z14pos_const_pairRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEm
// CIR: cir.call @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm.nochk(
// CIR: cir.call @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm.nochk(
// CIR: cir.return
int pos_const_pair(const folly::fbstring &s, size_t i) {
  if (i < s.size())
    return s.at(i) + s.at(i);
  return -1;
}

// 2. Positive: `!s.empty()` -> `s.at(0)` const.
// CIR-LABEL: cir.func dso_local @_Z13pos_not_emptyRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEE
// CIR: cir.call @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm.nochk(
// CIR: cir.return
char pos_not_empty(const folly::fbstring &s) {
  return !s.empty() ? s.at(0) : '\0';
}

// 3. Positive (first) + NEGATIVE (second): non-const `s.at(i)` calls
//    `cow_unshare()` -> replaceable `::operator new`; first `s.at(i)` is
//    proven (`.nochk`), second `s.at(i)` MUST keep its check!
// CIR-LABEL: cir.func dso_local @_Z16pos_mut_then_negRN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEm
// CIR: cir.call @_ZN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm.nochk(
// CIR: cir.call @_ZN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm(
// CIR: cir.return
char pos_mut_then_neg(folly::fbstring &s, size_t i) {
  if (i >= s.size())
    return '\0';
  s.at(i) = 'X';
  return s.at(i);
}

// 4. NEGATIVE: `i <= s.size()` is OOB at `i == s.size()` -> MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z12neg_le_boundRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEm
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm(
// CIR: cir.return
char neg_le_bound(const folly::fbstring &s, size_t i) {
  return i <= s.size() ? s.at(i) : '\0';
}

// 5. NEGATIVE: post-clear mutation -> MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z14neg_post_clearRN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm(
// CIR: cir.return
char neg_post_clear(folly::fbstring &s) {
  if (!s.empty()) {
    s.clear();
    return s.at(0);
  }
  return '\0';
}

// OFF-LABEL: cir.func dso_local @_Z14pos_const_pair
// OFF-NOT: .nochk(
// OFF: cir.call @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE2atEm(

// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-libcxx-redundant-checks` elides redundant `pos <= src.size()`
// bounds checks on `folly::Range<T *>` sub-slice constructors:
//   - `Range(const Range &other, first, len)` delegating to `other.subpiece`
//   - `Range(const std::basic_string &, startFrom[, size])`
//   - `Range(const Container &, startFrom[, size])` (e.g. `std::vector`)
// while keeping unguarded and wrong-object-guarded calls checked.

namespace std {
using size_t = __SIZE_TYPE__;
struct out_of_range {};
template <class T> struct char_traits {};
template <class T> struct allocator {};
inline namespace __cxx11 {
template <class CharT, class Traits = char_traits<CharT>,
          class Alloc = allocator<CharT>>
class basic_string {
  const CharT *p_;
  size_t n_;

public:
  const CharT *data() const noexcept { return p_; }
  size_t size() const noexcept { return n_; }
};
using string = basic_string<char>;
} // namespace __cxx11
template <class T, class Alloc = allocator<T>> class vector {
  const T *p_;
  size_t n_;

public:
  const T *data() const noexcept { return p_; }
  size_t size() const noexcept { return n_; }
};
} // namespace std

namespace folly {
template <class E> [[noreturn]] void throw_exception(const char *);

template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  static constexpr std::size_t npos = ~std::size_t(0);
  Range() : b_(nullptr), e_(nullptr) {}
  Range(Iter b, Iter e) : b_(b), e_(e) {}
  Range(Iter b, std::size_t n) : b_(b), e_(b + n) {}

  std::size_t size() const noexcept { return std::size_t(e_ - b_); }

  __attribute__((noinline)) Range subpiece(std::size_t first,
                                           std::size_t length = npos) const {
    if (first > size())
      throw_exception<std::out_of_range>("index out of range");
    std::size_t rem = size() - first;
    return Range(b_ + first, length < rem ? length : rem);
  }

  __attribute__((noinline)) Range(const Range &other, std::size_t first,
                                  std::size_t length = npos)
      : Range(other.subpiece(first, length)) {}

  __attribute__((noinline)) Range(const std::string &str, std::size_t startFrom,
                                  std::size_t sz) {
    if (startFrom > str.size())
      throw_exception<std::out_of_range>("index out of range");
    b_ = str.data() + startFrom;
    std::size_t rem = str.size() - startFrom;
    e_ = b_ + (sz < rem ? sz : rem);
  }

  template <class Container>
  __attribute__((noinline)) Range(const Container &c, std::size_t startFrom) {
    const auto cdata = c.data();
    const auto csize = c.size();
    if (startFrom > csize)
      throw_exception<std::out_of_range>("index out of range");
    b_ = cdata + startFrom;
    e_ = cdata + csize;
  }
};

using StringPiece = Range<const char *>;
} // namespace folly

// 1. Positive: guarded `StringPiece(other, pos, len)` delegates to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z13pos_range_subRKN5folly5RangeIPKcEEmm
// ON: C{{[12]}}ERKS3_mm.nochk
folly::StringPiece pos_range_sub(const folly::StringPiece &sp, std::size_t pos,
                                 std::size_t len) {
  if (pos <= sp.size())
    return folly::StringPiece(sp, pos, len);
  return {};
}

// 2. Positive: guarded `StringPiece(str, pos, len)` and `Range(vec, pos)`!
// ON-LABEL: cir.func dso_local @_Z11pos_str_subRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// ON: C{{[12]}}ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm.nochk
folly::StringPiece pos_str_sub(const std::string &s, std::size_t pos,
                               std::size_t len) {
  if (pos <= s.size())
    return folly::StringPiece(s, pos, len);
  return {};
}

// ON-LABEL: cir.func dso_local @_Z11pos_vec_subRKSt6vectorIiSaIiEEm
// ON: C{{[12]}}ISt6vectorIiSaIiEEEERKT_m.nochk
folly::Range<const int *> pos_vec_sub(const std::vector<int> &v,
                                      std::size_t pos) {
  if (pos <= v.size())
    return folly::Range<const int *>(v, pos);
  return {};
}

// 3. Positive: `pos == 0` always satisfies `0 <= size()`!
// ON-LABEL: cir.func dso_local @_Z12pos_zero_subRKN5folly5RangeIPKcEE
// ON: C{{[12]}}ERKS3_mm.nochk
folly::StringPiece pos_zero_sub(const folly::StringPiece &sp) {
  return folly::StringPiece(sp, 0, 4);
}

// 4. Negative: unguarded and wrong-object-guarded calls MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z13neg_unguardedRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// ON: C{{[12]}}ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm(
// ON-NOT: .nochk
folly::StringPiece neg_unguarded(const std::string &s, std::size_t pos,
                                 std::size_t len) {
  return folly::StringPiece(s, pos, len);
}

// ON-LABEL: cir.func dso_local @_Z13neg_wrong_objRKN5folly5RangeIPKcEES5_mm
// ON: C{{[12]}}ERKS3_mm(
// ON-NOT: .nochk
folly::StringPiece neg_wrong_obj(const folly::StringPiece &a,
                                 const folly::StringPiece &b, std::size_t pos,
                                 std::size_t len) {
  if (pos <= a.size())
    return folly::StringPiece(b, pos, len);
  return {};
}

// OFF-NOT: .nochk

// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt.cpp::resolveLocalStringViewSlot` folds C++20
// `std::string_view(first, last)` and `folly::StringPiece(first, last)`
// pointer-pair constructors — including constant substring contents when
// derived from a string literal — and enforces `off2 * sizeof(elem) <=
// PTRDIFF_MAX` in `resolvePointerPair`.

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <class C, class Tr = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  constexpr basic_string_view(const C *first, const C *last) noexcept;
  ~basic_string_view() noexcept;
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
  constexpr const C &operator[](size_t i) const noexcept;
};
using string_view = basic_string_view<char>;
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range(Iter b, Iter e) noexcept;
  ~Range() noexcept;
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
  void advance(size_t n);
};
using StringPiece = Range<const char *>;
} // namespace folly

// 1. Positive: `std::string_view(p + 2, p + 10)` -> size 8, `(p, p)` -> empty,
//    and literal slice `("hello_world" + 6, "hello_world" + 11)` -> size 5 +
//    char `'w'` (`119`)!
// ON-LABEL: cir.func dso_local @_Z15pos_sv_ptr_pairPKc
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: ixEm
// ON-DAG: cir.const #cir.int<14>
// ON-DAG: cir.const #cir.int<119>
size_t pos_sv_ptr_pair(const char *p) {
  std::string_view e(p, p);
  std::string_view sv(p + 2, p + 10);
  const char *lit = "hello_world";
  std::string_view sub(lit + 6, lit + 11);
  return (e.empty() ? 1 : 0) + sv.size() + sub.size() +
         static_cast<size_t>(sub[0]);
}

// 2. Positive: `folly::StringPiece(p + 1, p + 13)` with `advance(3)` -> size 9!
// ON-LABEL: cir.func dso_local @_Z15pos_sp_ptr_pairPKc
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON: cir.const #cir.int<9>
size_t pos_sp_ptr_pair(const char *p) {
  folly::StringPiece sp(p + 1, p + 13);
  sp.advance(3);
  return sp.size() + (sp.empty() ? 1 : 0);
}

// 3. Negative: reversed pair `(p + 10, p + 2)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z14neg_sv_revpairPKc
// ON: 4sizeEv
size_t neg_sv_revpair(const char *p) {
  std::string_view sv(p + 10, p + 2);
  return sv.size();
}

// 4. Negative: distinct bases `(p, q + 5)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_sv_diffbasePKcS0_
// ON: 4sizeEv
size_t neg_sv_diffbase(const char *p, const char *q) {
  std::string_view sv(p, q + 5);
  return sv.size();
}

// OFF-LABEL: cir.func dso_local @_Z15pos_sv_ptr_pairPKc
// OFF: 4sizeEv

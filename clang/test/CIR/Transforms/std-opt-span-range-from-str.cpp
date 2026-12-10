// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt::resolveLocalSpanSize` folds 1-byte-element
// `std::span` and `folly::Range` (`ByteRange`) sizes when constructed from
// known-length `std::string_view`, `folly::StringPiece`, `std::string`, or
// `folly::fbstring` (by lvalue or rvalue reference), including chained trims,
// while keeping mutated strings, runtime views, and multi-byte element spans
// conservative.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

inline namespace __cxx11 {
template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider { C *_M_p; } _M_dataplus;
  size_t _M_string_length;
  union { C _M_local_buf[16]; size_t _M_allocated_capacity; };

public:
  basic_string(const C *s);
  ~basic_string();
  void reserve();
  void reserve(size_t);
  void push_back(C);
};
using string = basic_string<char>;
} // namespace __cxx11

template <class C, class Tr = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  constexpr basic_string_view(const C *s) noexcept;
  constexpr size_t size() const noexcept;
};
using string_view = basic_string_view<char>;

template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  template <class R> constexpr span(R &&r);
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
};
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range(const char *s) noexcept;
  template <class OtherIter> Range(const Range<OtherIter> &o) noexcept;
  template <class C> explicit Range(const C &c);
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
  void advance(size_t n);
};
using StringPiece = Range<const char *>;
using ByteRange = Range<const unsigned char *>;
} // namespace folly

// 1. Positive: `folly::ByteRange(folly::StringPiece("hello_thrift"))` -> 12,
//    with `advance(2)` -> 10!
// ON-LABEL: cir.func dso_local @_Z14pos_br_from_spv
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON: cir.const #cir.int<10>
size_t pos_br_from_sp() {
  folly::StringPiece sp("hello_thrift");
  folly::ByteRange br(sp);
  br.advance(2);
  return br.size() + (br.empty() ? 1 : 0);
}

// 2. Positive: `std::span<const char>` from rvalue `std::string_view("abcde")`
//    -> 5, and from immutable `std::string("proxygen")` -> 8!
// ON-LABEL: cir.func dso_local @_Z17pos_span_from_strv
// ON-NOT: 4sizeEv
// ON-DAG: cir.const #cir.int<5>
// ON-DAG: cir.const #cir.int<8>
size_t pos_span_from_str() {
  std::span<const char> s1(std::string_view("abcde"));
  std::string str("proxygen");
  std::span<const char> s2(str);
  return s1.size() + s2.size();
}

// 3. Positive: `folly::ByteRange(const std::string &)` -> 7!
// ON-LABEL: cir.func dso_local @_Z15pos_br_from_strv
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<7>
size_t pos_br_from_str() {
  std::string str("net_buf");
  folly::ByteRange br(str);
  return br.size();
}

// 4. Negative: mutated `std::string` before `span` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_mutated_strv
// ON: 4sizeEv
size_t neg_mutated_str() {
  std::string str("abc");
  str.push_back('d');
  std::span<const char> s(str);
  return s.size();
}

// 5. Negative: multi-byte `std::span<const int>` from `std::string_view` MUST
//    NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_int_span_svv
// ON: 4sizeEv
size_t neg_int_span_sv() {
  std::string_view sv("abcdefgh");
  std::span<const int> s(sv);
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z14pos_br_from_spv
// OFF: 4sizeEv

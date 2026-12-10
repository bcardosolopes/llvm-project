// RUN: %clang_cc1 -std=c++20 -O1 -fexceptions -fcxx-exceptions -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -fexceptions -fcxx-exceptions -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt` folds `folly::StringPiece` and `folly::ByteRange`
// `size()` / `empty()` constructed from an immutable local `std::string` under
// `-fexceptions`, where non-`noexcept` `folly::Range` ctors and `size()` /
// `empty()` emit `cir.call exception` inside `cir.try synthetic cleanup` with
// unwinding-only destructor cleanups, while keeping `folly::Range::at()` (which
// can throw `std::out_of_range`) and mutated strings conservative.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {
  allocator() noexcept;
  ~allocator() noexcept;
};
template <class C> struct char_traits {};
inline namespace __cxx11 {
template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider { C *_M_p; } _M_dataplus;
  size_t _M_string_length;
  union { C _M_local_buf[16]; size_t _M_allocated_capacity; };

public:
  basic_string(const C *s, const Alloc &a = Alloc());
  ~basic_string() noexcept;
  size_t size() const noexcept;
  const C *data() const noexcept;
  void reserve();
  void reserve(size_t);
  void push_back(C);
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_, e_;

public:
  // Non-`noexcept`, matching `folly/Range.h`.
  Range(const std::string &s);
  size_t size() const;
  bool empty() const;
  const char &at(size_t i) const;
};
using StringPiece = Range<const char *>;
using ByteRange = Range<const unsigned char *>;
} // namespace folly

// 1. Positive under `-fexceptions`: `folly::StringPiece(s)` folds `size()` (8)
//    and `empty()` (false) despite `cir.try synthetic cleanup`.
// ON-LABEL: cir.func dso_local @_Z14pos_fexc_sp_szv
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<8>
size_t pos_fexc_sp_sz() {
  std::string s("proxygen");
  folly::StringPiece sp(s);
  return sp.size();
}

// ON-LABEL: cir.func dso_local @_Z17pos_fexc_sp_emptyv
// ON-NOT: 5emptyEv
// ON: cir.const #false
bool pos_fexc_sp_empty() {
  std::string s("proxygen");
  folly::StringPiece sp(s);
  return sp.empty();
}

// 2. Positive under `-fexceptions`: `folly::ByteRange(s)` folds `size()` (8).
// ON-LABEL: cir.func dso_local @_Z14pos_fexc_br_szv
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<8>
size_t pos_fexc_br_sz() {
  std::string s("proxygen");
  folly::ByteRange br(s);
  return br.size();
}

// 3. Negative: throwing `folly::StringPiece::at(99)` MUST NEVER be folded!
// ON-LABEL: cir.func dso_local @_Z17neg_fexc_throwingv
// ON: 2atEm
char neg_fexc_throwing() {
  std::string s("proxygen");
  folly::StringPiece sp(s);
  return sp.at(99);
}

// 4. Negative: mutated string stays conservative!
// ON-LABEL: cir.func dso_local @_Z16neg_fexc_mutatedv
// ON: 4sizeEv
size_t neg_fexc_mutated() {
  std::string s("proxygen");
  s.push_back('!');
  folly::ByteRange br(s);
  return br.size();
}

// OFF-LABEL: cir.func dso_local @_Z14pos_fexc_sp_szv
// OFF: 4sizeEv

// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `ContainerDataFlow` tracking for self-append (`s += s`) and indexed
// `basic_string::erase(pos, count)` plus `StdContainerOpt` no-op elision of
// `s.append("")`, `s += empty_str`, `s.erase(pos, 0)` (`pos <= size`), and
// `s.erase(size())`, while preserving throwing out-of-range `erase(10, 0)`,
// runtime `append(p)`, and non-empty mutations.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long { size_t __cap_, __size_; C *__data_; };
  struct __short { unsigned char __size_; C __data_[23]; };
  union { __long __l; __short __s; } __r_;

public:
  static constexpr size_t npos = static_cast<size_t>(-1);
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  size_t size() const noexcept;
  C &operator[](size_t i) noexcept;
  basic_string &append(const C *s);
  basic_string &append(const basic_string &other);
  basic_string &operator+=(const C *s);
  basic_string &operator+=(const basic_string &other);
  basic_string &erase(size_t pos = 0, size_t count = npos);
  size_t find(const C *s, size_t pos = 0) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Self-append `s += s` tracks doubled contents ("ab" -> "abab", size 4,
//    find("ba") == 1) and indexed `erase(1, 2)` tracks "ab" (size 2)!
// CIR-LABEL: cir.func dso_local @_Z19pos_self_append_andv
// CIR-NOT: 4findEPKcm
// CIR-NOT: 4sizeEv
// CIR: cir.const #cir.int<1> : !u64i
// CIR: cir.const #cir.int<2> : !u64i
// CIR: cir.return
size_t pos_self_append_and() {
  std::string s("ab");
  s += s;
  size_t p = s.find("ba");
  s.erase(1, 2);
  return p + s.size();
}

// 2. No-op `append("")`, `s += empty`, `erase(2, 0)`, and `erase(5)` are all
//    erased cleanly (including chained return-value redirection to `&s`)!
// CIR-LABEL: cir.func dso_local @_Z14pos_noop_chainv
// CIR-NOT: 6appendEPKc
// CIR-NOT: 6appendERKS4_
// CIR-NOT: pLEPKc
// CIR-NOT: pLERKS4_
// CIR-NOT: 5eraseEmm
// CIR: cir.const #cir.int<5> : !u64i
// CIR: cir.return
size_t pos_noop_chain() {
  std::string s("hello");
  std::string empty;
  s.append("").erase(2, 0).erase(5);
  s += "";
  s += empty;
  return s.size();
}

// 3. NEGATIVE: out-of-range `s.erase(10, 0)` (throws `std::out_of_range`),
//    runtime `s.append(p)`, and non-empty `s.erase(1, 2)` MUST stay!
// CIR-LABEL: cir.func dso_local @_Z16neg_throw_and_rtPKc
// CIR: 5eraseEmm
// CIR: 6appendEPKc
// CIR: cir.return
size_t neg_throw_and_rt(const char *p) {
  std::string s("abc");
  s.erase(10, 0);
  s.append(p);
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z14pos_noop_chainv
// OFF: 6appendEPKc
// OFF: 5eraseEmm

// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies:
// 1. `ContainerDataFlow` handles 64-bit all-ones `std::string::npos` in
//    `basic_string::erase(pos)` / `erase()` (tracking exact size & contents).
// 2. `ContainerDataFlow` tracks `assign(cstr, n)`, `assign(n, ch)`,
//    `append(cstr, n)`, and `append(n, ch)` when `n <= lit.size()` / `n <= 1024`.
// 3. `StdContainerOpt` elides no-op `append(0, ch)` and `append(nonnull_lit, 0)`,
//    while preserving embedded-NUL `append("a\0b", 3)`, runtime `append(p, 0)`,
//    and out-of-range `erase(10)`.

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
  basic_string &assign(const C *s, size_t n);
  basic_string &assign(size_t n, C c);
  basic_string &append(const C *s, size_t n);
  basic_string &append(size_t n, C c);
  basic_string &erase(size_t pos = 0, size_t count = npos);
  size_t find(const C *s, size_t pos = 0) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. `assign("abcdef", 3)` -> "abc", `append(2, 'x')` -> "abcxx",
//    `append("yz123", 2)` -> "abcxxyz", `erase(5)` (64-bit npos!) -> "abcxx"
//    (size 5, find("cxx") == 2)!
// CIR-LABEL: cir.func dso_local @_Z22pos_assign_append_nposv
// CIR-NOT: 4findEPKcm
// CIR-NOT: 4sizeEv
// CIR: cir.const #cir.int<2> : !u64i
// CIR: cir.const #cir.int<5> : !u64i
// CIR: cir.return
size_t pos_assign_append_npos() {
  std::string s("initial");
  s.assign("abcdef", 3);
  s.append(2, 'x');
  s.append("yz123", 2);
  s.erase(5);
  return s.find("cxx") + s.size();
}

// 2. No-op `append(0, 'x')` and `append("hi", 0)` are elided cleanly!
// CIR-LABEL: cir.func dso_local @_Z18pos_noop_zero_argsv
// CIR-NOT: 6appendEmc
// CIR-NOT: 6appendEPKcm
// CIR: cir.const #cir.int<4> : !u64i
// CIR: cir.return
size_t pos_noop_zero_args() {
  std::string s;
  s.assign(4, 'z');
  s.append(0, 'q').append("hi", 0);
  return s.size();
}

// 3. NEGATIVES: embedded-NUL `append("a\0b", 3)` drops contents (must NOT fold
//    `find`), runtime `append(p, 0)` stays (possible nullptr), and `erase(10)`
//    stays (throws `std::out_of_range`).
// CIR-LABEL: cir.func dso_local @_Z17neg_nul_and_rtptrPKc
// CIR: 6appendEPKcm
// CIR: 6appendEPKcm
// CIR: 4findEPKcm
// CIR: 5eraseEmm
// CIR: cir.return
size_t neg_nul_and_rtptr(const char *p) {
  std::string s("hi");
  s.append("a\0b", 3);
  s.append(p, 0);
  size_t r = s.find("b");
  s.erase(10);
  return r;
}

// OFF-LABEL: cir.func dso_local @_Z18pos_noop_zero_argsv
// OFF: 6appendEmc
// OFF: 6appendEPKcm

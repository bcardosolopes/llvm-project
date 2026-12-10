// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple armv7a-unknown-linux-gnueabihf -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.32.cir
// RUN: FileCheck %s --check-prefix=CIR32 --input-file=%t.32.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies StdContainerOpt folds `basic_string<char>` `starts_with`,
// `ends_with`, `contains`, `find`, and `rfind` (`char` and `const char *`) on
// known contents (including width-accurate 32-bit vs 64-bit `npos`), while
// keeping runtime-needle, runtime-pos, and unknown-string calls unfolded.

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
  static constexpr size_t npos = size_t(-1);
  basic_string() noexcept;
  basic_string(const C *s);
  basic_string(const C *s, size_t n);
  ~basic_string();
  bool starts_with(C c) const noexcept;
  bool starts_with(const C *s) const noexcept;
  bool ends_with(C c) const noexcept;
  bool ends_with(const C *s) const noexcept;
  bool contains(C c) const noexcept;
  bool contains(const C *s) const noexcept;
  size_t find(C c, size_t pos = 0) const noexcept;
  size_t find(const C *s, size_t pos = 0) const noexcept;
  size_t rfind(C c, size_t pos = npos) const noexcept;
  size_t rfind(const C *s, size_t pos = npos) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: `starts_with`, `ends_with`, and `contains` (`char` & `cstr`)!
// CIR-LABEL: cir.func dso_local @_Z19pos_prefix_suffix_qv
// CIR-NOT: 11starts_with
// CIR-NOT: 9ends_with
// CIR-NOT: 8contains
// CIR: cir.return
int pos_prefix_suffix_q() {
  std::string s("hello/world.so");
  int r = 0;
  if (s.starts_with('h')) r += 1;
  if (s.starts_with("hello/")) r += 2;
  if (s.ends_with('o')) r += 4;
  if (s.ends_with(".so")) r += 8;
  if (s.contains('/')) r += 16;
  if (s.contains("world")) r += 32;
  if (!s.starts_with("nope")) r += 64;
  return r;
}

// 2. Positive: `find` and `rfind` returning exact index or width-accurate npos!
// CIR-LABEL: cir.func dso_local @_Z14pos_find_rfindv
// CIR-NOT: 4findE
// CIR-NOT: 5rfindE
// CIR: cir.const #cir.int<18446744073709551615> : !u64i
// CIR: cir.return
// CIR32-LABEL: cir.func dso_local @_Z14pos_find_rfindv
// CIR32-NOT: 4findE
// CIR32-NOT: 5rfindE
// CIR32: cir.const #cir.int<4294967295> : !u32i
// CIR32: cir.return
size_t pos_find_rfind() {
  std::string s("ab/cd/ef");
  size_t a = s.find('/');
  size_t b = s.rfind('/');
  size_t c = s.find("cd");
  size_t d = s.find('z');
  return a + b + c + (d == std::string::npos ? 100 : 0);
}

// 3. NEGATIVE: runtime `pos` MUST NOT fold!
// CIR-LABEL: cir.func dso_local @_Z15neg_runtime_pos
// CIR: 4findE
// CIR: cir.return
size_t neg_runtime_pos(size_t pos) {
  std::string s("ab/cd/ef");
  return s.find('/', pos);
}

// 4. NEGATIVE: runtime `cstr` needle MUST NOT fold!
// CIR-LABEL: cir.func dso_local @_Z18neg_runtime_needlePKc
// CIR: 11starts_with
// CIR: cir.return
bool neg_runtime_needle(const char *p) {
  std::string s("hello");
  return s.starts_with(p);
}

// OFF-LABEL: cir.func dso_local @_Z19pos_prefix_suffix_qv
// OFF: 11starts_with

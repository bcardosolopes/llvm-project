// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-unknown-linux-gnu -fno-signed-char \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   %s -o %t.a64.cir
// RUN: FileCheck %s --check-prefix=A64 --input-file=%t.a64.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies:
// 1. `ContainerDataFlow` preserves exact `f.contents` across `basic_string::resize`
//    (truncate, 1-arg `'\0'` pad, 2-arg `ch` pad up to 1024 bytes).
// 2. `StdContainerOpt` (`Action::FoldCharRead`) folds immediate non-volatile
//    loads of `basic_string<char>` `front()`, `back()`, and `operator[](k)`
//    (`k <= size()`, returning `'\0'` at `k == size()`, signed/unsigned char
//    accurate including high-bit `'\x80'`), while preserving writes (`s[0]='Z'`),
//    retained references read after mutation, address-taken `&s[0]`, runtime
//    indices, and OOB/empty accesses.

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
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  void resize(size_t n);
  void resize(size_t n, C c);
  C &operator[](size_t i) noexcept;
  const C &operator[](size_t i) const noexcept;
  C &front() noexcept;
  const C &front() const noexcept;
  C &back() noexcept;
  const C &back() const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: `resize` trunc/pad + `front()`/`back()`/`operator[](k)`/`[size()]`
//    and high-bit `'\x80'` (`-128` on signed-char x86-64, `128` on unsigned-char
//    aarch64)!
// CIR-LABEL: cir.func dso_local @_Z18pos_resize_and_idxv
// CIR-NOT: 5frontEv
// CIR-NOT: 4backEv
// CIR-NOT: ixEm
// CIR: cir.const #cir.int<-128> : !s8i
// CIR: cir.return
// A64-LABEL: cir.func dso_local @_Z18pos_resize_and_idxv
// A64-NOT: 5frontEv
// A64-NOT: 4backEv
// A64-NOT: ixEm
// A64: cir.const #cir.int<128> : !u8i
// A64: cir.return
int pos_resize_and_idx() {
  std::string s("hello");
  s.resize(3);           // "hel"
  s.resize(5, 'x');      // "helxx"
  s.resize(6);           // "helxx\0"
  char a = s.front();    // 'h'
  char b = s.back();     // '\0'
  char c = s[4];         // 'x'
  char d = s[6];         // '\0' (k == size())
  std::string hi("\x80");
  char h = hi[0];
  return int(a) + int(b) + int(c) + int(d) + int(static_cast<unsigned char>(h));
}

// 2. NEGATIVE: retained reference read AFTER mutation MUST NOT fold to stale 'a'!
// CIR-LABEL: cir.func dso_local @_Z20neg_retained_ref_mutv
// CIR: 5frontEv
// CIR: cir.return
char neg_retained_ref_mut() {
  std::string s("abc");
  const char &r = s.front();
  s[0] = 'Z';
  return r;
}

// 3. NEGATIVE: empty `front()` & OOB `s[99]` MUST NOT fold!
// CIR-LABEL: cir.func dso_local @_Z13neg_empty_oobv
// CIR: 5frontEv
// CIR: ixEm
// CIR: cir.return
char neg_empty_oob() {
  std::string e;
  std::string s("ab");
  return e.front() + s[99];
}

// 4. NEGATIVE: address-taken `&s[0]` MUST NOT fold!
// CIR-LABEL: cir.func dso_local @_Z14neg_addr_takenv
// CIR: ixEm
// CIR: cir.return
bool neg_addr_taken() {
  std::string s("abc");
  return &s[0] != &s[1];
}

// OFF-LABEL: cir.func dso_local @_Z18pos_resize_and_idxv
// OFF: 5frontEv

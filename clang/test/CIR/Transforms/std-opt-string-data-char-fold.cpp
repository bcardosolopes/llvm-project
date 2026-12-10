// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-models-audited=libc++ -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt` (`FoldDataCharReads`) folds direct and
// `cir.ptr_stride` 8-bit loads from `basic_string::data()` / `c_str()` on local
// strings with known contents (including the trailing NUL at `size()` and
// high-bit signed bytes), erasing dead `data()`/`c_str()` calls, while leaving
// writes through non-const `data()`, intervening mutations, negative/OOB
// indices, and `volatile` loads untouched.

namespace std {
inline namespace __1 {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <class T> struct allocator {};
template <class CharT, class Traits = char_traits<CharT>,
          class Alloc = allocator<CharT>>
class basic_string {
  char *__p_;
  size_t __sz_, __cap_;

public:
  basic_string(const CharT *s);
  ~basic_string();
  const CharT *c_str() const noexcept;
  const CharT *data() const noexcept;
  CharT *data() noexcept;
  void push_back(CharT c);
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: `*s.c_str()`, `s.c_str()[4]`, and trailing NUL `s.data()[5]`
//    all fold to constants ('h'=104, 'o'=111, '\0'=0), erasing `c_str`/`data`!
// ON-LABEL: cir.func dso_local @_Z13pos_data_foldv()
// ON-NOT: 5c_strEv
// ON-NOT: 4dataEv
// ON: cir.const #cir.int<104> : !s8i
// ON: cir.const #cir.int<111> : !s8i
// ON: cir.const #cir.int<0> : !s8i
// OFF-LABEL: cir.func dso_local @_Z13pos_data_foldv()
// OFF: 5c_strEv
int pos_data_fold() {
  std::string s("hello");
  char a = *s.c_str();
  char b = s.c_str()[4];
  char z = s.data()[5];
  return (int)a + (int)b + (int)z;
}

// 2. Positive: high-bit signed char `'\x80'` folds to `-128` (`!s8i`).
// ON-LABEL: cir.func dso_local @_Z12pos_high_bitv()
// ON-NOT: 5c_strEv
// ON: cir.const #cir.int<-128> : !s8i
int pos_high_bit() {
  std::string s("\x80");
  return (int)s.c_str()[0];
}

// 3. Negative: store through non-const `data()` MUST NOT fold or erase `data`.
// ON-LABEL: cir.func dso_local @_Z17neg_nonconst_mut_v()
// ON: 4dataEv
char neg_nonconst_mut_() {
  std::string s("hello");
  char *p = s.data();
  p[0] = 'X';
  return p[0];
}

// 4. Negative: mutation between `c_str()` and load MUST NOT fold.
// ON-LABEL: cir.func dso_local @_Z19neg_intervening_mutv()
// ON: 5c_strEv
char neg_intervening_mut() {
  std::string s("hello");
  const char *p = s.c_str();
  s.push_back('!');
  return p[0];
}

// 5. Negative: negative index `p[-1]` and OOB `p[9]` MUST NOT fold.
// ON-LABEL: cir.func dso_local @_Z15neg_oob_and_negv()
// ON: 5c_strEv
char neg_oob_and_neg() {
  std::string s("hi");
  const char *p = s.c_str();
  return p[-1] + p[9];
}

// 6. Negative: `volatile` load MUST NOT fold.
// ON-LABEL: cir.func dso_local @_Z12neg_volatilev()
// ON: 5c_strEv
char neg_volatile() {
  std::string s("hi");
  const volatile char *p = s.c_str();
  return p[0];
}

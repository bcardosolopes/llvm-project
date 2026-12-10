// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `resolveCStringLiteral` resolves:
// - `static constexpr const char *kPrefix = "https://"` (`#cir.global_view`);
// - `static constexpr const char *kSub = &"https://example.com"[8]`
//   (`#cir.global_view` with index);
// - `"world" + 2` / `kArr + 2` (`cir.ptr_stride`) and `&kArr[1]`
//   (`cir.get_element`);
// - embedded-NUL suffix `&kWithNul[3]` -> `"cd"`;
// and rejects non-NUL-terminated arrays, past-the-end pointers, and mutable
// char buffers.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long {
    size_t __cap_, __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __size_;
    C __data_[23];
  };
  union {
    __long __l;
    __short __s;
  };

public:
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  size_t size() const noexcept;
};
using string = basic_string<char>;

template <class C, class Traits, class Alloc>
bool operator==(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept;
} // namespace __1
} // namespace std

static constexpr const char *kPrefix = "https://";
static constexpr const char *kSub = &"https://example.com"[8];
static constexpr char kArr[] = "hello";
static constexpr char kWithNul[] = "ab\0cd";
static constexpr char kNoNul[4] = {'a', 'b', 'c', 'd'};
static char gMutable[] = "mut";

// 1. `constexpr const char *` (`#cir.global_view<@".str">`): folds size to 8
//    and `s == kPrefix` to `true`.
// ON-LABEL: cir.func dso_local @_Z19fold_constexpr_cstrv()
// ON-NOT: 4sizeEv
// ON-NOT: @_ZNSt3__1eq
// ON: cir.const #cir.int<8> : !u64i
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z19fold_constexpr_cstrv()
// OFF: cir.call @_ZNKSt3__112basic_string
size_t fold_constexpr_cstr() {
  std::string s(kPrefix);
  return s == kPrefix ? s.size() : 0;
}

// 2. Indexed `#cir.global_view<@".str.1", [8]>`: `"example.com"` (size 11).
// ON-LABEL: cir.func dso_local @_Z19fold_indexed_gv_strv()
// ON-NOT: 4sizeEv
// ON-NOT: @_ZNSt3__1eq
// ON: cir.const #cir.int<11> : !u64i
// ON: cir.return
size_t fold_indexed_gv_str() {
  std::string s(kSub);
  return s == "example.com" ? s.size() : 0;
}

// 3. `cir.get_element` (`&kArr[1]` -> `"ello"`, size 4) and `cir.ptr_stride`
//    (`kArr + 2` -> `"llo"`, size 3) and embedded-NUL suffix `&kWithNul[3]`
//    -> `"cd"` (size 2).
// ON-LABEL: cir.func dso_local @_Z21fold_gep_stride_slicev()
// ON-NOT: 4sizeEv
// ON-NOT: @_ZNSt3__1eq
// ON: cir.const #cir.int<4> : !u64i
// ON: cir.const #cir.int<3> : !u64i
// ON: cir.const #cir.int<2> : !u64i
// ON: cir.return
size_t fold_gep_stride_slice() {
  std::string a(&kArr[1]);
  std::string b(kArr + 2);
  std::string c(&kWithNul[3]);
  if (a == "ello" && b == "llo" && c == "cd")
    return a.size() + b.size() + c.size();
  return 0;
}

// 4. Negative: non-NUL-terminated `const char[4]` must NOT fold.
// ON-LABEL: cir.func dso_local @_Z14neg_no_nul_arrv()
// ON: cir.call @_ZNKSt3__112basic_string
// ON: cir.return
size_t neg_no_nul_arr() {
  std::string s(&kNoNul[1]);
  return s.size();
}

// 5. Negative: mutable global `char[]` must NOT fold.
// ON-LABEL: cir.func dso_local @_Z15neg_mutable_arrv()
// ON: cir.call @_ZNKSt3__112basic_string
// ON: cir.return
size_t neg_mutable_arr() {
  std::string s(&gMutable[1]);
  return s.size();
}

// 6. Negative: past-the-end pointer `&kArr[6]` (array size is 6) must NOT fold.
// ON-LABEL: cir.func dso_local @_Z16neg_past_the_endv()
// ON: cir.call @_ZNKSt3__112basic_string
// ON: cir.return
size_t neg_past_the_end() {
  std::string s(kArr + 6);
  return s.size();
}

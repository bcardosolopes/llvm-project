// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `SpecializeContext::getWriters` does not treat local-buffer
// `cir.libc.memset`, `cir.memset_inline`, `cir.libc.memcpy`, `cir.get_element`,
// or `cir.prefetch` before a specialized string query as a writer of the
// parameter, while still treating `memset` into `s.data()`, `memcpy` of
// `s.data()` into a global, and non-local writes as writers.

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
  enum { __min_cap = 23 };
  bool __is_long() const noexcept { return (__s.__size_ & 1) != 0; }

public:
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  const C *data() const noexcept {
    return __is_long() ? __l.__data_ : __s.__data_;
  }
  size_t size() const noexcept;
  bool starts_with(const C *s) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

static char g_buf[16];

// 1. Positive: local `memset`, `memcpy` from `s.data()`, `buf[0]`, and
//    `__builtin_prefetch` before `s.starts_with("https://")` do NOT block
//    `noWriterBefore` -> specialized `.spec.` clone folds `starts_with` & `size`!
__attribute__((noinline)) static int check_with_local_mem(
    const std::string &s) {
  char buf[16];
  __builtin_memset(buf, 0, sizeof(buf));
  __builtin_prefetch(buf, 0, 1);
  __builtin_memcpy(buf, s.data(), 4);
  int c = buf[0];
  return (s.starts_with("https://") ? 10 : 0) + (int)s.size() + c;
}

// 2. Negative: `memset` into `s.data()` mutates `s` -> MUST NOT specialize/fold!
__attribute__((noinline)) static bool check_memset_s(std::string &s) {
  __builtin_memset(const_cast<char *>(s.data()), 'X', 1);
  return s.starts_with("https://");
}

// 3. Negative: `memcpy` into global `g_buf` publishes pointer/writes non-local!
__attribute__((noinline)) static bool check_memcpy_global(
    const std::string &s) {
  __builtin_memcpy(g_buf, s.data(), 4);
  return s.starts_with("https://");
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL20check_with_local_memRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// ON-NOT: 11starts_with
// ON-NOT: 4sizeEv
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z13call_local_okv()
// ON: cir.call @_ZL20check_with_local_memRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// OFF-LABEL: cir.func dso_local @_Z13call_local_okv()
// OFF: cir.call @_ZL20check_with_local_memRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
int call_local_ok() {
  std::string u("https://mars.org");
  return check_with_local_mem(u);
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL14check_memset_sRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// ON: cir.libc.memset
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE11starts_withEPKc(
// ON: cir.return
bool call_memset_s() {
  std::string u("https://mars.org");
  return check_memset_s(u);
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL19check_memcpy_globalRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// ON: cir.libc.memcpy
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE11starts_withEPKc(
// ON: cir.return
bool call_memcpy_glb() {
  std::string u("https://mars.org");
  return check_memcpy_global(u);
}

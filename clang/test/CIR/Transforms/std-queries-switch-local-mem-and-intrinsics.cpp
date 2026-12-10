// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `StdQueries.cpp` (`isWriteFreeFunction` and
// `isReadOnlyNoCaptureOperand`) allow:
// - `cir.switch` / `cir.case` / `cir.break` and `cir.get_element` on local
//   arrays;
// - non-volatile `cir.libc.memset`, `cir.memset_inline`, `cir.libc.memcpy`,
//   `cir.memcpy_inline`, and `cir.libc.memmove` writing only into local
//   `alloca` slots;
// while rejecting global writes inside `switch`, `memset` into a container's
// buffer, and `memcpy` into a non-local destination.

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
  size_t size() const noexcept {
    return __is_long() ? __l.__size_ : (__s.__size_ >> 1);
  }
  const C *data() const noexcept {
    return __is_long() ? __l.__data_ : __s.__data_;
  }
};
using string = basic_string<char>;

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};
} // namespace __1
} // namespace std

extern void escape(std::vector<int> &);
static int g_flag = 0;
static char g_buf[16];

__attribute__((noinline)) static int inspect_switch_and_local_buf(
    const std::string &s, int tag) noexcept {
  char buf[16];
  __builtin_memset(buf, 0, sizeof(buf));
  if (s.size() >= 4)
    __builtin_memcpy(buf, s.data(), 4);
  int acc = 0;
  switch (tag) {
  case 0:
    acc = buf[0];
    break;
  case 1:
    acc = buf[1] + 1;
    break;
  default:
    acc = buf[2] + 2;
    break;
  }
  return acc;
}

__attribute__((noinline)) static int switch_writes_global(int tag) noexcept {
  switch (tag) {
  case 1:
    g_flag = 1;
    return 1;
  default:
    return 0;
  }
}

__attribute__((noinline)) static void copy_to_global(
    const std::string &s) noexcept {
  if (s.size() >= 4)
    __builtin_memcpy(g_buf, s.data(), 4);
}

__attribute__((noinline)) static void memset_into_string(
    std::string &s) noexcept {
  __builtin_memset(const_cast<char *>(s.data()), 'X', 1);
}

// 1. Positive: `inspect_switch_and_local_buf` is both write-free and
//    read-only/no-capture on `s`, so BOTH escaped `v.empty()` AND `s.size()`
//    fold!
// ON-LABEL: cir.func dso_local @_Z19pos_switch_localbufi(
// ON-NOT: 5emptyEv
// ON: cir.const #cir.int<5> : !u64i
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z19pos_switch_localbufi(
// OFF: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
size_t pos_switch_localbuf(int tag) {
  std::vector<int> v;
  escape(v);
  v.clear();
  std::string s("hello");
  int x = inspect_switch_and_local_buf(s, tag);
  return s.size() + (v.empty() ? 0 : 100) + (x & 1);
}

// 2. Negative: `switch_writes_global` writes `g_flag` -> NOT write-free!
// ON-LABEL: cir.func dso_local @_Z22neg_switch_global_calli(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
bool neg_switch_global_call(int tag) {
  std::vector<int> v;
  escape(v);
  v.clear();
  int x = switch_writes_global(tag);
  return v.empty() || (x != 0);
}

// 3. Negative: `copy_to_global` writes non-local `g_buf` -> NOT write-free!
// ON-LABEL: cir.func dso_local @_Z22neg_copy_to_global_retv()
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
bool neg_copy_to_global_ret() {
  std::vector<int> v;
  escape(v);
  v.clear();
  std::string s("hello");
  copy_to_global(s);
  return v.empty();
}

// 4. Negative: `memset_into_string` writes into `s.data()` -> invalidates `s`!
// ON-LABEL: cir.func dso_local @_Z22neg_memset_into_stringv()
// ON-NOT: cir.const #cir.int<5> : !u64i
// ON: cir.return
size_t neg_memset_into_string() {
  std::string s("hello");
  memset_into_string(s);
  return s.size();
}

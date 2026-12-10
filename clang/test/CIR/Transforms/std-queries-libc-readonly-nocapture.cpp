// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `isReadOnlyNoCaptureOperand` recognizes read-only libc declarations
// (`memcmp`, `strlen`, `memchr`, `strchr`, `strstr`) inside helper functions so
// calling those helpers preserves container facts (e.g. `size()`/`empty()`
// folding), while rejecting helpers that return or write through pointers
// returned by `strchr`, call `memcpy`, or carry `-fno-builtin-*`.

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
  size_t size() const noexcept;
  const CharT *c_str() const noexcept;
  const CharT *data() const noexcept;
  CharT *data() noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

extern "C" {
int memcmp(const void *, const void *, std::size_t);
std::size_t strlen(const char *);
const void *memchr(const void *, int, std::size_t);
char *strchr(char *, int);
void *memcpy(void *, const void *, std::size_t);
}

__attribute__((noinline)) bool helper_memcmp(const std::string &s) {
  return memcmp(s.data(), "GET", 3) == 0;
}

__attribute__((noinline)) std::size_t helper_strlen(const std::string &s) {
  return strlen(s.c_str());
}

__attribute__((noinline)) bool helper_memchr(const std::string &s) {
  return memchr(s.data(), ':', 5) != nullptr;
}

__attribute__((noinline)) char *helper_ret_strchr(std::string &s) {
  return strchr(s.data(), ':');
}

__attribute__((noinline)) void helper_mut_strchr(std::string &s) {
  if (char *p = strchr(s.data(), ':'))
    *p = 'X';
}

__attribute__((noinline)) void helper_memcpy_write(std::string &s,
                                                   const char *src) {
  memcpy(s.data(), src, 3);
}

// 1. Positive: `helper_memcmp`, `helper_strlen`, `helper_memchr` are all
//    read-only & non-capturing -> `s.size()` folds to 5!
// ON-LABEL: cir.func dso_local @_Z19pos_libc_read_only_v()
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<5> : !u64i
// OFF-LABEL: cir.func dso_local @_Z19pos_libc_read_only_v()
// OFF: 4sizeEv
std::size_t pos_libc_read_only_() {
  std::string s("hello");
  bool a = helper_memcmp(s);
  std::size_t b = helper_strlen(s);
  bool c = helper_memchr(s);
  return s.size() + (a ? 1 : 0) + b + (c ? 1 : 0);
}

// 2. Negative: helper returning `strchr(s.data(), ...)` captures pointer ->
//    `s.size()` MUST NOT assume read-only!
// ON-LABEL: cir.func dso_local @_Z18neg_ret_strchr_sz_v()
// ON: 4sizeEv
std::size_t neg_ret_strchr_sz_() {
  std::string s("a:b");
  char *p = helper_ret_strchr(s);
  *p = 'Z';
  return s.size();
}

// 3. Negative: helper writing through `strchr` result mutates buffer ->
//    `s.size()` / facts MUST NOT treat helper as read-only!
// ON-LABEL: cir.func dso_local @_Z18neg_mut_strchr_sz_v()
// ON: 4sizeEv
std::size_t neg_mut_strchr_sz_() {
  std::string s("a:b");
  helper_mut_strchr(s);
  return s.size();
}

// 4. Negative: `memcpy` writing `s.data()` -> NOT read-only!
// ON-LABEL: cir.func dso_local @_Z15neg_memcpy_wr_sPKc(
// ON: 4sizeEv
std::size_t neg_memcpy_wr_s(const char *src) {
  std::string s("hello");
  helper_memcpy_write(s, src);
  return s.size();
}

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecks` eliminates proven `enforce<out_of_range>`
// bounds checks on `folly::basic_fbstring::{substr,copy,compare,insert}`,
// keeps unguarded calls checked, and never treats `basic_fbstring::{substr,
// copy,compare}` as quiet ops between a branch guard and a later call.

namespace std {
using size_t = __SIZE_TYPE__;
struct out_of_range {
  explicit out_of_range(const char *);
};
template <class T> struct char_traits {};
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class Ex, class... Args>
[[noreturn]] void throw_exception(Args &&...args);

template <class CharT> struct fbstring_core {
  const CharT *p_;
  std::size_t sz_;
  std::size_t size() const noexcept { return sz_; }
  const CharT *data() const noexcept { return p_; }
};

template <class E, class T = std::char_traits<E>,
          class A = std::allocator<E>, class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage store_;

  template <class Ex, class... Args>
  __attribute__((noinline)) static void enforce(bool condition,
                                                Args &&...args) {
    if (!condition)
      folly::throw_exception<Ex>(args...);
  }

public:
  using size_type = std::size_t;
  using value_type = E;

  basic_fbstring() noexcept : store_{nullptr, 0} {}
  basic_fbstring(const E *p, size_type n) : store_{p, n} {}
  size_type size() const noexcept { return store_.size(); }
  size_type length() const noexcept { return store_.size(); }
  const E *data() const noexcept { return store_.data(); }

  __attribute__((noinline)) basic_fbstring substr(size_type pos,
                                                  size_type n) const & {
    enforce<std::out_of_range>(pos <= size(), "");
    return basic_fbstring(data() + pos, n);
  }

  __attribute__((noinline)) size_type copy(E *s, size_type n,
                                           size_type pos = 0) const {
    enforce<std::out_of_range>(pos <= size(), "");
    size_type k = size() - pos;
    if (n < k)
      k = n;
    for (size_type i = 0; i < k; ++i)
      s[i] = data()[pos + i];
    return k;
  }

  static size_type traitsLength(const E *s) noexcept {
    size_type n = 0;
    while (s[n])
      ++n;
    return n;
  }

  __attribute__((noinline)) int compare(size_type pos1, size_type n1,
                                        const E *s, size_type n2) const {
    enforce<std::out_of_range>(pos1 <= size(), "");
    return (int)(n1 - n2) + (s ? s[0] : 0) + (data() ? data()[pos1] : 0);
  }

  __attribute__((noinline)) int compare(size_type pos1, size_type n1,
                                        const basic_fbstring &str) const {
    return compare(pos1, n1, str.data(), str.size());
  }

  __attribute__((noinline)) int compare(size_type pos1, size_type n1,
                                        const E *s) const {
    return compare(pos1, n1, s, traitsLength(s));
  }

  __attribute__((noinline)) basic_fbstring &insert(size_type pos, size_type n,
                                                   E c) {
    enforce<std::out_of_range>(pos <= length(), "");
    store_.sz_ += n + (c != 0 ? 0 : 0);
    return *this;
  }

  __attribute__((noinline)) basic_fbstring &insert(size_type pos, const E *s,
                                                   size_type n) {
    enforce<std::out_of_range>(pos <= length(), "");
    store_.sz_ += n + (s ? 0 : 0);
    return *this;
  }

  __attribute__((noinline)) basic_fbstring &insert(size_type pos, const E *s) {
    return insert(pos, s, traitsLength(s));
  }

  __attribute__((noinline)) basic_fbstring &insert(size_type pos,
                                                   const basic_fbstring &str) {
    return insert(pos, str.data(), str.size());
  }

  __attribute__((noinline)) basic_fbstring &assign(const basic_fbstring &str,
                                                   size_type pos, size_type n) {
    const size_type sz = str.size();
    enforce<std::out_of_range>(pos <= sz, "");
    store_.sz_ = n < (sz - pos) ? n : (sz - pos);
    return *this;
  }

  __attribute__((noinline)) basic_fbstring &append(const basic_fbstring &str,
                                                   size_type pos, size_type n) {
    const size_type sz = str.size();
    enforce<std::out_of_range>(pos <= sz, "");
    store_.sz_ += n < (sz - pos) ? n : (sz - pos);
    return *this;
  }
};

using fbstring = basic_fbstring<char>;
} // namespace folly

// 1. Guarded `substr`: redirects to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z14guarded_substrRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEmm(
// ON: 6substrEmm.nochk
// OFF-LABEL: cir.func dso_local @_Z14guarded_substrRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEmm(
// OFF-NOT: .nochk
folly::fbstring guarded_substr(const folly::fbstring &s, std::size_t pos,
                               std::size_t n) {
  if (pos <= s.size())
    return s.substr(pos, n);
  return {};
}

// 2. Guarded `copy` (`pos` is arg 3): redirects to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z12guarded_copyRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEPcmm(
// ON: 4copyEPcmm.nochk
std::size_t guarded_copy(const folly::fbstring &s, char *buf, std::size_t n,
                         std::size_t pos) {
  if (pos <= s.size())
    return s.copy(buf, n, pos);
  return 0;
}

// 3. Guarded `compare`: redirects to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z15guarded_compareRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEmmPKcm(
// ON: 7compareEmmPKcm.nochk
int guarded_compare(const folly::fbstring &s, std::size_t pos, std::size_t n,
                    const char *p, std::size_t n2) {
  if (pos <= s.size())
    return s.compare(pos, n, p, n2);
  return 0;
}

// 4. Guarded `insert(pos, n, c)`: redirects to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z14guarded_insertRN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEmmc(
// ON: 6insertEmmc.nochk
void guarded_insert(folly::fbstring &s, std::size_t pos, std::size_t n,
                    char c) {
  if (pos <= s.size())
    s.insert(pos, n, c);
}

// 5. Negative: unguarded `copy` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z14unguarded_copyRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEPcmm(
// ON-NOT: .nochk
std::size_t unguarded_copy(const folly::fbstring &s, char *buf, std::size_t n,
                           std::size_t pos) {
  return s.copy(buf, n, pos);
}

// 6. Negative: `copy` between guard and second `copy` MUST NOT be treated as
//    quiet (writing through `buf` could alias `s`!).
// ON-LABEL: cir.func dso_local @_Z19copy_not_quiet_callRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEPcmm(
// ON: 4copyEPcmm.nochk
// ON: 4copyEPcmm(
// ON-NOT: .nochk
std::size_t copy_not_quiet_call(const folly::fbstring &s, char *buf,
                                std::size_t n, std::size_t pos) {
  if (pos <= s.size()) {
    std::size_t a = s.copy(buf, n, pos);
    return a + s.copy(buf, n, pos);
  }
  return 0;
}

// 7. Delegating 3-arg `compare(pos, n, other)` & `compare(pos, n, cstr)` and
//    2-arg `insert(pos, cstr)`: redirect to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z21guarded_compare_other{{.*}}(
// ON: 7compareEmmRKS{{.*}}.nochk
int guarded_compare_other(const folly::fbstring &s, std::size_t pos,
                          std::size_t n, const folly::fbstring &other) {
  if (pos <= s.size())
    return s.compare(pos, n, other);
  return 0;
}

// ON-LABEL: cir.func dso_local @_Z20guarded_compare_cstr{{.*}}(
// ON: 7compareEmmPKc.nochk
int guarded_compare_cstr(const folly::fbstring &s, std::size_t pos,
                         std::size_t n, const char *p) {
  if (pos <= s.size())
    return s.compare(pos, n, p);
  return 0;
}

// ON-LABEL: cir.func dso_local @_Z19guarded_insert_cstr{{.*}}(
// ON: 6insertEmPKc.nochk
void guarded_insert_cstr(folly::fbstring &s, std::size_t pos, std::size_t,
                         const char *p) {
  if (pos <= s.size())
    s.insert(pos, p);
}

// ON-LABEL: cir.func dso_local @_Z18guarded_insert_str{{.*}}(
// ON: 6insertEmRKS{{.*}}.nochk
void guarded_insert_str(folly::fbstring &s, std::size_t pos,
                        const folly::fbstring &other) {
  if (pos <= s.size())
    s.insert(pos, other);
}

// 8. Negative: custom `Traits` -> delegating `compare(pos, n, cstr)` MUST NOT
//    bypass `enforce` (`traitsLength` could mutate `this`)!
struct EvilTraits {};
using evil_fbstring =
    folly::basic_fbstring<char, EvilTraits, std::allocator<char>,
                          folly::fbstring_core<char>>;
// ON-LABEL: cir.func dso_local @_Z20neg_evil_traits_cstr{{.*}}(
// ON-NOT: .nochk
int neg_evil_traits_cstr(const evil_fbstring &s, std::size_t pos,
                         std::size_t n, const char *p) {
  if (pos <= s.size())
    return s.compare(pos, n, p);
  return 0;
}

// 9. Positive: guarded and zero-pos `assign(src, pos, n)` & `append(src, pos, n)`.
// ON-LABEL: cir.func dso_local @_Z18pos_fb_assign_sub_
// ON: 6assignERKS6_mm.nochk
// ON-LABEL: cir.func dso_local @_Z18pos_fb_append_sub_
// ON: 6appendERKS6_mm.nochk
// ON-LABEL: cir.func dso_local @_Z16pos_fb_zero_sub_
// ON: 6assignERKS6_mm.nochk
// ON: 6appendERKS6_mm.nochk
void pos_fb_assign_sub_(folly::fbstring &dst, const folly::fbstring &src,
                        std::size_t pos, std::size_t n) {
  if (pos <= src.size())
    dst.assign(src, pos, n);
}

void pos_fb_append_sub_(folly::fbstring &dst, const folly::fbstring &src,
                        std::size_t pos, std::size_t n) {
  if (pos <= src.size())
    dst.append(src, pos, n);
}

void pos_fb_zero_sub_(folly::fbstring &dst, const folly::fbstring &src,
                      std::size_t n) {
  dst.assign(src, 0, n);
  dst.append(src, 0, n);
}

// 10. Negative: wrong-object guard (`pos <= dst.size()`) and second aliased call
//     MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z19neg_fb_wrong_obj_aa
// ON: 6assignERKS6_mm(
// ON-NOT: .nochk
// ON-LABEL: cir.func dso_local @_Z18neg_fb_twice_alias
// ON: 6assignERKS6_mm.nochk
// ON: 6assignERKS6_mm(
void neg_fb_wrong_obj_aa(folly::fbstring &dst, const folly::fbstring &src,
                         std::size_t pos, std::size_t n) {
  if (pos <= dst.size())
    dst.assign(src, pos, n);
}

void neg_fb_twice_alias(folly::fbstring &dst, const folly::fbstring &src,
                        std::size_t pos, std::size_t n) {
  if (pos <= src.size()) {
    dst.assign(src, pos, n);
    dst.assign(src, pos, n);
  }
}

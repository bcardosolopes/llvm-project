// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxModel` marks all six non-throwing `basic_string` search
// observers (`find`, `rfind`, `find_first_of`, `find_last_of`,
// `find_first_not_of`, `find_last_not_of`) with audited built-in/string/view
// arguments in `runsNoProgramCode` (preserving escaped containers), while
// rejecting arbitrary `StringViewLike` template conversions and throwing
// `substr`.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;
public:
  constexpr basic_string_view() noexcept : __data_(nullptr), __size_(0) {}
  constexpr void remove_prefix(size_t n) noexcept;
  constexpr void remove_suffix(size_t n) noexcept;
};
using string_view = basic_string_view<char>;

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
  static constexpr size_t npos = ~size_t(0);
  basic_string() noexcept;
  ~basic_string();
  size_t find(C c, size_t pos = 0) const noexcept;
  size_t find(const C *s, size_t pos = 0) const noexcept;
  size_t find(const basic_string &s, size_t pos = 0) const noexcept;
  template <class T> size_t find(const T &t, size_t pos = 0) const;
  size_t rfind(const C *s, size_t pos = npos) const noexcept;
  size_t find_first_of(const C *s, size_t pos = 0) const noexcept;
  size_t find_last_of(const C *s, size_t pos = npos) const noexcept;
  size_t find_first_not_of(C c, size_t pos = 0) const noexcept;
  size_t find_last_not_of(C c, size_t pos = npos) const noexcept;
  basic_string substr(size_t pos = 0, size_t n = npos) const;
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

struct EvilViewLike {
  operator std::string_view() const;
};

// 1. Positive: all six `basic_string` search observers preserve escaped
//    `v.empty()` (folds to `#true`).
// ON-LABEL: cir.func dso_local @_Z25fold_across_string_searchRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_(
// ON-NOT: 5emptyEv
// ON: cir.const #true
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z25fold_across_string_searchRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_(
// OFF: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool fold_across_string_search(const std::string &s, const std::string &o) {
  std::vector<int> v;
  escape(v);
  v.clear();
  size_t r = s.find('a') + s.find("bc") + s.find(o) + s.rfind("de") +
             s.find_first_of("xy") + s.find_last_of("xy") +
             s.find_first_not_of(' ') + s.find_last_not_of(' ');
  return v.empty() || (r == 0);
}

// 2. Negative: `StringViewLike` template parameter can run user conversion ->
//    keeps escaped `v.empty()` unfolded!
// ON-LABEL: cir.func dso_local @_Z25keep_across_evil_viewlikeRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEERK12EvilViewLike(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
bool keep_across_evil_viewlike(const std::string &s, const EvilViewLike &ev) {
  std::vector<int> v;
  escape(v);
  v.clear();
  size_t r = s.find(ev);
  return v.empty() || (r == 0);
}

// 3. Negative: throwing/allocating `substr` keeps escaped `v.empty()` unfolded!
// ON-LABEL: cir.func dso_local @_Z21keep_across_substr_bsRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
bool keep_across_substr_bs(const std::string &s) {
  std::vector<int> v;
  escape(v);
  v.clear();
  std::string sub = s.substr(1, 2);
  (void)sub;
  return v.empty();
}

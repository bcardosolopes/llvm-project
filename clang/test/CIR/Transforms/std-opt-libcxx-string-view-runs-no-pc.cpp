// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `LibcxxModel::mayCallAllocationFunctions`, `runsNoProgramCode`,
// and `readsSourceOnly` allow non-throwing `libc++` `basic_string<char>` and
// `basic_string_view<char>` search/compare observers inside reserved loops
// pushing to an escaped `std::vector<int> &out`, while keeping throwing
// `at()`, `compare(pos, n, ...)`, `substr()`, and `StringViewLike` user
// conversions conservative.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <> struct char_traits<char> {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;

public:
  using size_type = size_t;
  size_type size() const noexcept;
  const C *begin() const noexcept;
  const C *end() const noexcept;
  const C &front() const noexcept;
  const C &back() const noexcept;
  size_type max_size() const noexcept;
  const C &at(size_type i) const;
  size_type find(const C *s, size_type pos = 0) const noexcept;
  bool starts_with(const C *s) const noexcept;
  int compare(basic_string_view o) const noexcept;
  int compare(const C *s) const noexcept;
  basic_string_view substr(size_type pos = 0, size_type n = size_type(-1)) const;
};
using string_view = basic_string_view<char>;

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __short { C __data_[23]; unsigned char __size_; };
  enum { __min_cap = 23 };
  __short __s_;

public:
  using size_type = size_t;
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  void reserve(size_type n);
  void reserve();
  size_type find(const C *s, size_type pos = 0) const noexcept;
  template <class T> size_type find(const T &t, size_type pos = 0) const;
  bool starts_with(const C *s) const noexcept;
  int compare(const basic_string &o) const noexcept;
  int compare(const C *s) const noexcept;
  int compare(basic_string_view<C, Traits> sv) const noexcept;
  template <class T> int compare(const T &t) const;
  int compare(size_type pos, size_type n, const C *s) const;
  const C &at(size_type i) const;
  basic_string substr(size_type pos = 0, size_type n = size_type(-1)) const;
};
using string = basic_string<char>;

template <class T, class A = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;
  void __push_back_slow_path(const T &x);

public:
  void clear() noexcept;
  void reserve(size_t n);
  void push_back(const T &x) {
    if (__end_ != __cap_) {
      *__end_ = x;
      ++__end_;
    } else {
      __push_back_slow_path(x);
    }
  }
};
} // namespace __1
} // namespace std

struct EvilSVLike {
  operator std::string_view() const;
};

// 1. Positive: non-throwing `libc++` `string_view` & `string` search/compare
//    observers specialize `out.push_back`!
// CIR-LABEL: cir.func dso_local @_Z23pos_libcxx_sv_str_searc
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_libcxx_sv_str_searc(std::vector<int> &out, std::string_view sv,
                             const std::string &s, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    int v = static_cast<int>(sv.find("ab") + sv.max_size()) +
            sv.compare(sv) + sv.compare("ab") + s.compare(s) +
            s.compare("cd") + s.compare(sv) +
            static_cast<int>(sv.starts_with("a")) + static_cast<int>(sv.front());
    out.push_back(v);
  }
}

// 2. NEGATIVES: throwing `string::at`, `string_view::at`, `string::substr`,
//    `string_view::substr`, `string::compare(pos, n, ...)`, and
//    `EvilSVLike` template `compare`/`find` MUST NOT specialize `push_back`!
// CIR-LABEL: cir.func dso_local @_Z18neg_libcxx_sv_at__
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_libcxx_sv_at__(std::vector<int> &out, std::string_view sv, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(sv.at(i)));
}

// CIR-LABEL: cir.func dso_local @_Z22neg_libcxx_sv_substr__
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_libcxx_sv_substr__(std::vector<int> &out, std::string_view sv,
                            size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(sv.substr(i, 1).size()));
}

// CIR-LABEL: cir.func dso_local @_Z23neg_libcxx_str_svlike__
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_libcxx_str_svlike__(std::vector<int> &out, const std::string &s,
                             const EvilSVLike &e, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(s.compare(e));
}

// CIR-LABEL: cir.func dso_local @_Z27neg_libcxx_str_find_svlike_
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_libcxx_str_find_svlike_(std::vector<int> &out, const std::string &s,
                                 const EvilSVLike &e, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(s.find(e)));
}

// OFF-LABEL: cir.func dso_local @_Z23pos_libcxx_sv_str_searc
// OFF: cir.for
// OFF-NOT: .spec.
// OFF: cir.return

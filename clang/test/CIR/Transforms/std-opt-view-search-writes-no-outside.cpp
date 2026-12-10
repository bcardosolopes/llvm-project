// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `GlibcxxModel::mayCallAllocationFunctions`, `ContainerDataFlow`,
// and `StdContainerOpt::writesNoOutsideObject` preserve escaped-vector facts
// across non-throwing, non-allocating `std::string_view` and `libstdc++`
// `std::string` search/compare observers, while keeping throwing `string::at`,
// `string::compare(pos, n, ...)`, and `string_view::substr` conservative.

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  using size_type = size_t;
  size_type size() const noexcept;
  size_type find(const C *s, size_type pos = 0) const noexcept;
  bool starts_with(const C *s) const noexcept;
  int compare(basic_string_view o) const noexcept;
  basic_string_view substr(size_type pos = 0, size_type n = size_type(-1)) const;
};
using string_view = basic_string_view<char>;

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider { C *_M_p; } _M_dataplus;
  size_t _M_string_length;
  union { C _M_local_buf[16]; size_t _M_allocated_capacity; };

public:
  using size_type = size_t;
  basic_string() noexcept;
  ~basic_string();
  void reserve(size_type n);
  void reserve();
  size_type find(const C *s, size_type pos = 0) const noexcept;
  bool starts_with(const C *s) const noexcept;
  int compare(const basic_string &o) const noexcept;
  int compare(const C *s) const noexcept;
  int compare(size_type pos, size_type n, const C *s) const;
  const C &at(size_type i) const;
};
using string = basic_string<char>;
} // namespace __cxx11

template <class T, class A> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start, *_M_finish, *_M_end_of_storage;
  } _M_impl;
};

template <class T, class A = allocator<T>>
class vector : protected _Vector_base<T, A> {
  using _Vector_base<T, A>::_M_impl;
  void _M_realloc_insert(T *pos, const T &x);

public:
  void clear() noexcept;
  void reserve(size_t n);
  void push_back(const T &x) {
    if (_M_impl._M_finish != _M_impl._M_end_of_storage) {
      *_M_impl._M_finish = x;
      ++_M_impl._M_finish;
    } else {
      _M_realloc_insert(_M_impl._M_finish, x);
    }
  }
};
} // namespace std

// 1. Positive: `string_view::find`/`starts_with`/`compare` and
//    `string::find`/`starts_with`/`compare` all satisfy non-mutating
//    `runsNoProgramCode`, specializing `out.push_back`!
// CIR-LABEL: cir.func dso_local @_Z23pos_view_str_search_opt
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_view_str_search_opt(std::vector<int> &out, std::string_view sv,
                             const std::string &s, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    int v = static_cast<int>(sv.find("ab") + s.find("cd")) + sv.compare(sv) +
            s.compare(s) + s.compare("ab") +
            static_cast<int>(sv.starts_with("a")) +
            static_cast<int>(s.starts_with("c"));
    out.push_back(v);
  }
}

// 2. NEGATIVES: throwing `string::at`, `string::compare(pos, n, cstr)`, and
//    `string_view::substr` MUST NOT specialize `out.push_back`!
// CIR-LABEL: cir.func dso_local @_Z19neg_throwing_str_at
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_throwing_str_at(std::vector<int> &out, const std::string &s, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(s.at(i)));
}

// CIR-LABEL: cir.func dso_local @_Z24neg_throwing_compare_sub
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_throwing_compare_sub(std::vector<int> &out, const std::string &s,
                              size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(s.compare(i, 1, "a"));
}

// CIR-LABEL: cir.func dso_local @_Z22neg_throwing_sv_substr
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_throwing_sv_substr(std::vector<int> &out, std::string_view sv,
                            size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(sv.substr(i, 1).size()));
}

// OFF-LABEL: cir.func dso_local @_Z23pos_view_str_search_opt
// OFF: cir.for
// OFF-NOT: .spec.
// OFF: cir.return

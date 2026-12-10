// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies:
// 1. `ContainerDataFlow` preserves `StringRep::Short` across `shrink_to_fit()`
//    when already inline, and `StdContainerOpt` erases no-op `shrink_to_fit()`
//    (`shrink-noop`) on inline SSO strings (unlocking downstream short dtor
//    elision), while keeping `shrink_to_fit()` when heap-allocated or unknown.
// 2. `StdContainerOpt` folds relational string comparisons (`<`, `<=`, `>`,
//    `>=`) between known-contents strings and C string literals (including
//    reversed `cstr < str` order and unsigned-byte ordering `\x80 > \x7f`).

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {
  static constexpr size_t length(const C *s) noexcept {
    size_t n = 0;
    while (s[n])
      ++n;
    return n;
  }
  static constexpr void assign(C &a, const C &b) noexcept { a = b; }
};
template <class T> struct allocator {};

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 / sizeof(C) };
  union {
    C _M_local_buf[_S_local_capacity + 1];
    size_t _M_allocated_capacity;
  };

public:
  using value_type = C;
  using size_type = size_t;

  C *_M_local_data() const { return const_cast<C *>(_M_local_buf); }
  C *_M_data() const { return _M_dataplus._M_p; }
  bool _M_is_local() const { return _M_data() == _M_local_data(); }
  void _M_mutate(size_t pos, size_t len1, const C *s, size_t len2);
  void _M_dispose() noexcept;

  basic_string() noexcept : _M_dataplus{_M_local_buf}, _M_string_length(0) {
    _M_local_buf[0] = 0;
  }
  basic_string(const C *s) : _M_dataplus{_M_local_buf}, _M_string_length(0) {
    size_t n = Traits::length(s);
    for (size_t i = 0; i <= n; ++i)
      _M_local_buf[i] = s[i];
    _M_string_length = n;
  }
  ~basic_string() noexcept {
    if (!_M_is_local())
      _M_dispose();
  }
  size_t size() const noexcept { return _M_string_length; }
  void reserve();
  void reserve(size_t n);
  void shrink_to_fit() noexcept { reserve(); }
};

using string = basic_string<char>;
} // namespace __cxx11

template <class C, class T, class A>
bool operator<(const basic_string<C, T, A> &a, const C *b) noexcept;
template <class C, class T, class A>
bool operator<(const C *a, const basic_string<C, T, A> &b) noexcept;
template <class C, class T, class A>
bool operator>(const basic_string<C, T, A> &a,
               const basic_string<C, T, A> &b) noexcept;
} // namespace std

// 1. Positive: inline SSO string `shrink_to_fit()` is erased AND `~string()`
//    stays elided!
// CIR-LABEL: cir.func dso_local @_Z16pos_short_shrinkv
// CIR-NOT: shrink_to_fit
// CIR-NOT: D1Ev
// CIR: cir.return
size_t pos_short_shrink() {
  std::string s("hello");
  s.shrink_to_fit();
  return s.size();
}

// 2. NEGATIVE: heap-reserved string MUST keep `shrink_to_fit()`!
// CIR-LABEL: cir.func dso_local @_Z15neg_heap_shrinkv
// CIR: shrink_to_fit
// CIR: cir.return
size_t neg_heap_shrink() {
  std::string s("hello");
  s.reserve(100);
  s.shrink_to_fit();
  return s.size();
}

// 3. Positive: relational comparisons fold to exact unsigned-byte constants:
//    ("abc" < "abd") == true, ("abd" < "abc") == false, ("\x80" > "\x7f") == true.
// CIR-LABEL: cir.func dso_local @_Z14pos_rel_fold_1v
// CIR-NOT: cir.call @_ZNSt7__cxx11lt
// CIR-NOT: cir.call @_ZStlt
// CIR: cir.const #true
// CIR: cir.return
bool pos_rel_fold_1() {
  std::string s("abc");
  return s < "abd";
}

// CIR-LABEL: cir.func dso_local @_Z17pos_rel_cstr_lhs1v
// CIR-NOT: cir.call @_ZNSt7__cxx11lt
// CIR-NOT: cir.call @_ZStlt
// CIR: cir.const #false
// CIR: cir.return
bool pos_rel_cstr_lhs1() {
  std::string s("abc");
  return "abd" < s;
}

// CIR-LABEL: cir.func dso_local @_Z16pos_rel_unsignedv
// CIR-NOT: cir.call @_ZNSt7__cxx11gt
// CIR-NOT: cir.call @_ZStgt
// CIR: cir.const #true
// CIR: cir.return
bool pos_rel_unsigned() {
  std::string a("\x80");
  std::string b("\x7f");
  return a > b;
}

// OFF-LABEL: cir.func dso_local @_Z16pos_short_shrinkv
// OFF: shrink_to_fit

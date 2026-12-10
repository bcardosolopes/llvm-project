// Verify no-grow push_back and operator+=(char) specialization for audited
// size-threshold basic_string (libc++ and GNU libstdc++), while keeping
// COW basic_fbstring, SSO boundary overflows, shrink_to_fit, un-cleared
// parameters, and chained mutations unspecialized.
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -DTEST_LIBCXX -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-stats %s \
// RUN:   -o %t.libcxx.cir 2>&1 | FileCheck %s --check-prefix=LIBCXX-STATS
// RUN: FileCheck %s --check-prefix=LIBCXX-CIR < %t.libcxx.cir
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -DTEST_GLIBCXX -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly %s \
// RUN:   -o %t.glibcxx.cir 2>&1 | FileCheck %s --check-prefix=GLIBCXX-STATS
// RUN: FileCheck %s --check-prefix=GLIBCXX-CIR < %t.glibcxx.cir
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -DTEST_PRE_P0966_LIBCXX -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-stats %s \
// RUN:   -o %t.pre_p0966.cir 2>&1 | FileCheck %s --check-prefix=PRE-P0966-STATS
// RUN: FileCheck %s --check-prefix=PRE-P0966-CIR < %t.pre_p0966.cir
//
// LIBCXX-STATS: "xform.push_no_grow":5
// LIBCXX-STATS: "xform.push_no_grow_loop":3
// GLIBCXX-STATS: "xform.push_no_grow":5
// GLIBCXX-STATS: "xform.push_no_grow_loop":2
// PRE-P0966-STATS: "clones":0
// PRE-P0966-STATS-NOT: "xform.push_no_grow"
// PRE-P0966-STATS-NOT: "xform.reserve_covered"

using size_t = decltype(sizeof(0));

#ifdef TEST_LIBCXX
namespace std {
inline namespace __1 {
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

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  enum { __min_cap = 23 };
  struct __long {
    size_t __is_long_ : 1;
    size_t __cap_ : 63;
    size_t __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __is_long_ : 1;
    unsigned char __size_ : 7;
    C __data_[23];
  };
  union __rep {
    __long __l;
    __short __s;
  } __r_;

public:
  using value_type = C;
  using size_type = size_t;

  basic_string() noexcept {
    __r_.__s.__is_long_ = 0;
    __r_.__s.__size_ = 0;
    __r_.__s.__data_[0] = 0;
  }
  basic_string(const C *s) {
    size_t n = Traits::length(s);
    __r_.__s.__is_long_ = 0;
    __r_.__s.__size_ = n;
    for (size_t i = 0; i <= n; ++i)
      __r_.__s.__data_[i] = s[i];
  }
  ~basic_string() {}

  bool __is_long() const noexcept { return __r_.__s.__is_long_; }
  size_t __get_short_size() const noexcept { return __r_.__s.__size_; }
  size_t __get_long_size() const noexcept { return __r_.__l.__size_; }
  size_t __get_long_cap() const noexcept { return __r_.__l.__cap_ * 2; }
  C *__get_short_pointer() noexcept { return __r_.__s.__data_; }
  C *__get_long_pointer() noexcept { return __r_.__l.__data_; }
  void __set_short_size(size_t n) noexcept { __r_.__s.__size_ = n; }
  void __set_long_size(size_t n) noexcept { __r_.__l.__size_ = n; }

  size_t size() const noexcept {
    return __is_long() ? __get_long_size() : __get_short_size();
  }
  void clear() noexcept {
    if (__is_long())
      __set_long_size(0);
    else
      __set_short_size(0);
  }
  void reserve(size_t n);
  void shrink_to_fit();
  void __grow_by_without_replace(size_t, size_t, size_t, size_t, size_t);
  basic_string &append(const C *s);

  void push_back(C c) {
    bool is_short = !__is_long();
    size_t cap = is_short ? 22 : __get_long_cap() - 1;
    size_t sz = is_short ? __get_short_size() : __get_long_size();
    if (sz == cap) {
      __grow_by_without_replace(cap, 1, sz, sz, 0);
      is_short = false;
    }
    C *p = is_short ? __get_short_pointer() + sz : __get_long_pointer() + sz;
    if (is_short)
      __set_short_size(sz + 1);
    else
      __set_long_size(sz + 1);
    Traits::assign(*p, c);
    Traits::assign(*++p, C());
  }
  basic_string &operator+=(C c) {
    push_back(c);
    return *this;
  }
};
using string = basic_string<char>;
} // namespace __1
} // namespace std
#elif defined(TEST_PRE_P0966_LIBCXX)
namespace std {
inline namespace __1 {
template <class C> struct char_traits {
  static constexpr void assign(C &a, const C &b) noexcept { a = b; }
};
template <class T> struct allocator {};

// Pre-P0966 libc++ (NDK r23c/r25c): 0-arg `reserve() { reserve(0); }` without
// `__fits_in_sso`, where `reserve(size_t)` shrinks back to inline SSO.
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  enum { __min_cap = 23 };
  struct __long {
    size_t __is_long_ : 1;
    size_t __cap_ : 63;
    size_t __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __is_long_ : 1;
    unsigned char __size_ : 7;
    C __data_[23];
  };
  union __rep {
    __long __l;
    __short __s;
  } __r_;

public:
  basic_string() noexcept {
    __r_.__s.__is_long_ = 0;
    __r_.__s.__size_ = 0;
    __r_.__s.__data_[0] = 0;
  }
  ~basic_string() {}
  bool __is_long() const noexcept { return __r_.__s.__is_long_; }
  size_t __get_short_size() const noexcept { return __r_.__s.__size_; }
  size_t __get_long_size() const noexcept { return __r_.__l.__size_; }
  size_t __get_long_cap() const noexcept { return __r_.__l.__cap_ * 2; }
  C *__get_short_pointer() noexcept { return __r_.__s.__data_; }
  C *__get_long_pointer() noexcept { return __r_.__l.__data_; }
  void __set_short_size(size_t n) noexcept { __r_.__s.__size_ = n; }
  void __set_long_size(size_t n) noexcept { __r_.__l.__size_ = n; }
  void reserve(size_t n);
  void reserve() noexcept { reserve(0); }
  void __grow_by(size_t, size_t, size_t, size_t, size_t, size_t);
  void push_back(C c) {
    bool is_short = !__is_long();
    size_t cap = is_short ? 22 : __get_long_cap() - 1;
    size_t sz = is_short ? __get_short_size() : __get_long_size();
    if (sz == cap) {
      __grow_by(cap, 1, sz, sz, 0, 0);
      is_short = false;
    }
    C *p = is_short ? __get_short_pointer() + sz : __get_long_pointer() + sz;
    if (is_short)
      __set_short_size(sz + 1);
    else
      __set_long_size(sz + 1);
    Traits::assign(*p, c);
    Traits::assign(*++p, C());
  }
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// PRE-P0966-CIR-LABEL: cir.func {{.*}}@_Z28neg_pre_p0966_reserve_shrinkm
// PRE-P0966-CIR: reserveEm(
// PRE-P0966-CIR: reserveEm(
// PRE-P0966-CIR: push_backEc(
// PRE-P0966-CIR-NOT: push_backEc.spec.
// PRE-P0966-CIR: cir.return
std::string neg_pre_p0966_reserve_shrink(size_t m) {
  std::string s;
  s.reserve(100);
  s.reserve(m);
  for (size_t i = 0; i < 60; ++i)
    s.push_back('a');
  return s;
}
#else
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
  void _M_set_length(size_t n) {
    _M_string_length = n;
    _M_data()[n] = 0;
  }
  void _M_mutate(size_t pos, size_t len1, const C *s, size_t len2);
  void _M_dispose() {}

  basic_string() noexcept : _M_dataplus{_M_local_buf}, _M_string_length(0) {
    _M_local_buf[0] = 0;
  }
  basic_string(const C *s) : _M_dataplus{_M_local_buf}, _M_string_length(0) {
    size_t n = Traits::length(s);
    for (size_t i = 0; i <= n; ++i)
      _M_local_buf[i] = s[i];
    _M_string_length = n;
  }
  ~basic_string() { _M_dispose(); }

  size_t size() const noexcept { return _M_string_length; }
  // Intentionally noexcept calling non-noexcept _M_is_local() like GCC 11.2.
  size_t capacity() const noexcept {
    return _M_is_local() ? size_t(_S_local_capacity) : _M_allocated_capacity;
  }
  void clear() noexcept { _M_set_length(0); }
  void reserve(size_t n);
  void reserve();
  void shrink_to_fit();
  basic_string &append(const C *s);

  void push_back(C c) {
    const size_t sz = size();
    if (sz + 1 > capacity())
      _M_mutate(sz, 0, nullptr, 1);
    Traits::assign(_M_data()[sz], c);
    _M_set_length(sz + 1);
  }
  basic_string &operator+=(C c) {
    push_back(c);
    return *this;
  }
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std
#endif

#ifdef TEST_LIBCXX

// LIBCXX-CIR-LABEL: cir.func {{.*}}@_Z10libcxx_ssov
// LIBCXX-CIR: push_backEc.spec.
// LIBCXX-CIR: pLEc.spec.
std::string libcxx_sso() {
  std::string s("hello");
  s.push_back('!');
  s += '?';
  return s;
}

// LIBCXX-CIR-LABEL: cir.func {{.*}}@_Z16libcxx_loop_pushm
// LIBCXX-CIR: push_backEc.spec.
std::string libcxx_loop_push(size_t n) {
  std::string s;
  s.reserve(n);
  for (size_t i = 0; i < n; ++i)
    s.push_back('a');
  return s;
}

// LIBCXX-CIR-LABEL: cir.func {{.*}}@_Z18libcxx_loop_pluseqm
// LIBCXX-CIR: pLEc.spec.
std::string libcxx_loop_pluseq(size_t n) {
  std::string s;
  s.reserve(n);
  for (size_t i = 0; i < n; ++i)
    s += 'b';
  return s;
}

// LIBCXX-CIR-LABEL: cir.func {{.*}}@_Z17libcxx_param_loop
// LIBCXX-CIR: push_backEc.spec.
void libcxx_param_loop(std::string &s, size_t n) {
  s.clear();
  s.reserve(n);
  for (size_t i = 0; i < n; ++i)
    s.push_back('c');
}

// LIBCXX-CIR-LABEL: cir.func {{.*}}@_Z18neg_libcxx_sso_capv
// LIBCXX-CIR: push_backEc(
// LIBCXX-CIR-NOT: push_backEc.spec.
// LIBCXX-CIR: cir.return
std::string neg_libcxx_sso_cap() {
  std::string s("0123456789012345678901"); // 22 == libc++ SSO cap
  s.push_back('X');
  return s;
}

// LIBCXX-CIR-LABEL: cir.func {{.*}}@_Z17neg_libcxx_shrinkm
// LIBCXX-CIR: push_backEc(
// LIBCXX-CIR-NOT: push_backEc.spec.
// LIBCXX-CIR: cir.return
std::string neg_libcxx_shrink(size_t n) {
  std::string s;
  s.reserve(n);
  s.shrink_to_fit();
  for (size_t i = 0; i < n; ++i)
    s.push_back('a');
  return s;
}

#elif defined(TEST_GLIBCXX)

namespace folly {
template <class C> class fbstring_core {};
template <class C, class Traits = std::char_traits<C>,
          class Alloc = std::allocator<C>, class Storage = fbstring_core<C>>
class basic_fbstring {
  C *data_;
  size_t size_;
  size_t cap_;

public:
  basic_fbstring() noexcept : data_(nullptr), size_(0), cap_(0) {}
  void reserve(size_t n);
  void grow_slow(size_t);
  void push_back(C c) {
    if (size_ == cap_)
      grow_slow(size_ + 1);
    data_[size_++] = c;
  }
};
using fbstring = basic_fbstring<char>;
} // namespace folly

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z11glibcxx_ssov
// GLIBCXX-CIR: push_backEc.spec.
// GLIBCXX-CIR: pLEc.spec.
std::__cxx11::string glibcxx_sso() {
  std::__cxx11::string s("hello");
  s.push_back('!');
  s += '?';
  return s;
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z16glibcxx_reservedv
// GLIBCXX-CIR: push_backEc.spec.
std::__cxx11::string glibcxx_reserved() {
  std::__cxx11::string s;
  s.reserve(64);
  s.push_back('x');
  return s;
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z17glibcxx_loop_pushm
// GLIBCXX-CIR: push_backEc.spec.
std::__cxx11::string glibcxx_loop_push(size_t n) {
  std::__cxx11::string s;
  s.reserve(n);
  for (size_t i = 0; i < n; ++i)
    s.push_back('a');
  return s;
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z21glibcxx_param_addloop
// GLIBCXX-CIR: pLEc.spec.
void glibcxx_param_addloop(std::__cxx11::string &s, unsigned n) {
  s.reserve(s.size() + n);
  for (unsigned i = 0; i < n; ++i)
    s += 'z';
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z19neg_glibcxx_sso_capv
// GLIBCXX-CIR: push_backEc(
// GLIBCXX-CIR-NOT: push_backEc.spec.
// GLIBCXX-CIR: cir.return
std::__cxx11::string neg_glibcxx_sso_cap() {
  std::__cxx11::string s("0123456789abcde"); // 15 == libstdc++ SSO cap
  s.push_back('X');
  return s;
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z18neg_glibcxx_shrinkm
// GLIBCXX-CIR: push_backEc(
// GLIBCXX-CIR-NOT: push_backEc.spec.
// GLIBCXX-CIR: cir.return
std::__cxx11::string neg_glibcxx_shrink(size_t n) {
  std::__cxx11::string s;
  s.reserve(n);
  s.reserve(); // 0-arg libstdc++ ShrinkToFit
  for (size_t i = 0; i < n; ++i)
    s.push_back('a');
  return s;
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z18neg_param_no_clear
// GLIBCXX-CIR: push_backEc(
// GLIBCXX-CIR-NOT: push_backEc.spec.
// GLIBCXX-CIR: cir.return
void neg_param_no_clear(std::__cxx11::string &s, size_t n) {
  s.reserve(n);
  for (size_t i = 0; i < n; ++i)
    s.push_back('a');
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z18neg_chained_pluseqm
// GLIBCXX-CIR: pLEc(
// GLIBCXX-CIR-NOT: pLEc.spec.
// GLIBCXX-CIR: cir.return
std::__cxx11::string neg_chained_pluseq(size_t n) {
  std::__cxx11::string s;
  s.reserve(n);
  for (size_t i = 0; i < n; ++i)
    (s += 'a').append("extra");
  return s;
}

// GLIBCXX-CIR-LABEL: cir.func {{.*}}@_Z16neg_fbstring_cowm
// GLIBCXX-CIR: push_backEc(
// GLIBCXX-CIR-NOT: push_backEc.spec.
// GLIBCXX-CIR: cir.return
folly::fbstring neg_fbstring_cow(size_t n) {
  folly::fbstring s;
  s.reserve(n);
  for (size_t i = 0; i < n; ++i)
    s.push_back('a');
  return s;
}

#endif

// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=COPY --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 \
// RUN:   -DUSE_ASSERT_FAIL -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.fail.cir
// RUN: FileCheck %s --input-file=%t.fail.cir
// RUN: FileCheck %s --check-prefix=COPY --input-file=%t.fail.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DTEST_COW_STRING -fclangir -relaxed-aliasing \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cow.cir
// RUN: FileCheck %s --check-prefix=COW --input-file=%t.cow.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies that -cir-libcxx-redundant-checks eliminates proven libstdc++
// _GLIBCXX_ASSERTIONS element-access checks (__replacement_assert and
// __glibcxx_assert_fail) across vector, basic_string, basic_string_view, span,
// and array while keeping unproven accesses and zero-sized arrays checked.

using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __replacement_assert(const char *, int, const char *,
                                       const char *);
[[noreturn]] void __glibcxx_assert_fail(const char *, int, const char *,
                                        const char *) noexcept;
} // namespace std

#ifdef USE_ASSERT_FAIL
#define __glibcxx_assert_impl(_Condition)                                      \
  if (__builtin_expect(!bool(_Condition), false)) {                            \
    std::__glibcxx_assert_fail(__FILE__, __LINE__, __PRETTY_FUNCTION__,        \
                               #_Condition);                                   \
  }
#else
#define __glibcxx_assert_impl(_Condition)                                      \
  if (__builtin_expect(!bool(_Condition), false)) {                            \
    std::__replacement_assert(__FILE__, __LINE__, __PRETTY_FUNCTION__,         \
                              #_Condition);                                    \
  }
#endif
#define __glibcxx_assert(cond)                                                 \
  do {                                                                         \
    __glibcxx_assert_impl(cond);                                               \
  } while (false)
#define __glibcxx_requires_subscript(_N) __glibcxx_assert(_N < this->size())
#define __glibcxx_requires_nonempty() __glibcxx_assert(!this->empty())

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};

template <class T, class Alloc> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start;
    T *_M_finish;
    T *_M_end_of_storage;
  } _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
  using _Vector_base<T, Alloc>::_M_impl;

public:
  vector() noexcept;
  explicit vector(size_t n);
  ~vector();
  size_t size() const noexcept { return _M_impl._M_finish - _M_impl._M_start; }
  bool empty() const noexcept { return _M_impl._M_start == _M_impl._M_finish; }
  const T &operator[](size_t __n) const noexcept {
    __glibcxx_requires_subscript(__n);
    return *(_M_impl._M_start + __n);
  }
  const T &front() const noexcept {
    __glibcxx_requires_nonempty();
    return *_M_impl._M_start;
  }
  const T &back() const noexcept {
    __glibcxx_requires_nonempty();
    return *(_M_impl._M_finish - 1);
  }
};

#ifndef TEST_COW_STRING
inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 };
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };

public:
  basic_string(const C *s);
  ~basic_string();
  void reserve();
  void reserve(size_t n);
  size_t size() const noexcept { return _M_string_length; }
  bool empty() const noexcept { return _M_string_length == 0; }
  const C &operator[](size_t __pos) const noexcept {
    __glibcxx_assert(__pos <= size());
    return _M_dataplus._M_p[__pos];
  }
  const C &front() const noexcept {
    __glibcxx_assert(!empty());
    return operator[](0);
  }
  const C &back() const noexcept {
    __glibcxx_assert(!empty());
    return operator[](this->size() - 1);
  }
};
using string = basic_string<char>;
} // namespace __cxx11
#endif

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  size_t size() const noexcept { return _M_len; }
  bool empty() const noexcept { return _M_len == 0; }
  const C &operator[](size_t __pos) const noexcept {
    __glibcxx_assert(__pos < this->_M_len);
    return *(_M_str + __pos);
  }
  const C &front() const noexcept {
    __glibcxx_assert(this->_M_len > 0);
    return *_M_str;
  }
  const C &back() const noexcept {
    __glibcxx_assert(this->_M_len > 0);
    return *(_M_str + this->_M_len - 1);
  }
};
using string_view = basic_string_view<char>;

template <class T, size_t Extent = static_cast<size_t>(-1)> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  size_t size() const noexcept { return _M_extent; }
  bool empty() const noexcept { return _M_extent == 0; }
  T &operator[](size_t __idx) const noexcept {
    __glibcxx_assert(__idx < size());
    return *(_M_ptr + __idx);
  }
  T &front() const noexcept {
    __glibcxx_assert(!empty());
    return *_M_ptr;
  }
  T &back() const noexcept {
    __glibcxx_assert(!empty());
    return *(_M_ptr + (size() - 1));
  }
};

template <class T, size_t Nm> struct array {
  T _M_elems[Nm ? Nm : 1];
  constexpr size_t size() const noexcept { return Nm; }
  constexpr bool empty() const noexcept { return Nm == 0; }
  const T &operator[](size_t __n) const noexcept {
    __glibcxx_requires_subscript(__n);
    return _M_elems[__n];
  }
  const T &front() const noexcept {
    __glibcxx_requires_nonempty();
    return _M_elems[0];
  }
  const T &back() const noexcept {
    __glibcxx_requires_nonempty();
    return _M_elems[Nm ? Nm - 1 : 0];
  }
};

} // namespace std

// 1. Loop-proven vector [], front(), back().
// CHECK-LABEL: cir.func dso_local @_Z7sum_vecRKSt6vectorIiSaIiEE
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE4backEv.nochk(
// CHECK: cir.return
int sum_vec(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[i] + v.front() + v.back();
  return s;
}

// 2. Loop-proven string_view [], front(), back().
// CHECK-LABEL: cir.func dso_local @_Z6sum_svSt17basic_string_viewIcSt11char_traitsIcEE
// CHECK: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEEixEm.nochk(
// CHECK: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE4backEv.nochk(
// CHECK: cir.return
int sum_sv(std::string_view sv) {
  int s = 0;
  for (size_t i = 0; i < sv.size(); ++i)
    s += sv[i] + sv.front() + sv.back();
  return s;
}

#ifndef TEST_COW_STRING
// 3. Loop-proven basic_string [], front(), back().
// CHECK-LABEL: cir.func dso_local @_Z7sum_strRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE
// CHECK: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEixEm.nochk(
// CHECK: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE4backEv.nochk(
// CHECK: cir.return
int sum_str(const std::string &st) {
  int s = 0;
  for (size_t i = 0; i < st.size(); ++i)
    s += st[i] + st.front() + st.back();
  return s;
}
#endif

// 4. Loop-proven span [], front(), back().
// CHECK-LABEL: cir.func dso_local @_Z8sum_spanSt4spanIKiLm18446744073709551615EE
// CHECK: cir.call @_ZNKSt4spanIKiLm18446744073709551615EEixEm.nochk(
// CHECK: cir.call @_ZNKSt4spanIKiLm18446744073709551615EE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt4spanIKiLm18446744073709551615EE4backEv.nochk(
// CHECK: cir.return
int sum_span(std::span<const int> sp) {
  int s = 0;
  for (size_t i = 0; i < sp.size(); ++i)
    s += sp[i] + sp.front() + sp.back();
  return s;
}

// 5. Loop-proven array [], front(), back().
// CHECK-LABEL: cir.func dso_local @_Z7sum_arrRKSt5arrayIiLm4EE
// CHECK: cir.call @_ZNKSt5arrayIiLm4EEixEm.nochk(
// CHECK: cir.call @_ZNKSt5arrayIiLm4EE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt5arrayIiLm4EE4backEv.nochk(
// CHECK: cir.return
int sum_arr(const std::array<int, 4> &a) {
  int s = 0;
  for (size_t i = 0; i < a.size(); ++i)
    s += a[i] + a.front() + a.back();
  return s;
}

// 6. ContainerStateAnalysis size facts prove constant index & front()/back().
// CHECK-LABEL: cir.func dso_local @_Z14known_size_vecv
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE4backEv.nochk(
// CHECK: cir.return
int known_size_vec() {
  const std::vector<int> v(4);
  return v[3] + v.front() + v.back();
}

// 7. Unproven index keeps the original checked accessor.
// CHECK-LABEL: cir.func dso_local @_Z12unproven_vecRKSt6vectorIiSaIiEEm
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// CHECK: cir.return
int unproven_vec(const std::vector<int> &v, size_t idx) { return v[idx]; }

#ifdef TEST_COW_STRING
// Pre-C++11 COW libstdc++ basic_string lives directly in `namespace std`
// (not `std::__cxx11`), and its non-const front()/operator[] call `_M_leak()`
// which allocates via `::operator new`. It must NOT be added to `accessors` or
// `facts.memoryFree`, so `v[i]` in a loop calling `s.front()` keeps its check.
namespace std {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *_M_p;
  size_t _M_len;
  void _M_leak();

public:
  size_t size() const noexcept { return _M_len; }
  bool empty() const noexcept { return _M_len == 0; }
  C &operator[](size_t __pos) {
    __glibcxx_assert(__pos <= size());
    _M_leak();
    return _M_p[__pos];
  }
  C &front() {
    __glibcxx_assert(!empty());
    return operator[](0);
  }
};
using string = basic_string<char>;
} // namespace std

// COW-LABEL: cir.func dso_local @_Z19cow_front_keeps_chkRSt6vectorIiSaIiEERSs
// COW-NOT: .nochk
// COW: cir.call @_ZNSs5frontEv(
// COW: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// COW: cir.return
int cow_front_keeps_chk(std::vector<int> &v, std::string &s) {
  int sum = 0;
  const std::vector<int> &cv = v;
  for (size_t i = 0; i < cv.size(); ++i) {
    (void)s.front();
    sum += cv[i];
  }
  return sum;
}
#else
// 8. Zero-sized std::array<int, 0> never gets an unchecked clone.
// CHECK-LABEL: cir.func dso_local @_Z10zero_arrayRKSt5arrayIiLm0EE
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt5arrayIiLm0EE5frontEv(
// CHECK: cir.return
int zero_array(const std::array<int, 0> &a) { return a.front(); }
#endif

// Verify .nochk clones have neither assertion call nor do-while wrapper, and
// basic_string::front()/back() redirect their nested operator[] to .nochk too.
// COPY-LABEL: cir.func internal private @_ZNKSt6vectorIiSaIiEEixEm.nochk
// COPY-NOT: __replacement_assert
// COPY-NOT: __glibcxx_assert_fail
// COPY-NOT: cir.do
// COPY: cir.return
//
// COPY-LABEL: cir.func internal private @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5frontEv.nochk
// COPY-NOT: __replacement_assert
// COPY-NOT: __glibcxx_assert_fail
// COPY-NOT: cir.do
// COPY: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEixEm.nochk(
// COPY: cir.return
//
// OFF-NOT: .nochk

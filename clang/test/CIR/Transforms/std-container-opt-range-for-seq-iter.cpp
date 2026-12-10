// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=GLIB
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -mllvm -cir-std-containers \
// RUN:   -DLIBCXX=1 -emit-cir %s -o - | FileCheck %s --check-prefix=LIBCXX
//
// Verifies `-cir-std-containers` recognizes local-slot sequence iterator
// advances (`++it`) on both `libc++` `std::__1::__wrap_iter<T*>` and
// `libstdc++` `__gnu_cxx::__normal_iterator<T*, Container>` as writing no
// outside object, enabling `push-loop` `.nogrow` specialization on range-for
// loops over `std::span` into pre-reserved parameter vectors while refusing
// non-local iterator references.

#ifdef LIBCXX
using size_t = __SIZE_TYPE__;
using ptrdiff_t = __PTRDIFF_TYPE__;

namespace std {
inline namespace __1 {

template <class T> struct allocator {
  using value_type = T;
};

template <class Iter> class __wrap_iter {
  Iter __i_;

public:
  explicit __wrap_iter(Iter x) noexcept : __i_(x) {}
  auto operator*() const noexcept -> decltype(*__i_) { return *__i_; }
  __wrap_iter &operator++() noexcept {
    ++__i_;
    return *this;
  }
  Iter base() const noexcept { return __i_; }
};

template <class Iter>
bool operator==(const __wrap_iter<Iter> &a, const __wrap_iter<Iter> &b) noexcept {
  return a.base() == b.base();
}
template <class Iter>
bool operator!=(const __wrap_iter<Iter> &a, const __wrap_iter<Iter> &b) noexcept {
  return a.base() != b.base();
}

constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T, size_t Extent = dynamic_extent> class span {
  T *__data_;
  size_t __size_;

public:
  using iterator = __wrap_iter<T *>;
  size_t size() const noexcept { return __size_; }
  iterator begin() const noexcept { return iterator(__data_); }
  iterator end() const noexcept { return iterator(__data_ + __size_); }
};

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_ = nullptr;
  T *__end_ = nullptr;
  T *__cap_ = nullptr;
  void __push_back_slow_path(const T &x);

public:
  void clear() noexcept { __end_ = __begin_; }
  void reserve(size_t n);
  size_t size() const noexcept { return static_cast<size_t>(__end_ - __begin_); }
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

// LIBCXX-LABEL: cir.func dso_local @_Z16fill_from_span_lRNSt3__16vectorIiNS_9allocatorIiEEEENS_4spanIKiLm18446744073709551615EEE
// LIBCXX: cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi.spec.
void fill_from_span_l(std::vector<int> &dst, std::span<const int> src) {
  dst.clear();
  dst.reserve(src.size());
  for (int x : src)
    dst.push_back(x);
}

// LIBCXX-LABEL: cir.func dso_local @_Z20mut_param_iter_libcx
// LIBCXX: cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi(
// LIBCXX-NOT: .spec.
void mut_param_iter_libcx(std::vector<int> &dst, std::span<const int> src,
                          std::span<const int>::iterator &extIt) {
  dst.clear();
  dst.reserve(src.size());
  for (int x : src) {
    ++extIt;
    dst.push_back(x);
  }
}
#else
using size_t = __SIZE_TYPE__;
using ptrdiff_t = __PTRDIFF_TYPE__;

namespace __gnu_cxx {
template <typename It, typename Container>
class __normal_iterator {
  It _M_current;

 public:
  explicit __normal_iterator(const It& i) noexcept : _M_current(i) {}
  auto operator*() const noexcept -> decltype(*_M_current) { return *_M_current; }
  __normal_iterator& operator++() noexcept {
    ++_M_current;
    return *this;
  }
  const It& base() const noexcept { return _M_current; }
};

template <typename It, typename C>
bool operator==(const __normal_iterator<It, C>& a,
                const __normal_iterator<It, C>& b) noexcept {
  return a.base() == b.base();
}
template <typename It, typename C>
bool operator!=(const __normal_iterator<It, C>& a,
                const __normal_iterator<It, C>& b) noexcept {
  return a.base() != b.base();
}
} // namespace __gnu_cxx

namespace std {
template <typename T>
struct allocator {};

template <typename T, typename Alloc = allocator<T>>
struct _Vector_base {
  struct _Vector_impl_data {
    T* _M_start;
    T* _M_finish;
    T* _M_end_of_storage;
  } _M_impl;
};

template <typename T, typename Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
 public:
  using iterator = __gnu_cxx::__normal_iterator<T*, vector>;
  using const_iterator = __gnu_cxx::__normal_iterator<const T*, vector>;

  size_t size() const noexcept {
    return static_cast<size_t>(this->_M_impl._M_finish - this->_M_impl._M_start);
  }
  void clear() noexcept { this->_M_impl._M_finish = this->_M_impl._M_start; }
  void reserve(size_t n);
  void _M_realloc_insert(iterator pos, const T& v);
  void push_back(const T& v) {
    if (this->_M_impl._M_finish != this->_M_impl._M_end_of_storage) {
      *this->_M_impl._M_finish = v;
      ++this->_M_impl._M_finish;
    } else {
      _M_realloc_insert(end(), v);
    }
  }
  iterator end() noexcept { return iterator(this->_M_impl._M_finish); }
};

template <typename T, size_t Extent = static_cast<size_t>(-1)>
class span {
  T* _M_ptr;
  size_t _M_extent;

 public:
  using iterator = __gnu_cxx::__normal_iterator<T*, span>;
  span(T* p, size_t n) noexcept : _M_ptr(p), _M_extent(n) {}
  size_t size() const noexcept { return _M_extent; }
  iterator begin() const noexcept { return iterator(_M_ptr); }
  iterator end() const noexcept { return iterator(_M_ptr + _M_extent); }
};
} // namespace std

// Positive: range-for over `std::span` into cleared+reserved parameter vector
// uses `.spec.` (no-grow push_back).
// GLIB-LABEL: cir.func dso_local @_Z19fill_from_span_glib
// GLIB: cir.call @_ZNSt6vectorIiSaIiEE9push_backERKi.spec.
void fill_from_span_glib(std::vector<int>& dst, std::span<const int> src) {
  dst.clear();
  dst.reserve(src.size());
  for (int x : src)
    dst.push_back(x);
}

// Positive: `reserve(dst.size() + src.size())` with range-for over `std::span`.
// GLIB-LABEL: cir.func dso_local @_Z21append_from_span_glib
// GLIB: cir.call @_ZNSt6vectorIiSaIiEE9push_backERKi.spec.
void append_from_span_glib(std::vector<int>& dst, std::span<const int> src) {
  dst.reserve(dst.size() + src.size());
  for (int x : src)
    dst.push_back(x);
}

// Negative: mutating a non-local `iterator&` parameter inside the loop writes
// outside locals and MUST NOT specialize `push_back`.
// GLIB-LABEL: cir.func dso_local @_Z22mut_param_iter_refused
// GLIB: cir.call @_ZNSt6vectorIiSaIiEE9push_backERKi(
// GLIB-NOT: .spec.
void mut_param_iter_refused(std::vector<int>& dst, std::span<const int> src,
                            std::span<const int>::iterator& extIt) {
  dst.clear();
  dst.reserve(src.size());
  for (int x : src) {
    ++extIt;
    dst.push_back(x);
  }
}

#endif

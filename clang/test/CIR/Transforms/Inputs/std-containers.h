// A small stand-in for libc++'s std::string and std::vector, shaped like the
// libc++ 19 sources the passes classify: an inline namespace, the
// basic_string representation predicate __is_long(), the __min_cap enumerator,
// and vector::push_back's growth slow path.
#pragma once

typedef __SIZE_TYPE__ size_t;
void *operator new(size_t);
void operator delete(void *) noexcept;

namespace std {
inline namespace __1 {

template <class _Tp> struct remove_reference { typedef _Tp type; };
template <class _Tp> struct remove_reference<_Tp &> { typedef _Tp type; };
template <class _Tp>
constexpr typename remove_reference<_Tp>::type &&move(_Tp &&__t) noexcept {
  return static_cast<typename remove_reference<_Tp>::type &&>(__t);
}

template <class _Iter> class __wrap_iter {
  _Iter __i_;

public:
  explicit __wrap_iter(_Iter __x) noexcept : __i_(__x) {}
  auto operator*() const noexcept -> decltype(*__i_) { return *__i_; }
  __wrap_iter &operator++() noexcept {
    ++__i_;
    return *this;
  }
  __wrap_iter &operator+=(long __n) noexcept {
    __i_ += __n;
    return *this;
  }
  _Iter base() const noexcept { return __i_; }
};
template <class _Iter1>
bool operator==(const __wrap_iter<_Iter1> &__x,
                const __wrap_iter<_Iter1> &__y) noexcept {
  return __x.base() == __y.base();
}
template <class _Iter1>
bool operator!=(const __wrap_iter<_Iter1> &__x,
                const __wrap_iter<_Iter1> &__y) noexcept {
  return !(__x == __y);
}

template <class _Tp, size_t _Size> struct array {
  _Tp __elems_[_Size];
  _Tp *begin() noexcept { return __elems_; }
  _Tp *end() noexcept { return __elems_ + _Size; }
  constexpr size_t size() const noexcept { return _Size; }
};

template <class _Tp> struct default_delete {
  void operator()(_Tp *__p) const noexcept { delete __p; }
};
template <class _Tp, class _Dp = default_delete<_Tp>> class unique_ptr {
  _Tp *__ptr_ = nullptr;

public:
  unique_ptr() noexcept = default;
  explicit unique_ptr(_Tp *__p) noexcept : __ptr_(__p) {}
  unique_ptr(unique_ptr &&__u) noexcept : __ptr_(__u.__ptr_) {
    __u.__ptr_ = nullptr;
  }
  unique_ptr &operator=(unique_ptr &&__u) noexcept {
    _Tp *__t = __ptr_;
    __ptr_ = __u.__ptr_;
    __u.__ptr_ = __t;
    return *this;
  }
  ~unique_ptr() {
    if (__ptr_)
      _Dp()(__ptr_);
  }
};

template <class _CharT> struct char_traits {};
template <class _Tp> class allocator {};

template <class _Iter> class reverse_iterator {
  _Iter __t_;

public:
  explicit reverse_iterator(_Iter __x) : __t_(__x) {}
};

template <class _CharT, class _Traits = char_traits<_CharT>,
          class _Allocator = allocator<_CharT>>
class basic_string {
  struct __long {
    size_t __is_long_ : 1;
    size_t __cap_ : 63;
    size_t __size_;
    _CharT *__data_;
  };
  enum { __min_cap = 23 };
  struct __short {
    unsigned char __is_long_ : 1;
    unsigned char __size_ : 7;
#ifdef CIR_TEST_SHORT_DRIFT
    // A libc++ whose __min_cap no longer counts the whole short buffer.
    _CharT __data_[__min_cap + 1];
#else
    _CharT __data_[__min_cap];
#endif
  };
  union __rep {
    __short __s;
    __long __l;
  };
  __rep __r_;

  bool __is_long() const noexcept { return __r_.__s.__is_long_; }
  void __init(const _CharT *__s, size_t __sz);
  void __init_external(const _CharT *__s, size_t __sz);

public:
  basic_string() noexcept {
    __r_.__s.__is_long_ = 0;
    __r_.__s.__size_ = 0;
    __r_.__s.__data_[0] = 0;
  }
  basic_string(const _CharT *__s) { __init(__s, __builtin_strlen(__s)); }
  basic_string(basic_string &&__str) noexcept : __r_(__str.__r_) {
    __str.__r_.__s.__is_long_ = 0;
    __str.__r_.__s.__size_ = 0;
  }
  basic_string &operator=(basic_string &&__str) noexcept;
  basic_string &operator=(const basic_string &__str);
  basic_string(const basic_string &__str) {
    if (!__str.__is_long())
      __r_ = __str.__r_;
    else
      __init_external(__str.__r_.__l.__data_, __str.__r_.__l.__size_);
  }
  ~basic_string() {
    if (__is_long())
      ::operator delete(__r_.__l.__data_);
  }
  size_t size() const noexcept {
    return __is_long() ? __r_.__l.__size_ : __r_.__s.__size_;
  }
  bool empty() const noexcept { return size() == 0; }
  const _CharT *data() const noexcept {
    return __is_long() ? __r_.__l.__data_ : __r_.__s.__data_;
  }
  const _CharT *c_str() const noexcept { return data(); }
  typedef __wrap_iter<_CharT *> iterator;
  _CharT &operator[](size_t __i) noexcept {
    return const_cast<_CharT *>(data())[__i];
  }
  iterator begin() noexcept { return iterator(const_cast<_CharT *>(data())); }
  iterator end() noexcept {
    return iterator(const_cast<_CharT *>(data()) + size());
  }
  void reserve(size_t __n);
  void push_back(_CharT __c);
  basic_string &append(const _CharT *__s);
  basic_string &operator+=(const _CharT *__s);
  void clear() noexcept;
  basic_string &erase(size_t __pos = 0, size_t __n = size_t(-1));
  iterator erase(iterator __p);
  reverse_iterator<iterator> rbegin() noexcept;
  basic_string(basic_string &&__str, const _Allocator &__a);
  iterator insert(iterator __p, _CharT __c);
  basic_string &insert(size_t __pos, const _CharT *__s);
  basic_string &operator=(_CharT __c);
};

template <class _CharT, class _Traits, class _Allocator>
bool operator==(const basic_string<_CharT, _Traits, _Allocator> &__lhs,
                const _CharT *__rhs) noexcept;
template <class _CharT, class _Traits, class _Allocator>
bool operator==(const basic_string<_CharT, _Traits, _Allocator> &__lhs,
                const basic_string<_CharT, _Traits, _Allocator> &__rhs) noexcept;

typedef basic_string<char> string;

template <class _T1, class _T2> struct pair {
  _T1 first;
  _T2 second;
  pair() = default;
  pair(const pair &) = default;
  pair &operator=(const pair &) = default;
  // C++23 builds each member from a non-const lvalue.
  template <class _U1, class _U2>
  pair(pair<_U1, _U2> &__p) : first(__p.first), second(__p.second) {}
};

template <class _Tp, class _Allocator = allocator<_Tp>> class vector {
  _Tp *__begin_ = nullptr;
  _Tp *__end_ = nullptr;
  _Tp *__end_cap_ = nullptr;
  _Tp *__push_back_slow_path(const _Tp &__x);

public:
  vector() noexcept {}
  explicit vector(size_t __n);
  vector(const vector &__x);
  vector &operator=(const vector &__x);
  ~vector();
  vector &operator=(vector &&__x) noexcept;
  void reserve(size_t __n);
  vector(vector &&__x) noexcept
      : __begin_(__x.__begin_), __end_(__x.__end_),
        __end_cap_(__x.__end_cap_) {
    __x.__begin_ = __x.__end_ = __x.__end_cap_ = nullptr;
  }
  typedef __wrap_iter<_Tp *> iterator;
  iterator begin() noexcept { return iterator(__begin_); }
  iterator end() noexcept { return iterator(__end_); }
  iterator erase(iterator __p);
  size_t size() const noexcept { return __end_ - __begin_; }
  size_t capacity() const noexcept { return __end_cap_ - __begin_; }
  void push_back(const _Tp &__x) {
    _Tp *__end = __end_;
    if (__end < __end_cap_) {
      *__end = __x;
      ++__end;
    } else {
      __end = __push_back_slow_path(__x);
    }
    __end_ = __end;
  }
  void emplace_back(_Tp &&__x) {
    _Tp *__end = __end_;
    if (__end < __end_cap_) {
      *__end = static_cast<_Tp &&>(__x);
      ++__end;
    } else {
      __end = __push_back_slow_path(__x);
    }
    __end_ = __end;
  }
  void pop_back() { --__end_; }
  void swap(vector &__x) noexcept {
    _Tp *__b = __begin_, *__e = __end_, *__c = __end_cap_;
    __begin_ = __x.__begin_;
    __end_ = __x.__end_;
    __end_cap_ = __x.__end_cap_;
    __x.__begin_ = __b;
    __x.__end_ = __e;
    __x.__end_cap_ = __c;
  }
  template <class _Up> void emplace_back(_Up &__x) {
    _Tp *__end = __end_;
    if (__end < __end_cap_) {
      *__end = _Tp(__x);
      ++__end;
    } else {
      __end = __push_back_slow_path(__x);
    }
    __end_ = __end;
  }
  void clear() noexcept { __end_ = __begin_; }
};

} // namespace __1
} // namespace std

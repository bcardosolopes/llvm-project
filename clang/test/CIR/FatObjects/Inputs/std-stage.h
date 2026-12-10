// A small stand-in for the parts of libc++ the whole-app stage's stamps
// classify, in an app's inline namespace __ndk2: char_traits<char>::compare and
// __constexpr_memcmp, basic_string's compare overloads and its conversion to
// basic_string_view, basic_string_view's members, the relational operators,
// the initializer_list constructors, and map, set and unordered_map with
// their constructors, insert and emplace members.
#pragma once

typedef __SIZE_TYPE__ size_t;
void *operator new(size_t);
void operator delete(void *) noexcept;

namespace std {

template <class _Ep> class initializer_list {
  const _Ep *__begin_;
  size_t __size_;

public:
  constexpr size_t size() const noexcept { return __size_; }
  constexpr const _Ep *begin() const noexcept { return __begin_; }
};

struct strong_ordering {
  signed char __v;
};

inline namespace __ndk2 {

template <class _Tp, class _Up>
int __constexpr_memcmp(const _Tp *__l, const _Up *__r, size_t __n) {
  return __builtin_memcmp(__l, __r, __n);
}

template <class _CharT> struct char_traits;
template <> struct char_traits<char> {
  static int compare(const char *__l, const char *__r, size_t __n) {
    return __constexpr_memcmp(__l, __r, __n);
  }
  static size_t length(const char *__s) { return __builtin_strlen(__s); }
};

template <class _Tp> class allocator {};

template <class _CharT, class _Traits = char_traits<_CharT>>
class basic_string_view {
  const _CharT *__data_;
  size_t __size_;

public:
  basic_string_view() : __data_(nullptr), __size_(0) {}
  basic_string_view(const _CharT *__s)
      : __data_(__s), __size_(_Traits::length(__s)) {}
  basic_string_view(const _CharT *__s, size_t __n) : __data_(__s), __size_(__n) {}
  size_t size() const { return __size_; }
  const _CharT *data() const { return __data_; }
  int compare(basic_string_view __sv) const {
    return _Traits::compare(__data_, __sv.__data_,
                            __size_ < __sv.__size_ ? __size_ : __sv.__size_);
  }
  int compare(const _CharT *__s) const { return compare(basic_string_view(__s)); }
  int compare(size_t __pos, size_t __n, basic_string_view __sv) const {
    return basic_string_view(__data_ + __pos, __n).compare(__sv);
  }
};
typedef basic_string_view<char> string_view;

template <class _CharT, class _Traits>
bool operator==(basic_string_view<_CharT, _Traits> __l,
                basic_string_view<_CharT, _Traits> __r) {
  return __l.compare(__r) == 0;
}
template <class _CharT, class _Traits>
bool operator<(basic_string_view<_CharT, _Traits> __l,
               basic_string_view<_CharT, _Traits> __r) {
  return __l.compare(__r) < 0;
}
template <class _CharT, class _Traits>
bool operator<=(basic_string_view<_CharT, _Traits> __l,
                basic_string_view<_CharT, _Traits> __r) {
  return __l.compare(__r) <= 0;
}
template <class _CharT, class _Traits>
bool operator>(basic_string_view<_CharT, _Traits> __l,
               basic_string_view<_CharT, _Traits> __r) {
  return __l.compare(__r) > 0;
}
template <class _CharT, class _Traits>
bool operator>=(basic_string_view<_CharT, _Traits> __l,
                basic_string_view<_CharT, _Traits> __r) {
  return __l.compare(__r) >= 0;
}
template <class _CharT, class _Traits>
strong_ordering operator<=>(basic_string_view<_CharT, _Traits> __l,
                            basic_string_view<_CharT, _Traits> __r) {
  return strong_ordering{static_cast<signed char>(__l.compare(__r))};
}

template <class _CharT, class _Traits = char_traits<_CharT>,
          class _Allocator = allocator<_CharT>>
class basic_string {
  _CharT *__p_;
  size_t __size_;

public:
  typedef basic_string_view<_CharT, _Traits> __self_view;
  basic_string() : __p_(nullptr), __size_(0) {}
  basic_string(const _CharT *__s) : __p_(nullptr), __size_(_Traits::length(__s)) {}
  basic_string(const _CharT *__s, size_t __n) : __p_(nullptr), __size_(__n) {}
  basic_string(const basic_string &__s) : __p_(nullptr), __size_(__s.__size_) {}
  basic_string(basic_string &&__s) : __p_(__s.__p_), __size_(__s.__size_) {}
  basic_string(initializer_list<_CharT> __il)
      : __p_(nullptr), __size_(__il.size()) {}
  ~basic_string() {}
  size_t size() const { return __size_; }
  const _CharT *data() const { return __p_; }
  operator __self_view() const { return __self_view(__p_, __size_); }
  int compare(const basic_string &__s) const {
    return __self_view(*this).compare(__self_view(__s));
  }
  int compare(const _CharT *__s) const {
    return __self_view(*this).compare(__s);
  }
  template <class _Tp> int compare(const _Tp &__t) const {
    return __self_view(*this).compare(__self_view(__t));
  }
  int compare(size_t __pos, size_t __n, const basic_string &__s) const {
    return __self_view(*this).compare(__pos, __n, __self_view(__s));
  }
  // Defined in the library, as libc++'s extern templates are: a declaration.
  int compare(size_t __pos, size_t __n, const _CharT *__s) const;
};
typedef basic_string<char> string;

template <class _CharT, class _Traits, class _Allocator>
bool operator==(const basic_string<_CharT, _Traits, _Allocator> &__l,
                const basic_string<_CharT, _Traits, _Allocator> &__r) {
  return __l.compare(__r) == 0;
}
template <class _CharT, class _Traits, class _Allocator>
bool operator<(const basic_string<_CharT, _Traits, _Allocator> &__l,
               const basic_string<_CharT, _Traits, _Allocator> &__r) {
  return __l.compare(__r) < 0;
}
template <class _CharT, class _Traits, class _Allocator>
bool operator<=(const basic_string<_CharT, _Traits, _Allocator> &__l,
                const _CharT *__r) {
  return __l.compare(__r) <= 0;
}
template <class _CharT, class _Traits, class _Allocator>
bool operator>(const _CharT *__l,
               const basic_string<_CharT, _Traits, _Allocator> &__r) {
  return __r.compare(__l) < 0;
}
template <class _CharT, class _Traits, class _Allocator>
bool operator>=(const basic_string<_CharT, _Traits, _Allocator> &__l,
                const basic_string<_CharT, _Traits, _Allocator> &__r) {
  return __l.compare(__r) >= 0;
}
template <class _CharT, class _Traits, class _Allocator>
strong_ordering
operator<=>(const basic_string<_CharT, _Traits, _Allocator> &__l,
            const _CharT *__r) {
  return strong_ordering{static_cast<signed char>(__l.compare(__r))};
}

template <class _Tp, class _Allocator = allocator<_Tp>> class vector {
  _Tp *__begin_;
  _Tp *__end_;

public:
  vector() : __begin_(nullptr), __end_(nullptr) {}
  vector(initializer_list<_Tp> __il) : __begin_(nullptr), __end_(nullptr) {}
  ~vector() {}
  size_t size() const { return __end_ - __begin_; }
};

template <class _T1, class _T2> struct pair {
  _T1 first;
  _T2 second;
};
template <class _Tp> struct less {};
template <class _Tp> struct hash {};
template <class _Tp> struct equal_to {};

template <class _Key, class _Tp, class _Compare = less<_Key>,
          class _Allocator = allocator<pair<const _Key, _Tp>>>
class map {
  void *__root_;
  size_t __size_;

public:
  map() : __root_(nullptr), __size_(0) {}
  map(initializer_list<pair<const _Key, _Tp>> __il)
      : __root_(nullptr), __size_(__il.size()) {}
  ~map() {}
  void insert(const pair<const _Key, _Tp> &__v) { ++__size_; }
  template <class... _Args> void emplace(_Args &&...__args) { ++__size_; }
  template <class... _Args> void try_emplace(const _Key &__k, _Args &&...) {
    ++__size_;
  }
  size_t size() const { return __size_; }
};

template <class _Key, class _Compare = less<_Key>,
          class _Allocator = allocator<_Key>>
class set {
  void *__root_;

public:
  set() : __root_(nullptr) {}
  set(initializer_list<_Key> __il) : __root_(nullptr) {}
  ~set() {}
  void insert(const _Key &__v) {}
};

template <class _Key, class _Tp, class _Hash = hash<_Key>,
          class _Pred = equal_to<_Key>,
          class _Allocator = allocator<pair<const _Key, _Tp>>>
class unordered_map {
  void *__buckets_;

public:
  unordered_map() : __buckets_(nullptr) {}
  ~unordered_map() {}
  template <class... _Args> void emplace(_Args &&...__args) {}
};

} // namespace __ndk2
} // namespace std

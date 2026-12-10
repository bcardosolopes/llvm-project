// A small stand-in for libc++ 22's std::string, shaped like the libc++ 22
// sources in libcxx/include/string: the representation and the allocator are
// members of one anonymous struct (_LIBCPP_COMPRESSED_PAIR, whose padding
// members are empty for these types and left out), the copy constructor
// stores select_on_container_copy_construction(__str.__alloc_) straight into
// __alloc_, and the destructor calls __reset_internal_buffer, which ends with
// `__rep_ = __new_rep`. The address-sanitizer annotations are calls that do
// nothing, as without AddressSanitizer.
//
// Knobs for negative tests:
//   LIBCXX22_ALLOCATOR_MEMBER  a member declaration added to std::allocator.
//   LIBCXX22_RESET_EXTRA       a statement added at the end of
//                              __reset_internal_buffer.
#pragma once

typedef __SIZE_TYPE__ size_t;
void *operator new(size_t);
void operator delete(void *) noexcept;

extern int __libcxx22_test_sink;
extern void *__libcxx22_test_escape;
void __libcxx22_test_use(const void *);

namespace std {
inline namespace __1 {

template <class _CharT> struct char_traits {};

template <class _Tp> class allocator {
#ifdef LIBCXX22_ALLOCATOR_MEMBER
  LIBCXX22_ALLOCATOR_MEMBER
#endif
public:
  void deallocate(_Tp *__p, size_t) noexcept { ::operator delete(__p); }
};

template <class _Alloc> struct allocator_traits {
  static _Alloc select_on_container_copy_construction(const _Alloc &__a) {
    return __a;
  }
  template <class _Tp>
  static void deallocate(_Alloc &__a, _Tp *__p, size_t __n) noexcept {
    __a.deallocate(__p, __n);
  }
};

template <class _CharT, class _Traits = char_traits<_CharT>,
          class _Allocator = allocator<_CharT>>
class basic_string {
  typedef allocator_traits<_Allocator> __alloc_traits;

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
    _CharT __data_[__min_cap];
  };
  struct __uninitialized_tag {};
  union __rep {
    __short __s;
    __long __l;

    __rep() = default;
    __rep(__uninitialized_tag) {}
  };

  struct {
    __rep __rep_;
    [[no_unique_address]] _Allocator __alloc_;
  };

  bool __is_long() const noexcept { return __rep_.__s.__is_long_; }
  _CharT *__get_short_pointer() noexcept { return __rep_.__s.__data_; }
  const _CharT *__get_short_pointer() const noexcept {
    return __rep_.__s.__data_;
  }
  const _CharT *__get_pointer() const noexcept {
    return __is_long() ? __rep_.__l.__data_ : __get_short_pointer();
  }

  // Without AddressSanitizer the annotations do nothing, but the calls
  // stay: __annotate_contiguous_container is not noexcept.
  void __annotate_contiguous_container(const void *, const void *) const {}
  void __annotate_new(size_t __current_size) const noexcept {
    __annotate_contiguous_container(data() + capacity() + 1,
                                    data() + __current_size + 1);
  }
  void __annotate_delete() const noexcept {
    __annotate_contiguous_container(data() + size() + 1,
                                    data() + capacity() + 1);
  }
  void __init(const _CharT *__s, size_t __sz);
  void __init_copy_ctor_external(const _CharT *__s, size_t __sz);

  void __reset_internal_buffer(__rep __new_rep = __rep()) {
    __annotate_delete();
    if (__is_long())
      __alloc_traits::deallocate(__alloc_, __rep_.__l.__data_,
                                 __rep_.__l.__cap_);
    __rep_ = __new_rep;
#ifdef LIBCXX22_RESET_EXTRA
    LIBCXX22_RESET_EXTRA;
#endif
  }

public:
  basic_string(const _CharT *__s) { __init(__s, __builtin_strlen(__s)); }
  basic_string(const basic_string &__str)
      : __alloc_(__alloc_traits::select_on_container_copy_construction(
            __str.__alloc_)) {
    if (!__str.__is_long()) {
      __rep_ = __str.__rep_;
      __annotate_new(__rep_.__s.__size_);
    } else
      __init_copy_ctor_external(__str.__rep_.__l.__data_,
                                __str.__rep_.__l.__size_);
  }
  ~basic_string() { __reset_internal_buffer(__rep(__uninitialized_tag())); }

  size_t size() const noexcept {
    return __is_long() ? __rep_.__l.__size_ : __rep_.__s.__size_;
  }
  size_t capacity() const noexcept {
    return (__is_long() ? __rep_.__l.__cap_ : size_t(__min_cap)) - 1;
  }
  const _CharT *data() const noexcept { return __get_pointer(); }
  const _CharT *c_str() const noexcept { return data(); }
};

typedef basic_string<char> string;

} // namespace __1
} // namespace std

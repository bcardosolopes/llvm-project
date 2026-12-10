// A small model of the libc++ containers that cir-loop-opt reads: the same
// names, member layouts and signatures, and a hardening check in
// operator[].

typedef __typeof__(sizeof(int)) size_t;

[[noreturn]] void hardening_failure() noexcept;

// LOOP_OPT_ABI names the inline namespace (libc++ builds use __1, __ndk1
// or __ndk2). LOOP_OPT_CXX20_ITER gives the iterator libc++'s C++20 form:
// a defaulted operator== and no operator!=, so `a != b` is `!(a == b)`.
#ifndef LOOP_OPT_ABI
#define LOOP_OPT_ABI __1
#endif

namespace std {
// LOOP_OPT_NO_ABI_NAMESPACE puts the classes in plain std, as libstdc++
// puts its vector.
#ifndef LOOP_OPT_NO_ABI_NAMESPACE
inline namespace LOOP_OPT_ABI {
#endif

template <class T> struct allocator {};

template <class It> class __wrap_iter {
public:
  It __i_;
  __wrap_iter(It i) noexcept : __i_(i) {}
  decltype(*It()) operator*() const noexcept { return *__i_; }
  __wrap_iter &operator++() noexcept {
    ++__i_;
    return *this;
  }
#ifdef LOOP_OPT_CXX20_ITER
  friend bool operator==(const __wrap_iter &, const __wrap_iter &) = default;
#endif
};

#ifndef LOOP_OPT_CXX20_ITER
template <class It>
bool operator!=(const __wrap_iter<It> &a, const __wrap_iter<It> &b) noexcept {
  return a.__i_ != b.__i_;
}
#endif

// LOOP_OPT_VECTOR_LAYOUT gives vector newer libc++'s form: its members live
// in a `__vector_layout`.
#ifdef LOOP_OPT_VECTOR_LAYOUT
template <class T, class A> struct __vector_layout {
  T *__begin_;
  T *__end_;
  T *__cap_;
};
#define LOOP_OPT_V(m) __layout_.m
#else
#define LOOP_OPT_V(m) m
#endif

// LOOP_OPT_VECTOR_DRIFT renames vector's first member, as a libc++ that put
// another pointer first would look.
#ifdef LOOP_OPT_VECTOR_DRIFT
#define __begin_ __first_
#endif

template <class T, class A = allocator<T>> class vector {
#ifdef LOOP_OPT_VECTOR_LAYOUT
  __vector_layout<T, A> __layout_;
#else
  T *__begin_;
  T *__end_;
  T *__cap_;
#endif

public:
  vector() noexcept;
  explicit vector(size_t n);
  ~vector();
  size_t size() const noexcept { return LOOP_OPT_V(__end_) - LOOP_OPT_V(__begin_); }
  T &operator[](size_t n) noexcept {
    if (!(n < size()))
      hardening_failure();
    return LOOP_OPT_V(__begin_)[n];
  }
  const T &operator[](size_t n) const noexcept {
    if (!(n < size()))
      hardening_failure();
    return LOOP_OPT_V(__begin_)[n];
  }
  __wrap_iter<T *> begin() noexcept { return __wrap_iter<T *>(LOOP_OPT_V(__begin_)); }
  __wrap_iter<T *> end() noexcept { return __wrap_iter<T *>(LOOP_OPT_V(__end_)); }
  __wrap_iter<const T *> begin() const noexcept {
    return __wrap_iter<const T *>(LOOP_OPT_V(__begin_));
  }
  __wrap_iter<const T *> end() const noexcept {
    return __wrap_iter<const T *>(LOOP_OPT_V(__end_));
  }
  void push_back(const T &v);
};

template <class T, size_t N> struct array {
  T __elems_[N];
  T &operator[](size_t n) noexcept {
    if (!(n < N))
      hardening_failure();
    return __elems_[n];
  }
  const T &operator[](size_t n) const noexcept {
    if (!(n < N))
      hardening_failure();
    return __elems_[n];
  }
  T *begin() noexcept { return __elems_; }
  T *end() noexcept { return __elems_ + N; }
  const T *begin() const noexcept { return __elems_; }
  const T *end() const noexcept { return __elems_ + N; }
};

template <class T> class span {
  T *__data_;
  size_t __size_;

public:
  span(T *d, size_t n) noexcept : __data_(d), __size_(n) {}
  size_t size() const noexcept { return __size_; }
  T *data() const noexcept { return __data_; }
  T &operator[](size_t i) const noexcept {
    if (!(i < __size_))
      hardening_failure();
    return __data_[i];
  }
};

#ifndef LOOP_OPT_NO_ABI_NAMESPACE
} // namespace LOOP_OPT_ABI
#endif
} // namespace std

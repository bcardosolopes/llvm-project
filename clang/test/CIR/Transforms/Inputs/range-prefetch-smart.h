// A small model of libc++'s std::unique_ptr and std::shared_ptr layouts.
// Found through -isystem, as a system header.
#ifndef LOOP_OPT_ABI
#define LOOP_OPT_ABI __1
#endif

namespace std {
inline namespace LOOP_OPT_ABI {
template <class T> struct default_delete {
  void operator()(T *p) const noexcept { delete p; }
};
template <class T1, class T2> struct __compressed_pair {
  T1 __first_;
  [[no_unique_address]] T2 __second_;
};
template <class T, class D = default_delete<T>> class unique_ptr {
  __compressed_pair<T *, D> __ptr_;

public:
  unique_ptr() noexcept : __ptr_{nullptr, D()} {}
  T *get() const noexcept { return __ptr_.__first_; }
  T *operator->() const noexcept { return __ptr_.__first_; }
  T &operator*() const noexcept { return *__ptr_.__first_; }
};
template <class T, class D> class unique_ptr<T[], D> {
  __compressed_pair<T *, D> __ptr_;

public:
  T &operator[](unsigned long i) const { return __ptr_.__first_[i]; }
  T *get() const noexcept { return __ptr_.__first_; }
};
struct __shared_weak_count {
  long __shared_owners_;
  long __shared_weak_owners_;
};
template <class T> class shared_ptr {
  T *__ptr_;
  __shared_weak_count *__cntrl_;

public:
  T *get() const noexcept { return __ptr_; }
  T *operator->() const noexcept { return __ptr_; }
  T &operator*() const noexcept { return *__ptr_; }
  explicit operator bool() const noexcept { return __ptr_ != nullptr; }
};
// Not a smart pointer the pass knows.
template <class T> class __handle {
  T *__ptr_;

public:
  T *operator->() const noexcept { return __ptr_; }
};
} // namespace LOOP_OPT_ABI
} // namespace std

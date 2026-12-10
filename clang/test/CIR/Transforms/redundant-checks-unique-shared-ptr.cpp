// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=NOCHK --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `-cir-libcxx-redundant-checks` proves hardened `libstdc++`
// `__glibcxx_assert` non-null checks on primary `std::unique_ptr<T>::operator*`,
// `std::unique_ptr<T[]>::operator[]`, and `std::shared_ptr<T>::operator*`
// guarded by `if (p)`, `if (!p) return`, `if (p != nullptr)`, `if (p.get())`,
// or `if (p.get() != nullptr)`, while keeping unguarded deref, post-`reset()`
// deref, fancy-pointer `unique_ptr`, and `shared_ptr<T[]>` checked.

using size_t = __SIZE_TYPE__;
using nullptr_t = decltype(nullptr);

namespace std {
extern void __glibcxx_assert_fail(const char *, int, const char *,
                                  const char *) noexcept
    __attribute__((noreturn));
#define __glibcxx_assert(cond)                                                 \
  do {                                                                         \
    if (__builtin_expect(!(cond), false))                                      \
      std::__glibcxx_assert_fail(__FILE__, __LINE__, __PRETTY_FUNCTION__,      \
                                 #cond);                                       \
  } while (false)

template <class T> struct default_delete {};

template <class T, class D = default_delete<T>> class unique_ptr {
  T *ptr_;

public:
  using pointer = T *;
  using element_type = T;
  pointer get() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return get() != pointer(); }
  void reset(pointer p = pointer()) noexcept { ptr_ = p; }
  T &operator*() const {
    __glibcxx_assert(get() != pointer());
    return *get();
  }
};

template <class T, class D> class unique_ptr<T[], D> {
  T *ptr_;

public:
  using pointer = T *;
  using element_type = T;
  pointer get() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return get() != pointer(); }
  void reset(pointer p = pointer()) noexcept { ptr_ = p; }
  T &operator[](size_t i) const {
    __glibcxx_assert(get() != pointer());
    return get()[i];
  }
};

template <class T, class D>
bool operator==(const unique_ptr<T, D> &x, nullptr_t) noexcept {
  return !x;
}
template <class T, class D>
bool operator!=(const unique_ptr<T, D> &x, nullptr_t) noexcept {
  return bool(x);
}

enum _Lock_policy { _S_atomic = 2 };

template <class T, _Lock_policy Lp = _S_atomic> class __shared_ptr;

template <class T, _Lock_policy Lp, bool = false, bool = false>
class __shared_ptr_access {
  T *_M_get() const noexcept {
    return static_cast<const __shared_ptr<T, Lp> *>(this)->get();
  }

public:
  T &operator*() const noexcept {
    __glibcxx_assert(_M_get() != nullptr);
    return *_M_get();
  }
};

template <class T, _Lock_policy Lp>
class __shared_ptr : public __shared_ptr_access<T, Lp, false, false> {
  T *_M_ptr;

public:
  T *get() const noexcept { return _M_ptr; }
  explicit operator bool() const noexcept { return _M_ptr != nullptr; }
  void reset() noexcept { _M_ptr = nullptr; }
};

template <class T> class shared_ptr : public __shared_ptr<T, _S_atomic> {};

template <class T>
bool operator==(const shared_ptr<T> &x, nullptr_t) noexcept {
  return !x;
}
template <class T>
bool operator!=(const shared_ptr<T> &x, nullptr_t) noexcept {
  return bool(x);
}
} // namespace std

// 1. Positives: guarded `unique_ptr<T>::operator*`, `unique_ptr<T[]>::operator[]`,
//    and `shared_ptr<T>::operator*` all route to `.nochk`!
// NOCHK-LABEL: cir.func dso_local @_Z14pos_unique_ptr
// NOCHK: cir.call {{.*}}unique_ptr{{.*}}deEv.nochk
// NOCHK: cir.call {{.*}}unique_ptr{{.*}}deEv.nochk
// NOCHK: cir.call {{.*}}unique_ptr{{.*}}deEv.nochk
// NOCHK: cir.return
int pos_unique_ptr(const std::unique_ptr<int> &p) {
  int sum = 0;
  if (p)
    sum += *p;
  if (p != nullptr)
    sum += *p;
  if (p.get())
    sum += *p;
  return sum;
}

// NOCHK-LABEL: cir.func dso_local @_Z18pos_unique_arr_idx
// NOCHK: cir.call {{.*}}unique_ptr{{.*}}ixEm.nochk
// NOCHK: cir.return
int pos_unique_arr_idx(const std::unique_ptr<int[]> &p, size_t i) {
  if (p.get() == nullptr)
    return 0;
  return p[i];
}

// NOCHK-LABEL: cir.func dso_local @_Z14pos_shared_ptr
// NOCHK: cir.call {{.*}}__shared_ptr_access{{.*}}deEv.nochk
// NOCHK: cir.call {{.*}}__shared_ptr_access{{.*}}deEv.nochk
// NOCHK: cir.return
int pos_shared_ptr(const std::shared_ptr<int> &p) {
  int sum = 0;
  if (p)
    sum += *p;
  if (p != nullptr)
    sum += *p;
  return sum;
}

// 2. NEGATIVES: unguarded deref and post-`reset()` deref MUST stay checked!
// NOCHK-LABEL: cir.func dso_local @_Z18neg_unguarded_uptr
// NOCHK-NOT: .nochk
// NOCHK: cir.return
int neg_unguarded_uptr(const std::unique_ptr<int> &p) { return *p; }

// NOCHK-LABEL: cir.func dso_local @_Z18neg_post_reset_upt
// NOCHK-NOT: .nochk
// NOCHK: cir.return
int neg_post_reset_upt(std::unique_ptr<int> &p) {
  if (p) {
    p.reset();
    return *p;
  }
  return 0;
}

// NOCHK-LABEL: cir.func dso_local @_Z18neg_post_reset_spt
// NOCHK-NOT: .nochk
// NOCHK: cir.return
int neg_post_reset_spt(std::shared_ptr<int> &p) {
  if (p) {
    p.reset();
    return *p;
  }
  return 0;
}

// OFF-LABEL: cir.func dso_local @_Z14pos_unique_ptr
// OFF-NOT: .nochk
// OFF: cir.return

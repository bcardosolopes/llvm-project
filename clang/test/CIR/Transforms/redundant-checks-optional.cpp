// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DTEST_LIBSTDCXX -fclangir -relaxed-aliasing \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.gcc.cir
// RUN: FileCheck %s --check-prefix=GCC --input-file=%t.gcc.cir
// RUN: FileCheck %s --check-prefix=GCC-COPY --input-file=%t.gcc.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DTEST_LIBCXX -fclangir -relaxed-aliasing \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.libcxx.cir
// RUN: FileCheck %s --check-prefix=LIBCXX --input-file=%t.libcxx.cir
// RUN: FileCheck %s --check-prefix=LIBCXX-COPY --input-file=%t.libcxx.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DTEST_LIBSTDCXX -fclangir -relaxed-aliasing \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies that -cir-libcxx-redundant-checks eliminates proven std::optional
// operator*() and operator->() engaged checks for both libstdc++
// (_Optional_base_impl::_M_get + __replacement_assert) and libc++
// (__optional_storage_base::has_value + __builtin_verbose_trap), while keeping
// nested inner derefs, post-reset derefs, unguarded derefs, and functions with
// setjmp/returns_twice checked.

extern "C" int setjmp(void *) __attribute__((returns_twice));

struct S {
  int x;
  int y;
};

#ifdef TEST_LIBSTDCXX
namespace std {
[[noreturn]] void __replacement_assert(const char *, int, const char *,
                                       const char *);
} // namespace std

#define __glibcxx_assert_impl(_Condition)                                      \
  if (__builtin_expect(!bool(_Condition), false)) {                            \
    std::__replacement_assert(__FILE__, __LINE__, __PRETTY_FUNCTION__,         \
                              #_Condition);                                    \
  }
#define __glibcxx_assert(cond)                                                 \
  do {                                                                         \
    __glibcxx_assert_impl(cond);                                               \
  } while (false)

namespace std {
template <class T, class Dp> struct _Optional_base_impl {
  bool _M_is_engaged() const noexcept {
    return static_cast<const Dp *>(this)->_M_engaged;
  }
  const T &_M_get() const noexcept {
    __glibcxx_assert(this->_M_is_engaged());
    return static_cast<const Dp *>(this)->_M_val;
  }
  T &_M_get() noexcept {
    __glibcxx_assert(this->_M_is_engaged());
    return static_cast<Dp *>(this)->_M_val;
  }
};

template <class T>
struct _Optional_base : _Optional_base_impl<T, _Optional_base<T>> {
  T _M_val;
  bool _M_engaged;
};

template <class T> class optional : private _Optional_base<T> {
  using _Base = _Optional_base<T>;

public:
  explicit operator bool() const noexcept { return this->_M_is_engaged(); }
  bool has_value() const noexcept { return this->_M_is_engaged(); }
  void reset() noexcept { this->_M_engaged = false; }
  const T *operator->() const noexcept { return &this->_M_get(); }
  T *operator->() noexcept { return &this->_M_get(); }
  const T &operator*() const & noexcept { return this->_M_get(); }
  T &operator*() & noexcept { return this->_M_get(); }
};
} // namespace std
#else
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  (__builtin_expect(bool(cond), 1)                                             \
       ? (void)0                                                               \
       : __builtin_verbose_trap("valid-element-access", msg))

namespace std {
inline namespace __1 {
template <class T, bool Trivial = true> struct __optional_storage_base {
  T __val_;
  bool __engaged_;
  bool has_value() const noexcept { return __engaged_; }
  const T &__get() const & noexcept { return __val_; }
  T &__get() & noexcept { return __val_; }
};

template <class T> class optional : private __optional_storage_base<T> {
public:
  using __optional_storage_base<T>::has_value;
  explicit operator bool() const noexcept { return this->has_value(); }
  void reset() noexcept { this->__engaged_ = false; }
  const T *operator->() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        this->has_value(), "optional operator-> called on a disengaged value");
    return &this->__get();
  }
  const T &operator*() const & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        this->has_value(), "optional operator* called on a disengaged value");
    return this->__get();
  }
  T &operator*() & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        this->has_value(), "optional operator* called on a disengaged value");
    return this->__get();
  }
};
} // namespace __1
} // namespace std
#endif

// 1. Enclosing `if (o)` proves o->x and (*o).y.
// GCC-LABEL: cir.func dso_local @_Z11read_opt_ifRKSt8optionalI1SE
// GCC: cir.call @_ZNKSt8optionalI1SEptEv.nochk(
// GCC: cir.call @_ZNKRSt8optionalI1SEdeEv.nochk(
// GCC: cir.return
// LIBCXX-LABEL: cir.func dso_local @_Z11read_opt_ifRKNSt3__18optionalI1SEE
// LIBCXX: cir.call @_ZNKSt3__18optionalI1SEptEv.nochk(
// LIBCXX: cir.call @_ZNKRSt3__18optionalI1SEdeEv.nochk(
// LIBCXX: cir.return
int read_opt_if(const std::optional<S> &o) {
  if (o)
    return o->x + (*o).y;
  return 0;
}

// 2. Early-return `if (!o.has_value()) return -1;` proves (*o).x and o->y.
// GCC-LABEL: cir.func dso_local @_Z14read_opt_earlyRKSt8optionalI1SE
// GCC: cir.call @_ZNKRSt8optionalI1SEdeEv.nochk(
// GCC: cir.call @_ZNKSt8optionalI1SEptEv.nochk(
// GCC: cir.return
// LIBCXX-LABEL: cir.func dso_local @_Z14read_opt_earlyRKNSt3__18optionalI1SEE
// LIBCXX: cir.call @_ZNKRSt3__18optionalI1SEdeEv.nochk(
// LIBCXX: cir.call @_ZNKSt3__18optionalI1SEptEv.nochk(
// LIBCXX: cir.return
int read_opt_early(const std::optional<S> &o) {
  if (!o.has_value())
    return -1;
  return (*o).x + o->y;
}

// 3. Nested optional<optional<int>>: outer *oo is proven, inner **oo stays
//    checked.
// GCC-LABEL: cir.func dso_local @_Z10nested_optRKSt8optionalIS_IiEE
// GCC: cir.call @_ZNKRSt8optionalIS_IiEEdeEv.nochk(
// GCC: cir.call @_ZNKRSt8optionalIiEdeEv(
// GCC: cir.return
// LIBCXX-LABEL: cir.func dso_local @_Z10nested_optRKNSt3__18optionalINS0_IiEEEE
// LIBCXX: cir.call @_ZNKRSt3__18optionalINS0_IiEEEdeEv.nochk(
// LIBCXX: cir.call @_ZNKRSt3__18optionalIiEdeEv(
// LIBCXX: cir.return
int nested_opt(const std::optional<std::optional<int>> &oo) {
  if (oo)
    return **oo;
  return 0;
}

// 4. NEGATIVE: o.reset() between guard and deref stays checked.
// GCC-LABEL: cir.func dso_local @_Z9neg_resetRSt8optionalIiE
// GCC-NOT: .nochk
// GCC: cir.call @_ZNRSt8optionalIiEdeEv(
// GCC: cir.return
// LIBCXX-LABEL: cir.func dso_local @_Z9neg_resetRNSt3__18optionalIiEE
// LIBCXX-NOT: .nochk
// LIBCXX: cir.call @_ZNRSt3__18optionalIiEdeEv(
// LIBCXX: cir.return
int neg_reset(std::optional<int> &o) {
  if (o) {
    o.reset();
    return *o;
  }
  return 0;
}

// 5. NEGATIVE: unguarded deref stays checked.
// GCC-LABEL: cir.func dso_local @_Z13neg_unguardedRKSt8optionalIiE
// GCC-NOT: .nochk
// GCC: cir.call @_ZNKRSt8optionalIiEdeEv(
// GCC: cir.return
// LIBCXX-LABEL: cir.func dso_local @_Z13neg_unguardedRKNSt3__18optionalIiEE
// LIBCXX-NOT: .nochk
// LIBCXX: cir.call @_ZNKRSt3__18optionalIiEdeEv(
// LIBCXX: cir.return
int neg_unguarded(const std::optional<int> &o) { return *o; }

// 6. NEGATIVE: function with setjmp (returns_twice) skips branch-guard proofs.
// GCC-LABEL: cir.func dso_local @_Z10neg_setjmpRKSt8optionalI1SEPv
// GCC-NOT: .nochk
// GCC: cir.call @_ZNKRSt8optionalI1SEdeEv(
// GCC: cir.return
// LIBCXX-LABEL: cir.func dso_local @_Z10neg_setjmpRKNSt3__18optionalI1SEEPv
// LIBCXX-NOT: .nochk
// LIBCXX: cir.call @_ZNKRSt3__18optionalI1SEdeEv(
// LIBCXX: cir.return
int neg_setjmp(const std::optional<S> &o, void *jb) {
  if (setjmp(jb))
    return 0;
  if (!o)
    return -1;
  return (*o).x;
}

// Verify .nochk clones have no assertion/trap and libstdc++ wrapper redirects
// to _M_get.nochk.
// GCC-COPY-LABEL: cir.func internal private @_ZNKSt19_Optional_base_implI1SSt14_Optional_baseIS0_EE6_M_getEv.nochk
// GCC-COPY-NOT: __replacement_assert
// GCC-COPY-NOT: cir.do
// GCC-COPY: cir.return
//
// GCC-COPY-LABEL: cir.func internal private @_ZNKSt8optionalI1SEptEv.nochk
// GCC-COPY: cir.call @_ZNKSt19_Optional_base_implI1SSt14_Optional_baseIS0_EE6_M_getEv.nochk(
// GCC-COPY: cir.return
//
// LIBCXX-COPY-LABEL: cir.func internal private @_ZNKRSt3__18optionalI1SEdeEv.nochk
// LIBCXX-COPY-NOT: llvm.trap
// LIBCXX-COPY: cir.return
//
// OFF-NOT: .nochk

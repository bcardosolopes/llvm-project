// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -emit-cir %s -o - | FileCheck %s --check-prefix=POS
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DBYVAL_ALIGNED=1 -emit-cir %s -o - | FileCheck %s --check-prefix=ALIGN16
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DSWAP_BRANCHES=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DWRONG_NS=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DEXTRA_STMT=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DFOUR_ARGS=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DNEGATED=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DLEAF_SWAP=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DCALL_IF_TWICE=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DESCAPE=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DGROW_OTHER=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-std-containers -DROOM_GROWS_OTHER=1 -emit-cir %s -o - | FileCheck %s --check-prefix=REFUSE
//
// Verifies `StdLibraryModel::matchLikelySplit`, `findGrowthSplit`, and
// `commitToRoom` on libc++ 22's exact `__builtin_constant_p` + `[[likely]]`
// `std::__1::__if_likely_else` lambda-wrapped vector growth check:
// (1) Positive case: specializes `emplace_back` / `push_back`, dropping
//     `__if_likely_else` and `__emplace_back_slow_path` from the clone.
// (2) Over-aligned (`__int128`) by-value capture emits `__room_closure` alloca
//     with `alignment = 16` (fail-first vs hard-coded align 8).
// (3) Refusals: swapped branches, wrong namespace, extra statement, 4th arg,
//     negated cond, leaf mismatch, double call, escaping closure, and foreign
//     receiver grow calls all fail closed (zero `.spec.` clones).

namespace user_ns {
template <class IfFn, class ElseFn>
void __if_likely_else(bool cond, IfFn if_fn, ElseFn else_fn) {
  if (__builtin_constant_p(cond)) {
    if (cond) if_fn(); else else_fn();
  } else {
    if (cond) [[likely]] if_fn(); else else_fn();
  }
}
} // namespace user_ns

namespace std {
inline namespace __1 {

using size_t = __SIZE_TYPE__;

template <class T> struct allocator { using value_type = T; };

void __opaque_escape(const void *);

template <class IfFn, class ElseFn>
void __if_likely_else(bool __cond, IfFn __if, ElseFn __else) {
#ifdef EXTRA_STMT
  extern int __sink;
  __sink = 1;
#endif
#if defined(SWAP_BRANCHES)
  if (__builtin_constant_p(__cond)) {
    if (__cond) __else(); else __if();
  } else {
    if (__cond) [[likely]] __else(); else __if();
  }
#elif defined(NEGATED)
  if (__builtin_constant_p(__cond)) {
    if (!__cond) __if(); else __else();
  } else {
    if (!__cond) [[likely]] __if(); else __else();
  }
#elif defined(LEAF_SWAP)
  if (__builtin_constant_p(__cond)) {
    if (__cond) __else(); else __if();
  } else {
    if (__cond) [[likely]] __if(); else __else();
  }
#elif defined(CALL_IF_TWICE)
  if (__builtin_constant_p(__cond)) {
    if (__cond) __if(); else __else();
  } else {
    if (__cond) [[likely]] { __if(); } else __else();
    if (__cond) __if();
  }
#else
  if (__builtin_constant_p(__cond)) {
    if (__cond) __if(); else __else();
  } else {
    if (__cond) [[likely]] __if(); else __else();
  }
#endif
}

#ifdef FOUR_ARGS
template <class IfFn, class ElseFn, class X>
void __if_likely_else(bool __cond, IfFn __if, ElseFn __else, X) {
  if (__builtin_constant_p(__cond)) {
    if (__cond) __if(); else __else();
  } else {
    if (__cond) [[likely]] __if(); else __else();
  }
}
#endif

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_ = nullptr;
  T *__end_ = nullptr;
  T *__cap_ = nullptr;
  vector *__other_ = nullptr;

  void __emplace_back_assume_capacity(const T &v) { *__end_ = v; }
  T *__emplace_back_slow_path(const T &v);

public:
  void clear() noexcept { __end_ = __begin_; }
  void reserve(size_t n);
  size_t size() const noexcept { return static_cast<size_t>(__end_ - __begin_); }

  T &emplace_back(const T &v) {
    T *__end = __end_;
    bool __c = __end < __cap_;
#if defined(WRONG_NS)
    user_ns::__if_likely_else(
        __c,
        [&] { __emplace_back_assume_capacity(v); ++__end; },
        [&] { __end = __emplace_back_slow_path(v); });
#elif defined(BYVAL_ALIGNED)
    __int128 __wide = 1;
    std::__1::__if_likely_else(
        __c,
        [&, __wide] { __emplace_back_assume_capacity(v + int(__wide)); ++__end; },
        [&] { __end = __emplace_back_slow_path(v); });
#elif defined(ESCAPE)
    auto __fast = [&] { __emplace_back_assume_capacity(v); ++__end; };
    auto __slow = [&] { __end = __emplace_back_slow_path(v); };
    __opaque_escape(&__fast);
    std::__1::__if_likely_else(__c, __fast, __slow);
#elif defined(GROW_OTHER)
    std::__1::__if_likely_else(
        __c,
        [&] { __emplace_back_assume_capacity(v); ++__end; },
        [&] { __end = __other_->__emplace_back_slow_path(v); });
#elif defined(ROOM_GROWS_OTHER)
    std::__1::__if_likely_else(
        __c,
        [&] { __emplace_back_assume_capacity(v); __other_->__emplace_back_slow_path(v); ++__end; },
        [&] { __end = __emplace_back_slow_path(v); });
#elif defined(FOUR_ARGS)
    std::__1::__if_likely_else(
        __c,
        [&] { __emplace_back_assume_capacity(v); ++__end; },
        [&] { __end = __emplace_back_slow_path(v); },
        0);
#else
    std::__1::__if_likely_else(
        __c,
        [&] { __emplace_back_assume_capacity(v); ++__end; },
        [&] { __end = __emplace_back_slow_path(v); });
#endif
    __end_ = __end;
    return *(__end - 1);
  }

  void push_back(const T &v) { emplace_back(v); }
};

} // namespace __1
} // namespace std

// POS-LABEL: cir.func dso_local @_Z12push_countedRNSt3__16vectorIiNS_9allocatorIiEEEEPKij
// POS: cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi.spec.
//
// POS-LABEL: cir.func {{.*}}@_ZNSt3__16vectorIiNS_9allocatorIiEEE12emplace_backERKi.spec.
// POS-NOT: __if_likely_else
// POS-NOT: __emplace_back_slow_path
// POS: cir.call @_ZZNSt3__16vectorIiNS_9allocatorIiEEE12emplace_backERKiENKUlvE_clEv
//
// ALIGN16-LABEL: cir.func {{.*}}@_ZNSt3__16vectorIiNS_9allocatorIiEEE12emplace_backERKi.spec.
// ALIGN16: ["__room_closure"] {alignment = 16 : i64}
// ALIGN16: cir.store align(16)
// ALIGN16-NOT: __if_likely_else
//
// REFUSE-NOT: .spec.
void push_counted(std::vector<int> &dst, const int *p, unsigned n) {
  dst.clear();
  dst.reserve(n);
  for (unsigned i = 0; i < n; ++i)
    dst.push_back(p[i]);
}

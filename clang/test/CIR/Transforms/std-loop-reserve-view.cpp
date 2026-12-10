// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies StdContainerOpt eliminates vector growth checks inside loops for:
// 1. Tracked and untracked vectors reserved from an unescaped by-value view
//    (`std::span`, `std::string_view`, counted and range-for), even though
//    `reserve()` sits between `view.size()` and the loop.
// 2. Non-empty tracked vectors (`s0 > 0`) with `reserve(v.size() + src.size())`
//    or `reserve(k + uint32_n)` where neither summand can wrap.
// 3. Negatives: potential unsigned wrap (`v.size() + size_t(n)`), const-ref
//    view parameter (could alias a global mutated by custom `::operator new`),
//    rebound view between `reserve()` and the loop, and default-off compilation.

using size_t = __SIZE_TYPE__;
using uint32_t = __UINT32_TYPE__;

namespace std {
inline namespace __1 {
template <class T> class allocator {};

template <class T> class __wrap_iter {
  T *__i_;

public:
  constexpr explicit __wrap_iter(T *p) noexcept : __i_(p) {}
  constexpr T &operator*() const noexcept { return *__i_; }
  constexpr __wrap_iter &operator++() noexcept {
    ++__i_;
    return *this;
  }
  friend constexpr bool operator!=(const __wrap_iter &a,
                                   const __wrap_iter &b) noexcept {
    return a.__i_ != b.__i_;
  }
};

template <class T, size_t Extent = static_cast<size_t>(-1)> class span {
  T *__data_;
  size_t __size_;

public:
  constexpr span(T *p, size_t n) noexcept : __data_(p), __size_(n) {}
  constexpr size_t size() const noexcept { return __size_; }
  constexpr __wrap_iter<T> begin() const noexcept {
    return __wrap_iter<T>(__data_);
  }
  constexpr __wrap_iter<T> end() const noexcept {
    return __wrap_iter<T>(__data_ + __size_);
  }
  constexpr T &operator[](size_t i) const noexcept { return __data_[i]; }
};

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_ = nullptr;
  T *__end_ = nullptr;
  T *__cap_ = nullptr;

  void __push_back_slow_path(const T &v);

public:
  vector() noexcept = default;
  ~vector() noexcept;
  size_t size() const noexcept { return static_cast<size_t>(__end_ - __begin_); }
  void clear() noexcept { __end_ = __begin_; }
  void reserve(size_t n);
  void push_back(const T &v) {
    if (__end_ != __cap_) {
      *__end_ = v;
      ++__end_;
    } else {
      __push_back_slow_path(v);
    }
  }
};
} // namespace __1
} // namespace std

// 1. Tracked local vector reserved from by-value std::span (counted).
// CIR-LABEL: cir.func dso_local @_Z14copy_span_loopNSt3__14spanIKiLm18446744073709551615EEE
// CIR: push_backERKi.spec.
// CIR: cir.return
std::vector<int> copy_span_loop(std::span<const int> src) {
  std::vector<int> out;
  out.reserve(src.size());
  for (size_t i = 0; i < src.size(); ++i)
    out.push_back(src[i]);
  return out;
}

// 2. Tracked local vector reserved from by-value std::span (range-for).
// CIR-LABEL: cir.func dso_local @_Z15copy_span_rangeNSt3__14spanIKiLm18446744073709551615EEE
// CIR: push_backERKi.spec.
// CIR: cir.return
std::vector<int> copy_span_range(std::span<const int> src) {
  std::vector<int> out;
  out.reserve(src.size());
  for (int x : src)
    out.push_back(x);
  return out;
}

// 3. Non-empty tracked local vector (`s0 = 1`) with `reserve(out.size() + src.size())`.
// CIR-LABEL: cir.func dso_local @_Z16with_header_spanNSt3__14spanIKiLm18446744073709551615EEE
// CIR: push_backERKi(
// CIR: push_backERKi.spec.
// CIR: cir.return
std::vector<int> with_header_span(std::span<const int> src) {
  std::vector<int> out;
  int hdr = 42;
  out.push_back(hdr);
  out.reserve(out.size() + src.size());
  for (size_t i = 0; i < src.size(); ++i)
    out.push_back(src[i]);
  return out;
}

// 4. Non-empty tracked local vector (`s0 = 1`) with `reserve(out.size() + uint32_t)`.
// CIR-LABEL: cir.func dso_local @_Z15with_header_u32j
// CIR: push_backERKi(
// CIR: push_backERKi.spec.
// CIR: cir.return
std::vector<int> with_header_u32(uint32_t n) {
  std::vector<int> out;
  int hdr = 42;
  out.push_back(hdr);
  out.reserve(out.size() + static_cast<size_t>(n));
  for (uint32_t i = 0; i < n; ++i) {
    int v = static_cast<int>(i);
    out.push_back(v);
  }
  return out;
}

// 5. Untracked parameter vector cleared & reserved from by-value std::span.
// CIR-LABEL: cir.func dso_local @_Z15copy_span_paramNSt3__14spanIKiLm18446744073709551615EEERNS_6vectorIiNS_9allocatorIiEEEE
// CIR: push_backERKi.spec.
// CIR: cir.return
void copy_span_param(std::span<const int> src, std::vector<int> &dst) {
  dst.clear();
  dst.reserve(src.size());
  for (size_t i = 0; i < src.size(); ++i)
    dst.push_back(src[i]);
}

// 6. NEGATIVE: raw size_t n can wrap `1 + SIZE_MAX == 0` -> MUST stay checked.
// CIR-LABEL: cir.func dso_local @_Z15neg_wrap_size_tm
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
std::vector<int> neg_wrap_size_t(size_t n) {
  std::vector<int> out;
  int hdr = 42;
  out.push_back(hdr);
  out.reserve(out.size() + n);
  for (size_t i = 0; i < n; ++i) {
    int v = static_cast<int>(i);
    out.push_back(v);
  }
  return out;
}

// 7. NEGATIVE: const-ref span parameter may be aliased by ::operator new.
// CIR-LABEL: cir.func dso_local @_Z17neg_constref_spanRKNSt3__14spanIKiLm18446744073709551615EEE
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
std::vector<int> neg_constref_span(const std::span<const int> &src) {
  std::vector<int> out;
  out.reserve(src.size());
  for (size_t i = 0; i < src.size(); ++i)
    out.push_back(src[i]);
  return out;
}

// 8. NEGATIVE: span rebound between reserve and loop -> MUST stay checked.
// CIR-LABEL: cir.func dso_local @_Z15neg_rebind_spanNSt3__14spanIKiLm18446744073709551615EEES2_
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
std::vector<int> neg_rebind_span(std::span<const int> src,
                                 std::span<const int> big) {
  std::vector<int> out;
  out.reserve(src.size());
  src = big;
  for (size_t i = 0; i < src.size(); ++i)
    out.push_back(src[i]);
  return out;
}

// 9. NEGATIVE: multi-store pointer slot (`p = &src; if (flag) p = &src; *p = big`)
//    MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z17neg_two_store_ptrNSt3__14spanIKiLm18446744073709551615EEES2_b
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
std::vector<int> neg_two_store_ptr(std::span<const int> src,
                                   std::span<const int> big, bool flag) {
  std::span<const int> *p = &src;
  if (flag)
    p = &src;
  std::vector<int> out;
  out.reserve(src.size());
  *p = big;
  for (int x : src)
    out.push_back(x);
  return out;
}

// 10. NEGATIVE: copying a local pointer slot (`&p`) to global memory escapes
//     `&src` -> MUST stay checked!
struct PtrWrap {
  std::span<const int> *p;
};
PtrWrap g_wrap;
// CIR-LABEL: cir.func dso_local @_Z17neg_copy_ptr_slotNSt3__14spanIKiLm18446744073709551615EEE
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
std::vector<int> neg_copy_ptr_slot(std::span<const int> src) {
  std::span<const int> *p = &src;
  g_wrap = *reinterpret_cast<PtrWrap *>(&p);
  std::vector<int> out;
  out.reserve(src.size());
  for (int x : src)
    out.push_back(x);
  return out;
}

// OFF-NOT: .spec.

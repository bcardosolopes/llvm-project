// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecks eliminates proven runtime throw checks in
// std::vector::at, std::array::at, std::basic_string::at,
// std::basic_string_view::at, and std::optional::value (covering both `cir.if`
// and `cir.ternary` check shapes and libstdc++ `_M_range_check` delegation)
// even without hardening assertions enabled, while keeping all unguarded,
// `i <= size()`, `array<T, 0>`, and mutated-between-guard-and-access calls
// throwing.

using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);
[[noreturn]] void __throw_out_of_range(const char *);
[[noreturn]] void __throw_bad_optional_access();

template <class T> struct allocator {};
template <class C> struct char_traits {};

template <class T, class A> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start;
    T *_M_finish;
    T *_M_end_of_storage;
  } _M_impl;
};

template <class T, class A = allocator<T>> class vector : _Vector_base<T, A> {
  void _M_range_check(size_t __n) const {
    if (__n >= this->size())
      __throw_out_of_range_fmt("vec", __n, this->size());
  }

public:
  size_t size() const noexcept {
    return static_cast<size_t>(this->_M_impl._M_finish -
                               this->_M_impl._M_start);
  }
  const T &operator[](size_t __n) const noexcept {
    return this->_M_impl._M_start[__n];
  }
  const T &at(size_t __n) const {
    _M_range_check(__n);
    return (*this)[__n];
  }
};

template <class T, size_t N> struct array {
  T _M_elems[N == 0 ? 1 : N];
  constexpr size_t size() const noexcept { return N; }
  const T &at(size_t __n) const {
    return __n < N ? _M_elems[__n]
                   : (__throw_out_of_range_fmt("arr", __n, N), _M_elems[0]);
  }
};

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class A = allocator<C>>
class basic_string {
  C *_M_p;
  size_t _M_len;

public:
  void reserve() {}
  size_t size() const noexcept { return _M_len; }
  const C &at(size_t __n) const {
    if (__n >= this->size())
      __throw_out_of_range_fmt("str", __n, this->size());
    return _M_p[__n];
  }
};
} // namespace __cxx11

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  size_t size() const noexcept { return _M_len; }
  const C &at(size_t __pos) const {
    return __pos >= this->size()
               ? (__throw_out_of_range("sv"), _M_str[0])
               : _M_str[__pos];
  }
};

template <class T> class _Optional_base_impl {
protected:
  T _M_val;
  bool _M_engaged;

public:
  bool _M_is_engaged() const noexcept { return _M_engaged; }
  const T &_M_get() const noexcept { return _M_val; }
};

template <class T> class optional : public _Optional_base_impl<T> {
public:
  bool has_value() const noexcept { return this->_M_is_engaged(); }
  explicit operator bool() const noexcept { return this->_M_is_engaged(); }
  void reset() noexcept { this->_M_engaged = false; }
  const T &value() const & {
    return this->_M_is_engaged()
               ? this->_M_get()
               : (__throw_bad_optional_access(), this->_M_get());
  }
};
} // namespace std

// 1. Proven vector::at in counted loop and branch guard -> .nochk (no _M_range_check).
// CIR-LABEL: cir.func dso_local @_Z12pos_vec_loopRKSt6vectorIiSaIiEE
// CIR: _ZNKSt6vectorIiSaIiEE2atEm.nochk(
// CIR: cir.return
int pos_vec_loop(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v.at(i);
  return s;
}

// CIR-LABEL: cir.func dso_local @_Z13pos_vec_guardRKSt6vectorIiSaIiEEm
// CIR: _ZNKSt6vectorIiSaIiEE2atEm.nochk(
// CIR: cir.return
int pos_vec_guard(const std::vector<int> &v, size_t i) {
  return i < v.size() ? v.at(i) : -1;
}

// 2. Proven array::at(2) via array extent -> .nochk (ternary collapsed).
// CIR-LABEL: cir.func dso_local @_Z10pos_arr_atRKSt5arrayIiLm4EE
// CIR: _ZNKSt5arrayIiLm4EE2atEm.nochk(
// CIR: cir.return
int pos_arr_at(const std::array<int, 4> &a) { return a.at(2); }

// 3. Proven basic_string::at via strict `i < s.size()` -> .nochk.
// CIR-LABEL: cir.func dso_local @_Z10pos_str_atRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEm
// CIR: _ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE2atEm.nochk(
// CIR: cir.return
char pos_str_at(const std::basic_string<char> &s, size_t i) {
  return i < s.size() ? s.at(i) : 0;
}

// 4. Proven basic_string_view::at via `i < sv.size()` -> .nochk (ternary collapsed).
// CIR-LABEL: cir.func dso_local @_Z9pos_sv_atSt17basic_string_viewIcSt11char_traitsIcEEm
// CIR: _ZNKSt17basic_string_viewIcSt11char_traitsIcEE2atEm.nochk(
// CIR: cir.return
char pos_sv_at(std::basic_string_view<char> sv, size_t i) {
  return i < sv.size() ? sv.at(i) : 0;
}

// 5. Proven optional::value() via if(o.has_value()) and ternary -> .nochk.
// CIR-LABEL: cir.func dso_local @_Z11pos_opt_valRKSt8optionalIiE
// CIR: _ZNKRSt8optionalIiE5valueEv.nochk(
// CIR: cir.return
int pos_opt_val(const std::optional<int> &o) {
  if (o.has_value())
    return o.value();
  return -1;
}

// 6. NEGATIVES: all MUST stay throwing (NOT .nochk)!
// 6a. `i <= s.size()` MUST NOT prove basic_string::at(i) (at(size()) throws!).
// CIR-LABEL: cir.func dso_local @_Z10neg_str_leRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEm
// CIR: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE2atEm(
// CIR-NOT: .nochk(
// CIR: cir.return
char neg_str_le(const std::basic_string<char> &s, size_t i) {
  return i <= s.size() ? s.at(i) : 0;
}

// 6b. Out-of-bounds array::at(4) and array<int, 0>::at(0).
// CIR-LABEL: cir.func dso_local @_Z11neg_arr_oobRKSt5arrayIiLm4EERKS_IiLm0EE
// CIR: cir.call @_ZNKSt5arrayIiLm4EE2atEm(
// CIR: cir.call @_ZNKSt5arrayIiLm0EE2atEm(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_arr_oob(const std::array<int, 4> &a, const std::array<int, 0> &z) {
  return a.at(4) + z.at(0);
}

// 6c. optional mutated between guard and value().
// CIR-LABEL: cir.func dso_local @_Z13neg_opt_resetRSt8optionalIiE
// CIR: cir.call @_ZNKRSt8optionalIiE5valueEv(
// CIR-NOT: .nochk(
// CIR: cir.return
int neg_opt_reset(std::optional<int> &o) {
  if (o.has_value()) {
    o.reset();
    return o.value();
  }
  return -1;
}

// Verify .nochk clones have ZERO throw calls and ZERO _M_range_check calls!
// CLONE-LABEL: cir.func internal private @_ZNKSt6vectorIiSaIiEE2atEm.nochk
// CLONE-NOT: _M_range_check
// CLONE-NOT: __throw_out_of_range
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKSt5arrayIiLm4EE2atEm.nochk
// CLONE-NOT: __throw_out_of_range
// CLONE-NOT: cir.ternary
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE2atEm.nochk
// CLONE-NOT: __throw_out_of_range
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE2atEm.nochk
// CLONE-NOT: __throw_out_of_range
// CLONE-NOT: cir.ternary
// CLONE: cir.return

// CLONE-LABEL: cir.func internal private @_ZNKRSt8optionalIiE5valueEv.nochk
// CLONE-NOT: __throw_bad_optional_access
// CLONE-NOT: cir.ternary
// CLONE: cir.return

// OFF-NOT: .nochk

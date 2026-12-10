// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecksPass eliminates redundant `bad_variant_access`
// checks in `std::get<I>` / `std::get<T>` (both libstdc++-style `index() != I`
// and libc++-style `!__holds_alternative<I>` via `__generic_get<I>`) under
// proven `std::holds_alternative<T>`, `v.index() == I`, early-exit
// `if (v.index() != I) return`, and non-fallthrough `switch (v.index())`
// guards, while preserving checks for `!holds_alternative`, `index() != 0`,
// wrong-index, switch fallthrough / `default`, post-mutation, and default-off.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct remove_reference { using type = T; };
template <class T> struct remove_reference<T &> { using type = T; };
template <class T> struct remove_reference<T &&> { using type = T; };

template <class T>
constexpr typename remove_reference<T>::type &&move(T &&t) noexcept {
  return static_cast<typename remove_reference<T>::type &&>(t);
}

[[noreturn]] void __throw_bad_variant_access(bool);

template <class... Types> class variant {
  size_t idx_;
  union {
    int a_;
    double b_;
    long c_;
  };

public:
  size_t index() const noexcept { return idx_; }
  bool valueless_by_exception() const noexcept { return idx_ == size_t(-1); }
  void reset_to_b(double d) {
    b_ = d;
    idx_ = 1;
  }
  const int &raw0() const noexcept { return a_; }
  int &raw0() noexcept { return a_; }
  int &&raw0_rval() && noexcept { return std::move(a_); }
  const double &raw1() const noexcept { return b_; }
  const long &raw2() const noexcept { return c_; }
};

template <size_t I, class... Types>
constexpr bool __holds_alternative(const variant<Types...> &v) noexcept {
  return v.index() == I;
}

template <class T, class... Types>
constexpr bool holds_alternative(const variant<Types...> &v) noexcept;
template <>
constexpr bool holds_alternative<int, int, double, long>(
    const variant<int, double, long> &v) noexcept {
  return v.index() == 0;
}
template <>
constexpr bool holds_alternative<double, int, double, long>(
    const variant<int, double, long> &v) noexcept {
  return v.index() == 1;
}

// libstdc++-style direct `get<I>` checking `v.index() != I`.
template <size_t I, class... Types>
const int &get(const variant<Types...> &v) {
  if (v.index() != I)
    __throw_bad_variant_access(v.valueless_by_exception());
  return v.raw0();
}

template <size_t I, class... Types>
int &&get(variant<Types...> &&v) {
  if (v.index() != I)
    __throw_bad_variant_access(v.valueless_by_exception());
  return std::move(v).raw0_rval();
}

// libc++-style `__generic_get<I>` checking `!__holds_alternative<I>(v)`.
template <size_t I, class... Types>
const double &__generic_get(const variant<Types...> &v) {
  if (!__holds_alternative<I>(v))
    __throw_bad_variant_access(false);
  return v.raw1();
}

template <class T, class... Types>
const int &get(const variant<Types...> &v);
template <>
const int &get<int, int, double, long>(const variant<int, double, long> &v) {
  return get<0>(v);
}

template <>
const int &get<1, int, double, long>(const variant<int, double, long> &v) {
  return reinterpret_cast<const int &>(__generic_get<1>(v));
}

template <class T, class... Types>
int &&get(variant<Types...> &&v);
template <>
int &&get<int, int, double, long>(variant<int, double, long> &&v) {
  return get<0>(std::move(v));
}
} // namespace std

using V = std::variant<int, double, long>;
using DupV = std::variant<int, int>;

// 1. Positive: holds_alternative<int> -> get<int> (libstdc++-style).
// CIR-LABEL: cir.func dso_local @_Z13pos_holds_intRKSt7variantIJidlEE
// CIR: cir.call @_ZSt3getIiJid
// CIR-SAME: .nochk(
// CIR: cir.return
int pos_holds_int(const V &v) {
  return std::holds_alternative<int>(v) ? std::get<int>(v) : -1;
}

// 2. Positive: index() == 1 -> __generic_get<1> (libc++-style).
// CIR-LABEL: cir.func dso_local @_Z16pos_index_libcxxRKSt7variantIJidlEE
// CIR: cir.call @_ZSt13__generic_getILm1EJidlEERKdRKSt7variantIJDpT0_EE.nochk(
// CIR: cir.return
double pos_index_libcxx(const V &v) {
  if (v.index() == 1)
    return std::__generic_get<1>(v);
  return 0.0;
}

// 3. Positive: early-exit `if (v.index() != 0) return;` -> `get<0>(move(v))`.
// CIR-LABEL: cir.func dso_local @_Z14pos_early_moveSt7variantIJidlEE
// CIR: cir.call @_ZSt3getIiJidlEEOiOSt7variantIJDpT0_EE.nochk(
// CIR: cir.return
int pos_early_move(V v) {
  if (v.index() != 0)
    return -1;
  return std::get<int>(std::move(v));
}

// 4. Positive: clean switch(v.index()) with non-fallthrough cases.
// CIR-LABEL: cir.func dso_local @_Z10pos_switchRKSt7variantIJidlEE
// CIR: cir.call @_ZSt3getILm0EJidlEERKiRKSt7variantIJDpT0_EE.nochk(
// CIR: cir.call @_ZSt13__generic_getILm1EJidlEERKdRKSt7variantIJDpT0_EE.nochk(
// CIR: cir.return
int pos_switch(const V &v) {
  switch (v.index()) {
  case 0:
    return std::get<0>(v);
  case 1:
    return static_cast<int>(std::__generic_get<1>(v));
  default:
    return -1;
  }
}

// 5. Positive: duplicate-type variant<int, int> guarded by exact index() == 0.
// CIR-LABEL: cir.func dso_local @_Z12pos_dup_idx0RKSt7variantIJiiEE
// CIR: cir.call @_ZSt3getILm0EJiiEERKiRKSt7variantIJDpT0_EE.nochk(
// CIR: cir.return
int pos_dup_idx0(const DupV &v) {
  return v.index() == 0 ? std::get<0>(v) : -1;
}

// 6. NEGATIVE: `!holds_alternative<double>` does NOT prove `int` (valueless!).
// CIR-LABEL: cir.func dso_local @_Z13neg_not_holdsRKSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt3getIiJidlEERKiRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_not_holds(const V &v) {
  return !std::holds_alternative<double>(v) ? std::get<int>(v) : -1;
}

// 7. NEGATIVE: `v.index() != 1` does NOT prove index 0.
// CIR-LABEL: cir.func dso_local @_Z10neg_idx_neRKSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt3getILm0EJidlEERKiRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_idx_ne(const V &v) {
  return v.index() != 1 ? std::get<0>(v) : -1;
}

// 8. NEGATIVE: wrong index (`index() == 0` -> `__generic_get<1>`).
// CIR-LABEL: cir.func dso_local @_Z13neg_wrong_idxRKSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt13__generic_getILm1EJidlEERKdRKSt7variantIJDpT0_EE(
// CIR: cir.return
double neg_wrong_idx(const V &v) {
  return v.index() == 0 ? std::__generic_get<1>(v) : 0.0;
}

// 9. NEGATIVE: switch fallthrough from case 0 into case 1 MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z19neg_switch_fallthruRKSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt13__generic_getILm1EJidlEERKdRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_switch_fallthru(const V &v) {
  int r = 0;
  switch (v.index()) {
  case 0:
    r += 1;
    [[fallthrough]];
  case 1:
    r += static_cast<int>(std::__generic_get<1>(v));
    break;
  default:
    return -1;
  }
  return r;
}

// 10. NEGATIVE: switch conditional return still falls through to case 1!
// CIR-LABEL: cir.func dso_local @_Z19neg_switch_cond_retRKSt7variantIJidlEEb
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt13__generic_getILm1EJidlEERKdRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_switch_cond_ret(const V &v, bool c) {
  switch (v.index()) {
  case 0:
    if (c)
      return 7;
    [[fallthrough]];
  case 1:
    return static_cast<int>(std::__generic_get<1>(v));
  default:
    return -1;
  }
}

// 11. NEGATIVE: switch `default:` MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z18neg_switch_defaultRKSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt3getILm0EJidlEERKiRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_switch_default(const V &v) {
  switch (v.index()) {
  case 1:
    return 1;
  default:
    return std::get<0>(v);
  }
}

// 12. NEGATIVE: post-mutation between guard and get MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z12neg_post_mutRSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt3getILm0EJidlEERKiRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_post_mut(V &v) {
  if (v.index() == 0) {
    v.reset_to_b(2.5);
    return std::get<0>(static_cast<const V &>(v));
  }
  return -1;
}

// 13. NEGATIVE: narrowing switch cast (unsigned _BitInt(1) / unsigned char)
//     truncates high indices onto case 0 -> MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z21neg_switch_trunc_bit1RKSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt3getILm0EJidlEERKiRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_switch_trunc_bit1(const V &v) {
  switch (static_cast<unsigned _BitInt(1)>(v.index())) {
  case 0:
    return std::get<0>(v);
  default:
    return -1;
  }
}

// CIR-LABEL: cir.func dso_local @_Z19neg_switch_trunc_u8RKSt7variantIJidlEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZSt3getILm0EJidlEERKiRKSt7variantIJDpT0_EE(
// CIR: cir.return
int neg_switch_trunc_u8(const V &v) {
  switch (static_cast<unsigned char>(v.index())) {
  case 0:
    return std::get<0>(v);
  default:
    return -1;
  }
}

// OFF-LABEL: cir.func dso_local @_Z13pos_holds_int
// OFF-NOT: .nochk(
// OFF: cir.call @_ZSt3getIiJidlEERKiRKSt7variantIJDpT0_EE(

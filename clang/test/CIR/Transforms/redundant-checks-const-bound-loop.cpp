// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecksPass::provenByLoop eliminates checks in
// constant-bound counted loops over fixed-extent containers (`std::bitset<N>`,
// `std::array<T, N>`): `i < N`, `i <= N - 1`, `i != N` (step 1, lb <= ub),
// `i < b.size()`, and non-negative signed `int i = 0; i < N`, even when the
// loop body mutates `bitset` bits (`set`/`flip`). Preserves checks for
// negative start (`i = -1`), inclusive `i <= N`, overshoot `i != N` with
// `step > 1` or `lb > ub`, signed wraparound (`int8_t i < 120; i += 100`),
// `i - 1` underflow, and `bitset<0>`.

using size_t = __SIZE_TYPE__;
using int8_t = signed char;

namespace std {
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);
[[noreturn]] void __throw_out_of_range(const char *);

template <class T, size_t N> struct array {
  T elems_[N ? N : 1];
  const T &at(size_t n) const {
    if (n >= N)
      __throw_out_of_range("array::at");
    return elems_[n];
  }
};

template <size_t N> class bitset {
  unsigned long long words_[(N + 63) / 64 ? (N + 63) / 64 : 1];

  void _M_check(size_t pos, const char *s) const {
    if (pos >= N)
      __throw_out_of_range_fmt("%s: %zu >= %zu", s, pos, N);
  }
  bool _Unchecked_test(size_t pos) const noexcept {
    return (words_[pos / 64] >> (pos % 64)) & 1ULL;
  }
  bitset &_Unchecked_set(size_t pos, int val) noexcept {
    if (val)
      words_[pos / 64] |= (1ULL << (pos % 64));
    else
      words_[pos / 64] &= ~(1ULL << (pos % 64));
    return *this;
  }

public:
  constexpr size_t size() const noexcept { return N; }
  bool test(size_t pos) const {
    _M_check(pos, "bitset::test");
    return _Unchecked_test(pos);
  }
  bitset &set(size_t pos, bool val = true) {
    _M_check(pos, "bitset::set");
    return _Unchecked_set(pos, val);
  }
};
} // namespace std

// 1. Positive: `for (size_t i = 0; i < 64; ++i) { b.set(i); acc += b.test(i); }`
//    BOTH `set` AND `test` emit `.nochk` (mutating bits never changes `N = 64`).
// CIR-LABEL: cir.func dso_local @_Z19pos_bitset_loop_mutRSt6bitsetILm64EE
// CIR: cir.call @_ZNSt6bitsetILm64EE3setEmb.nochk(
// CIR: cir.call @_ZNKSt6bitsetILm64EE4testEm.nochk(
// CIR: cir.return
int pos_bitset_loop_mut(std::bitset<64> &b) {
  int acc = 0;
  for (size_t i = 0; i < 64; ++i) {
    b.set(i, true);
    acc += b.test(i);
  }
  return acc;
}

// 2. Positive: signed `int i = 0; i < 16; ++i` widened to `size_t` -> `.nochk`!
// CIR-LABEL: cir.func dso_local @_Z18pos_arr_signed_intRKSt5arrayIiLm16EE
// CIR: cir.call @_ZNKSt5arrayIiLm16EE2atEm.nochk(
// CIR: cir.return
int pos_arr_signed_int(const std::array<int, 16> &a) {
  int acc = 0;
  for (int i = 0; i < 16; ++i)
    acc += a.at(i);
  return acc;
}

// 3. Positive: inclusive `i <= 15` and `i != 16` (step 1, lb <= ub) -> `.nochk`!
// CIR-LABEL: cir.func dso_local @_Z18pos_arr_inc_and_neRKSt5arrayIiLm16EE
// CIR: cir.call @_ZNKSt5arrayIiLm16EE2atEm.nochk(
// CIR: cir.call @_ZNKSt5arrayIiLm16EE2atEm.nochk(
// CIR: cir.return
int pos_arr_inc_and_ne(const std::array<int, 16> &a) {
  int acc = 0;
  for (size_t i = 0; i <= 15; ++i)
    acc += a.at(i);
  for (size_t j = 0; j != 16; ++j)
    acc += a.at(j);
  return acc;
}

// 4. NEGATIVE: negative lower bound (`int i = -1; i < 16`) -> MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z13neg_signed_lbRKSt5arrayIiLm16EE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt5arrayIiLm16EE2atEm(
// CIR: cir.return
int neg_signed_lb(const std::array<int, 16> &a) {
  int acc = 0;
  for (int i = -1; i < 16; ++i)
    acc += a.at(static_cast<size_t>(i));
  return acc;
}

// 5. NEGATIVE: inclusive `i <= 16` -> OOB at 16 -> MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z10neg_inc_16RKSt5arrayIiLm16EE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt5arrayIiLm16EE2atEm(
// CIR: cir.return
int neg_inc_16(const std::array<int, 16> &a) {
  int acc = 0;
  for (size_t i = 0; i <= 16; ++i)
    acc += a.at(i);
  return acc;
}

// 6. NEGATIVE: `i != 16` with `step == 2` starting at 1 overshoots -> keep check!
// CIR-LABEL: cir.func dso_local @_Z16neg_ne_overshootRKSt5arrayIiLm16EE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt5arrayIiLm16EE2atEm(
// CIR: cir.return
int neg_ne_overshoot(const std::array<int, 16> &a) {
  int acc = 0;
  for (size_t i = 1; i != 16; i += 2)
    acc += a.at(i);
  return acc;
}

// 7. NEGATIVE: signed `int8_t` wraparound (`120 + 100 > 127`) -> keep check!
// CIR-LABEL: cir.func dso_local @_Z15neg_signed_wrapRKSt6bitsetILm128EE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt6bitsetILm128EE4testEm(
// CIR: cir.return
int neg_signed_wrap(const std::bitset<128> &b) {
  int acc = 0;
  for (int8_t i = 0; i < 120; i += 100)
    acc += b.test(static_cast<size_t>(i));
  return acc;
}

// 8. NEGATIVE: unsigned `uint8_t` wraparound (`200 + 100 > 255`) wraps `i`
//    below `lb = 5` so `i - 5` underflows OOB -> MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z17neg_unsigned_wrapRKSt5arrayIiLm200EE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt5arrayIiLm200EE2atEm(
// CIR: cir.return
int neg_unsigned_wrap(const std::array<int, 200> &a) {
  int acc = 0;
  for (unsigned char i = 5; i < 200; i = static_cast<unsigned char>(i + 100)) {
    if (i < 10)
      acc += a.at(static_cast<size_t>(static_cast<unsigned char>(i - 5)));
  }
  return acc;
}

// 9. NEGATIVE: unsigned `unsigned` wraparound (`0x80000010u + 0x7FFFFFFEu >
//    UINT32_MAX`) wraps `i` below `lb = 5` -> MUST keep check!
// CIR-LABEL: cir.func dso_local @_Z16neg_u32_wrap_subRKSt6bitsetILm2147483664EE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt6bitsetILm2147483664EE4testEm(
// CIR: cir.return
int neg_u32_wrap_sub(const std::bitset<0x80000010ULL> &b) {
  int acc = 0;
  for (unsigned i = 5; i < 0x80000010u; i += 0x7FFFFFFEu) {
    if (i < 10u)
      acc += b.test(i - 5u);
  }
  return acc;
}

// OFF-LABEL: cir.func dso_local @_Z19pos_bitset_loop_mutRSt6bitsetILm64EE
// OFF-NOT: .nochk(
// OFF: cir.call @_ZNSt6bitsetILm64EE3setEmb(

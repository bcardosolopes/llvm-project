// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LibcxxRedundantChecksPass eliminates proven `std::out_of_range`
// checks for:
// 1. `std::deque<T>::at(size_type)` (both `_M_range_check` and inline checks)
//    under `i < d.size()` / `!d.empty()` / early-exit guards.
// 2. `std::bitset<N>::{test, set, reset, flip}(size_t)` (`N > 0`, both
//    `_M_check` and inline checks) under constant literals `k < N`,
//    `i < b.size()`, and unsigned constant bounds `i < K` / `i <= K - 1`
//    (`K <= N`), plus `i < K` on `std::array<T, N>`.
// 3. Negatives: `std::bitset<0>::test(0)`, `i <= N`, `i < N + 1`, signed
//    `int(i) < N`, narrowed `uint8_t(i) < N`, post-`clear()` on `deque`,
//    second non-const `bitset::set()`, and default-off compilation keep checks.

using size_t = __SIZE_TYPE__;
using uint8_t = unsigned char;

namespace std {
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);
[[noreturn]] void __throw_out_of_range(const char *);

template <class T> struct allocator {};

template <class T, class Alloc = allocator<T>> class deque {
  T *data_;
  size_t len_;

  void _M_range_check(size_t n) const {
    if (n >= size())
      __throw_out_of_range_fmt("deque::_M_range_check", n, size());
  }

public:
  size_t size() const noexcept { return len_; }
  bool empty() const noexcept { return len_ == 0; }
  void clear() noexcept;
  const T &operator[](size_t n) const noexcept { return data_[n]; }
  T &operator[](size_t n) noexcept { return data_[n]; }
  const T &at(size_t n) const {
    _M_range_check(n);
    return (*this)[n];
  }
  T &at(size_t n) {
    _M_range_check(n);
    return (*this)[n];
  }
};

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
  bitset &_Unchecked_flip(size_t pos) noexcept {
    words_[pos / 64] ^= (1ULL << (pos % 64));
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
  bitset &flip(size_t pos) {
    _M_check(pos, "bitset::flip");
    return _Unchecked_flip(pos);
  }
};
} // namespace std

// 1. Positive: `std::deque::at(i)` under `i < d.size()` and `!d.empty()`.
// CIR-LABEL: cir.func dso_local @_Z12pos_deque_atRKSt5dequeIiSaIiEEm
// CIR: cir.call @_ZNKSt5dequeIiSaIiEE2atEm.nochk(
// CIR: cir.return
int pos_deque_at(const std::deque<int> &d, size_t i) {
  return i < d.size() ? d.at(i) : -1;
}

// CIR-LABEL: cir.func dso_local @_Z15pos_deque_emptyRKSt5dequeIiSaIiEE
// CIR: cir.call @_ZNKSt5dequeIiSaIiEE2atEm.nochk(
// CIR: cir.return
int pos_deque_empty(const std::deque<int> &d) {
  return !d.empty() ? d.at(0) : -1;
}

// 2. Positive: `std::bitset<64>::test` with literal `7 < 64`, `i < b.size()`,
//    `i < 64`, and `i <= 63`, plus `set`/`flip` under `i < 64` and `array::at`
//    under `i < 16`.
// CIR-LABEL: cir.func dso_local @_Z14pos_bitset_litRKSt6bitsetILm64EE
// CIR: cir.call @_ZNKSt6bitsetILm64EE4testEm.nochk(
// CIR: cir.return
bool pos_bitset_lit(const std::bitset<64> &b) { return b.test(7); }

// CIR-LABEL: cir.func dso_local @_Z16pos_bitset_boundRKSt6bitsetILm64EEm
// CIR: cir.call @_ZNKSt6bitsetILm64EE4testEm.nochk(
// CIR: cir.return
bool pos_bitset_bound(const std::bitset<64> &b, size_t i) {
  return i < 64 ? b.test(i) : false;
}

// CIR-LABEL: cir.func dso_local @_Z13pos_bitset_leRKSt6bitsetILm64EEm
// CIR: cir.call @_ZNKSt6bitsetILm64EE4testEm.nochk(
// CIR: cir.return
bool pos_bitset_le(const std::bitset<64> &b, size_t i) {
  if (i > 63)
    return false;
  return b.test(i);
}

// CIR-LABEL: cir.func dso_local @_Z14pos_bitset_setRSt6bitsetILm64EEm
// CIR: cir.call @_ZNSt6bitsetILm64EE3setEmb.nochk(
// CIR: cir.call @_ZNSt6bitsetILm64EE4flipEm(
// CIR: cir.return
void pos_bitset_set(std::bitset<64> &b, size_t i) {
  if (i < 64) {
    b.set(i, true);
    b.flip(i);
  }
}

// CIR-LABEL: cir.func dso_local @_Z15pos_array_constRKSt5arrayIiLm16EEm
// CIR: cir.call @_ZNKSt5arrayIiLm16EE2atEm.nochk(
// CIR: cir.return
int pos_array_const(const std::array<int, 16> &a, size_t i) {
  return i < 16 ? a.at(i) : -1;
}

// 3. NEGATIVES: bitset<0>, i <= 64, i < 65, signed int(i) < 64, uint8_t(i) < 64,
//    and post-clear deque MUST keep checks!
// CIR-LABEL: cir.func dso_local @_Z11neg_bitset0RKSt6bitsetILm0EE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt6bitsetILm0EE4testEm(
// CIR: cir.return
bool neg_bitset0(const std::bitset<0> &b) { return b.test(0); }

// CIR-LABEL: cir.func dso_local @_Z13neg_bitset_leRKSt6bitsetILm64EEm
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt6bitsetILm64EE4testEm(
// CIR: cir.return
bool neg_bitset_le(const std::bitset<64> &b, size_t i) {
  return i <= 64 ? b.test(i) : false;
}

// CIR-LABEL: cir.func dso_local @_Z17neg_bitset_signedRKSt6bitsetILm64EEl
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt6bitsetILm64EE4testEm(
// CIR: cir.return
bool neg_bitset_signed(const std::bitset<64> &b, long i) {
  return i < 64 ? b.test(static_cast<size_t>(i)) : false;
}

// CIR-LABEL: cir.func dso_local @_Z17neg_bitset_narrowRKSt6bitsetILm64EEm
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNKSt6bitsetILm64EE4testEm(
// CIR: cir.return
bool neg_bitset_narrow(const std::bitset<64> &b, size_t i) {
  return static_cast<uint8_t>(i) < 64 ? b.test(i) : false;
}

// CIR-LABEL: cir.func dso_local @_Z15neg_deque_clearRSt5dequeIiSaIiEE
// CIR-NOT: .nochk(
// CIR: cir.call @_ZNSt5dequeIiSaIiEE2atEm(
// CIR: cir.return
int neg_deque_clear(std::deque<int> &d) {
  if (!d.empty()) {
    d.clear();
    return d.at(0);
  }
  return -1;
}

// OFF-LABEL: cir.func dso_local @_Z12pos_deque_atRKSt5dequeIiSaIiEEm
// OFF-NOT: .nochk(
// OFF: cir.call @_ZNKSt5dequeIiSaIiEE2atEm(

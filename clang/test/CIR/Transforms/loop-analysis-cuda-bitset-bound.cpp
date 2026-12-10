// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopAnalysis::isInvariant and computeConstTripCount accept:
// 1. Pure LLVM intrinsics in loop conditions (`i < bzhi(n, bits)`, or CUDA
//    `i < blockDim.x` / `gridDim.x`), hoisting them out of `cir.for` `cond`.
// 2. `std::bitset<N>::size()` even when the loop body mutates `b` (`b.set(i)`).
// 3. `std::array<T, N>::size()` even when the loop body writes `a[i] = val`.
// 4. Rejects non-std `my::bitset::size()` when mutated in the loop.

using size_t = __SIZE_TYPE__;
using uint64_t = unsigned long long;

namespace std {
inline namespace __1 {
template <class T, size_t N> struct array {
  T __elems_[N ? N : 1];
  constexpr size_t size() const noexcept { return N; }
  T &operator[](size_t i) noexcept { return __elems_[i]; }
};
template <size_t N> class bitset {
  unsigned long long words_[(N + 63) / 64 ? (N + 63) / 64 : 1];
public:
  constexpr size_t size() const noexcept { return N; }
  void set(size_t i) noexcept { words_[i / 64] |= (1ULL << (i % 64)); }
};
} // namespace __1
} // namespace std

namespace my {
struct FakeBitset {
  size_t n;
  size_t size() const noexcept { return n; }
  void shrink() noexcept {
    if (n)
      --n;
  }
};
} // namespace my

// 1. Positive: pure intrinsic `crc32` in `cond` hoists BEFORE `cir.for`!
// CIR-LABEL: cir.func dso_local @_Z21pos_intr_bound_hoistsPKyyyy
// CIR: cir.call_llvm_intrinsic "x86.sse42.crc32.64.64"
// CIR: cir.for
// CIR-NOT: x86.sse42.crc32.64.64
// CIR: cir.return
uint64_t pos_intr_bound_hoists(const uint64_t *p, uint64_t n, uint64_t bits,
                               uint64_t k) {
  uint64_t acc = 0;
  for (uint64_t i = 0; i < (__builtin_ia32_crc32di(n, bits) & 7ULL); ++i)
    acc += p[i] ^ k;
  return acc;
}

// 2. Positive: `std::bitset<64>::size()` in `cond` hoists BEFORE `cir.for`
//    even while the loop body mutates `b` via `b.set(i)`!
// CIR-LABEL: cir.func dso_local @_Z20pos_bitset_size_loopRNSt3__16bitsetILm64EEE
// CIR: cir.call @_ZNKSt3__16bitsetILm64EE4sizeEv(
// CIR: cir.for
// CIR-NOT: _ZNKSt3__16bitsetILm64EE4sizeEv
// CIR: cir.return
void pos_bitset_size_loop(std::bitset<64> &b) {
  for (size_t i = 0; i < b.size(); ++i)
    b.set(i);
}

// 3. Positive: `std::array<int, 16>::size()` in `cond` hoists BEFORE `cir.for`
//    even while the loop body writes `a[i]`!
// CIR-LABEL: cir.func dso_local @_Z21pos_array_mut_sz_loopRNSt3__15arrayIiLm16EEEi
// CIR: cir.call @_ZNKSt3__15arrayIiLm16EE4sizeEv(
// CIR: cir.for
// CIR-NOT: _ZNKSt3__15arrayIiLm16EE4sizeEv
// CIR: cir.return
void pos_array_mut_sz_loop(std::array<int, 16> &a, int v) {
  for (size_t i = 0; i < a.size(); ++i)
    a[i] = v;
}

// 4. NEGATIVE: non-std `my::FakeBitset::size()` mutated in loop MUST NOT hoist!
// CIR-LABEL: cir.func dso_local @_Z19neg_fake_bitset_mutRN2my10FakeBitsetE
// CIR-NOT: _ZNK2my10FakeBitset4sizeEv
// CIR: cir.for
// CIR: cir.call @_ZNK2my10FakeBitset4sizeEv(
// CIR: cir.return
size_t neg_fake_bitset_mut(my::FakeBitset &b) {
  size_t c = 0;
  for (size_t i = 0; i < b.size(); ++i) {
    b.shrink();
    ++c;
  }
  return c;
}

// OFF-LABEL: cir.func dso_local @_Z21pos_intr_bound_hoistsPKyyyy
// OFF: cir.for
// OFF: x86.sse42.crc32.64.64

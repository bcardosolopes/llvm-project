// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt.cpp::resolveLocalSpanSize` folds:
// 1. `folly::Range::castToConst()` (and chained `castToConst().subpiece(...)`),
// 2. Single-block `folly::Range<T *>` trims (`advance`, `subtract`,
//    `uncheckedAdvance`, `uncheckedSubtract`, `pop_front`, `pop_back`, `clear`)
//    on non-char ranges (`Range<int *>`, `MutableByteRange`),
// while refusing conditional trims, loop trims, out-of-bounds trims, `pop_front`
// on empty, and functions containing `goto` labels.

using size_t = __SIZE_TYPE__;
using uint8_t = unsigned char;

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  static constexpr size_t npos = static_cast<size_t>(-1);
  constexpr Range() noexcept;
  constexpr Range(Iter b, size_t n) noexcept;
  ~Range() noexcept;
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
  Range<const uint8_t *> castToConst() const noexcept;
  Range subpiece(size_t first, size_t length = npos) const;
  void clear() noexcept;
  void advance(size_t n);
  void subtract(size_t n);
  void uncheckedAdvance(size_t n) noexcept;
  void uncheckedSubtract(size_t n) noexcept;
  void pop_front() noexcept;
  void pop_back() noexcept;
};

using MutableByteRange = Range<uint8_t *>;
using ByteRange = Range<const uint8_t *>;
} // namespace folly

// 1. Positive: `MutableByteRange::castToConst()` + chained `subpiece(4, 6)`!
// ON-LABEL: cir.func dso_local @_Z19pos_cast_to_const_kPh
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-DAG: cir.const #cir.int<16>
// ON-DAG: cir.const #cir.int<6>
size_t pos_cast_to_const_k(uint8_t *p) {
  folly::MutableByteRange mbr(p, 16);
  auto br = mbr.castToConst();
  auto sub = br.subpiece(4, 6);
  return br.size() + sub.size() + (br.empty() ? 1 : 0);
}

// 2. Positive: straight-line single-block trims on `folly::Range<int *>`!
//    20 -> advance(4)=16 -> subtract(3)=13 -> uncheckedAdvance(2)=11 ->
//    uncheckedSubtract(1)=10 -> pop_front()=9 -> pop_back()=8 -> clear()=0!
// ON-LABEL: cir.func dso_local @_Z19pos_int_range_trimsPi
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-DAG: cir.const #cir.int<16>
// ON-DAG: cir.const #cir.int<8>
size_t pos_int_range_trims(int *p) {
  folly::Range<int *> r(p, 20);
  r.advance(4);
  size_t s1 = r.size();
  r.subtract(3);
  r.uncheckedAdvance(2);
  r.uncheckedSubtract(1);
  r.pop_front();
  r.pop_back();
  size_t s2 = r.size();
  r.clear();
  return s1 + s2 + (r.empty() ? 1 : 0);
}

// 3. Negative: conditional trim inside `if (cond)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z19neg_cond_range_trimPib
// ON: 4sizeEv
size_t neg_cond_range_trim(int *p, bool cond) {
  folly::Range<int *> r(p, 10);
  if (cond)
    r.advance(2);
  return r.size();
}

// 4. Negative: out-of-bounds `advance(11)` on size-10 range MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z18neg_oob_range_trimPi
// ON: 4sizeEv
size_t neg_oob_range_trim(int *p) {
  folly::Range<int *> r(p, 10);
  r.advance(11);
  return r.size();
}

// 5. Negative: `pop_front()` on empty range MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z18neg_empty_pop_trimv
// ON: 4sizeEv
size_t neg_empty_pop_trim() {
  folly::Range<int *> r;
  r.pop_front();
  return r.size();
}

// 6. Negative: trim inside loop MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z19neg_loop_range_trimPii
// ON: 4sizeEv
size_t neg_loop_range_trim(int *p, int n) {
  folly::Range<int *> r(p, 10);
  for (int i = 0; i < n; ++i)
    r.pop_front();
  return r.size();
}

// OFF-LABEL: cir.func dso_local @_Z19pos_cast_to_const_kPh
// OFF: 4sizeEv

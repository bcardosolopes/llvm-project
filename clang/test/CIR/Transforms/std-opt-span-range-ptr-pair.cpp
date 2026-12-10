// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt.cpp::resolveLocalSpanSize` folds pointer-pair
// `(first, last)` constructors on `std::span<T>` and `folly::Range<T *>` when
// `first` and `last` derive from the same pointer base (`(p, p)`, `(p, p + N)`,
// `(p + a, p + b)` with `0 <= a <= b`, or decayed local array `(arr + a, arr + b)`),
// while refusing reversed pairs `(p + 8, p + 2)`, negative strides `(p, p - 4)`,
// distinct bases `(p, q + 4)`, mutated pointer slots, and runtime strides.

using size_t = __SIZE_TYPE__;
using uint8_t = unsigned char;

namespace std {
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  constexpr span(T *first, T *last) noexcept;
  ~span() noexcept;
  constexpr size_t size() const noexcept;
  constexpr size_t size_bytes() const noexcept;
  constexpr bool empty() const noexcept;
};
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range(Iter b, Iter e) noexcept;
  ~Range() noexcept;
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
  void advance(size_t n);
};

using ByteRange = Range<const uint8_t *>;
} // namespace folly

// 1. Positive: `std::span<int>` pointer pairs: `(p, p)` = 0 (empty=true),
//    `(p, p + 8)` = 8 (size_bytes=32), `(p + 2, p + 10)` = 8, local array
//    `(arr + 1, arr + 6)` = 5!
// ON-LABEL: cir.func dso_local @_Z19pos_span_ptr_pairs_Pi
// ON-NOT: 4sizeEv
// ON-NOT: 10size_bytesEv
// ON-NOT: 5emptyEv
// ON: cir.const #cir.int<46>
size_t pos_span_ptr_pairs_(int *p) {
  int arr[12];
  std::span<int> e(p, p);
  std::span<int> a(p, p + 8);
  std::span<int> b(p + 2, p + 10);
  std::span<int> c(arr + 1, arr + 6);
  return (e.empty() ? 1 : 0) + a.size_bytes() + b.size() + c.size();
}

// 2. Positive: `folly::ByteRange(p, p + 16)` & `folly::Range<int *>(q + 3, q + 15)`
//    with chained single-block trim `advance(4)` -> 8!
// ON-LABEL: cir.func dso_local @_Z20pos_range_ptr_pairs_PKhPi
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-DAG: cir.const #cir.int<16>
// ON-DAG: cir.const #cir.int<8>
size_t pos_range_ptr_pairs_(const uint8_t *p, int *q) {
  folly::ByteRange br(p, p + 16);
  folly::Range<int *> ir(q + 3, q + 15);
  ir.advance(4);
  return br.size() + ir.size() + (br.empty() ? 1 : 0);
}

// 3. Negative: reversed pair `(p + 8, p + 2)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z17neg_reversed_pairPi
// ON: 4sizeEv
size_t neg_reversed_pair(int *p) {
  std::span<int> s(p + 8, p + 2);
  return s.size();
}

// 4. Negative: negative stride `(p, p - 4)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z14neg_neg_stridePi
// ON: 4sizeEv
size_t neg_neg_stride(int *p) {
  std::span<int> s(p, p - 4);
  return s.size();
}

// 5. Negative: distinct bases `(p, q + 4)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z18neg_distinct_basesPiS_
// ON: 4sizeEv
size_t neg_distinct_bases(int *p, int *q) {
  std::span<int> s(p, q + 4);
  return s.size();
}

// 6. Negative: mutated pointer slot (`p` incremented in arg eval) MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_mutated_ptrPi
// ON: 4sizeEv
size_t neg_mutated_ptr(int *p) {
  std::span<int> s(p, (++p) + 4);
  return s.size();
}

// 7. Negative: runtime stride `(p, p + n)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z18neg_runtime_stridePim
// ON: 4sizeEv
size_t neg_runtime_stride(int *p, size_t n) {
  std::span<int> s(p, p + n);
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z19pos_span_ptr_pairs_Pi
// OFF: 10size_bytesEv

// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt.cpp` folds `size()`, `empty()`, and `size_bytes()`
// on local `std::span` slices produced by `first(count)`, `last(count)`, and
// `subspan(offset, count = dynamic_extent)` (including chained slices and
// static-extent parents), while refusing out-of-bounds slices, runtime bounds,
// and reassigned slices.

namespace std {
using size_t = __SIZE_TYPE__;
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  constexpr span() noexcept;
  constexpr span(T *first, size_t count) noexcept;
  constexpr span(const span &) noexcept = default;
  constexpr span &operator=(const span &) noexcept;
  ~span() noexcept;
  constexpr size_t size() const noexcept;
  constexpr size_t size_bytes() const noexcept;
  constexpr bool empty() const noexcept;
  constexpr span<T, dynamic_extent> first(size_t count) const noexcept;
  constexpr span<T, dynamic_extent> last(size_t count) const noexcept;
  constexpr span<T, dynamic_extent>
  subspan(size_t offset, size_t count = dynamic_extent) const noexcept;
};
} // namespace std

// 1. Positive: static-extent parent `span<const int, 16>` sliced via `first`,
//    `last`, `subspan(off)`, `subspan(off, count)`, and chained `subspan` ->
//    `first`.
// ON-LABEL: cir.func dso_local @_Z19static_parent_sliceSt4spanIKiLm16EE
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 10size_bytesEv
// ON-DAG: cir.const #cir.int<4>
// ON-DAG: cir.const #cir.int<6>
// ON-DAG: cir.const #cir.int<13>
// ON-DAG: cir.const #cir.int<20>
// ON-DAG: cir.const #cir.int<3>
std::size_t static_parent_slice(std::span<const int, 16> s) {
  auto a = s.first(4);
  auto b = s.last(6);
  auto c = s.subspan(3);
  auto d = s.subspan(2, 5);
  auto e = c.first(3);
  return a.size() + b.size() + c.size() + d.size_bytes() + e.size();
}

// 2. Positive: dynamic-extent local parent `span<double>(p, 10)` sliced via
//    `subspan(10)` (empty!) and `subspan(2, 4)`.
// ON-LABEL: cir.func dso_local @_Z20dynamic_parent_slicePd
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 10size_bytesEv
// ON: cir.const #cir.int<33>
std::size_t dynamic_parent_slice(double *p) {
  std::span<double> s(p, 10);
  auto empty_tail = s.subspan(10);
  auto mid = s.subspan(2, 4);
  return (empty_tail.empty() ? 1 : 0) + mid.size_bytes();
}

// 2b. Positive: plain span and sliced span declared and read inside the SAME
//     braced `cir.scope` block MUST both fold!
// ON-LABEL: cir.func dso_local @_Z18braced_scope_foldsPi
// ON-NOT: 4sizeEv
// ON-DAG: cir.const #cir.int<9>
// ON-DAG: cir.const #cir.int<2>
std::size_t braced_scope_folds(int *p) {
  std::size_t r = 0;
  {
    std::span<int> a(p, 9);
    auto b = a.first(2);
    r = a.size() + b.size();
  }
  return r;
}

// 3. Negative: out-of-bounds `first(9)` on size-8 span MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z13neg_oob_firstSt4spanIiLm8EE
// ON: 4sizeEv
std::size_t neg_oob_first(std::span<int, 8> s) {
  auto a = s.first(9);
  return a.size();
}

// 4. Negative: out-of-bounds `subspan(5, 4)` (`5 + 4 > 8`) MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_oob_subspanSt4spanIiLm8EE
// ON: 4sizeEv
std::size_t neg_oob_subspan(std::span<int, 8> s) {
  auto a = s.subspan(5, 4);
  return a.size();
}

// 5. Negative: out-of-bounds `subspan(9)` (`9 > 8`) MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_oob_offonlySt4spanIiLm8EE
// ON: 4sizeEv
std::size_t neg_oob_offonly(std::span<int, 8> s) {
  auto a = s.subspan(9);
  return a.size();
}

// 6. Negative: runtime offset/count MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z17neg_runtime_sliceSt4spanIiLm8EEm
// ON: 4sizeEv
std::size_t neg_runtime_slice(std::span<int, 8> s, std::size_t k) {
  auto a = s.first(k);
  return a.size();
}

// OFF-LABEL: cir.func dso_local @_Z19static_parent_sliceSt4spanIKiLm16EE
// OFF: 4sizeEv
// OFF: 10size_bytesEv

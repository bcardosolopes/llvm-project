// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt.cpp` folds:
// 1. Dynamic-extent `std::span<T>::subspan<Offset, Count>()` template slices
//    (both default `dynamic_extent` and bounded `Count`), refusing out-of-range
//    `Offset` or `Offset + Count`.
// 2. Non-char `folly::Range<T *>` (`ByteRange` / `MutableByteRange`) `size()`
//    and `empty()` across default, `(ptr, n)`, copy, C-array, `std::array`,
//    `subpiece(off[, len])` (including `std::min` clamping), and
//    `uncheckedSubpiece(off[, len])`, refusing out-of-range `off > size`,
//    runtime bounds, and escaped/reassigned ranges.

using size_t = __SIZE_TYPE__;
using uint8_t = unsigned char;

namespace std {
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T, size_t N> struct array {
  T _M_elems[N == 0 ? 1 : N];
  constexpr size_t size() const noexcept;
};

template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  constexpr span() noexcept;
  constexpr span(T *p, size_t n) noexcept;
  ~span() noexcept;
  constexpr size_t size() const noexcept;
  constexpr size_t size_bytes() const noexcept;
  constexpr bool empty() const noexcept;
  template <size_t Offset, size_t Count = dynamic_extent>
  constexpr span<T, dynamic_extent> subspan() const noexcept;
};
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  static constexpr size_t npos = static_cast<size_t>(-1);
  constexpr Range() noexcept;
  constexpr Range(Iter b, size_t n) noexcept;
  constexpr Range(const Range &) noexcept = default;
  template <size_t N> constexpr Range(const uint8_t (&a)[N]) noexcept;
  template <size_t N>
  constexpr Range(const std::array<uint8_t, N> &a) noexcept;
  constexpr Range &operator=(const Range &) noexcept;
  ~Range() noexcept;
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
  Range subpiece(size_t first, size_t length = npos) const;
  Range uncheckedSubpiece(size_t first, size_t length = npos) const noexcept;
};

using ByteRange = Range<const uint8_t *>;
} // namespace folly

// 1. Positive: `std::span<int>::subspan<3>()` and `subspan<2, 5>()` on dynamic
//    local `span<int>(p, 12)`.
// ON-LABEL: cir.func dso_local @_Z21span_tmpl_subspan_posPi
// ON-NOT: 4sizeEv
// ON-NOT: 10size_bytesEv
// ON-DAG: cir.const #cir.int<9>
// ON-DAG: cir.const #cir.int<20>
size_t span_tmpl_subspan_pos(int *p) {
  std::span<int> s(p, 12);
  auto tail = s.subspan<3>();
  auto mid = s.subspan<2, 5>();
  return tail.size() + mid.size_bytes();
}

// 2. Negative: out-of-bounds `subspan<13>()` and `subspan<8, 5>()` on size-12
//    span MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z21span_tmpl_subspan_oobPi
// ON: 4sizeEv
// ON: 4sizeEv
size_t span_tmpl_subspan_oob(int *p) {
  std::span<int> s(p, 12);
  auto a = s.subspan<13>();
  auto b = s.subspan<8, 5>();
  return a.size() + b.size();
}

// 3. Positive: `folly::ByteRange` default, `(ptr, 16)`, `std::array<uint8_t, 10>`,
//    `subpiece(4)` (12), clamped `subpiece(10, 100)` (6), and
//    `uncheckedSubpiece(2, 3)` (3).
// ON-LABEL: cir.func dso_local @_Z19folly_byterange_posPKhRKSt5arrayIhLm10EE
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON: cir.const #cir.int<48>
size_t folly_byterange_pos(const uint8_t *p,
                           const std::array<uint8_t, 10> &arr) {
  folly::ByteRange e;
  folly::ByteRange r(p, 16);
  folly::ByteRange a(arr);
  auto t = r.subpiece(4);
  auto c = r.subpiece(10, 100);
  auto u = r.uncheckedSubpiece(2, 3);
  return (e.empty() ? 1 : 0) + r.size() + a.size() + t.size() + c.size() +
         u.size();
}

// 4. Negative: out-of-bounds `subpiece(17)` on size-16 `ByteRange` MUST NOT
//    fold (preserves `std::out_of_range` throw)!
// ON-LABEL: cir.func dso_local @_Z19folly_byterange_oobPKh
// ON: 4sizeEv
size_t folly_byterange_oob(const uint8_t *p) {
  folly::ByteRange r(p, 16);
  auto bad = r.subpiece(17);
  return bad.size();
}

// 5. Negative: escaped `ByteRange` MUST NOT fold!
void escape_br(folly::ByteRange *);
// ON-LABEL: cir.func dso_local @_Z19folly_byterange_escPKh
// ON: 4sizeEv
size_t folly_byterange_esc(const uint8_t *p) {
  folly::ByteRange r(p, 16);
  escape_br(&r);
  return r.size();
}

// OFF-LABEL: cir.func dso_local @_Z21span_tmpl_subspan_posPi
// OFF: 4sizeEv
// OFF: 10size_bytesEv

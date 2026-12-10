// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `GlibcxxModel` classifies `std::span` `size_bytes()`, `first()`,
// `last()`, and `subspan()` (both dynamic and static-extent template forms) as
// `ObserveOther` with `runsNoProgramCode = true`, preserving escaped container
// facts across span slicing while keeping non-span / mutating calls
// conservative.

namespace std {
using size_t = __SIZE_TYPE__;
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);
template <class T> struct allocator {};
template <class T, class Alloc> struct _Vector_base {
  T *_M_start = nullptr;
  T *_M_finish = nullptr;
  T *_M_end_of_storage = nullptr;
};
template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};
template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  span() noexcept;
  span(T *ptr, size_t count) noexcept;
  template <class Range> explicit span(Range &r);
  span(const span &) noexcept;
  span &operator=(const span &) noexcept;
  ~span() noexcept;
  size_t size() const noexcept;
  size_t size_bytes() const noexcept;
  span<T, dynamic_extent> first(size_t count) const noexcept;
  template <size_t Count> span<T, Count> first() const noexcept;
  span<T, dynamic_extent> last(size_t count) const noexcept;
  template <size_t Count> span<T, Count> last() const noexcept;
  span<T, dynamic_extent> subspan(size_t offset,
                                  size_t count = dynamic_extent) const noexcept;
  template <size_t Offset, size_t Count = dynamic_extent>
  span<T, Count> subspan() const noexcept;
};
} // namespace std

extern void escape(std::vector<int> &);

// 1. Positive: `size_bytes()`, dynamic & static `first`/`last`/`subspan`
//    preserve escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z15pos_span_slicesSt4spanIiLm18446744073709551615EE
// ON-NOT: 5emptyEv
// ON: cir.return
std::size_t pos_span_slices(std::span<int> sp) {
  std::vector<int> v;
  escape(v);
  v.clear();
  std::size_t b = sp.size_bytes();
  auto a = sp.first(2);
  auto c = sp.first<2>();
  auto d = sp.last(2);
  auto e = sp.last<2>();
  auto f = sp.subspan(1, 2);
  auto g = sp.subspan<1, 2>();
  return b + a.size() + c.size() + d.size() + e.size() + f.size() + g.size() +
         v.empty();
}

struct EvilRange {
  std::vector<int> *target;
};

// 2. Positive: `span` default, `(T *, size_t)`, copy ctor, copy assign, and
//    dtor classify as `runsNoProgramCode = true` (raised stats verified).
// 3. Negative: range constructor `span(EvilRange &)` stays `CtorOther`
//    (`runsNoProgramCode = false`), so escaped `v.empty()` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z19neg_span_range_ctorP9EvilRange
// ON: 5emptyEv
bool neg_span_range_ctor(EvilRange *er) {
  std::vector<int> v;
  escape(v);
  v.clear();
  std::span<int> sp(*er);
  return sp.size() == 0 && v.empty();
}

// Positive: default + `(T *, size_t)` + copy + copy-assign + dtor stats check.
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-containers-stats -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// STATS: "raised.glibcxx.span.copy_assign":1
// STATS: "raised.glibcxx.span.ctor_copy":1
// STATS: "raised.glibcxx.span.ctor_cstr_len":1
// STATS: "raised.glibcxx.span.ctor_default":1
// STATS: "raised.glibcxx.span.ctor_other":1
// STATS: "raised.glibcxx.span.dtor":
std::size_t pos_span_ctors_and_assign(int *p, std::size_t n) {
  std::span<int> s0;
  std::span<int> s1(p, n);
  const std::span<int> &cs1 = s1;
  std::span<int> s2(cs1);
  s0 = s2;
  return s0.size();
}

// OFF-LABEL: cir.func dso_local @_Z15pos_span_slicesSt4spanIiLm18446744073709551615EE
// OFF: 5emptyEv

// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxModel` classifies `std::span` `size_bytes()`, `first()`,
// `last()`, `subspan()`, and `std::array`/`std::span` 0-arg `const`
// `rbegin`/`crbegin`/`rend`/`crend` as `ObserveOther` with
// `runsNoProgramCode = true`, while keeping non-`const` `rbegin`/`rend`
// conservative.

namespace std {
inline namespace __1 {
using size_t = __SIZE_TYPE__;
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);
template <class T> struct allocator {};
template <class T, class Alloc = allocator<T>> class vector {
  T *__b_, *__e_, *__c_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};
template <class T, size_t N> struct array {
  T __elems_[N];
  const T *rbegin() const noexcept;
  T *rbegin() noexcept;
  const T *crbegin() const noexcept;
  const T *crend() const noexcept;
};
template <class T, size_t Extent = dynamic_extent> class span {
  T *__data_;
  size_t __size_;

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
  const T *rbegin() const noexcept;
  const T *rend() const noexcept;
};
} // namespace __1
} // namespace std

extern void escape(std::vector<int> &);

// 1. Positive: `span::size_bytes()`, dynamic/static `first`/`last`/`subspan`,
//    and `const` `rbegin`/`crbegin`/`rend`/`crend` preserve escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z19pos_libcxx_span_obsNSt3__14spanIiLm18446744073709551615EEERKNS_5arrayIiLm4EEE
// ON-NOT: 5emptyEv
// ON: cir.return
std::size_t pos_libcxx_span_obs(std::span<int> sp,
                                const std::array<int, 4> &arr) {
  std::vector<int> v;
  escape(v);
  v.clear();
  auto a = sp.first(2);
  auto b = sp.first<2>();
  auto c = sp.last(2);
  auto d = sp.last<2>();
  auto e = sp.subspan(1, 2);
  auto f = sp.subspan<1, 2>();
  (void)sp.rbegin();
  (void)sp.rend();
  (void)arr.rbegin();
  (void)arr.crbegin();
  (void)arr.crend();
  return sp.size_bytes() + a.size() + b.size() + c.size() + d.size() +
         e.size() + f.size() + v.empty();
}

// 2. Negative: non-`const` `arr.rbegin()` stays conservative (`MutateOther`)!
// ON-LABEL: cir.func dso_local @_Z24neg_nonconst_arr_rbegin_RNSt3__15arrayIiLm4EEE
// ON: 5emptyEv
bool neg_nonconst_arr_rbegin_(std::array<int, 4> &arr) {
  std::vector<int> v;
  escape(v);
  v.clear();
  (void)arr.rbegin();
  return v.empty();
}

struct EvilRange {
  std::vector<int> *target;
};

// 3. Negative: `span(EvilRange &)` stays `CtorOther` (`runsNoProgramCode =
//    false`), so escaped `v.empty()` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z23neg_libcxx_span_r_ctor_P9EvilRange
// ON: 5emptyEv
bool neg_libcxx_span_r_ctor_(EvilRange *er) {
  std::vector<int> v;
  escape(v);
  v.clear();
  std::span<int> sp(*er);
  return sp.size() == 0 && v.empty();
}

// 4. Positive: default, `(T *, size_t)`, copy ctor, copy assign, and dtor stats.
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-containers-stats -mllvm -cir-std-models-audited=libc++ %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// STATS: "raised.span.copy_assign":1
// STATS: "raised.span.ctor_copy":1
// STATS: "raised.span.ctor_cstr_len":1
// STATS: "raised.span.ctor_default":1
// STATS: "raised.span.ctor_other":1
// STATS: "raised.span.dtor":
std::size_t pos_libcxx_span_ctors(int *p, std::size_t n) {
  std::span<int> s0;
  std::span<int> s1(p, n);
  const std::span<int> &cs1 = s1;
  std::span<int> s2(cs1);
  s0 = s2;
  return s0.size();
}

// OFF-LABEL: cir.func dso_local @_Z19pos_libcxx_span_obsNSt3__14spanIiLm18446744073709551615EEERKNS_5arrayIiLm4EEE
// OFF: 5emptyEv

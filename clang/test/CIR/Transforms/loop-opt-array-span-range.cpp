// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,parallel,array-bounds \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --allow-empty
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -clangir-loop-opt=bounds,parallel,array-bounds \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --allow-empty
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -clangir-loop-opt=bounds,parallel,array-bounds,licm \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR

// Verifies GlibcxxModel (`std::array`, `std::span`), FollyModel (`folly::Range`
// with pointer iterators), and LoopContainerAdapter integration (`array-bounds`,
// `bounds` hoisting, `parallel`, `__gnu_cxx::__normal_iterator` over `span`),
// plus gating and negative controls (non-pointer `Range`, `span`/`Range`
// aliasing against globals).

using size_t = decltype(sizeof(0));

namespace __gnu_cxx {
template <class Iter, class Container> class __normal_iterator {
protected:
  Iter _M_current;

public:
  __normal_iterator() noexcept : _M_current(nullptr) {}
  explicit __normal_iterator(const Iter &i) noexcept : _M_current(i) {}
  decltype(*Iter{}) operator*() const noexcept { return *_M_current; }
  __normal_iterator &operator++() noexcept {
    ++_M_current;
    return *this;
  }
  const Iter &base() const noexcept { return _M_current; }
};
template <class I, class C>
bool operator==(const __normal_iterator<I, C> &a,
                const __normal_iterator<I, C> &b) noexcept {
  return a.base() == b.base();
}
} // namespace __gnu_cxx

namespace std {
template <class T, size_t N> struct array {
  T _M_elems[N];
  constexpr size_t size() const noexcept { return N; }
  constexpr bool empty() const noexcept { return N == 0; }
  T &operator[](size_t i) noexcept;
  const T &operator[](size_t i) const noexcept;
  T *begin() noexcept;
  T *end() noexcept;
};

template <size_t Extent> struct __extent_storage {
  size_t _M_extent_value;
};

template <class T, size_t Extent = static_cast<size_t>(-1)> class span {
  T *_M_ptr;
  __extent_storage<Extent> _M_extent;

public:
  using iterator = __gnu_cxx::__normal_iterator<T *, span>;
  size_t size() const noexcept;
  bool empty() const noexcept;
  T *data() const noexcept;
  T &operator[](size_t i) const noexcept;
  iterator begin() const noexcept;
  iterator end() const noexcept;
};
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  // Real `folly/Range.h` omits `noexcept` on `size()` (which executes
  // `assert(b_ <= e_)` under `-UNDEBUG`), so `empty()`/`data()`/`begin()`/
  // `end()` stay `noexcept` here for testing `folly.range`, while `size()` is
  // non-`noexcept` to verify `licm` never speculates it out of a 0-trip loop.
  size_t size() const;
  bool empty() const noexcept;
  Iter data() const noexcept;
  Iter begin() const noexcept;
  Iter end() const noexcept;
  decltype(*Iter{}) operator[](size_t i) const noexcept;
};
} // namespace folly

struct CustomIter {
  int *p;
  int &operator*() const { return *p; }
  CustomIter &operator++() {
    ++p;
    return *this;
  }
  bool operator!=(const CustomIter &o) const { return p != o.p; }
};

// 1. GNU libstdc++ std::array: array-bounds replaces a[i] for 0 <= i < 16.
int glibcxx_array_bounds(const std::array<int, 16> &a) {
  int sum = 0;
  for (size_t i = 0; i < 16; ++i)
    sum += a[i];
  return sum;
}

// 2. GNU libstdc++ std::array range-for: parallel.
void glibcxx_array_range_par(std::array<int, 16> &a, int k) {
  for (int &x : a)
    x += k;
}

// 3. GNU libstdc++ std::span: hoist size() + __normal_iterator range-for parallel.
int glibcxx_span_bounds(std::span<const int> sp) {
  int sum = 0;
  for (size_t i = 0; i < sp.size(); ++i)
    sum += sp[i];
  return sum;
}

int glibcxx_span_range_sum(std::span<int> sp) {
  int sum = 0;
  for (int x : sp)
    sum += x;
  return sum;
}

// 4. folly::Range<const int*>: non-noexcept size() is NOT speculated by licm
// out of a potentially 0-trip loop; pointer range-for still fires parallel.
size_t neg_folly_range_licm_0trip(const folly::Range<const int *> &r,
                                  size_t n) {
  size_t acc = 0;
  for (size_t i = 0; i < n; ++i)
    acc += r.size();
  return acc;
}

int folly_range_sum(folly::Range<const int *> r) {
  int sum = 0;
  for (int x : r)
    sum += x;
  return sum;
}

// 5. Negative controls: non-pointer folly::Range, and span/Range vs global alias.
int neg_nonptr_range(folly::Range<CustomIter> r) {
  int sum = 0;
  for (size_t i = 0; i < r.size(); ++i)
    sum += r[i];
  return sum;
}

static int g_buf[64];
void neg_span_global_alias(std::span<int> sp) {
  int *p = sp.data();
  for (size_t i = 1; i < 64; ++i)
    g_buf[i] = p[i - 1] + 1;
}

void neg_range_global_alias(folly::Range<int *> r) {
  int *p = r.data();
  for (size_t i = 1; i < 64; ++i)
    g_buf[i] = p[i - 1] + 1;
}

// OFF-NOT: replaced 1 checked std::array
// OFF: remark: iterations touch disjoint memory: marked parallel
// OFF-NOT: remark: iterations touch disjoint memory: marked parallel

// REMARK: remark: replaced 1 checked std::array operator[] call(s) by element addresses
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK-NOT: moved {{[0-9]+}} container accessor call(s)
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK-NOT: iterations touch disjoint memory: marked parallel

// CIR-LABEL: cir.func dso_local @_Z20glibcxx_array_bounds
// CIR: cir.get_member
// CIR: cir.ptr_stride
// CIR-NOT: _ZNKSt5arrayIiLm16EEixEm
// CIR: cir.return

// CIR-LABEL: cir.func dso_local @_Z26neg_folly_range_licm_0trip
// CIR: cir.for : cond {
// CIR: cir.call @_ZNK5folly5RangeIPKiE4sizeEv
// CIR: cir.return

// CIR-LABEL: cir.func dso_local @_Z16neg_nonptr_range
// CIR: cir.for : cond {
// CIR: cir.call @_ZNK5folly5RangeI10CustomIterE4sizeEv
// CIR: cir.return

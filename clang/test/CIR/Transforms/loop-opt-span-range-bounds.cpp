// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=bounds,unroll,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopAnalysis / LoopOpt extensions:
// 1. Counted std::array<T, N> (`i < arr.size()`) and fixed-extent std::span<T, N>
//    (`i < sp.size()` and range-for `begin..end`) compute constant trip count N,
//    enabling array-bounds removal and unrolling.
// 2. transformBounds eliminates checked operator[] and hoists the data pointer
//    for dynamic std::span, libstdc++ basic_string_view (`_M_str` at member 1),
//    and folly::Range<const int *> (`b_` at member 0).
// 3. Negatives: std::array<int, 0>, dynamic std::span<int>, and a span mutated
//    inside the loop body do not get a bogus constant trip count or hoisted data
//    pointer.

using size_t = __SIZE_TYPE__;

namespace std {
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T, size_t N> struct array {
  T _M_elems[N == 0 ? 1 : N];
  constexpr size_t size() const noexcept { return N; }
  const T &operator[](size_t i) const noexcept { return _M_elems[i]; }
};

template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  constexpr size_t size() const noexcept {
    return Extent == dynamic_extent ? _M_extent : Extent;
  }
  T *begin() const noexcept { return _M_ptr; }
  T *end() const noexcept { return _M_ptr + size(); }
  T &operator[](size_t i) const noexcept { return _M_ptr[i]; }
};

template <class C> struct char_traits {};
template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  constexpr size_t size() const noexcept { return _M_len; }
  const C &operator[](size_t i) const noexcept { return _M_str[i]; }
};
using string_view = basic_string_view<char>;
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  const int &operator[](size_t i) const noexcept { return b_[i]; }
};
} // namespace folly

// 1. Counted std::array<int, 4> (`i < a.size()`): constant trip count 4 +
//    array operator[] replaced by direct element address.
// REMARK-DAG: "func":"_Z13sum_array_cntRKSt5arrayIiLm4EE"{{.*}}"trip":4
// CIR-LABEL: cir.func dso_local @_Z13sum_array_cntRKSt5arrayIiLm4EE
// CIR-NOT: _ZNKSt5arrayIiLm4EEixEm(
// CIR: cir.return
int sum_array_cnt(const std::array<int, 4> &a) {
  int s = 0;
  for (size_t i = 0; i < a.size(); ++i)
    s += a[i];
  return s;
}

// 2. Counted fixed-extent std::span<const int, 4>: constant trip count 4 +
//    operator[] replaced by ptr_stride(data, i).
// REMARK-DAG: "func":"_Z12sum_span_fixSt4spanIKiLm4EE"{{.*}}"trip":4
// CIR-LABEL: cir.func dso_local @_Z12sum_span_fixSt4spanIKiLm4EE
// CIR-NOT: _ZNKSt4spanIKiLm4EEixEm(
// CIR: cir.return
int sum_span_fix(std::span<const int, 4> sp) {
  int s = 0;
  for (size_t i = 0; i < sp.size(); ++i)
    s += sp[i];
  return s;
}

// 3. Range-for fixed-extent std::span<const int, 4>: constant trip count 4.
// REMARK-DAG: "func":"_Z14sum_span_rangeSt4spanIKiLm4EE"{{.*}}"trip":4
int sum_span_range(std::span<const int, 4> sp) {
  int s = 0;
  for (int x : sp)
    s += x;
  return s;
}

// 4. Dynamic std::span<const int>: operator[] replaced via hoisted `_M_ptr`.
// CIR-LABEL: cir.func dso_local @_Z12sum_span_dynSt4spanIKiLm18446744073709551615EE
// CIR: cir.get_member {{.*}}[0] {name = "_M_ptr"}
// CIR-NOT: _ZNKSt4spanIKiLm18446744073709551615EEixEm(
// CIR: cir.return
int sum_span_dyn(std::span<const int> sp) {
  int s = 0;
  for (size_t i = 0; i < sp.size(); ++i)
    s += sp[i];
  return s;
}

// 5. libstdc++ string_view: operator[] replaced via hoisted `_M_str` (member 1).
// CIR-LABEL: cir.func dso_local @_Z6sum_svSt17basic_string_viewIcSt11char_traitsIcEE
// CIR: cir.get_member {{.*}}[1] {name = "_M_str"}
// CIR-NOT: _ZNKSt17basic_string_viewIcSt11char_traitsIcEEixEm(
// CIR: cir.return
int sum_sv(std::string_view sv) {
  int s = 0;
  for (size_t i = 0; i < sv.size(); ++i)
    s += static_cast<unsigned char>(sv[i]);
  return s;
}

// 6. folly::Range<const int *>: operator[] replaced via hoisted `b_` (member 0).
// CIR-LABEL: cir.func dso_local @_Z9sum_rangeN5folly5RangeIPKiEE
// CIR: cir.get_member {{.*}}[0] {name = "b_"}
// CIR-NOT: _ZNK5folly5RangeIPKiEixEm(
// CIR: cir.return
int sum_range(folly::Range<const int *> r) {
  int s = 0;
  for (size_t i = 0; i < r.size(); ++i)
    s += r[i];
  return s;
}

// 7. NEGATIVE: std::array<int, 0> has const_trip 0 (never 1 despite dummy
//    1-element storage).
// REMARK-DAG: "func":"_Z14neg_zero_arrayRKSt5arrayIiLm0EE"{{.*}}"trip":0
int neg_zero_array(const std::array<int, 0> &a) {
  int s = 0;
  for (size_t i = 0; i < a.size(); ++i)
    s += a[i];
  return s;
}

// 8. NEGATIVE: by-reference span written through its elements may alias its own
//    header, so operator[] MUST NOT be hoisted!
// CIR-LABEL: cir.func dso_local @_Z18neg_aliased_span_wRSt4spanIiLm18446744073709551615EE
// CIR: _ZNKSt4spanIiLm18446744073709551615EEixEm(
// CIR: cir.return
void neg_aliased_span_w(std::span<int> &sp) {
  for (size_t i = 0; i < sp.size(); ++i)
    sp[i] = static_cast<int>(i);
}

// 9. NEGATIVE: fixed-extent std::span<int, 4> rebound between sp.begin() and
//    sp.end() MUST NOT infer constant trip count 4 or unroll!
void shift_span(std::span<int, 4> &sp, int *arr);
// REMARK-DAG: "func":"_Z15neg_span_rebindSt4spanIiLm4EEPi"{{.*}}"entry_trip":"none"
// CIR-LABEL: cir.func dso_local @_Z15neg_span_rebindSt4spanIiLm4EEPi
// CIR: cir.for : cond {
// CIR: cir.return
int neg_span_rebind(std::span<int, 4> sp, int *arr) {
  int sum = 0;
  for (auto p = sp.begin(), e = (shift_span(sp, arr), sp.end()); p != e; ++p)
    sum += *p;
  return sum;
}

// OFF-LABEL: cir.func dso_local @_Z12sum_span_dynSt4spanIKiLm18446744073709551615EE
// OFF: _ZNKSt4spanIKiLm18446744073709551615EEixEm(

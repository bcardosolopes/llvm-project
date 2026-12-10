// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats %s \
// RUN:   -o %t.cir 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: FileCheck %s --check-prefix=CIR < %t.cir
// RUN: FileCheck %s --check-prefix=CLONE < %t.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-containers-stats \
// RUN:   %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=OFF

// Verifies folly::small_vector NoGrowPush specialization (both straight-line
// and counted push_back loops) when -cir-std-model-folly and folly auditing
// are enabled:
// 1. FollyModel maps small_vector::makeSize to StdMember::GrowSlowPath (only
//    when smallVectorAllowsHeapReserve holds, excluding policy_in_situ_only).
// 2. LoopContainerAdapter::isVectorAppendCall recognizes SmallVector appends.
// 3. SpecializeContext::noWriterBefore ignores writers inside an earlier
//    early-returning cir.if branch (small_vector::emplace_back's inline path),
//    while still conservatively seeing writers when a try/catch or fallthrough
//    branch can reach the growth check.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T, T v> struct integral_constant {
  static constexpr T value = v;
};
template <bool B> using bool_constant = integral_constant<bool, B>;
} // namespace std

namespace folly {
namespace small_vector_policy {
template <bool Value> struct policy_in_situ_only {
  using in_situ_only = std::bool_constant<Value>;
};
} // namespace small_vector_policy

template <class T, size_t MaxInline = 1, class Policy = void>
class small_vector {
  size_t isize_ = 0;
  size_t cap_ = MaxInline;
  T *heap_ = nullptr;
  T buf_[MaxInline ? MaxInline : 1];

  void makeSize(size_t newSize);

public:
  small_vector() noexcept = default;
  ~small_vector();
  size_t size() const noexcept { return isize_; }
  size_t capacity() const noexcept { return cap_; }
  void reserve(size_t n);
  void shrink_to_fit();

  T &emplace_back(const T &x) {
    if (isize_ < MaxInline) {
      buf_[isize_] = x;
      ++isize_;
      return buf_[isize_ - 1];
    }
    size_t curSize = size();
    size_t curCap = capacity();
    if (curCap == curSize) {
      makeSize(curSize + 1);
    } else {
      heap_[curSize] = x;
    }
    ++isize_;
    return heap_[curSize];
  }

  void push_back(const T &x) { emplace_back(x); }
};

// Negative control: writer inside a non-returning if before the growth check
// must NOT be ignored by noWriterBefore.
template <class T, size_t MaxInline = 1>
class small_vector_fallthrough {
  size_t isize_ = 0;
  size_t cap_ = MaxInline;
  T *heap_ = nullptr;
  T buf_[MaxInline];

  void makeSize(size_t newSize);

public:
  small_vector_fallthrough() noexcept = default;
  ~small_vector_fallthrough();
  void reserve(size_t n);
  void push_back(const T &x) {
    if (isize_ < MaxInline) {
      ++isize_; // falls through: may change size before growth check!
    }
    if (cap_ == isize_) {
      makeSize(isize_ + 1);
    } else {
      heap_[isize_] = x;
    }
  }
};
} // namespace folly

// 1. Positive: straight-line reserve + push_back specializes out makeSize.
void sv_push_straight(int a, int b) {
  folly::small_vector<int, 4> v;
  v.reserve(8);
  v.push_back(a);
  v.push_back(b);
}

// 2. Positive: counted push_back loop after reserve(n) specializes out makeSize.
void sv_push_loop(size_t n) {
  folly::small_vector<int, 4> v;
  v.reserve(n);
  for (size_t i = 0; i < n; ++i)
    v.push_back(static_cast<int>(i));
}

// 3. Negative: NoHeap (policy_in_situ_only<true>) must NOT classify reserve or
// makeSize as heap-reserving / GrowSlowPath.
void sv_noheap_not_specialized(int a) {
  folly::small_vector<int, 4, folly::small_vector_policy::policy_in_situ_only<true>> v;
  v.reserve(4);
  v.push_back(a);
}

// 4. Negative: returns_twice (setjmp/longjmp) creates an unmodeled backward
// edge out of an early-returning/unreachable branch, so it must NOT specialize.
extern "C" int my_setjmp(void *) __attribute__((returns_twice));
extern "C" [[noreturn]] void my_longjmp(void *, int);
static void *g_jmp_buf;

static size_t callee_setjmp(folly::small_vector<int, 4> &v, int x) {
  if (my_setjmp(g_jmp_buf) == 0) {
    v.push_back(x);
    my_longjmp(g_jmp_buf, 1);
  }
  return v.size();
}

size_t sv_setjmp_not_specialized(int x) {
  folly::small_vector<int, 4> v;
  v.reserve(8);
  return callee_setjmp(v, x);
}

// 5. Positive + boundary: inline MaxInline capacity allows no-grow push_back
//    for the first 4 pushes without reserve(), while the 5th push stays
//    unspecialized so it spills to the heap.
// CIR-LABEL: cir.func dso_local @_Z20sv_inline_no_reservev
// CIR: push_backERKi.spec.
// CIR: push_backERKi.spec.
// CIR: push_backERKi.spec.
// CIR: push_backERKi.spec.
// CIR: push_backERKi(
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
void sv_inline_no_reserve() {
  folly::small_vector<int, 4> v;
  int a = 1;
  v.push_back(a);
  v.push_back(a);
  v.push_back(a);
  v.push_back(a);
  v.push_back(a);
}

// 6. Positive: counted loop fitting in MaxInline specializes without reserve().
// CIR-LABEL: cir.func dso_local @_Z19sv_inline_loop_fitsv
// CIR: push_backERKi.spec.
// CIR: cir.return
void sv_inline_loop_fits() {
  folly::small_vector<int, 4> v;
  for (int i = 0; i < 4; ++i)
    v.push_back(i + 1);
}

// 7. Negative: counted loop exceeding MaxInline without reserve() stays
//    unspecialized.
// CIR-LABEL: cir.func dso_local @_Z24sv_inline_loop_overflowsv
// CIR: push_backERKi(
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
void sv_inline_loop_overflows() {
  folly::small_vector<int, 4> v;
  for (int i = 0; i < 5; ++i)
    v.push_back(i + 1);
}

// 8. Positive: reserve(n <= MaxInline) is deleted as covered.
// CIR-LABEL: cir.func dso_local @_Z25sv_inline_reserve_coveredi
// CIR-NOT: 7reserveEm
// CIR: push_backERKi.spec.
// CIR: cir.return
void sv_inline_reserve_covered(int a) {
  folly::small_vector<int, 4> v;
  v.reserve(4);
  v.push_back(a);
}

// 9. Negative: small_vector<int, 0> has zero inline capacity, so push_back
//    without reserve() stays unspecialized.
// CIR-LABEL: cir.func dso_local @_Z30sv_zero_inline_not_specializedi
// CIR: push_backERKi(
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
void sv_zero_inline_not_specialized(int a) {
  folly::small_vector<int, 0> v;
  v.push_back(a);
}

// 10. Positive + boundary: shrink_to_fit() after reserve(16) drops the lower
//     bound back to MaxInline (4), specializing the 4-iter loop but keeping
//     the 5th push unspecialized.
// CIR-LABEL: cir.func dso_local @_Z26sv_shrink_keeps_inline_capv
// CIR: 7reserveEm
// CIR: 13shrink_to_fitEv
// CIR: push_backERKi.spec.
// CIR: push_backERKi(
// CIR-NOT: push_backERKi.spec.
// CIR: cir.return
void sv_shrink_keeps_inline_cap() {
  folly::small_vector<int, 4> v;
  v.reserve(16);
  v.shrink_to_fit();
  for (int i = 0; i < 4; ++i)
    v.push_back(i + 1);
  int x = 99;
  v.push_back(x);
}

// OFF-NOT: "xform.push_no_grow"
// OFF-NOT: "xform.reserve_covered"

// STATS: "xform.push_no_grow":10
// STATS: "xform.push_no_grow_loop":3
// STATS: "xform.reserve_covered":1

// Specialized emplace_back clone drops the makeSize call while keeping the
// early-return inline path intact.
// CLONE-LABEL: cir.func internal private{{.*}}@_ZN5folly12small_vectorIiLm4EvE12emplace_backERKi.spec.
// CLONE-NOT: makeSize
// CLONE: cir.return

// NoHeap small_vector and setjmp callees must not produce specialized clones.
// CLONE-NOT: policy_in_situ_onlyILb1EEE12emplace_backERKi.spec.
// CLONE-NOT: callee_setjmp{{.*}}.spec.

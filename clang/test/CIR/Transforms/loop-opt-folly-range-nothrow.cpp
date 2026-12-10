// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DASSERT_INDEX -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.assert.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ASSERT
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DWEAK_SIZE -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.weak.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=WEAK
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DATOMIC_SIZE -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.atomic.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REJECT_BOUND
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DCOPY_SIZE -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.copy.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REJECT_BOUND
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -DLONGJMP_INDEX -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all,object-model,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.lj.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ASSERT

// Verifies that LoopAnalysis recognizes audited container methods that omit
// `noexcept` (such as folly::Range::size() and operator[] under -DNDEBUG) when
// their defined non-interposable CIR bodies consist strictly of allowlisted
// straight-line read-only ops, while rejecting external assertions, weak
// interposable definitions, atomics, cir.copy, and __builtin_longjmp.

using size_t = __SIZE_TYPE__;
extern "C" [[noreturn]] void __assert_fail(const char *, const char *, unsigned,
                                           const char *) noexcept;

#ifdef ATOMIC_SIZE
int g_atomic = 0;
#endif
#ifdef COPY_SIZE
struct Pair {
  int a;
  int b;
  int c;
  int d;
};
Pair g_src = {1, 2, 3, 4};
Pair g_dst = {0, 0, 0, 0};
#endif
#ifdef LONGJMP_INDEX
void *g_jb[5];
#endif

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  // Intentionally omits `noexcept`, matching folly/Range.h.
#ifdef WEAK_SIZE
  __attribute__((weak)) size_t size() const { return size_t(e_ - b_); }
#elif defined(ATOMIC_SIZE)
  size_t size() const {
    __atomic_fetch_add(&g_atomic, 1, __ATOMIC_RELAXED);
    return size_t(e_ - b_);
  }
#elif defined(COPY_SIZE)
  size_t size() const {
    g_dst = g_src;
    return size_t(e_ - b_);
  }
#else
  constexpr size_t size() const { return size_t(e_ - b_); }
#endif
  constexpr bool empty() const { return b_ == e_; }
  constexpr Iter data() const { return b_; }
  constexpr Iter begin() const { return b_; }
  constexpr Iter end() const { return e_; }
  constexpr const char &operator[](size_t i) const {
#ifdef ASSERT_INDEX
    if (!(i < size()))
      __assert_fail("i < size()", __FILE__, __LINE__, __PRETTY_FUNCTION__);
#elif defined(LONGJMP_INDEX)
    if (i == 1)
      __builtin_longjmp(g_jb, 1);
#endif
    return b_[i];
  }
};
using StringPiece = Range<const char *>;
} // namespace folly

// REMARK: "func":"_Z9sum_rangeN5folly5RangeIPKcEE"{{.*}}"raised":true{{.*}}"may_throw":false
// REMARK: moved the loop bound out of the condition
//
// Under -DASSERT_INDEX or -DLONGJMP_INDEX, operator[] fails the allowlist so
// the loop keeps may_throw=true, while pure size() is still hoisted.
// ASSERT: "func":"_Z9sum_rangeN5folly5RangeIPKcEE"{{.*}}"raised":true{{.*}}"may_throw":true
// ASSERT: moved the loop bound out of the condition
//
// Under -DWEAK_SIZE, -DATOMIC_SIZE, or -DCOPY_SIZE, size() fails the allowlist.
// WEAK: "func":"_Z9sum_rangeN5folly5RangeIPKcEE"{{.*}}"raised":false,"reason":"bound-not-invariant"
// REJECT_BOUND: "func":"_Z9sum_rangeN5folly5RangeIPKcEE"{{.*}}"raised":false,"reason":"bound-not-invariant"
int sum_range(folly::StringPiece sp) {
  int s = 0;
  for (size_t i = 0; i < sp.size(); ++i)
    s += sp[i];
  return s;
}

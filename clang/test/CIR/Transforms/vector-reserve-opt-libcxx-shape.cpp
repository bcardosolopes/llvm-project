// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -DLIBCXX_19 -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t19.cir 2>&1 | FileCheck --check-prefix=REMARK19 %s
// RUN: FileCheck --check-prefix=CIR19 %s < %t19.cir
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -DLIBCXX_22 -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t22.cir 2>&1 | FileCheck --check-prefix=REMARK22 %s
// RUN: FileCheck --check-prefix=CIR22 %s < %t22.cir
//
// `cir-vector-reserve-opt` finds the capacity check by looking
// for a `cir.if` whose slow-path branch calls a known growth function. That
// model is a property of how libc++ happens to SPELL push_back, and libc++
// changed the spelling between the two versions in this tree:
//
//   * 19.x — what the NDK ships and therefore what Android apps actually
//     compile against:
//         if (__end_ != __end_cap_) { construct } else { __push_back_slow_path(...) }
//     A plain `if` with a growth callee. This is the shape the pass handles.
//
//   * 22.x (this tree's own libcxx) — where libc++ is heading:
//         std::__if_likely_else(__end < __cap_, [&]{ ...assume_capacity... },
//                                               [&]{ ...slow_path... });
//     TWO LAMBDA CALLS, no `cir.if` at all at the point this pass runs.
//
// The consequence is a silent one, which is why it is pinned here: on the 22.x
// spelling the capacity ANALYSIS still succeeds and still counts the site, but
// the clone step finds no `if` to rewrite and declines. Before
// `classifyCloneFeasibility()` was added, that decline was invisible; now it is
// counted as VrContainerShapeUnsupported. This test asserts BOTH halves so the
// day the NDK moves to a 22.x-era libc++, the fire count does not quietly
// collapse to zero with nothing to point at.
//
// Mocked rather than #include'd: the 19.x headers need vendor availability
// macros that a bare cc1 run does not supply.

namespace std {

#ifdef LIBCXX_22
// libc++ 22.x's branch-free-looking spelling. Not a statement — a call taking
// two callables.
template <class _If, class _Else>
inline void __if_likely_else(bool __cond, _If __if, _Else __else) {
  if (__cond)
    __if();
  else
    __else();
}
#endif

template <typename T>
class vector {
  T *begin_;
  T *end_;
  T *cap_;

public:
  vector() : begin_(nullptr), end_(nullptr), cap_(nullptr) {}
  ~vector();

  unsigned size() const { return (unsigned)(end_ - begin_); }
  void reserve(unsigned n);

  // The growth callee, named exactly as libc++ names it so
  // isVectorGrowthCallee's mangled-substring match is what is under test.
  T *__push_back_slow_path(const T &v);

  void __emplace_back_assume_capacity(const T &v) {
    *end_ = v;
  }

#ifdef LIBCXX_19
  void push_back(const T &v) {
    if (end_ != cap_) {
      __emplace_back_assume_capacity(v);
      ++end_;
    } else {
      end_ = __push_back_slow_path(v);
    }
  }
#endif

#ifdef LIBCXX_22
  void push_back(const T &v) {
    T *__end = end_;
    std::__if_likely_else(
        __end < cap_,
        [&] {
          __emplace_back_assume_capacity(v);
          ++__end;
        },
        [&] { __end = __push_back_slow_path(v); });
    end_ = __end;
  }
#endif
};

} // namespace std

void test_reserve_then_push() {
  std::vector<int> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
}

//===----------------------------------------------------------------------===//
// 19.x — the shape the apps compile. Analysis fires AND the clone is built.
//
// `__push_back_slow_path` was only added to isVectorGrowthCallee later;
// before that the list held libstdc++'s `_M_realloc_insert` and named
// the libc++ symbol in a comment only. So this CIR19 line is the regression
// guard for the fix that makes the Android fire counts real transforms rather
// than analysis-only tallies.
//===----------------------------------------------------------------------===//
// REMARK19: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK19: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK19-NOT: has no capacity-check if to rewrite

// CIR19: cir.call @_ZNSt6vectorIiE9push_backERKi.nocapcheck({{.*}}) {cir.vector_capacity_guaranteed}

//===----------------------------------------------------------------------===//
// 22.x — the analysis still succeeds, the clone cannot be built, and the
// decline is COUNTED instead of silent.
//===----------------------------------------------------------------------===//
// REMARK22: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK22: remark: push_back body has no capacity-check if to rewrite [addressable] [-Rpass-missed=cir-vector-reserve-opt]

// No clone is produced, so the call must still target the original push_back.
// CIR22-NOT: push_backERKi.nocapcheck

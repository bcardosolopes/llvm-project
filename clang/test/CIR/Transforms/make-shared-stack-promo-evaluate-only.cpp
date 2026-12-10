// Verify -fclangir-opt-evaluate-only turns the MakeSharedStackPromo pass
// (cir-make-shared-stack-promo) into an analysis-only / dry run: it performs its
// real detection and classification -- still emitting the applied remark and
// bumping the NumMSPromoted ALWAYS_ENABLED_STATISTIC counter -- but skips the
// IR-mutating stack promotion, so the make_shared call is left in place and the
// __make_shared_promoted stack alloca is never created.
//
// The evaluate-only "would-fire" count must
// equal exactly what a normal transform run fires on, with zero IR mutation.
// The detect/transform seam is a real split of the old promote() into
// classifyPromotion() (counters + remarks, no mutation) + applyPromotion().
//
// The -print-stats counter dump needs an asserts build, so the whole test is
// gated on it (same as make-shared-stack-promo-stats.cpp in this directory).
// REQUIRES: asserts
//
// (1) The applied remark still fires under -fclangir-opt-evaluate-only: the pass
//     classified the make_shared as promotable even though it did not transform.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -O1 \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks -Rpass=cir-make-shared-stack-promo \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=EVAL-REMARK
//
// (2) Under evaluate-only the transform did NOT run: the make_shared call is
//     still present and NO __make_shared_promoted stack alloca was created.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -O1 \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-opt-evaluate-only \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-make-shared-stack-promo \
// RUN:   %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=EVAL-IR
//
// (3) Control: a normal (transform) run DOES mutate the IR -- the promoted stack
//     alloca appears and the make_shared call is gone. This confirms it is
//     evaluate-only that suppressed the mutation, not the input shape.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -O1 \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-make-shared-stack-promo \
// RUN:   %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=XFORM-IR
//
// (4) The applied counter is IDENTICAL with and without evaluate-only
//     (detection is unchanged): both runs report the SAME NumMSPromoted value.
//     The single STATS check-prefix is run against BOTH command lines.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -O1 \
// RUN:   -fclangir-make-shared-stack-promo -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -O1 \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-opt-evaluate-only \
// RUN:   -print-stats -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STATS

namespace std {
inline namespace __1 {

template <class T>
class shared_ptr {
public:
  shared_ptr() noexcept : ptr_(nullptr), cb_(nullptr) {}
  shared_ptr(const shared_ptr &other) noexcept
      : ptr_(other.ptr_), cb_(other.cb_) {}
  ~shared_ptr() {}
  T *get() const noexcept { return ptr_; }

private:
  T *ptr_;
  void *cb_;
};

template <class T, class... Args>
__attribute__((noinline)) shared_ptr<T> make_shared(Args &&...args) {
  return shared_ptr<T>();
}

} // namespace __1

using __1::shared_ptr;
using __1::make_shared;

} // namespace std

struct Inner {
  int x;
  int y;
};

// A non-escaping make_shared<Inner>: the shared_ptr alloca is consumed only by
// its destructor (which takes its address), so MSSP promotes it to a stack
// allocation.
void test_promote() {
  std::make_shared<Inner>();
}

// (1) Applied remark fires even under evaluate-only.
// EVAL-REMARK: remark: promoted to stack allocation{{.*}}-Rpass=cir-make-shared-stack-promo

// (2) Evaluate-only leaves the IR unchanged: the make_shared call survives and
//     no promoted stack alloca is created.
// EVAL-IR-LABEL: cir.func{{.*}}@_Z12test_promotev
// EVAL-IR: cir.call {{.*}}make_sharedI5InnerJ
// EVAL-IR-NOT: cir.alloca {{.*}}["__make_shared_promoted"]

// (3) The transform run creates the promoted stack alloca (IR is mutated).
// XFORM-IR-LABEL: cir.func{{.*}}@_Z12test_promotev
// XFORM-IR: cir.alloca {{.*}}["__make_shared_promoted"]

// (4) Same applied-counter value in both runs: one promotable make_shared -> 1.
// STATS: {{^ *}}1 cir-make-shared-stack-promo {{.*}}promoted to stack alloca

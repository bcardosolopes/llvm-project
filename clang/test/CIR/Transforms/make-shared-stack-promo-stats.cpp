// Verify that the make-shared-stack-promo (cir-make-shared-stack-promo) pass
// records BOTH an "applied" statistic (NumMSPromoted) and a per-reason
// "rejected" statistic (NumMSRejectedTooLarge) as ALWAYS_ENABLED_STATISTIC
// counters. With -print-stats these surface in the LLVM
// "Statistics Collected" dump; each line is "<count> <debug-type> - <desc>".
//
// This exercises the counter-coverage invariant: a promotable make_shared and
// a rejected (too-large) make_shared each bump exactly one counter.
//
// REQUIRES: asserts
// RUN: %clang -fclangir -O1 -fclangir-make-shared-stack-promo \
// RUN:   -Xclang -print-stats -std=c++17 -emit-cir -S %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s

#include <memory>

// Positive: a non-escaping make_shared<int> whose managed object never leaves
// the frame is promoted to a stack allocation -> bumps NumMSPromoted.
int test_promote() {
  auto p = std::make_shared<int>(42);
  return *p;
}

// Negative: a non-escaping make_shared whose managed object exceeds the
// default max-promotion-size (128 bytes) passes the escape analysis but is
// rejected by the size gate -> bumps NumMSRejectedTooLarge.
struct Big {
  long f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15,
      f16;
};
void test_too_large() {
  auto p = std::make_shared<Big>();
  (void)p;
}

// The applied counter and the too-large reject counter both appear, tagged
// with the pass debug-type. Order in the dump is sorted, so use -DAG.
// CHECK-DAG: cir-make-shared-stack-promo {{.*}} make_shared calls promoted to stack alloca
// CHECK-DAG: cir-make-shared-stack-promo {{.*}} rejected {{.*}} exceeds

// Verify that the dead-moved-from-dtor (cir-dead-moved-from-dtor) and
// make-shared-stack-promo (cir-make-shared-stack-promo) passes route their
// applied remarks through the canonical cir::emitOptimizationRemark helpers,
// so they:
//   * carry the pass name and are filterable by -Rpass=, and
//   * are gated by -fclangir-emit-pass-remarks (no unconditional stderr noise).
// (cir-vector-reserve-opt is covered by vector-reserve-opt-pass-remarks.cpp,
// which uses the minimal std::vector shape its matcher recognizes.)
//
// With the flag on (and -Rpass=<pass>) the applied "firing" remarks surface,
// each tagged with its pass name.
// RUN: %clang -fclangir -O1 \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-dead-moved-from-dtor -Rpass=cir-make-shared-stack-promo \
// RUN:   -std=c++17 -emit-cir -S %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LOUD
//
// Without -fclangir-emit-pass-remarks (and without -Rpass), the applied
// remarks are silently dropped -- no unconditional stderr noise.
// RUN: %clang -fclangir -O1 \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -std=c++17 -emit-cir -S %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=SILENT --allow-empty

#include <memory>
#include <utility>

// cir-make-shared-stack-promo firing site: a non-escaping make_shared whose
// managed object never leaves the frame is promoted to a stack allocation.
int test_make_shared() {
  auto p = std::make_shared<int>(42);
  return *p;
}

struct Widget {
  Widget() {}
  // The pass now PROVES that destroying the moved-from
  // source is a no-op instead of assuming it, so the fixture has to model a
  // real owning type -- the move ctor clears the source and the destructor's
  // one side effect is guarded by that null test. The declaration-only move
  // ctor this file used before is now rejected as DmdtMoveCtorNotVisible.
  Widget(Widget &&o) : data(o.data) { o.data = nullptr; }
  ~Widget() { if (data) delete data; }
  int *data;
};
void consume(Widget w);

// cir-dead-moved-from-dtor firing site: after the move into
// consume(), the source's destructor is dead and eliminated.
void test_dead_moved_dtor() {
  Widget a;
  consume(std::move(a));
}

// LOUD-DAG: remark: promoted to stack allocation{{.*}}-Rpass=cir-make-shared-stack-promo
// LOUD-DAG: remark: {{.*}}eliminated dead moved-from destructor{{.*}}-Rpass=cir-dead-moved-from-dtor

// SILENT-NOT: promoted to stack allocation
// SILENT-NOT: eliminated dead moved-from destructor

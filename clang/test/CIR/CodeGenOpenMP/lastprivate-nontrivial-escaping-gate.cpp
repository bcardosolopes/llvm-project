// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ -std=c++17 \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// The lastprivate copy-back on the last iteration calls the copy-assignment
// operator, which may throw; its unwind edge lands on the original variable's
// destructor cleanup, which predates the outlined region. That cleanup is
// compiler-generated region teardown, not a user exception escaping the region,
// so the escaping-exception gate must not fire on it: the copy-assignment
// keeps its unwind edge instead of calling std::terminate. A negative case
// confirms the gate still fires for a user throwing-call that genuinely escapes
// the region, which calls std::terminate inside the region.

struct W {
  int v;
  W() : v(0) {}
  W(const W &o) : v(o.v) {}
  W &operator=(const W &);
  ~W();
};

// The lastprivate copy-back must NOT be gated.
void lastprivateNonTrivial() {
  W last;
#pragma omp parallel for lastprivate(last) num_threads(4)
  for (int i = 0; i < 10; ++i)
    last.v = i;
}

// CHECK-LABEL: cir.func {{.*}}@_Z21lastprivateNonTrivialv
// CHECK-NOT:     cir.terminate_on_throw
// CHECK:         cir.return

void mayThrow();

// A user call that can throw, inside an outlined region wrapped by an
// out-of-region handler, DOES escape and must still be gated. This guards
// against the copy-back suppression being scoped too broadly.
void escapingCallStillGated() {
  try {
#pragma omp parallel num_threads(4)
    {
      mayThrow();
    }
  } catch (...) {
  }
}

// CHECK-LABEL: cir.func {{.*}}@_Z22escapingCallStillGatedv
// CHECK:         omp.parallel
// CHECK:           cir.call @_Z8mayThrowv() {cir.terminate_on_throw}

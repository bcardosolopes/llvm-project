// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM

// The body of an OpenMP directive that is not outlined (critical, an orphaned
// for, ...) is still a separate region. A throwing call in it whose unwind
// destination -- here the destructor cleanup of a local declared outside the
// region -- lies outside the region used to unwind to a landing pad outside
// the region; the region translation then emitted that landing pad twice into
// one LLVM block ("Terminator found in the middle of a basic block"). Such a
// call now calls std::terminate inside the region, as classic CodeGen does.

struct S {
  S();
  ~S();
};
void mayThrow();

void criticalWithOuterCleanup(int n) {
  S s;
  for (int i = 0; i < n; ++i) {
#pragma omp critical
    { mayThrow(); }
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z24criticalWithOuterCleanupi
// CIR:         omp.critical {
// CIR-NEXT:      cir.call @_Z8mayThrowv() {cir.terminate_on_throw}

// LLVM-LABEL: define dso_local void @_Z24criticalWithOuterCleanupi(
// LLVM:         call void @__kmpc_critical(
// LLVM:         invoke void @_Z8mayThrowv()
// LLVM-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:         call void @__kmpc_end_critical(

void orphanedForWithOuterCleanup(int n) {
  S s;
#pragma omp for
  for (int i = 0; i < n; ++i)
    mayThrow();
}

// CIR-LABEL: cir.func {{.*}}@_Z27orphanedForWithOuterCleanupi
// CIR:         omp.wsloop
// CIR:           cir.call @_Z8mayThrowv() {cir.terminate_on_throw}

// LLVM-LABEL: define dso_local void @_Z27orphanedForWithOuterCleanupi(
// LLVM:         landingpad { ptr, i32 }
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(
// LLVM:         invoke void @_Z8mayThrowv()
// LLVM-NEXT:      to label %{{.*}} unwind label %omp.loop_nest.region{{[0-9]*}}

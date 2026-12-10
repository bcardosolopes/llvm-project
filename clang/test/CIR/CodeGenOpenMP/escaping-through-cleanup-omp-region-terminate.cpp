// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM

// An exception raised inside an OpenMP region escapes the region when its
// unwind chain reaches an EH scope established outside it -- here a C++ try
// wrapping the region -- even when an in-region cleanup (a RAII destructor)
// sits between the throw or call and that outer handler. Such an exception
// calls std::terminate inside the region instead (see
// try-wrapping-omp-region-terminate.cpp). The in-region cleanup does not run
// first, which [except.terminate] permits.

struct G {
  ~G();
};
void mayThrow();

// Throwing call escaping through an in-region RAII cleanup to an outer try.
void callEscapesThroughCleanup() {
  try {
#pragma omp parallel
    {
      G g;
      mayThrow();
    }
  } catch (int) {
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z25callEscapesThroughCleanupv
// CIR:         omp.parallel
// CIR:           cir.call @_Z8mayThrowv() {cir.terminate_on_throw}

// LLVM-LABEL: define internal void @_Z25callEscapesThroughCleanupv..omp_par(
// LLVM:         invoke void @_Z8mayThrowv()
// LLVM-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM-NEXT:    landingpad { ptr, i32 }
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(

// Direct throw escaping through an in-region RAII cleanup to an outer try.
void throwEscapesThroughCleanup() {
  try {
#pragma omp parallel
    {
      G g;
      throw 1;
    }
  } catch (int) {
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z26throwEscapesThroughCleanupv
// CIR:         omp.parallel
// CIR:           cir.throw {{.*}} @_ZTIi {cir.terminate_on_throw}

// LLVM-LABEL: define internal void @_Z26throwEscapesThroughCleanupv..omp_par(
// LLVM:         invoke void @__cxa_throw(
// LLVM-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM-NEXT:    landingpad { ptr, i32 }
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(

// A handler established inside the region catches the exception before it can
// escape, even though an in-region cleanup is also present.
void handledInsideRegionWithCleanup() {
  try {
#pragma omp parallel
    {
      G g;
      try {
        mayThrow();
      } catch (...) {
      }
    }
  } catch (int) {
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z30handledInsideRegionWithCleanupv
// CIR-NOT:     cir.terminate_on_throw
// CIR:         cir.return

// An in-region cleanup with no enclosing handler: the exception unwinds through
// the cleanup, which stays inside the region.
void cleanupNoHandler() {
#pragma omp parallel
  {
    G g;
    throw 1;
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z16cleanupNoHandlerv
// CIR-NOT:     cir.terminate_on_throw
// CIR:         cir.return

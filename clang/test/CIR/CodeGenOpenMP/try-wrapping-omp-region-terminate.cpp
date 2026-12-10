// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM

// An OpenMP structured block may not be left by an exception. A potentially
// throwing call inside an OpenMP region whose unwind destination -- here a C++
// try wrapping the region -- lies outside the region calls std::terminate
// instead, as classic CodeGen's terminate scope around every region body
// (CGOpenMPRegionInfo::EmitBody) does. CIRGen emits it as a plain call marked
// cir.terminate_on_throw, which lowers to an invoke whose terminate landing pad
// stays inside the region, so OpenMPIRBuilder can still outline the region.
// Before this, CIRGen rejected the call as "exception escaping an OpenMP
// region".

void mayThrow();

void tryWrapsParallelFor() {
  try {
#pragma omp parallel for
    for (int i = 0; i < 4; ++i)
      mayThrow();
  } catch (int) {
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z19tryWrapsParallelForv
// CIR:         omp.wsloop
// CIR:           cir.call @_Z8mayThrowv() {cir.terminate_on_throw}

// LLVM-LABEL: define internal void @_Z19tryWrapsParallelForv..omp_par(
// LLVM:         invoke void @_Z8mayThrowv()
// LLVM-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM-NEXT:    landingpad { ptr, i32 }
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(

void tryWrapsParallel() {
  try {
#pragma omp parallel
    { mayThrow(); }
  } catch (int) {
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z16tryWrapsParallelv
// CIR:         omp.parallel
// CIR:           cir.call @_Z8mayThrowv() {cir.terminate_on_throw}

// LLVM-LABEL: define internal void @_Z16tryWrapsParallelv..omp_par(
// LLVM-SAME:    personality ptr @__gxx_personality_v0
// LLVM:         invoke void @_Z8mayThrowv()
// LLVM-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM-NEXT:    landingpad { ptr, i32 }
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(

// A handler established inside the region catches the exception before it
// escapes: the call unwinds to that handler, not to std::terminate.
void handledInsideParallel() {
#pragma omp parallel
  {
    try {
      mayThrow();
    } catch (...) {
    }
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z21handledInsideParallelv
// CIR-NOT:     cir.terminate_on_throw
// CIR:         cir.return

// With no enclosing handler or cleanup the call is a plain call.
void noHandlerInParallel() {
#pragma omp parallel
  { mayThrow(); }
}

// CIR-LABEL: cir.func {{.*}}@_Z19noHandlerInParallelv
// CIR:         cir.call @_Z8mayThrowv() : () -> ()

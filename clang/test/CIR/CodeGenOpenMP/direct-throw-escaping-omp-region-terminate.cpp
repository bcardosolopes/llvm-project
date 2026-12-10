// RUN: %clang_cc1 -fopenmp -fcxx-exceptions -fexceptions -x c++ \
// RUN:   -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR

// A direct C++ throw inside an OpenMP region whose unwind destination -- a
// C++ try wrapping the region -- lies outside the region calls std::terminate
// inside the region: the throw carries no unwind edge and is marked
// cir.terminate_on_throw, which lowers to an invoke of __cxa_throw with a
// terminate landing pad (see escaping-through-cleanup-omp-region-terminate.cpp
// for the LLVM IR). A direct throw reaches CIRGen through emitCXXThrowExpr, not
// emitCall, so it needs its own handling. Only CIR is checked here: a parallel
// for loop body that never falls through (a throw or noreturn call) does not
// yet outline in OpenMPIRBuilder, with or without a handler.

void tryWrapsParallelDirectThrow() {
  try {
#pragma omp parallel
    {
      throw 1;
    }
  } catch (int) {
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z27tryWrapsParallelDirectThrowv
// CIR:         omp.parallel
// CIR:           cir.throw {{.*}} @_ZTIi {cir.terminate_on_throw}

void tryWrapsParallelForDirectThrow() {
  try {
#pragma omp parallel for
    for (int i = 0; i < 4; ++i)
      throw 1;
  } catch (int) {
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z30tryWrapsParallelForDirectThrowv
// CIR:         omp.loop_nest
// CIR:           cir.throw {{.*}} @_ZTIi {cir.terminate_on_throw}

// A direct throw with no enclosing handler is a plain throw.
void directThrowNoHandler() {
#pragma omp parallel
  {
    throw 1;
  }
}

// CIR-LABEL: cir.func {{.*}}@_Z20directThrowNoHandlerv
// CIR-NOT:     cir.terminate_on_throw
// CIR:         cir.return

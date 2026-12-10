// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s -check-prefix=CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s -check-prefix=LLVM
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s -check-prefix=OGCG

// A catch-all handler ends with __cxa_end_catch, which throws when the
// destructor of the caught object throws. That exception must unwind through
// the cleanups that enclose the try statement: here, the destructor of `d`.
// The handler's own end-catch cleanup must not run again.

struct D {
  D();
  ~D();
};
void thrower();
void sink();

void handlerReturns() {
  D d;
  try {
    thrower();
  } catch (...) {
    return;
  }
  sink();
}

// CIR-LABEL: cir.func {{.*}} @_Z14handlerReturnsv()
// CIR:         %[[D:.*]] = cir.alloca !rec_D, !cir.ptr<!rec_D>, ["d", init]
// CIR:         cir.try {
// CIR:         } catch all {
// CIR:           cir.catch_param
// CIR-NEXT:      cir.call exception @__cxa_end_catch() {cir.end_catch_call} : () -> () cleanup {
// CIR-NEXT:        cir.call @_ZN1DD1Ev(%[[D]]) nothrow
// CIR-NEXT:        cir.yield
// CIR-NEXT:      }
// CIR-NEXT:      cir.call @_ZN1DD1Ev(%[[D]]) nothrow
// CIR-NEXT:      cir.return

// LLVM-LABEL: define dso_local void @_Z14handlerReturnsv()
// LLVM:         %[[D:.*]] = alloca %struct.D
// LLVM:         call ptr @__cxa_begin_catch
// LLVM-NEXT:    invoke void @__cxa_end_catch()
// LLVM-NEXT:            to label %[[RET:.*]] unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM-NEXT:    landingpad { ptr, i32 }
// LLVM-NEXT:            cleanup
// LLVM-NOT:     __cxa_end_catch
// LLVM:         call void @_ZN1DD1Ev(ptr {{.*}} %[[D]])
// LLVM-NOT:     __cxa_end_catch
// LLVM:         resume { ptr, i32 }
// LLVM:       [[RET]]:
// LLVM-NEXT:    call void @_ZN1DD1Ev(ptr {{.*}} %[[D]])
// LLVM-NEXT:    ret void

// OGCG-LABEL: define dso_local void @_Z14handlerReturnsv()
// OGCG:         call ptr @__cxa_begin_catch
// OGCG:         invoke void @__cxa_end_catch()
// OGCG-NEXT:            to label %{{.*}} unwind label %[[LPAD:.*]]
// OGCG:       [[LPAD]]:
// OGCG-NEXT:    landingpad { ptr, i32 }
// OGCG-NEXT:            cleanup
// OGCG-NOT:     __cxa_end_catch
// OGCG:         call void @_ZN1DD1Ev(ptr {{.*}} %d)
// OGCG:         br label %eh.resume

void inLoop(int n) {
  for (int i = 0; i < n; ++i) {
    D d;
    try {
      thrower();
    } catch (...) {
    }
    sink();
  }
}

// CIR-LABEL: cir.func {{.*}} @_Z6inLoopi(
// CIR:         %[[D:.*]] = cir.alloca !rec_D, !cir.ptr<!rec_D>, ["d", init]
// CIR:         } catch all {
// CIR:           cir.catch_param
// CIR-NEXT:      cir.call exception @__cxa_end_catch() {cir.end_catch_call} : () -> () cleanup {
// CIR-NEXT:        cir.call @_ZN1DD1Ev(%[[D]]) nothrow
// CIR-NEXT:        cir.yield
// CIR-NEXT:      }
// CIR-NEXT:      cir.yield

// LLVM-LABEL: define dso_local void @_Z6inLoopi(
// LLVM:         %[[D:.*]] = alloca %struct.D
// LLVM:         call ptr @__cxa_begin_catch
// LLVM-NEXT:    invoke void @__cxa_end_catch()
// LLVM-NEXT:            to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM-NEXT:    landingpad { ptr, i32 }
// LLVM-NEXT:            cleanup
// LLVM-NOT:     __cxa_end_catch
// LLVM:         call void @_ZN1DD1Ev(ptr {{.*}} %[[D]])
// LLVM-NOT:     __cxa_end_catch
// LLVM:         resume { ptr, i32 }

// OGCG-LABEL: define dso_local void @_Z6inLoopi(
// OGCG:         call ptr @__cxa_begin_catch
// OGCG:         invoke void @__cxa_end_catch()
// OGCG-NEXT:            to label %{{.*}} unwind label %[[LPAD:.*]]
// OGCG:       [[LPAD]]:
// OGCG-NEXT:    landingpad { ptr, i32 }
// OGCG-NEXT:            cleanup
// OGCG-NOT:     __cxa_end_catch
// OGCG:         call void @_ZN1DD1Ev(ptr {{.*}} %d)
// OGCG:         br label %eh.resume

// With -fassume-nothrow-exception-dtor, as in the Android builds,
// __cxa_end_catch cannot throw and stays a plain call.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -fassume-nothrow-exception-dtor -emit-cir %s -o %t-nothrow.cir
// RUN: FileCheck --input-file=%t-nothrow.cir %s -check-prefix=NOTHROW
// NOTHROW-NOT: cir.end_catch_call
// NOTHROW:     cir.catch_param end {cir.end_catch_nothrow}
// NOTHROW-NOT: cir.end_catch_call

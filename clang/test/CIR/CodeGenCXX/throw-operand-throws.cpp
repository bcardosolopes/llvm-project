// When the constructor of a thrown object throws, the landing pad frees the
// exception object and then continues into the cleanup that destroys the
// enclosing local, which runs once. The synthetic cir.try around the throw
// destroys the local in its handler, so the cleanup scope of the exception
// object inside that try must not destroy it too.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -std=c++17 -fclangir -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -std=c++17 -emit-llvm %s -o %t-ogcg.ll
// RUN: FileCheck --check-prefix=OGCG --input-file=%t-ogcg.ll %s

struct O {
  O();
  ~O();
  void *get() const;
};
struct Err {
  Err(const char *);
  Err(const Err &);
  ~Err();
};
bool c();

bool f() {
  O o;
  if (c())
    throw Err("x");
  return o.get() != nullptr;
}

// CIR-LABEL: cir.func {{.*}}@_Z1fv()
// CIR:         %[[O:.*]] = cir.alloca !rec_O, !cir.ptr<!rec_O>, ["o", init]
// CIR:         %[[EXN:.*]] = cir.alloc.exception 1 -> !cir.ptr<!rec_Err>
// CIR:         cir.cleanup.scope {
// CIR-NEXT:      cir.call exception @_ZN3ErrC1EPKc(%[[EXN]],
// CIR-NEXT:      cir.yield
// CIR-NEXT:    } cleanup {
// CIR-NEXT:      %[[P:.*]] = cir.cast bitcast %[[EXN]]
// CIR-NEXT:      cir.call @__cxa_free_exception(%[[P]])
// CIR-NEXT:      cir.yield
// CIR-NEXT:    }
// CIR-NEXT:    cir.throw %[[EXN]]
// CIR:       } unwind {
// CIR-NEXT:    cir.call @_ZN1OD1Ev(%[[O]])
// CIR-NEXT:    cir.resume

// Both code generators free the exception object and then branch to the one
// block that destroys `o`.

// LLVM-LABEL: define {{.*}}@_Z1fv()
// LLVM:         %[[EXN:.*]] = call ptr @__cxa_allocate_exception(
// LLVM-NEXT:    invoke void @_ZN3ErrC1EPKc(ptr {{.*}}%[[EXN]],
// LLVM-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM:         call void @__cxa_free_exception(ptr %[[EXN]])
// LLVM-NEXT:    br label %[[EHCLEANUP:.*]]
// LLVM:       [[EHCLEANUP]]:
// LLVM:         call void @_ZN1OD1Ev(
// LLVM-NOT:     call void @_ZN1OD1Ev(
// LLVM:         resume

// OGCG-LABEL: define {{.*}}@_Z1fv()
// OGCG:         %[[EXN:.*]] = call ptr @__cxa_allocate_exception(
// OGCG-NEXT:    invoke void @_ZN3ErrC1EPKc(ptr {{.*}}%[[EXN]],
// OGCG-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// OGCG:       [[LPAD]]:
// OGCG:         call void @__cxa_free_exception(ptr %[[EXN]])
// OGCG-NEXT:    br label %[[EHCLEANUP:.*]]
// OGCG:       [[EHCLEANUP]]:
// OGCG-NEXT:    call void @_ZN1OD1Ev(
// OGCG-NOT:     call void @_ZN1OD1Ev(
// OGCG:         resume

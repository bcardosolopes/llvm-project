// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM

// On a normal path or an exit, a C++ cleanup function that can throw unwinds
// as any other call does, as in classic CodeGen: the objects around it are
// destroyed, and in a noexcept function the program terminates. A nothrow
// cleanup function and an extern "C" one keep a plain call.

struct D { ~D(); };
void cf(int *);
void cf_nothrow(int *) noexcept;
extern "C" void c_cf(int *);

int fall() {
  D d;
  { int c __attribute__((cleanup(cf))) = 1; }
  return 0;
}

// CIR-LABEL: cir.func {{.*}}@_Z4fallv(
// CIR:         cir.call exception @_Z2cfPi({{.*}}) {cir.cleanup_attr_early_exit} : (!cir.ptr<!s32i>) -> () cleanup {
// CIR-NEXT:      cir.call @_ZN1DD1Ev(

// LLVM-LABEL: define {{.*}}@_Z4fallv(
// LLVM:         invoke void @_Z2cfPi(
// LLVM-NEXT:      to label %{{.*}} unwind label %[[LPAD:.*]]
// LLVM:       [[LPAD]]:
// LLVM-NEXT:    landingpad
// LLVM-NEXT:      cleanup
// LLVM:         call void @_ZN1DD1Ev(

int ret(int k) {
  D d;
  {
    int c __attribute__((cleanup(cf))) = 1;
    if (k == 0)
      return 1;
  }
  return 0;
}

// The exit clears the flag of the cleanup it runs, so a throw from cf does
// not run cf again.
// CIR-LABEL: cir.func {{.*}}@_Z3reti(
// CIR:         %[[CF:.*]] = cir.alloca !cir.bool, {{.*}}["cleanup.cond"]
// CIR:         cir.cleanup.scope {
// CIR:           cir.store {{.*}}, %[[CF]]
// CIR-NEXT:      cir.call exception @_Z2cfPi(
// CIR:         } cleanup {
// CIR:           %[[L:.*]] = cir.load {{.*}}%[[CF]]
// CIR-NEXT:      cir.if %[[L]] {
// CIR-NEXT:        cir.call @_Z2cfPi({{.*}}) {cir.cleanup_attr_early_exit, cir.terminate_on_throw}

int nx(int k) noexcept {
  int c __attribute__((cleanup(cf))) = 1;
  if (k == 0)
    return 1;
  return 0;
}

// LLVM-LABEL: define {{.*}}@_Z2nxi(
// LLVM:         invoke void @_Z2cfPi(
// LLVM-NEXT:      to label %{{.*}} unwind label %[[TERM:.*]]
// LLVM:       [[TERM]]:
// LLVM-NEXT:    landingpad
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(

int plain() {
  D d;
  { int c __attribute__((cleanup(cf_nothrow))) = 1; }
  { int c __attribute__((cleanup(c_cf))) = 1; }
  return 0;
}

// CIR-LABEL: cir.func {{.*}}@_Z5plainv(
// CIR:         cir.call @_Z10cf_nothrowPi({{.*}}) {cir.cleanup_attr_early_exit} :
// CIR:         cir.call @c_cf({{.*}}) {cir.cleanup_attr_early_exit} :

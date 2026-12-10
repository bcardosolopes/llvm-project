// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-llvm %s -o %t-og.ll
// RUN: FileCheck --input-file=%t-og.ll %s --check-prefix=LLVM

// A cleanup function that throws while the cleanup runs for an exception
// terminates, as classic CodeGen's terminate scope makes it: its call in the
// EH cleanup carries cir.terminate_on_throw, unless it cannot throw or is
// declared extern "C", a static one in an extern "C" block included.

void fn(int *);
void fn_nothrow(int *) noexcept;
extern "C" void c_fn(int *);
extern "C" {
static inline void c_static_fn(int *) {}
}
static void cxx_static_fn(int *);
void may();

int may_throw() {
  int x __attribute__((cleanup(fn))) = 1;
  may();
  return 0;
}

// CIR-LABEL: cir.func {{.*}}@_Z9may_throwv(
// CIR:         cir.call exception @_Z3mayv() : () -> () cleanup {
// CIR-NEXT:      cir.call @_Z2fnPi({{.*}}) {{{.*}}cir.terminate_on_throw}
// CIR:         cir.call @_Z2fnPi({{.*}}) {cir.cleanup_attr_early_exit} :

// LLVM-LABEL: define {{.*}}@_Z9may_throwv(
// LLVM:         landingpad
// LLVM:         invoke void @_Z2fnPi(
// LLVM-NEXT:      to label %{{.*}} unwind label %[[TERM:.*]]
// LLVM:       [[TERM]]:
// LLVM-NEXT:    landingpad
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(

int cannot_throw() {
  int x __attribute__((cleanup(fn_nothrow))) = 1;
  may();
  return 0;
}

// CIR-LABEL: cir.func {{.*}}@_Z12cannot_throwv(
// CIR:         cir.call exception @_Z3mayv() : () -> () cleanup {
// CIR-NEXT:      cir.call @_Z10fn_nothrowPi({{.*}}) {cir.cleanup_attr_early_exit} :

int c_linkage() {
  int x __attribute__((cleanup(c_fn))) = 1;
  may();
  return 0;
}

// CIR-LABEL: cir.func {{.*}}@_Z9c_linkagev(
// CIR:         cir.call exception @_Z3mayv() : () -> () cleanup {
// CIR-NEXT:      cir.call @c_fn({{.*}}) {cir.cleanup_attr_early_exit} :

int c_static() {
  int x __attribute__((cleanup(c_static_fn))) = 1;
  may();
  return 0;
}

// CIR-LABEL: cir.func {{.*}}@_Z8c_staticv(
// CIR:         cir.call exception @_Z3mayv() : () -> () cleanup {
// CIR-NEXT:      cir.call @_ZL11c_static_fnPi({{.*}}) {cir.cleanup_attr_early_exit} :

int cxx_static() {
  int x __attribute__((cleanup(cxx_static_fn))) = 1;
  may();
  return 0;
}

// CIR-LABEL: cir.func {{.*}}@_Z10cxx_staticv(
// CIR:         cir.call exception @_Z3mayv() : () -> () cleanup {
// CIR-NEXT:      cir.call @_ZL13cxx_static_fnPi({{.*}}) {{{.*}}cir.terminate_on_throw}

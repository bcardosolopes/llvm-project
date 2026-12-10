// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -std=c++20 -O2 \
// RUN:   -fclangir -emit-cir -clangir-disable-passes %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: not grep tls_init %t.cir

// CIRGen reaches an `extern thread_local` that is not `constinit` only
// through its wrapper (`_ZTW`), which calls the `extern_weak` `_ZTH` of the
// variable itself when that is defined. So no access to the declaration
// outside the wrapper runs an initializer, and no access to a declaration
// is marked `tls_init`: before LoweringPrepare, a pass may take every
// unmarked `cir.get_global` as free. A `constinit` declaration with a trivial
// destructor has no initializer to run and is read directly; one with a
// non-trivial destructor goes through its wrapper too, which registers the
// destructor.

struct A {
  int v;
  A();
};
extern thread_local A ea;
extern thread_local int ei;
extern thread_local constinit int ec;
struct D {
  int v = 1;
  ~D();
};
extern thread_local constinit D ecd;

// CHECK-LABEL: cir.func {{.*}}@_ZTW2ea()
// CHECK:         cir.get_global @_ZTH2ea
// CHECK:         cir.call @_ZTH2ea()
// CHECK:         cir.get_global thread_local @ea
// CHECK-LABEL: cir.func {{.*}}@_Z2rav()
// CHECK-NOT:     cir.get_global thread_local @ea
// CHECK:         cir.call @_ZTW2ea()
// CHECK-NOT:     cir.get_global thread_local @ea
// CHECK:         cir.return
int ra() { return ea.v; }

// CHECK-LABEL: cir.func {{.*}}@_ZTW2ei()
// CHECK:         cir.call @_ZTH2ei()
// CHECK:         cir.get_global thread_local @ei
// CHECK-LABEL: cir.func {{.*}}@_Z2riv()
// CHECK-NOT:     cir.get_global thread_local @ei
// CHECK:         cir.call @_ZTW2ei()
// CHECK-NOT:     cir.get_global thread_local @ei
// CHECK:         cir.return
int ri() { return ei; }

// CHECK-LABEL: cir.func {{.*}}@_Z2rcv()
// CHECK-NOT:     cir.call @_ZTW
// CHECK:         cir.get_global thread_local @ec
// CHECK:         cir.return
int rc() { return ec; }

// CHECK-LABEL: cir.func {{.*}}@_ZTW3ecd()
// CHECK:         cir.call @_ZTH3ecd()
// CHECK:         cir.get_global thread_local @ecd
// CHECK-LABEL: cir.func {{.*}}@_Z3rcdv()
// CHECK-NOT:     cir.get_global thread_local @ecd
// CHECK:         cir.call @_ZTW3ecd()
// CHECK-NOT:     cir.get_global thread_local @ecd
// CHECK:         cir.return
int rcd() { return ecd.v; }

// CHECK-NOT: @_ZTW2ec(

// An ordered, atomic or volatile access between a copy and its destructor
// lets another thread synchronize with the window, read the count, which is
// one lower without the copy, or release the source's owner. Even when no
// other code can reach the source, cir-refcount-opt keeps the copy, whether
// the access is in the window or in a callee the window reaches.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

using webrtc::scoped_refptr;
int flag, ack;

// CHECK-LABEL: cir.func {{.*}}@_Z9handshakev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int handshake() {
  scoped_refptr<Obj> src(new Obj(1));
  scoped_refptr<Obj> c = src;
  __atomic_store_n(&flag, 1, __ATOMIC_RELEASE);
  while (__atomic_load_n(&ack, __ATOMIC_ACQUIRE) != 2) {
  }
  return c->v;
}

static int waitForAck() { return __atomic_load_n(&ack, __ATOMIC_ACQUIRE); }

// CHECK-LABEL: cir.func {{.*}}@_Z15handshakeInCallv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int handshakeInCall() {
  scoped_refptr<Obj> src(new Obj(2));
  scoped_refptr<Obj> c = src;
  int r = waitForAck();
  return c->v + r;
}

// Positive control: no such access, and the copy goes away.
// CHECK-LABEL: cir.func {{.*}}@_Z8noAccessv(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int noAccess() {
  scoped_refptr<Obj> src(new Obj(3));
  scoped_refptr<Obj> c = src;
  return c->v;
}

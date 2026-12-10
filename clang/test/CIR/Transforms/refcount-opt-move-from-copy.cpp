// A move from the copy hands the copy's owner to the move's destination.
// Redirecting the move to the source would let it take the source's owner:
// the source would be empty after it, and the object would die with the
// destination, possibly before the source's destructor while a raw pointer
// into it is still used. cir-refcount-opt never redirects such a move. When
// the destination is only read, the copy borrows its source instead: it
// becomes a bitwise copy, the move moves the borrowed pointer, and neither
// the copy nor the destination is destroyed, so the source keeps its owner
// and the object lives as long as it did.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

using webrtc::scoped_refptr;
scoped_refptr<Obj> make(int);
int seen;

// The source is read after the move.
// CHECK-LABEL: cir.func {{.*}}@_Z15readAfterMovingv(
// CHECK-NOT: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1EOS2_(
// CHECK-NOT: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int readAfterMoving() {
  scoped_refptr<Obj> src = make(42);
  {
    scoped_refptr<Obj> c = src;
    scoped_refptr<Obj> d = std::move(c);
    seen = d->v;
  }
  return src ? src->v : -1;
}

// Nothing reads the source after the move, but a raw pointer into the object
// is used after the destination is gone.
// The source's destructor still runs after the read through the raw pointer.
// CHECK-LABEL: cir.func {{.*}}@_Z21rawPointerAfterMovingv(
// CHECK: %[[SRC:.*]] = cir.alloca {{.*}}["src", init]
// CHECK-NOT: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1EOS2_(
// CHECK-NOT: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjED1Ev(
// CHECK: cir.get_member {{.*}}{name = "v"}
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjED1Ev(%[[SRC]])
// CHECK: cir.return
int rawPointerAfterMoving() {
  scoped_refptr<Obj> src = make(7);
  Obj *raw = src.get();
  {
    scoped_refptr<Obj> c = src;
    scoped_refptr<Obj> d = std::move(c);
  }
  return raw->v;
}

// Nothing reads the source or the object after the move.
// CHECK-LABEL: cir.func {{.*}}@_Z15deadAfterMovingv(
// CHECK-NOT: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1EOS2_(
// CHECK: cir.return
int deadAfterMoving() {
  scoped_refptr<Obj> src = make(43);
  scoped_refptr<Obj> c = src;
  scoped_refptr<Obj> d = std::move(c);
  return d->v;
}

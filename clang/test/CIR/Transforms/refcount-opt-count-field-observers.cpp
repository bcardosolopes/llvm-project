// Without the copy, the object has one owner fewer between the copy and its
// destructor. cir-refcount-opt keeps the copy when code there reads the
// field the object's count updates write, through any member function or
// directly, not only through members with an observer's name. Reading
// another field does not keep it.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

using webrtc::scoped_refptr;

struct Buf {
  void AddRef() const { ++rc; }
  void Release() const {
    if (--rc == 0)
      delete this;
  }
  bool IsShared() const { return rc > 1; }
  mutable int rc = 0;
  int v = 7;
};

// CHECK-LABEL: cir.func {{.*}}@_Z8isSharedv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3BufEC1ERKS2_(
// CHECK: cir.return
int isShared() {
  scoped_refptr<Buf> src(new Buf);
  scoped_refptr<Buf> c = src;
  return c->IsShared();
}

// CHECK-LABEL: cir.func {{.*}}@_Z9readCountv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3BufEC1ERKS2_(
// CHECK: cir.return
int readCount() {
  scoped_refptr<Buf> src(new Buf);
  scoped_refptr<Buf> c = src;
  return c->rc;
}

// A member with no observer's name that reads WebRTC's count.
// CHECK-LABEL: cir.func {{.*}}@_Z9exclusivev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI7CountedEC1ERKS2_(
// CHECK: cir.return
bool exclusive() {
  scoped_refptr<Counted> src(new Counted);
  scoped_refptr<Counted> c = src;
  return c->Exclusive();
}

// Reading another field does not keep the copy, for a class whose count
// nothing outside its count updates reads. Buf's count is read above, so
// even this read keeps Buf's copy; see refcount-opt-count-exposed.cpp.
// CHECK-LABEL: cir.func {{.*}}@_Z9readValuev(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int readValue() {
  scoped_refptr<Obj> src(new Obj(7));
  scoped_refptr<Obj> c = src;
  return c->v;
}

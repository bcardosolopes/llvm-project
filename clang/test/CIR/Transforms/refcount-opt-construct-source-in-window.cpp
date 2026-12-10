// A constructor on the source between the copy and its destructor, such as
// a placement new, replaces what the source holds; reads redirected from the
// copy to the source would see the new object. cir-refcount-opt counts such
// a construction as a write and keeps the copy. The source's initial
// construction, before the copy, is not a write.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

void *operator new(decltype(sizeof(0)), void *p) noexcept;

using webrtc::scoped_refptr;
scoped_refptr<Obj> make(int);

// CHECK-LABEL: cir.func {{.*}}@_Z15placementInSpanv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int placementInSpan() {
  scoped_refptr<Obj> src = make(1);
  int r;
  {
    scoped_refptr<Obj> c = src;
    new (&src) scoped_refptr<Obj>(new Obj(2));
    r = c->v;
  }
  return r;
}

// The source is constructed before the copy, so the copy goes away.
// CHECK-LABEL: cir.func {{.*}}@_Z17constructedBeforev(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int constructedBefore() {
  scoped_refptr<Obj> src(new Obj(3));
  scoped_refptr<Obj> c = src;
  return c->v;
}

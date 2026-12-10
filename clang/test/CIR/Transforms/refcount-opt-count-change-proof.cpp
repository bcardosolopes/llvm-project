// Removing a copy and its destructor drops one increment and one decrement
// of the count. cir-refcount-opt removes the pair only when the bodies show
// that the increment and the decrement change the count and nothing else.
// A decrement may do anything once the count reaches zero, which cannot
// happen while the source holds an owner.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

using webrtc::scoped_refptr;

// The count updates also count calls.
int calls;
struct Logged {
  void AddRef() const {
    ++calls;
    ++n;
  }
  void Release() const {
    ++calls;
    if (--n == 0)
      delete this;
  }
  mutable int n = 0;
  int v = 5;
};

// CHECK-LABEL: cir.func {{.*}}@_Z10loggedReadv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI6LoggedEC1ERKS2_(
// CHECK: cir.return
int loggedRead() {
  scoped_refptr<Logged> src(new Logged);
  scoped_refptr<Logged> c = src;
  return c->v;
}

// A decrement that does something before the count reaches zero.
int lastButOne;
struct Noted {
  void AddRef() const { ++n; }
  void Release() const {
    if (--n == 1)
      ++lastButOne;
    if (n == 0)
      delete this;
  }
  mutable int n = 0;
  int v = 6;
};

// CHECK-LABEL: cir.func {{.*}}@_Z9notedReadv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI5NotedEC1ERKS2_(
// CHECK: cir.return
int notedRead() {
  scoped_refptr<Noted> src(new Noted);
  scoped_refptr<Noted> c = src;
  return c->v;
}

// A virtual count update: the pass cannot read the body that runs.
struct Iface {
  virtual void AddRef() const = 0;
  virtual void Release() const = 0;
  int v = 7;
};
// CHECK-LABEL: cir.func {{.*}}@_Z11virtualReadP5Iface(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI5IfaceEC1ERKS2_(
// CHECK: cir.return
int virtualRead(Iface *p) {
  scoped_refptr<Iface> src(p);
  scoped_refptr<Iface> c = src;
  return c->v;
}

// WebRTC's RefCounter is taken by its name: its DecRef status is
// kDroppedLastRef only when it dropped the last owner.
// CHECK-LABEL: cir.func {{.*}}@_Z11countedReadv(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI7CountedEC1ERKS2_(
// CHECK: cir.return
int countedRead() {
  scoped_refptr<Counted> src(new Counted);
  scoped_refptr<Counted> c = src;
  return c->v;
}

// Positive control: the count updates only change the count.
// CHECK-LABEL: cir.func {{.*}}@_Z9plainReadv(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int plainRead() {
  scoped_refptr<Obj> src(new Obj(8));
  scoped_refptr<Obj> c = src;
  return c->v;
}

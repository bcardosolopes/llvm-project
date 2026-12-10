// When the source of a copy is a member of a union, a store to another
// member of the union ends the source's lifetime in the window, and reads
// redirected from the copy to the source would see what the store wrote.
// cir-refcount-opt counts a store into the local that holds the source as a
// write and keeps the copy.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

void *operator new(decltype(sizeof(0)), void *p) noexcept;

using webrtc::scoped_refptr;

union U {
  scoped_refptr<Obj> rp;
  Obj *raw;
  U() {}
  ~U() {}
};

// CHECK-LABEL: cir.func {{.*}}@_Z11otherMemberv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int otherMember() {
  U u;
  new (&u.rp) scoped_refptr<Obj>(new Obj(19));
  int r;
  {
    scoped_refptr<Obj> c = u.rp;
    u.raw = nullptr;
    r = c ? c->v : -1;
  }
  return r;
}

// Positive control: the store goes to another local, and the copy goes
// away.
// CHECK-LABEL: cir.func {{.*}}@_Z10otherLocalv(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int otherLocal() {
  U u;
  Obj *other;
  new (&u.rp) scoped_refptr<Obj>(new Obj(20));
  int r;
  {
    scoped_refptr<Obj> c = u.rp;
    other = nullptr;
    r = c ? c->v : -1;
  }
  return r + (other ? 1 : 0);
}

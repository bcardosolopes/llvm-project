// The window check sees reads of an object's count field in the window and
// in the callees it reaches. A pointer to the field taken anywhere else, a
// pointer to data member, or a copy of the object's bytes can read it in the
// window without a visible access, so cir-refcount-opt keeps every copy of a
// class whose count is exposed that way anywhere in the module. So does a
// pointer to the class cast to an integer or another pointer type
// (`reinterpret_cast`, `void *`, a pointer to such a pointer), held in a
// union, or passed to inline assembly: each can read the count's bytes with
// another type. The class's own constructor initializing the count does not
// expose it, and neither does its deleting destructor passing `this` to
// `operator delete`.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

using webrtc::scoped_refptr;

#define COUNTED(NAME)                                                          \
  struct NAME {                                                                \
    void AddRef() const { ++n; }                                               \
    void Release() const {                                                     \
      if (--n == 0)                                                            \
        delete this;                                                           \
    }                                                                          \
    mutable int n = 0;                                                         \
    int v = 1;                                                                 \
  };
COUNTED(ByMemberPointer)
COUNTED(ByBytes)
COUNTED(ByAddress)
COUNTED(ByCast)
COUNTED(ByVoid)
COUNTED(ByPointerPun)
COUNTED(ByUnion)
COUNTED(ByAsm)

int peek(const ByMemberPointer &o) {
  int ByMemberPointer::*count = &ByMemberPointer::n;
  return o.*count;
}
int peek(const ByBytes &o) {
  ByBytes copy;
  __builtin_memcpy(&copy, &o, sizeof(o));
  return copy.n;
}
int *counter;
void remember(ByAddress &o) { counter = &o.n; }
int peek(ByCast *o) { return *reinterpret_cast<int *>(o); }
void *identity(void *p) { return p; }
int peek(ByVoid *o) { return *static_cast<int *>(identity(o)); }
int peek(ByPointerPun *o) { return **reinterpret_cast<int **>(&o); }
int peek(ByUnion *o) {
  union {
    ByUnion *object;
    int *count;
  } pun;
  pun.object = o;
  return *pun.count;
}
int peek(ByAsm *o) {
  int r;
  asm volatile("ldr %w0, [%1]" : "=r"(r) : "r"(o) : "memory");
  return r;
}

#define CAST_USE(NAME, FN)                                                     \
  int FN() {                                                                   \
    scoped_refptr<NAME> src(new NAME);                                         \
    scoped_refptr<NAME> c = src;                                               \
    return peek(c.get());                                                      \
  }
// CHECK-LABEL: cir.func {{.*}}@_Z7castUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI6ByCastEC1ERKS2_(
// CHECK: cir.return
CAST_USE(ByCast, castUse)
// CHECK-LABEL: cir.func {{.*}}@_Z7voidUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI6ByVoidEC1ERKS2_(
// CHECK: cir.return
CAST_USE(ByVoid, voidUse)
// CHECK-LABEL: cir.func {{.*}}@_Z13pointerPunUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI12ByPointerPunEC1ERKS2_(
// CHECK: cir.return
CAST_USE(ByPointerPun, pointerPunUse)
// CHECK-LABEL: cir.func {{.*}}@_Z8unionUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI7ByUnionEC1ERKS2_(
// CHECK: cir.return
CAST_USE(ByUnion, unionUse)
// CHECK-LABEL: cir.func {{.*}}@_Z6asmUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI5ByAsmEC1ERKS2_(
// CHECK: cir.return
CAST_USE(ByAsm, asmUse)

// CHECK-LABEL: cir.func {{.*}}@_Z16memberPointerUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI15ByMemberPointerEC1ERKS2_(
// CHECK: cir.return
int memberPointerUse() {
  scoped_refptr<ByMemberPointer> src(new ByMemberPointer);
  scoped_refptr<ByMemberPointer> c = src;
  return peek(*c.get());
}

// CHECK-LABEL: cir.func {{.*}}@_Z8bytesUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI7ByBytesEC1ERKS2_(
// CHECK: cir.return
int bytesUse() {
  scoped_refptr<ByBytes> src(new ByBytes);
  scoped_refptr<ByBytes> c = src;
  return c->v;
}

// The address is taken before the copy; the window only reads through it.
// CHECK-LABEL: cir.func {{.*}}@_Z10addressUsev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI9ByAddressEC1ERKS2_(
// CHECK: cir.return
int addressUse() {
  scoped_refptr<ByAddress> src(new ByAddress);
  remember(*src.get());
  scoped_refptr<ByAddress> c = src;
  return *counter;
}

// Positive control: Obj's count is only initialized and updated.
// CHECK-LABEL: cir.func {{.*}}@_Z6objUsev(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int objUse() {
  scoped_refptr<Obj> src(new Obj(3));
  scoped_refptr<Obj> c = src;
  return c->v;
}

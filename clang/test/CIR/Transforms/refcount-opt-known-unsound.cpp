// cir-refcount-opt is known to be unsound. Each function below reads the
// count of an object in the window through a route that has no visible count
// access, no cast of a pointer to the class and no byte copy of the object,
// so the pass still removes the copy that the read needs (the joint audit's
// last round). Every case should keep its copy; the test is
// expected to fail until all four do. The pass is left out of every build
// mode: the owner-observer cases below must be fixed before turning it on.
//
// XFAIL: *
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

using webrtc::scoped_refptr;
typedef unsigned long uintptr_t;
void *operator new(decltype(sizeof(0)), void *p) noexcept;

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

// The object lives in a byte buffer; the count is read through the buffer.
struct InBuffer {
  void AddRef() const { ++n; }
  void Release() const { --n; }
  mutable int n = 0;
  int v = 1;
};
alignas(InBuffer) unsigned char buffer[sizeof(InBuffer)];
// CHECK-LABEL: cir.func {{.*}}@_Z8inBufferv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI8InBufferEC1ERKS2_(
// CHECK: cir.return
int inBuffer() {
  scoped_refptr<InBuffer> src(new (buffer) InBuffer);
  scoped_refptr<InBuffer> c = src;
  int r;
  __builtin_memcpy(&r, buffer, sizeof r);
  return r;
}

// A pointer to another member, stepped back to the count.
COUNTED(StepBack)
// CHECK-LABEL: cir.func {{.*}}@_Z8stepBackv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI8StepBackEC1ERKS2_(
// CHECK: cir.return
int stepBack() {
  scoped_refptr<StepBack> src(new StepBack);
  scoped_refptr<StepBack> c = src;
  return (&c->v)[-1];
}

// A base subobject that holds no count, stepped back to the one that does.
struct Count {
  void AddRef() const { ++n; }
  mutable int n = 0;
};
struct Other {
  int w = 9;
};
struct TwoBases : Count, Other {
  void Release() const {
    if (--n == 0)
      delete this;
  }
};
// CHECK-LABEL: cir.func {{.*}}@_Z12otherBaseBackv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI8TwoBasesEC1ERKS2_(
// CHECK: cir.return
int otherBaseBack() {
  scoped_refptr<TwoBases> src(new TwoBases);
  scoped_refptr<TwoBases> c = src;
  return reinterpret_cast<int *>(static_cast<Other *>(c.get()))[-1];
}

// The address held as an integer by code in another unit.
COUNTED(Handle)
uintptr_t toHandle(Handle *);
// CHECK-LABEL: cir.func {{.*}}@_Z9intHandlev(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI6HandleEC1ERKS2_(
// CHECK: cir.return
int intHandle() {
  scoped_refptr<Handle> src(new Handle);
  uintptr_t h = toHandle(src.get());
  scoped_refptr<Handle> c = src;
  return *reinterpret_cast<int *>(h);
}

// A longjmp back to a setjmp, or a second return from vfork, runs the code
// after the call again, and no ordering cir-refcount-opt uses accounts for
// that. The pass leaves every copy alone in a function that calls a function
// that can return twice.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.x86.cir
// RUN: FileCheck --input-file=%t.x86.cir %s --check-prefixes=CHECK,X86

#include "refcount-opt-intrusive.h"

using webrtc::scoped_refptr;
typedef long jmp_buf[32];
extern "C" int setjmp(jmp_buf) __attribute__((returns_twice));
struct ucontext;
extern "C" int swapcontext(ucontext *, const ucontext *);
jmp_buf env;
void *builtinEnv[5];
ucontext *ctx1, *ctx2;

// CHECK-LABEL: cir.func {{.*}}@_Z10withSetjmpv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int withSetjmp() {
  scoped_refptr<Obj> src(new Obj(1));
  if (setjmp(env))
    return -1;
  scoped_refptr<Obj> c = src;
  return c->v;
}

// `swapcontext` by its name: it can return into a context that
// `getcontext` saved. `__builtin_setjmp`, which AArch64 does not offer, is
// checked on x86-64.
// CHECK-LABEL: cir.func {{.*}}@_Z15withSwapcontextv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int withSwapcontext() {
  scoped_refptr<Obj> src(new Obj(1));
  swapcontext(ctx1, ctx2);
  scoped_refptr<Obj> c = src;
  return c->v;
}

// Positive control: the same function without setjmp loses its copy.
// CHECK-LABEL: cir.func {{.*}}@_Z13withoutSetjmpv(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int withoutSetjmp() {
  scoped_refptr<Obj> src(new Obj(1));
  scoped_refptr<Obj> c = src;
  return c->v;
}

#ifdef __x86_64__
// X86-LABEL: cir.func {{.*}}@_Z17withBuiltinSetjmpv(
// X86: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// X86: cir.return
int withBuiltinSetjmp() {
  scoped_refptr<Obj> src(new Obj(1));
  if (__builtin_setjmp(builtinEnv))
    return -1;
  scoped_refptr<Obj> c = src;
  return c->v;
}
#endif

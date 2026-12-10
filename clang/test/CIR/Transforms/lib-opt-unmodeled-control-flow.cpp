// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-idiom-recognizer -fclangir-lib-opt -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fno-builtin -fclangir-idiom-recognizer -fclangir-lib-opt -emit-cir \
// RUN:   %s -o %t.nobuiltin.cir
// RUN: FileCheck --input-file=%t.nobuiltin.cir %s

// cir-idiom-recognizer and cir-lib-opt leave alone a function whose control
// flow the regions do not describe. Here a case label sits inside the
// compound statement of an earlier case, as in Duff's device: the switch
// enters that case past the ops before it, so block order is not execution
// order. The same code with a flat switch still gets memchr.

extern "C" unsigned long strlen(const char *);

// CHECK-LABEL: cir.func {{.*}}@_Z6nestedPKci(
// CHECK-NOT: cir.libc.memchr
// CHECK: cir.call @strlen(
// CHECK-NOT: cir.libc.memchr
// CHECK: cir.return
bool nested(const char *s, int k) {
  bool r = false;
  switch (k) {
  case 0: {
    r = true;
  case 1:
    r = strlen(s) < 1000;
  }
  }
  return r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z4flatPKci(
// CHECK: cir.libc.memchr
// CHECK: cir.return
bool flat(const char *s, int k) {
  bool r = false;
  switch (k) {
  case 0:
    r = true;
    [[fallthrough]];
  case 1:
    r = strlen(s) < 1000;
  }
  return r;
}

// A call that returns twice is control flow the regions do not describe
// either: `longjmp` returns into the `_setjmp` call again. Under
// -fno-builtin, CIRGen marks a call to a plainly declared `sigsetjmp` as
// returning twice only on the callee, and the pass still finds it by name.
typedef long jmp_buf[32];
extern "C" int _setjmp(jmp_buf) __attribute__((returns_twice));
extern "C" int sigsetjmp(jmp_buf, int);
jmp_buf jb;

// CHECK-LABEL: cir.func {{.*}}@_Z10withSetjmpPKc(
// CHECK-NOT: cir.libc.memchr
// CHECK: cir.call @strlen(
// CHECK-NOT: cir.libc.memchr
// CHECK: cir.return
bool withSetjmp(const char *s) {
  if (_setjmp(jb))
    return false;
  return strlen(s) < 1000;
}

// CHECK-LABEL: cir.func {{.*}}@_Z13withSigsetjmpPKc(
// CHECK-NOT: cir.libc.memchr
// CHECK: cir.call @strlen(
// CHECK-NOT: cir.libc.memchr
// CHECK: cir.return
bool withSigsetjmp(const char *s) {
  if (sigsetjmp(jb, 0))
    return false;
  return strlen(s) < 1000;
}

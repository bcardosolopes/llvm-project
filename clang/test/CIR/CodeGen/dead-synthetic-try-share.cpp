// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -Os -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=slot-a \
// RUN:   -mllvm -clangir-structured-inline-threshold=100000 \
// RUN:   -emit-llvm -disable-llvm-passes %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s

// `f1` and `f2` may throw when `caller` is emitted, so their calls share one
// synthetic try: `f1`'s call carries `v`'s cleanup and `f2`'s call carries
// cir.share_synthetic_cleanup. Both are later inferred nothrow, so the try is
// dead and its calls become plain calls. A plain call has no landing pad to
// share: the attribute must go with the try.

struct V { ~V(); };
struct W { ~W(); };
void may_throw();
__attribute__((noinline)) inline void f1(int *p) { *p = 1; }
__attribute__((noinline)) inline void f2(int *p) { *p += 2; }
__attribute__((noinline)) inline void f3(int *p) { *p = 3; }
__attribute__((noinline)) inline void f4(int *p) { *p += 4; }

#define R4(x) x x x x
#define R1024(x) R4(R4(R4(R4(R4(x)))))

void caller(int *p) {
  V v;
  int x;
  f1(&x);
  f2(&x);
  p[0] = x;
  // Too many ops for popping `v`'s cleanup to fold the try into a
  // cir.cleanup.scope.
  R1024(p[1] += p[2];)
}

// CHECK-LABEL: cir.func {{.*}}@_Z6callerPi(
// CHECK: cir.call @_Z2f1Pi(
// CHECK-NOT: cir.share_synthetic_cleanup
// CHECK: cir.call @_Z2f2Pi(
// CHECK-NOT: cir.share_synthetic_cleanup
// CHECK: cir.return

// `g` has the same dead try, with callees of its own (`caller` makes `f1` and
// `f2` known nothrow before `g` is emitted). `g` itself may throw, so `h`'s call of `g`
// stays in a synthetic try. The structured inliner inlines `g` there, and
// `g`'s plain calls can unwind again. A call that kept the attribute then had
// no earlier call in the try to share a cleanup with, and FlattenCFG asserted
// in `buildLandingPads`.

inline void g(int *p) {
  {
    V v;
    int x;
    f3(&x);
    f4(&x);
    p[0] = x;
    R1024(p[1] += p[2];)
  }
  may_throw();
}

void h(int *p) {
  W w;
  g(p);
  R1024(p[3] += p[4];)
}

// LLVM: define {{.*}}@_Z1hPi(
// LLVM: invoke void @_Z2f4Pi(

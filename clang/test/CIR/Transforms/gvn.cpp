// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir -O1 -fcxx-exceptions -fexceptions %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir.func(cir-gvn))' -mlir-pass-statistics -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: FileCheck %s --input-file=%t.out.cir
// RUN: FileCheck %s --input-file=%t.out.cir --check-prefix=NRVOG
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir.func(cir-gvn),cir-hoist-allocas,cir-flatten-cfg)' --verify-each -o /dev/null

// STATS: CIRGVN
// STATS: 4 forwarded
// STATS: 1 functions-refused
// STATS: 6 loads
// STATS: 1 read-only

struct S { int a; int b; };
union U { int i; float f; };
void ext();
int cf(int) __attribute__((const));
int pf(int) __attribute__((pure));
extern int g;
extern const int cg;

// Field loads of one pointer repeat: the second pair goes.
// CHECK-LABEL: cir.func{{.*}} @_Z9sameLoadsP1S
// CHECK-COUNT-2: cir.load
// CHECK-NOT: cir.load
// CHECK: cir.return
int sameLoads(S *s) { return s->a + s->b + s->a + s->b; }

// A store forwards to the next load of the same field; the store to the
// other field does not stop it.
// CHECK-LABEL: cir.func{{.*}} @_Z7forwardP1Si(%arg0: {{.*}}, %arg1: !s32i)
// CHECK-NOT: cir.load
// CHECK: cir.return %arg1
int forward(S *s, int x) { s->a = x; s->b = 0; return s->a; }

// A call may write what an argument points to.
// CHECK-LABEL: cir.func{{.*}} @_Z12callClobbersP1S
// CHECK: cir.load
// CHECK: cir.call @_Z3extv()
// CHECK: cir.load
// CHECK: cir.return
int callClobbers(S *s) { int v = s->a; ext(); return v + s->a; }

// A local whose address never leaves the function survives the call.
// CHECK-LABEL: cir.func{{.*}} @_Z12privateLocali(%arg0: !s32i)
// CHECK: %[[TWO:.*]] = cir.const #cir.int<2>
// CHECK: cir.call @_Z3extv()
// CHECK-NOT: cir.load
// CHECK: cir.binop(add, %arg0, %[[TWO]])
int privateLocal(int c) { int x[2]; x[0] = c; x[1] = 2; ext(); return x[0] + x[1]; }

// Its address goes to a call: the call may write it.
void take(int *);
// CHECK-LABEL: cir.func{{.*}} @_Z12escapedLocali
// CHECK: cir.call @_Z4takePi
// CHECK: cir.load
// CHECK: cir.call @_Z3extv()
// CHECK: cir.load
// CHECK: cir.return
int escapedLocal(int c) { int x = c; take(&x); int y = x; ext(); return y + x; }

// An outer value is reused in a nested region; the loop writes s->a, so the
// load in its body stays.
// CHECK-LABEL: cir.func{{.*}} @_Z4loopP1Si
// CHECK: %[[A:.*]] = cir.get_member %arg0[0] {name = "a"}
// CHECK: cir.load{{.*}} %[[A]]
// CHECK: cir.for
// CHECK: cir.load{{.*}} %[[A]]
// CHECK: cir.store{{.*}}, %[[A]]
int loop(S *s, int n) {
  int t = s->a;
  for (int i = 0; i < n; ++i) { t += s->a; s->a = i; }
  return t + s->b;
}

// The body reuses the load before the try; the handler is left as it is.
// CHECK-LABEL: cir.func{{.*}} @_Z7handlerP1S
// CHECK: %[[A:.*]] = cir.get_member %arg0[0] {name = "a"}
// CHECK: %[[V:.*]] = cir.load{{.*}} %[[A]]
// CHECK: cir.try {
// CHECK-NEXT: cir.binop(add, %[[V]], %[[V]])
// CHECK: } catch all {
// CHECK: %[[A2:.*]] = cir.get_member %arg0[0] {name = "a"}
// CHECK: cir.load{{.*}} %[[A2]]
int handler(S *s) {
  int v = s->a;
  try { v += s->a; ext(); } catch (...) { return v + s->a; }
  return v;
}

// const calls fold; pure calls fold only without a write between.
// CHECK-LABEL: cir.func{{.*}} @_Z5callsiP1S
// CHECK: cir.call @_Z2cfi
// CHECK-NOT: cir.call @_Z2cfi
// CHECK: cir.call @_Z2pfi
// CHECK: cir.store
// CHECK: cir.call @_Z2pfi
// CHECK-NOT: cir.call
// CHECK: cir.return
int calls(int x, S *s) {
  int r = cf(x) + cf(x) + pf(x) + pf(x);
  s->a = 1;
  return r + pf(x);
}

// A union's members overlap.
// CHECK-LABEL: cir.func{{.*}} @_Z12unionMembersP1U
// CHECK: cir.store
// CHECK: cir.store
// CHECK: cir.load
float unionMembers(U *u) { u->i = 1; u->f = 2.0f; return u->i; }

// A volatile load stays, and loads after it are not reused across it.
// CHECK-LABEL: cir.func{{.*}} @_Z12volatileLoadPViP1S
// CHECK: cir.load align(4)
// CHECK: cir.load volatile
// CHECK: cir.load volatile
// CHECK: cir.load align(4)
int volatileLoad(volatile int *p, S *s) { int v = s->a; int w = *p; return v + w + *p + s->a; }

// A constant global never changes.
// CHECK-LABEL: cir.func{{.*}} @_Z11constGlobalv
// CHECK: %[[V:.*]] = cir.load
// CHECK: cir.call @_Z3extv()
// CHECK-NEXT: cir.binop(add, %[[V]], %[[V]])
int constGlobal() { int v = cg; ext(); return v + cg; }

// A global and an argument may be the same memory.
// CHECK-LABEL: cir.func{{.*}} @_Z9globalArgPi
// CHECK: cir.store
// CHECK: cir.store
// CHECK: cir.load
int globalArg(int *p) { g = 1; *p = 2; return g; }

// The then and else regions do not see each other's values.
// CHECK-LABEL: cir.func{{.*}} @_Z8branchesP1Sb
// CHECK: cir.if
// CHECK: cir.load
// CHECK: } else {
// CHECK: cir.load
// CHECK: }
// CHECK: cir.load
int branches(S *s, bool c) {
  int r;
  if (c) r = s->a + 1; else r = s->a + 2;
  return r + s->a;
}

// goto: left alone.
// CHECK-LABEL: cir.func{{.*}} @_Z8withGotoP1Si
// CHECK: cir.load
// CHECK: cir.load
// CHECK: cir.load
int withGoto(S *s, int c) {
  int v = s->a;
  if (c) goto out;
  v += s->a;
out:
  return v + s->a;
}

// The loop writes only its own locals: the load before it serves the body
// and the code after it.
// CHECK-LABEL: cir.func{{.*}} @_Z8readLoopP1Si
// CHECK: %[[A:.*]] = cir.get_member %arg0[0] {name = "a"}
// CHECK: %[[V:.*]] = cir.load{{.*}} %[[A]]
// CHECK-NOT: cir.load{{.*}} %[[A]]
// CHECK: cir.return
int readLoop(S *s, int n) {
  int t = s->a;
  for (int i = 0; i < n; ++i)
    t += s->a;
  return t + s->a;
}

// Case 1 is entered from the switch as well as from case 0: the store in
// case 0 does not reach its load.
// CHECK-LABEL: cir.func{{.*}} @_Z2swP1Si
// CHECK: cir.case(equal, [#cir.int<0> : !s32i])
// CHECK: cir.store
// CHECK: cir.case(equal, [#cir.int<1> : !s32i])
// CHECK: cir.load
int sw(S *s, int c) {
  switch (c) {
  case 0:
    s->a = 1;
    [[fallthrough]];
  case 1:
    return s->a;
  default:
    break;
  }
  return 0;
}

// A thread-local address is not shared between two reads.
// CHECK-LABEL: cir.func{{.*}} @_Z3tlsv
// CHECK: cir.get_global thread_local @t
// CHECK: cir.load
// CHECK: cir.get_global thread_local @t
// CHECK: cir.load
thread_local int t;
int tls() { return t + t; }

// The walk from an address to its object gives up after 64 steps; such an
// address may still point into a local that does not escape.
// CHECK-LABEL: cir.func{{.*}} @_Z11deepAddressi
// CHECK: cir.store align(1) %{{.*}}, %{{.*}} : !u8i
// CHECK: cir.store align(1) %{{.*}}, %{{.*}} : !u8i
// CHECK: cir.load align(1)
#define ADV4 p++; p++; p++; p++;
#define ADV16 ADV4 ADV4 ADV4 ADV4
int deepAddress(int x) {
  unsigned char buf[80];
  buf[64] = 1;
  unsigned char *p = buf;
  ADV16 ADV16 ADV16 ADV16
  *p = (unsigned char)x;
  return buf[64];
}

// An acquire on one variable orders the loads of the others after it.
// CHECK-LABEL: cir.func{{.*}} @_Z11atomicOrderv
// CHECK: cir.load
// CHECK: cir.atomic.fetch add acquire
// CHECK: cir.load
int shared2, flag2;
int atomicOrder() {
  int a = shared2;
  while (__atomic_fetch_add(&flag2, 0, __ATOMIC_ACQUIRE) == 0)
    ;
  return a + shared2;
}

// `r` becomes the result slot of `make`, whose object may keep its address.
// CHECK-LABEL: cir.func{{.*}} @_Z4sretv
// CHECK: cir.call @_Z4makev()
// CHECK: cir.load
// CHECK: cir.call @_Z4bumpv()
// CHECK: cir.load
struct R { int v; int w; R(); R(const R &) = delete; };
R make();
void bump();
int sret() {
  R r = make();
  int a = r.v;
  bump();
  return a * 10 + r.v;
}

// A record argument may become the caller's temporary.
// CHECK-LABEL: cir.func{{.*}} @_Z7byValue2R2
// CHECK: cir.call @_Z4bumpv()
// CHECK: cir.load
struct R2 { int v; R2(); R2(const R2 &); ~R2(); };
int byValue(R2 r) {
  int a = r.v;
  bump();
  return a * 10 + r.v;
}

// Numbering the two field addresses would give `cir.copy` the same source
// and destination, which does not verify.
// CHECK-LABEL: cir.func{{.*}} @_Z8selfCopyP1T
// CHECK: cir.copy %[[SRC:.*]] to %[[DST:.*]] {
struct In { unsigned a; unsigned b[3]; };
struct T { unsigned x; In in; };
unsigned selfCopy(T *s) {
  T *t = s;
  s->in = t->in;
  return s->in.a;
}

// A stride from a field's address may reach another field.
// CHECK-LABEL: cir.func{{.*}} @_Z11fieldStridef
// CHECK: %[[Y:.*]] = cir.load
// CHECK: cir.return %[[Y]]
struct Vec3 { float x, y, z; };
float fieldStride(float a) {
  Vec3 v = {a, 2.0f, 3.0f};
  float *q = &v.x;
  q[1] = 7.0f;
  return v.y;
}

// The return slot of a record returned through memory becomes the caller's
// result slot, the object being initialized, which `touch` may write.
// CHECK-LABEL: cir.func{{.*}} @_Z4nrvov
// CHECK: cir.call @_Z5touchv()
// CHECK: cir.load{{.*}} : !cir.ptr<!s32i>, !s32i
struct RV { int v; int pad[6]; };
void touch();
RV nrvo() {
  RV r;
  r.v = 1;
  touch();
  r.pad[0] = r.v;
  return r;
}

// The object being initialized can be a global the callee names.
// The global's initializer puts this function first in the output, so it
// has a check prefix of its own.
// NRVOG-LABEL: cir.func{{.*}} @_Z10nrvoGlobalv
// NRVOG-NOT: cir.func
// NRVOG: cir.load{{.*}} : !cir.ptr<!s32i>, !s32i
RV nrvoGlobal();
RV gRV = nrvoGlobal();
RV nrvoGlobal() {
  RV r;
  r.v = 1;
  gRV.v = 5;
  r.pad[0] = r.v;
  return r;
}

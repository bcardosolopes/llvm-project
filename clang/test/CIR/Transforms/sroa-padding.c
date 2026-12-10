// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -O2 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-sroa{refuse-unsplit-copies=false whole-copy-slices=false}))' \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-sroa))' \
// RUN:   -o - | FileCheck %s
//
// The first cir-opt run turns the copy rules of cir-sroa off, so that every
// local below reaches the copy-out and memset rules this file tests. With the
// rules on, the second run, the output is the same.
//
// cir-sroa keeps every byte that the whole-slot memset or copy it splits
// would have written. A member that a typed store does not cover byte for
// byte, such as a union or a record with padding, gets a memset of its own
// bytes, not a store of #cir.zero, whose padding LLVM leaves undefined. A
// slot whose record has gaps between its members stays whole when it is
// copied out, since one copy per member would leave the destination's gap
// bytes as they were.

void *memset(void *, int, __SIZE_TYPE__);

union U { struct { char c; int i; } s; unsigned arr[2]; };
struct Outer { union U u; int k; };
union U gU;

// The union member's other alternative reads the bytes the memset zeroed.
// CHECK-LABEL: cir.func {{.*}} @unionMember(
// CHECK: %[[U:.*]] = cir.alloca !rec_U, !cir.ptr<!rec_U>, ["o.u"
// CHECK-NOT: #cir.zero : !rec_U
// CHECK: %[[D:.*]] = cir.cast bitcast %[[U]] : !cir.ptr<!rec_U> -> !cir.ptr<!void>
// CHECK: cir.libc.memset %{{.*}} bytes from %[[D]]
// CHECK: cir.copy %[[U]] to
void unionMember(int x) {
  struct Outer o;
  memset(&o, 0, sizeof o);
  o.k = x;
  gU = o.u;
}

struct In { char c; int i; };
struct Out { struct In in; int k; };
volatile struct In vIn;

// The nested record stays whole for the volatile copy, which sends its
// padding out: the auto-init fill zeroes that padding.
// CHECK-LABEL: cir.func {{.*}} @paddedMember(
// CHECK: %[[I:.*]] = cir.alloca !rec_In, !cir.ptr<!rec_In>, ["o.in"
// CHECK-NOT: #cir.zero : !rec_In
// CHECK: %[[P:.*]] = cir.cast bitcast %[[I]] : !cir.ptr<!rec_In> -> !cir.ptr<!void>
// CHECK: cir.libc.memset %{{.*}} bytes from %[[P]]
// CHECK: cir.copy %[[I]] to %{{.*}} volatile
void paddedMember(int x) {
  struct Out o;
  o.k = x;
  o.in.i = x;
  vIn = o.in;
}

struct S { char c; int i; };

// A copy out of a record with a gap after `c`: the slot stays whole.
// CHECK-LABEL: cir.func {{.*}} @gapCopyOut(
// CHECK: cir.alloca !rec_S, !cir.ptr<!rec_S>, ["s", init]
// CHECK-NOT: ["s.c"
// CHECK: cir.copy %{{.*}} to %{{.*}} : !cir.ptr<!rec_S>
void gapCopyOut(struct S *out, int a) {
  struct S s;
  s.c = a;
  s.i = a + 1;
  *out = s;
}

typedef float float3 __attribute__((ext_vector_type(3)));
struct Box { float3 v[2]; };
struct Box gBox;

// A 3-element vector has 12 bytes of value in 16 of storage. Its zero is a
// memset of all 16 bytes of the member's own slot, not a typed store of 12.
// CHECK-LABEL: cir.func {{.*}} @vec3Fill(
// CHECK-NOT: #cir.zero : !cir.vector<3 x !cir.float>
// CHECK: %[[V0:.*]] = cir.alloca !cir.vector<3 x !cir.float>, {{.*}} ["b.v.0", init] {alignment = 16 : i64}
// CHECK: %[[V1:.*]] = cir.alloca !cir.vector<3 x !cir.float>, {{.*}} ["b.v.1", init] {alignment = 16 : i64}
// CHECK-NOT: #cir.zero : !cir.vector<3 x !cir.float>
// CHECK: %[[P0:.*]] = cir.cast bitcast %[[V0]]
// CHECK: %[[L0:.*]] = cir.const #cir.int<16> : !u64i
// CHECK: cir.libc.memset %[[L0]] bytes from %[[P0]]
// CHECK: %[[P1:.*]] = cir.cast bitcast %[[V1]]
// CHECK: %[[L1:.*]] = cir.const #cir.int<16> : !u64i
// CHECK: cir.libc.memset %[[L1]] bytes from %[[P1]]
float vec3Fill(float x) {
  struct Box b;
  b.v[0].x = x;
  return b.v[0].y + b.v[1].z;
}

// The member memset covers the member's own slot, a separate alloca of the
// member's type, which LLVM allocates at its storage size. In a packed
// record a 3-element vector still takes its 16 bytes: the record is 20
// bytes, and the vector's slot gets a 16-byte memset.
struct __attribute__((packed)) PB { int a; float3 v; };
float gF;
// CHECK-LABEL: cir.func {{.*}} @packedVec3Last(
// CHECK: %[[V:.*]] = cir.alloca !cir.vector<3 x !cir.float>, {{.*}} ["b.v", init] {alignment = 16 : i64}
// CHECK: %[[P:.*]] = cir.cast bitcast %[[V]]
// CHECK: %[[L:.*]] = cir.const #cir.int<16> : !u64i
// CHECK: cir.libc.memset %[[L]] bytes from %[[P]]
void packedVec3Last(int x) {
  struct PB b;
  b.a = x;
  gF = b.v.y + (float)b.a;
}

// A copy out of a record holding 3-element vectors keeps the slot whole:
// one copy per element would skip the 4 bytes after each vector's value.
// CHECK-LABEL: cir.func {{.*}} @vec3CopyOut(
// CHECK: cir.alloca !rec_Box, !cir.ptr<!rec_Box>, ["b", init]
// CHECK: cir.copy %{{.*}} to %{{.*}} : !cir.ptr<!rec_Box>
void vec3CopyOut(struct Box *d, const struct Box *s, float x) {
  struct Box b = *s;
  b.v[1].y = x;
  *d = b;
}

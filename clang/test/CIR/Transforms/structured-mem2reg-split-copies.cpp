// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -ftrivial-auto-var-init=zero \
// RUN:   -mllvm -cir-record-layout-facts -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true forward-copies-whole=true}))' -o %t.whole.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true forward-copies-whole=true \
// RUN:   split-copies=false}))' -o %t.off.cir
// RUN: diff %t.whole.cir %t.off.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true forward-copies-whole=true \
// RUN:   split-copies=true}))' -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir %s --check-prefixes=CHECK,ON
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefixes=CHECK,OFF

// `split-copies`: a copy of a small struct from an argument into a local
// whose address goes to a call becomes member loads and stores, as classic
// CodeGen's register return of a small struct leaves it, so the argument is
// only loaded.

typedef __SIZE_TYPE__ size_t;
struct Range {
  const char *b;
  const char *e;
};
size_t qfind(const Range &haystack, char needle);

struct Wide {
  const char *a, *b, *c;
};
size_t wfind(const Wide &, char);
struct Padded {
  char c;
  int i;
};
size_t pfind(const Padded &);
struct Chars {
  char c[8];
};
size_t cfind(const Chars &);
struct Flag {
  bool on;
  char c;
  short s;
  int w;
};
size_t ffind(const Flag &);
struct Bits {
  _BitInt(7) b;
  unsigned char c;
  short s;
  int w;
};
size_t bfind(const Bits &);

struct Holder {
  Range r;
  Wide w;
  Padded p;
  Chars x;
  Flag fl;
  Bits bi;
  size_t find(char c) const;
  size_t flag() const;
  size_t bits() const;
  size_t wide(char c) const;
  size_t padded() const;
  size_t chars() const;
  size_t duff(char c, int k) const;
  void loop(int n);
};
bool next(int &);

// A member copied from `this` into a temporary passed on by reference, as
// folly's `Range::find` passes `castToConst()` to `qfind`.
// CHECK-LABEL: cir.func {{.*}}@_ZNK6Holder4findEc(
// ON-NOT: cir.copy %
// ON: %[[B:.*]] = cir.get_member %[[R:.*]][0] {name = ""}
// ON-NEXT: %[[BV:.*]] = cir.load align(8) %[[B]]
// ON-NEXT: %[[E:.*]] = cir.get_member %[[R]][1] {name = ""}
// ON-NEXT: %[[EV:.*]] = cir.load align(8) %[[E]]
// ON-NEXT: %[[TB:.*]] = cir.get_member %[[T:.*]][0] {name = ""}
// ON-NEXT: cir.store align(8) %[[BV]], %[[TB]]
// ON-NEXT: %[[TE:.*]] = cir.get_member %[[T]][1] {name = ""}
// ON-NEXT: cir.store align(8) %[[EV]], %[[TE]]
// ON-NEXT: cir.call @_Z5qfindRK5Rangec(%[[T]]
// OFF: cir.copy
size_t Holder::find(char c) const {
  Range t = r;
  return qfind(t, c);
}

// More than 16 bytes: no split.
// CHECK-LABEL: cir.func {{.*}}@_ZNK6Holder4wideEc(
// CHECK: cir.copy
size_t Holder::wide(char c) const {
  Wide t = w;
  return wfind(t, c);
}

// Padding: member stores would not write the bytes a copy writes.
// CHECK-LABEL: cir.func {{.*}}@_ZNK6Holder6paddedEv(
// CHECK: cir.copy
size_t Holder::padded() const {
  Padded t = p;
  return pfind(t);
}

// An array member: no split.
// CHECK-LABEL: cir.func {{.*}}@_ZNK6Holder5charsEv(
// CHECK: cir.copy
size_t Holder::chars() const {
  Chars t = x;
  return cfind(t);
}

// A `bool` member moves as its byte, as the copy moved it: a byte other
// than 0 or 1 stays what it was.
// CHECK-LABEL: cir.func {{.*}}@_ZNK6Holder4flagEv(
// ON-NOT: cir.copy %
// ON: %[[P:.*]] = cir.cast bitcast %{{.*}} : !cir.ptr<!cir.bool> -> !cir.ptr<!u8i>
// ON-NEXT: %[[V:.*]] = cir.load align({{[0-9]+}}) %[[P]] : !cir.ptr<!u8i>, !u8i
// ON: %[[Q:.*]] = cir.cast bitcast %{{.*}} : !cir.ptr<!cir.bool> -> !cir.ptr<!u8i>
// ON-NEXT: cir.store align(4) %[[V]], %[[Q]] : !u8i, !cir.ptr<!u8i>
// OFF: cir.copy
size_t Holder::flag() const {
  Flag t = fl;
  return ffind(t);
}

// A `_BitInt(7)` member is its 8-bit storage in the record, so its load
// keeps the padding bit and the copy splits.
// CHECK-LABEL: cir.func {{.*}}@_ZNK6Holder4bitsEv(
// ON-NOT: cir.copy %
// ON: cir.load align({{[0-9]+}}) %{{.*}} : !cir.ptr<!s8i>, !s8i
// OFF: cir.copy
size_t Holder::bits() const {
  Bits t = bi;
  return bfind(t);
}

// A case nested in another case's scope, as in Duff's device: mem2reg
// leaves `this` in its slot in such a function, so the copy's source is a
// load and not an argument, and nothing is split.
// CHECK-LABEL: cir.func {{.*}}@_ZNK6Holder4duffEci(
// CHECK: cir.case(equal, [#cir.int<0> : !s32i]) {
// CHECK: cir.copy
// CHECK: cir.case(equal, [#cir.int<1> : !s32i]) {
size_t Holder::duff(char c, int k) const {
  Range t{};
  size_t n = 0;
  switch (k) {
  case 0: {
    t = r;
  case 1:
    n = qfind(t, c);
  }
  }
  return n;
}

// The source is written later in a loop that passes the local on: the
// split loads the source where the copy runs, before the loop.
// CHECK-LABEL: cir.func {{.*}}@_ZN6Holder4loopEi(
// ON: %[[B:.*]] = cir.load align(8) %{{.*}} : !cir.ptr<!cir.ptr<!s8i>>
// ON: cir.store align(8) %[[B]], %{{.*}} : !cir.ptr<!s8i>
// ON: cir.do {
// ON: cir.call @_Z5qfindRK5Rangec(
// OFF: cir.copy
void Holder::loop(int n) {
  Range t = r;
  do {
    qfind(t, 'c');
    r.b = nullptr;
  } while (next(n));
}

// A source that is not an argument (a global): no split.
Range global;
// CHECK-LABEL: cir.func {{.*}}@_Z10fromGlobalc(
// CHECK: cir.copy
size_t fromGlobal(char c) {
  Range t = global;
  return qfind(t, c);
}

// A local only loaded, with no call: `forward-copies` takes it; no split.
// CHECK-LABEL: cir.func {{.*}}@_ZNK5Sized4sizeEv(
// CHECK-NOT: cir.copy %
// CHECK: cir.return
struct Sized {
  Range r;
  size_t size() const {
    Range t = r;
    return t.e - t.b;
  }
};
size_t size(const Sized &s) { return s.size(); }

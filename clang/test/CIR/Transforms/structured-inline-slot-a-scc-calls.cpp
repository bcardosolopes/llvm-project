// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.off.cir 2>&1 | FileCheck %s --check-prefix=OFF-REMARK
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefix=OFF
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a scc-calls=true \
// RUN:   remarks=true' -o %t.on.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.on.cir %s
//
// `step` and `parse` call each other, so they form one call-graph SCC, as
// SQLite's `sqlite3Parser` and `sqlite3RunParser` do. `step` has one use, in
// `parse`. Without `scc-calls` slot-a keeps every call inside an SCC; with it,
// the single-use rule inlines `step` into `parse`, as LLVM's inliner does.
// `parse` then grows past the size rule, and `run` must judge it from its new
// body, not from the summary of its body before the inlining. A call to the
// caller itself, as in `count`, stays a call.

int ext(int);

static int parse(int *s, int n);

static int step(int *s, int n) {
  int t = ext(n) + ext(n + 1) * 3 + ext(n + 2) * 5 + ext(n + 3) * 7;
  if (t > 100)
    return parse(s, n - 1);
  return t + s[0];
}

static int parse(int *s, int n) {
  int r = 0;
  for (int i = 0; i < n; ++i)
    r += step(s, i);
  return r;
}

static int count(int n) { return n ? count(n - 1) + ext(n) : 0; }

// OFF-REMARK-NOT: inlined _ZL4stepPii
// OFF-REMARK-COUNT-2: inlined _ZL5parsePii (size)
// OFF-REMARK-NOT: inlined
// OFF-LABEL: cir.func {{.*}} @_ZL5parsePii(
// OFF: cir.call @_ZL4stepPii(

// REMARK: inlined _ZL4stepPii (only use)
// REMARK-NOT: inlined
// CHECK-LABEL: cir.func {{.*}} @_ZL5parsePii(
// CHECK-NOT: cir.call @_ZL4stepPii(
// CHECK: cir.call @_ZL5parsePii(
// CHECK-LABEL: cir.func {{.*}} @_ZL5counti(
// CHECK: cir.call @_ZL5counti(
// CHECK-LABEL: cir.func {{.*}} @_Z3runPii(
// CHECK-COUNT-2: cir.call @_ZL5parsePii(
int run(int *s, int n) { return parse(s, n) + parse(s, n + 1) + count(n); }

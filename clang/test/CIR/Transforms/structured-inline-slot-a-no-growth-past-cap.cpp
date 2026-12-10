// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -Os -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   max-caller-size=10})' -o %t.off.cir
// RUN: FileCheck --check-prefix=OFF --input-file=%t.off.cir %s
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   max-caller-size=10 no-growth-past-cap=true})' -o %t.on.cir
// RUN: FileCheck --check-prefix=ON --input-file=%t.on.cir %s

// A caller past `max-caller-size` takes no more inlined code. With
// `no-growth-past-cap`, it still takes a callee that weighs no more than the
// call it replaces, as @wrap, whose body is one call with the same argument:
// inlining it does not grow the caller. A bigger callee, as @work, stays a
// call.

__attribute__((noinline)) int inner(int);

static int wrap(int x) { return inner(x); }
static int work(int x) { return inner(x) + inner(x + 1) * 3 + inner(x - 2); }

int caller(int k) {
  int s = inner(k) + inner(k + 1) + inner(k + 2) + inner(k + 3);
  s += wrap(k);
  s += work(k);
  return s;
}

// OFF-LABEL: cir.func {{.*}}@_Z6calleri(
// OFF:         cir.call @_ZL4wrapi(
// OFF:         cir.call @_ZL4worki(
// OFF:         cir.return

// ON-LABEL: cir.func {{.*}}@_Z6calleri(
// ON-NOT:      cir.call @_ZL4wrapi(
// ON:          cir.call @_ZL4worki(
// ON-NOT:      cir.call @_ZL4wrapi(
// ON:          cir.return

// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O1 -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -o - --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir.func(cir-structured-sccp{erase-dead-tails=true}),cir.func(cir-peephole),cir.func(cir-gvn),cir.func(cir-generic-canonicalize),cir-symbol-dce)' | FileCheck %s

// A std::function-like record, not trivial for calls, passed by value: the
// callee gets the caller's temporary and moves from it. Once the slot (a)
// inliner inlines the move constructor and the destructor, the destructor's
// reads of the temporary after the call must stay; forwarding the policy
// stored before the call made the caller destroy what the callee kept.

struct Pol { void (*destroy)(int *); };
static int live = 0;
static void kill(int *p) { --live; *p = -1; }
static const Pol full = {kill};
static const Pol empty = {nullptr};
#define AI __attribute__((always_inline))
struct Fn {
  int *obj;
  const Pol *pol;
  AI Fn(int *o) : obj(o), pol(&full) { ++live; }
  AI Fn(Fn &&f) : obj(f.obj), pol(f.pol) { f.pol = &empty; }
  AI ~Fn() { if (pol->destroy) pol->destroy(obj); }
};
int *keptObj;
const Pol *keptPol;
__attribute__((noinline)) void initiate(Fn f) {
  keptObj = f.obj;
  keptPol = f.pol;
  f.pol = &empty;
}

// CHECK-LABEL: cir.func {{.*}}@_Z9subscribe2Fn(
// CHECK: %[[TMP:.*]] = cir.alloca !rec_Fn, !cir.ptr<!rec_Fn>, ["agg.tmp0"]
// CHECK: %[[OBJ:.*]] = cir.get_member %[[TMP]][0] {name = "obj"}
// CHECK: %[[POL:.*]] = cir.get_member %[[TMP]][1] {name = "pol"}
// CHECK: %[[V:.*]] = cir.load {{.*}}%[[TMP]] : !cir.ptr<!rec_Fn>, !rec_Fn
// CHECK-NEXT: cir.call @_Z8initiate2Fn(%[[V]])
// CHECK-NEXT: cir.load {{.*}}%[[POL]]
// CHECK: cir.load {{.*}}%[[OBJ]]
__attribute__((noinline)) void subscribe(Fn fn) {
  initiate(static_cast<Fn &&>(fn));
}

int main() {
  int x = 42;
  subscribe(Fn(&x));
  return live == 1 && x == 42 ? 0 : 1;
}

// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -std=c++20 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// Without the pass every table call stays indirect.
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a simplify-pipeline="cir-structured-mem2reg"})' \
// RUN:   -o - | FileCheck %s --check-prefix=OFF
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a simplify-pipeline="cir-structured-mem2reg,cir-jump-table-to-switch{remarks=true}"})' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --input-file=%t.out.cir
// The size limits are LLVM's options.
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a simplify-pipeline="cir-structured-mem2reg,cir-jump-table-to-switch{size-threshold=2 remarks=true}"})' \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=SMALL
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a simplify-pipeline="cir-structured-mem2reg,cir-jump-table-to-switch{function-size-threshold=1 remarks=true}"})' \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=TINY --allow-empty

// cir-jump-table-to-switch turns a call through a small constant table of
// functions, as libc++'s std::variant visitation emits, into a switch of
// direct calls. It runs in the slot (a) inliner's per-SCC simplification:
// once `operator[]` is inlined into `visit_at`, before `visit_at`'s callers
// size it.

struct V { union { long l; double d; void *p; } u; unsigned char idx; };
template <unsigned I> struct disp { static void dispatch(V &dst, const V &src); };
template <> void disp<0>::dispatch(V &d, const V &s) { d.u.l = s.u.l; }
template <> void disp<1>::dispatch(V &d, const V &s) { d.u.d = s.u.d; }
template <> void disp<2>::dispatch(V &d, const V &s) { d.u.p = s.u.p; }
using Fn = void (*)(V &, const V &);
template <class T, unsigned long N> struct farray {
  T e[N];
  constexpr const T &operator[](unsigned long i) const { return e[i]; }
};
static constexpr farray<Fn, 3> make() {
  return {{&disp<0>::dispatch, &disp<1>::dispatch, &disp<2>::dispatch}};
}

// A `constexpr` local, which CIRGen copies from its constant global: the
// pass reads the global.
// CHECK-LABEL: cir.func {{.*}} @_Z8visit_atmR1VRKS_(
// CHECK: cir.switch(%{{.*}} : !u64i) {
// CHECK-NEXT: cir.case(equal, [#cir.int<0> : !u64i]) {
// CHECK-NEXT: cir.call @_ZN4dispILj0EE8dispatchER1VRKS1_(
// CHECK-NEXT: cir.break
// CHECK: cir.case(equal, [#cir.int<1> : !u64i]) {
// CHECK-NEXT: cir.call @_ZN4dispILj1EE8dispatchER1VRKS1_(
// CHECK: cir.case(equal, [#cir.int<2> : !u64i]) {
// CHECK-NEXT: cir.call @_ZN4dispILj2EE8dispatchER1VRKS1_(
// CHECK: cir.case(default, []) {
// CHECK-NEXT: cir.unreachable
// CHECK-NOT: cir.call %
// CHECK: cir.return
// OFF-LABEL: cir.func {{.*}} @_Z8visit_atmR1VRKS_(
// OFF-NOT: cir.switch
// OFF: cir.call %
// REMARK-DAG: remark: expanded indirect call into a switch over 3 functions
// SMALL-NOT: switch over 3 functions
// TINY-NOT: remark: expanded
inline void visit_at(unsigned long i, V &d, const V &s) {
  constexpr auto table = make();
  return table[i](d, s);
}
void copy(V &d, const V &s) {
  if (s.idx != 255)
    visit_at(s.idx, d, s);
}

// A table global read directly, with a result: the result goes through a
// local that mem2reg promotes.
using Gn = int (*)(int);
int one(int x) { return x + 1; }
int two(int x) { return x * 2; }
const Gn gtable[2] = {&one, &two};
// CHECK-LABEL: cir.func {{.*}} @_Z6directji(
// CHECK: cir.switch(
// CHECK: cir.call @_Z3onei(
// CHECK: cir.call @_Z3twoi(
// CHECK: cir.unreachable
// CHECK-NOT: cir.call %
// REMARK-DAG: remark: expanded indirect call into a switch over 2 functions
// SMALL: remark: expanded indirect call into a switch over 2 functions
int direct(unsigned i, int x) { return gtable[i](x); }

// A table that may change is left alone.
Gn mutable_table[2] = {&one, &two};
// CHECK-LABEL: cir.func {{.*}} @_Z8writablei(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int writable(int i) { return mutable_table[i](i); }

// A call that may unwind to a handler of the function stays: LLVM's pass
// takes calls, not invokes.
// CHECK-LABEL: cir.func {{.*}} @_Z10in_handlerji(
// CHECK-NOT: cir.switch
// CHECK: cir.call exception %
int in_handler(unsigned i, int x) {
  try {
    return gtable[i](x);
  } catch (...) {
    return 0;
  }
}

// An entry that is not a defined function of the call's type is left alone.
int declared(int);
const Gn decl_table[2] = {&one, &declared};
// CHECK-LABEL: cir.func {{.*}} @_Z11not_definedji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int not_defined(unsigned i, int x) { return decl_table[i](x); }

const Gn null_table[2] = {&one, nullptr};
// CHECK-LABEL: cir.func {{.*}} @_Z9with_nullji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int with_null(unsigned i, int x) { return null_table[i](x); }

// A local copy the function writes again is not the global.
// CHECK-LABEL: cir.func {{.*}} @_Z12written_copymR1VRKS_(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
void written_copy(unsigned long i, V &d, const V &s) {
  auto table = make();
  table.e[0] = &disp<2>::dispatch;
  table[i](d, s);
}

// A call that returns a value from an if's else region, a ternary's false
// region or a handler keeps its result local in that region.
using Nn = int (*)(int) noexcept;
int none(int x) noexcept { return x + 3; }
int ntwo(int x) noexcept { return x * 5; }
const Nn ntable[2] = {&none, &ntwo};
void sink(int);
void may_throw();
// CHECK-LABEL: cir.func {{.*}} @_Z4ternbji(
// CHECK: cir.ternary
// CHECK: cir.alloca !s32i, !cir.ptr<!s32i>, ["jump.table.result"]
// CHECK: cir.switch(
// CHECK-NOT: cir.call %
// CHECK: cir.return
int tern(bool c, unsigned i, int x) { return c ? 7 : gtable[i](x); }
// CHECK-LABEL: cir.func {{.*}} @_Z6ifelsebji(
// CHECK: cir.switch(
// CHECK-NOT: cir.call %
// CHECK: cir.return
int ifelse(bool c, unsigned i, int x) {
  int r = 0;
  if (c)
    sink(1);
  else
    r = gtable[i](x);
  return r;
}
// A call that cannot throw is a call, not an invoke, even in a handler.
// CHECK-LABEL: cir.func {{.*}} @_Z7handlerji(
// CHECK: cir.switch(
// CHECK-NOT: cir.call %
// CHECK: cir.return
int handler(unsigned i, int x) {
  try {
    may_throw();
  } catch (...) {
    return ntable[i](x);
  }
  return 0;
}

// An alias is not a function LLVM's pass takes.
extern "C" int c_one(int x) { return x + 1; }
extern "C" int c_one_alias(int) __attribute__((alias("c_one")));
const Gn alias_table[2] = {&c_one_alias, &c_one};
// CHECK-LABEL: cir.func {{.*}} @_Z10alias_callji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int alias_call(unsigned i, int x) { return alias_table[i](x); }

// An entry of another function type is left alone.
long other(long x) { return x; }
const Gn mixed_table[2] = {&one, reinterpret_cast<Gn>(&other)};
// CHECK-LABEL: cir.func {{.*}} @_Z5mixedji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int mixed(unsigned i, int x) { return mixed_table[i](x); }

// A musttail call stays.
// CHECK-LABEL: cir.func {{.*}} @_Z9tail_calli(
// CHECK-NOT: cir.switch
// CHECK: cir.call {{.*}}%
int tail_call(int x) { [[clang::musttail]] return gtable[x & 1](x); }

// A thread-local or interposable table, a table inside a larger global and
// a table at a nonzero offset are left alone: LLVM's table is the whole of a
// global with a definitive initializer.
thread_local const Gn tls_table[2] = {&one, &two};
// CHECK-LABEL: cir.func {{.*}} @_Z8tls_callji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int tls_call(unsigned i, int x) { return tls_table[i](x); }
extern const Gn weak_table[2];
__attribute__((weak)) extern const Gn weak_table[2] = {&one, &two};
// CHECK-LABEL: cir.func {{.*}} @_Z9weak_callji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int weak_call(unsigned i, int x) { return weak_table[i](x); }
struct WithTail { Gn a[2]; Gn tail; };
const WithTail with_tail = {{&one, &two}, &one};
// CHECK-LABEL: cir.func {{.*}} @_Z9tail_partji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int tail_part(unsigned i, int x) { return with_tail.a[i](x); }
struct WithHead { long head; Gn a[2]; };
const WithHead with_head = {0, {&one, &two}};
// CHECK-LABEL: cir.func {{.*}} @_Z9head_partji(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
int head_part(unsigned i, int x) { return with_head.a[i](x); }

// A local that is not const is not read as its global.
// CHECK-LABEL: cir.func {{.*}} @_Z9not_constmR1VRKS_(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
void not_const(unsigned long i, V &d, const V &s) {
  auto table = make();
  table[i](d, s);
}

// A const local written through a const_cast (undefined, but emitted) is not
// read as its global.
// CHECK-LABEL: cir.func {{.*}} @_Z12cast_writtenmR1VRKS_(
// CHECK-NOT: cir.switch
// CHECK: cir.call %
void cast_written(unsigned long i, V &d, const V &s) {
  constexpr auto table = make();
  const_cast<farray<Fn, 3> &>(table).e[1] = &disp<2>::dispatch;
  table[i](d, s);
}

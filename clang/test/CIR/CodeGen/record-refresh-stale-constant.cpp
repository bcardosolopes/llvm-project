// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir -emit-cir -ftrivial-auto-var-init=pattern %s -o %t.cir
// RUN: cir-opt %t.cir -o %t.roundtrip.cir
// RUN: FileCheck --input-file=%t.cir %s

// A function pointer whose return type is an incomplete record gets a
// placeholder function type in the record layout. Once the record is
// complete, CIRGen replaces the placeholder in the member types of every
// record in place. Constants built before that, here the initializer of `gs`
// and the pattern that `-ftrivial-auto-var-init` stores into `s`, must take
// the new member type too: their record constants are checked against the
// record's members when the module is read back.

template <class T> struct UP {
  T *p;
  ~UP();
};
struct T;
template <class R> struct Invoker {
  R (*call)(void *);
};
struct S {
  int a;
  Invoker<UP<T>> inv;
};

UP<T> callIt(void *);
S gs = {1, {&callIt}};

void use(S &);
void g() {
  S s;
  use(s);
}

void h() { UP<T> u = callIt(nullptr); }

// CHECK: !rec_Invoker3CUP3CT3E3E = !cir.record<struct "Invoker<UP<T>>" {!cir.ptr<!cir.func<(!cir.ptr<!void>) -> !rec_UP3CT3E>>}>

// CHECK-DAG: cir.global external @gs = #cir.const_record<{#cir.int<1> : !s32i, #cir.const_record<{#cir.global_view<@_Z6callItPv> : !cir.ptr<!cir.func<(!cir.ptr<!void>) -> !rec_UP3CT3E>>}> : !rec_Invoker3CUP3CT3E3E}> : !rec_S

// CHECK-DAG: cir.global "private" constant cir_private @__const._Z1gv.s = #cir.const_record<{{.*}}#cir.const_record<{#cir.ptr<-6148914691236517206 : i64> : !cir.ptr<!cir.func<(!cir.ptr<!void>) -> !rec_UP3CT3E>>}> : !rec_Invoker3CUP3CT3E3E}>

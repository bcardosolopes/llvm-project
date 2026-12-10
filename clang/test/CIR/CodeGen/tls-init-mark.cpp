// The access in a thread_local variable's wrapper stands for the variable's
// initializer until LoweringPrepare puts the call to it (_ZTH) in front.
// CIRGen marks that access `tls_init`; LoweringPrepare clears the mark.
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -std=c++20 -fclangir -emit-cir -clangir-disable-passes %s -o - | FileCheck %s --check-prefix=CIRGEN
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -std=c++20 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=PREPARED

// An inliner before LoweringPrepare copies the wrapper's access into its
// callers. LoweringPrepare puts the wrapper's initializer call in front of
// each marked copy and keeps the access, so the copy still gives the
// variable's address; the wrapper of a reference returns the referenced
// object. Without that, the initializers of `a`, `r` and `rc` and the
// destructor registration of `d` would never run.
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -std=c++20 -O2 -fclangir -emit-cir -mllvm -clangir-structured-inline -mllvm -clangir-structured-inline-policy=all -mllvm -clangir-structured-inline-threshold=1000 %s -o - | FileCheck %s --check-prefix=INLINED

extern "C" int printf(const char *, ...);
struct A { int v; A() : v(7) { printf("A init\n"); } };
thread_local A a;
thread_local int c = 3;
struct D { ~D(); };
thread_local D d;

int g_ = 7;
int &g() { return g_; }
thread_local int &r = g();
A &ga() { static A s; return s; }
thread_local A &rc = ga();

void touch() { (void)a; }
int readc() { return c; }
void touchd() { (void)d; }
int readr() { return r; }
int readrc() { return rc.v; }

// CIRGEN-LABEL: @_ZTW1a()
// CIRGEN-NEXT:    cir.get_global thread_local tls_init @a
// CIRGEN-LABEL: @_Z5touchv()
// CIRGEN-NEXT:    cir.call @_ZTW1a()
// CIRGEN-LABEL: @_Z5readcv()
// CIRGEN:         cir.get_global thread_local @c
// CIRGEN-LABEL: @_ZTW1d()
// CIRGEN-NEXT:    cir.get_global thread_local tls_init @d
// CIRGEN-LABEL: @_ZTW1c()
// CIRGEN-NEXT:    cir.get_global thread_local @c

// PREPARED-NOT: thread_local tls_init
// PREPARED-LABEL: @_ZTW1a()
// PREPARED-NEXT:    cir.call @_ZTH1a()
// PREPARED-NEXT:    cir.get_global thread_local @a
// PREPARED-LABEL: @_ZTW1d()
// PREPARED-NEXT:    cir.call @_ZTH1d()
// PREPARED-NEXT:    cir.get_global thread_local @d
// PREPARED-NOT: thread_local tls_init

// INLINED-NOT: thread_local tls_init
// INLINED-LABEL: @_Z5touchv()
// INLINED-NEXT:    cir.call @_ZTH1a()
// INLINED-NEXT:    cir.get_global thread_local @a
// INLINED-LABEL: @_Z6touchdv()
// INLINED-NEXT:    cir.call @_ZTH1d()
// INLINED-NEXT:    cir.get_global thread_local @d
// INLINED-LABEL: @_Z5readrv()
// INLINED:         cir.call @_ZTH1r()
// INLINED-NEXT:    %[[R:.*]] = cir.get_global thread_local @r : !cir.ptr<!cir.ptr<!s32i>>
// INLINED-NEXT:    %[[P:.*]] = cir.load {{.*}}%[[R]] : !cir.ptr<!cir.ptr<!s32i>>, !cir.ptr<!s32i>
// INLINED-NEXT:    cir.load {{.*}}%[[P]] : !cir.ptr<!s32i>, !s32i
// INLINED-LABEL: @_Z6readrcv()
// INLINED:         cir.call @_ZTH2rc()
// INLINED-NEXT:    %[[RC:.*]] = cir.get_global thread_local @rc : !cir.ptr<!cir.ptr<!rec_A>>
// INLINED-NEXT:    cir.load {{.*}}%[[RC]] : !cir.ptr<!cir.ptr<!rec_A>>, !cir.ptr<!rec_A>
// INLINED-NOT: thread_local tls_init

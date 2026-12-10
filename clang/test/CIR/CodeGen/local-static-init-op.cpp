// -fclangir-local-static-init-op emits each thread-safe function-local static
// with a dynamic initializer as a cir.local_static_init region, and
// LoweringPrepare lowers it to the guard protocol CIRGen emits without the
// option. The LLVM IR must be the same either way.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -fclangir -fcxx-exceptions -fexceptions -fclangir-local-static-init-op -clangir-disable-passes -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android30 -fclangir -fcxx-exceptions -fexceptions -fclangir-local-static-init-op -emit-cir %s -o %t.prepared.cir
// RUN: FileCheck --input-file=%t.prepared.cir %s --check-prefix=PREPARED

// RUN: %clang_cc1 -triple aarch64-linux-android30 -fclangir -fcxx-exceptions -fexceptions -O2 -disable-llvm-passes -emit-llvm %s -o %t.ll
// RUN: %clang_cc1 -triple aarch64-linux-android30 -fclangir -fcxx-exceptions -fexceptions -O2 -disable-llvm-passes -fclangir-local-static-init-op -emit-llvm %s -o %t.op.ll
// RUN: diff %t.ll %t.op.ll
// RUN: FileCheck --input-file=%t.op.ll %s --check-prefix=LLVM

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -O2 -disable-llvm-passes -emit-llvm %s -o %t.x86.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -O2 -disable-llvm-passes -fclangir-local-static-init-op -emit-llvm %s -o %t.x86.op.ll
// RUN: diff %t.x86.ll %t.x86.op.ll

// RUN: %clang_cc1 -triple aarch64-linux-android30 -fclangir -O2 -disable-llvm-passes -emit-llvm %s -o %t.noexc.ll
// RUN: %clang_cc1 -triple aarch64-linux-android30 -fclangir -O2 -disable-llvm-passes -fclangir-local-static-init-op -emit-llvm %s -o %t.noexc.op.ll
// RUN: diff %t.noexc.ll %t.noexc.op.ll

int compute(int);
int mayThrow() noexcept(false);

struct Obj {
  Obj(int v);
  ~Obj();
  int v;
};

struct Pod {
  int a, b;
};
Pod makePod();

// A trivially destructible static initialized from a call.
int callInit() {
  static int x = compute(1);
  return x;
}

// CIR-LABEL: cir.func {{.*}} @_Z8callInitv
// CIR: cir.local_static_init @_ZZ8callInitvE1x guard @_ZGVZ8callInitvE1x guard_bit0 {
// CIR: cir.cleanup.scope {
// CIR: cir.call exception @_Z7computei
// CIR: } cleanup {
// CIR: cir.call @__cxa_guard_abort
// CIR: cir.yield
// CIR-NOT: __cxa_guard_acquire
// CIR: cir.return

// PREPARED-NOT: cir.local_static_init

// The initializer reads the function's parameter.
int paramInit(int n) {
  static int x = compute(n);
  return x;
}

// CIR-LABEL: cir.func {{.*}} @_Z9paramIniti
// CIR: cir.local_static_init @_ZZ9paramInitiE1x guard @_ZGVZ9paramInitiE1x

// A static with a destructor registered at exit.
int withDtor() {
  static Obj o(7);
  return o.v;
}

// CIR-LABEL: cir.func {{.*}} @_Z8withDtorv
// CIR: cir.local_static_init @_ZZ8withDtorvE1o guard @_ZGVZ8withDtorvE1o
// CIR: __cxa_atexit

// A const static of class type, which gets llvm.invariant.start.
int constPod() {
  static const Pod p = makePod();
  return p.a;
}

// An array whose destructor runs through a helper.
int arrayDtor() {
  static Obj arr[2] = {Obj(1), Obj(2)};
  return arr[1].v;
}

// A reference.
int &refInit() {
  static int &r = *new int(compute(3));
  return r;
}

// An inline function: the guard is linkonce_odr in a COMDAT of its own.
inline int inlineFn() {
  static int y = mayThrow();
  return y;
}
int useInline() { return inlineFn(); }

// A template.
template <typename T> T tmpl() {
  static T t = T(compute(4));
  return t;
}
int useTmpl() { return tmpl<int>(); }

// A static whose initializer holds another static.
int nested() {
  static int outer = [] {
    static int inner = compute(5);
    return inner + 1;
  }();
  return outer;
}

// Not affected: thread-local statics and constant initializers.
int tls() {
  thread_local int t = compute(6);
  return t;
}
int constant() {
  static int c = 42;
  return c;
}

// CIR-LABEL: cir.func {{.*}} @_Z3tlsv
// CIR-NOT: cir.local_static_init
// CIR: cir.return

// LLVM-LABEL: define {{.*}} @_Z8callInitv
// LLVM: load atomic i8, ptr @_ZGVZ8callInitvE1x acquire
// LLVM: call i32 @__cxa_guard_acquire(ptr @_ZGVZ8callInitvE1x)
// LLVM: call void @__cxa_guard_release(ptr @_ZGVZ8callInitvE1x)

// REQUIRES: arm-registered-target
// RUN: %clang --target=armv7-none-linux-androideabi26 -std=c++20 -O1 \
// RUN:   -fclangir -fclangir-fat-objects -flto=full -ffat-lto-objects \
// RUN:   -fwhole-program-vtables -fvisibility=hidden -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a single-use=hidden' \
// RUN:   -o %t.out.cir
// RUN: FileCheck --input-file=%t.out.cir %s
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o %t.ll
// RUN: opt -passes=verify -disable-output %t.ll
//
// With absolute vtables and whole-program vtables, LoweringPrepare loads a
// virtual member function pointer's slot through a call of the stub
// `__cir_virtual_memptr_slot_load`, which the conversion rewrites into a type
// test and a load. Inlined where a call may unwind, as `Deleter`'s call
// operator into the noexcept destructor's synthetic `cir.try`, the stub call
// must stay a plain call: it does not unwind, and the conversion's rewrite
// of a call with an unwind destination lost the branch to its normal one.

struct Env {
  virtual void release(void *);
};

template <void (Env::*F)(void *)> struct Deleter {
  Env *env;
  void operator()(void *p) const {
    if (p)
      (env->*F)(p);
  }
};

struct Holder {
  void *p;
  Deleter<&Env::release> d;
  ~Holder() {
    void *q = p;
    p = nullptr;
    if (q)
      d(q);
  }
};

// CHECK-LABEL: cir.func {{.*}} @_ZN6HolderD2Ev(
// CHECK: cir.try synthetic
// CHECK-NOT: cir.call exception @__cir_virtual_memptr_slot_load
// CHECK: cir.call @__cir_virtual_memptr_slot_load
// CHECK: cir.return
void destroy(Holder *h) { h->~Holder(); }

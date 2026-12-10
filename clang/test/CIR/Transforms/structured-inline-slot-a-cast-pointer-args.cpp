// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -mconstructor-aliases \
// RUN:   -mllvm -cir-fold-all-structor-stubs \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=OFF
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a \
// RUN:   cast-pointer-args=true remarks=true' -o %t.out.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
//
// `Nonnull` adds nothing to `Ref`, so its destructor is `Ref`'s, and the
// object is destroyed with a call of `Ref`'s destructor on a `Nonnull`
// pointer. LLVM's opaque pointers do not tell the two apart; in ClangIR the
// parameter type differs from the argument's. With `cast-pointer-args`,
// slot-a inlines such a call with a bitcast of the argument to the
// parameter's type.

extern "C" void release(const void *);
extern "C" const void *make(int);
int use(const void *);

template <typename T> struct Ref {
  T p;
  Ref(T x) noexcept : p(x) {}
  __attribute__((always_inline)) ~Ref() noexcept { release(p); }
  T get() const noexcept { return p; }
};
template <typename T> struct Nonnull : public Ref<T> {
  Nonnull(T x) noexcept : Ref<T>(x) {}
};

// CIR-LABEL: cir.func {{.*}} @_Z1fi(
// CIR: cir.call @_ZN3RefIPKvED2Ev(%{{.*}}) {{.*}}: (!cir.ptr<!rec_Nonnull3Cconst_void_2A3E>) -> ()

// OFF: kept _ZN3RefIPKvED2Ev: signature

// REMARK-COUNT-2: inlined _ZN3RefIPKvED2Ev (always_inline)
// CHECK-LABEL: cir.func {{.*}} @_Z1fi(
// CHECK: cir.cast bitcast %{{.*}} : !cir.ptr<!rec_Nonnull3Cconst_void_2A3E> -> !cir.ptr<!rec_Ref3Cconst_void_2A3E>
// CHECK-NOT: cir.call @_ZN3RefIPKvED2Ev
// CHECK: cir.return
int f(int x) {
  Nonnull<const void *> b(make(x));
  Ref<const void *> a(make(x + 1));
  return use(a.get()) + use(b.get());
}

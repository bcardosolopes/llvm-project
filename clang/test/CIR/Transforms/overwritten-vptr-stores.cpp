// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mconstructor-aliases -emit-cir %s \
// RUN:   -o %t.cir
// RUN: cir-opt %t.cir --verify-each -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-overwritten-vptr-stores,cir-symbol-dce)' \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.cir --verify-each -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-symbol-dce)' \
// RUN:   -o - | FileCheck %s --check-prefix=BEFORE
// On ARM's 32-bit ABI constructors return `this`.
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mconstructor-aliases -emit-cir %s \
// RUN:   -o %t.arm.cir
// RUN: cir-opt %t.arm.cir --verify-each -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-overwritten-vptr-stores,cir-symbol-dce)' \
// RUN:   -o - | FileCheck %s --check-prefix=ARM
//
// cir-overwritten-vptr-stores erases a base constructor's vtable pointer
// store, whether a call to a constructor that does nothing else or the store
// itself, when the derived constructor's own store into the same vtable
// pointer follows and nothing in between may read it. A, B and E have their
// key functions elsewhere, so this unit only names their vtables through
// their inline constructors.

// The output holds D5's complete-object constructor first: the virtual base
// case, checked below with its source.
// CHECK-LABEL: cir.func {{.*}}@_ZN2D5C1Ev(
// CHECK-NEXT:    cir.base_class_addr
// CHECK-NEXT:    cir.call @_ZN1AC2Ev(
// CHECK:         cir.call exception @_ZN1VC2Ev(

struct A { virtual ~A(); virtual void f(); };
struct B { virtual ~B(); virtual void g(); };

// One base: the call to A's constructor goes, then A's constructor with it.
struct D1 final : A { D1(int v) : v(v) {} void f() override; int v; };
D1 *make1(int v) { return new D1(v); }
// BEFORE-LABEL: cir.func {{.*}}@_ZN2D1C2Ei(
// BEFORE:          cir.call @_ZN1AC2Ev(
// ARM-LABEL: cir.func {{.*}}@_ZN2D1C2Ei(
// ARM-NOT:     cir.call @_ZN1AC2Ev(
// ARM:         cir.return %arg0
// CHECK-LABEL: cir.func {{.*}}@_ZN2D1C2Ei(
// CHECK-NEXT:  cir.vtable.address_point(@_ZTV2D1,
// CHECK-NEXT:  cir.vtable.get_vptr %arg0
// CHECK-NEXT:  cir.get_member
// CHECK-NEXT:  cir.store {{.*}} tbaa(#tbaa_vptr)
// CHECK-NEXT:  cir.store
// CHECK-NEXT:  cir.return

// Two bases, at offsets 0 and 8: each call is followed by writes to other
// vtable pointers of the object only, then by its own.
struct D2 final : A, B { D2() {} void f() override; void g() override; };
D2 *make2() { return new D2; }
// CHECK-LABEL: cir.func {{.*}}@_ZN2D2C2Ev(
// CHECK-NOT:   cir.call @
// CHECK:       cir.return

// The derived store opens a cleanup scope (C's constructor calls a function
// that may throw): A's call goes. C's constructor reads its object (it hands
// `this` to use), so D3's call to it stays.
void use(A *);
struct C : A { C() { use(this); } };
struct D3 final : C { D3() {} };
D3 *make3() { return new D3; }
// CHECK-LABEL: cir.func {{.*}}@_ZN1CC2Ev(
// CHECK-NOT:   cir.call @_ZN1AC2Ev(
// CHECK:       cir.cleanup.scope {
// CHECK-NEXT:    cir.store {{.*}} tbaa(#tbaa_vptr)
// CHECK-NEXT:    cir.call exception @_Z3useP1A(
// CHECK-LABEL: cir.func {{.*}}@_ZN2D3C2Ev(
// CHECK:       cir.call @_ZN1CC2Ev(

// A chain: once A's call goes, E's constructor only stores its own address
// point, and D4's call to it goes too.
struct E : A { };
struct D4 final : E { D4() {} };
D4 *make4() { return new D4; }
// CHECK-NOT: cir.func {{.*}}@_ZN1EC2Ev(
// CHECK-LABEL: cir.func {{.*}}@_ZN2D4C2Ev(
// CHECK-NOT:   cir.call @
// CHECK:       cir.return

// A virtual base: V's constructor takes a VTT and reads the vtable pointer
// for the virtual base's offset, so the call to A's constructor before it
// stays.
struct V : virtual A { V() {} };
struct D5 final : V { D5() {} };
D5 *make5() { return new D5; }

// A noinline base constructor stays a call, as LLVM's pre-link pipeline
// keeps it; an optnone constructor keeps its calls.
struct N { virtual ~N(); __attribute__((noinline)) N() {} };
struct D6 final : N { D6() {} };
D6 *make6() { return new D6; }
struct D7 final : A { __attribute__((optnone, noinline)) D7() {} };
D7 *make7() { return new D7; }
// CHECK-LABEL: cir.func {{.*}}@_ZN2D6C2Ev(
// CHECK:         cir.call @_ZN1NC2Ev(
// CHECK-LABEL: cir.func {{.*}}@_ZN2D7C2Ev(
// CHECK:         cir.call @_ZN1AC2Ev(

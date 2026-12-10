// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -O1 -mconstructor-aliases -fclangir -emit-cir -mllvm -cir-fold-all-structor-stubs %s -o %t.cir
// RUN: FileCheck --check-prefix=NOD1 --input-file=%t.cir %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -O1 -mconstructor-aliases -fclangir -emit-llvm -disable-llvm-passes -mllvm -cir-fold-all-structor-stubs %s -o %t-cir.ll
// RUN: FileCheck --check-prefixes=LLVM,NOD1 --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -O1 -mconstructor-aliases -emit-llvm -disable-llvm-passes %s -o %t-ogcg.ll
// RUN: FileCheck --check-prefixes=LLVM,NOD1 --input-file=%t-ogcg.ll %s
//
// A user alias to a stub whose base variant is only declared keeps the stub:
// an alias must name a definition.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -O1 -mconstructor-aliases -fclangir -emit-llvm -disable-llvm-passes -mllvm -cir-fold-all-structor-stubs -DUSER_ALIAS %s -o - | FileCheck --check-prefix=ALIAS %s
// ALIAS: @a = alias void (ptr), ptr @_ZN4UserD1Ev
// ALIAS: define linkonce_odr void @_ZN4UserD1Ev(
//
// Without the option the stubs stay, as before.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -O1 -mconstructor-aliases -fclangir -emit-cir %s -o %t-off.cir
// RUN: FileCheck --check-prefix=OFF --input-file=%t-off.cir %s

// Three kinds of complete-object stubs that -cir-fold-all-structor-stubs folds
// into their base variant, so every reference names the base variant, as in
// classic CodeGen.
//
// First, a destructor with a trivial body over one base with a non-trivial
// destructor, at offset zero: CIRGen replaces its base-object variant by the
// base class's (tryEmitBaseDestructorAsAlias), and the complete-object
// variant becomes a stub calling the base class's D2. When this module only
// declares that D2, the stub is folded like a defined one.
//
// Second, a constructor taking an empty class by value, such as an allocator:
// the stub passes `#cir.undef` for it rather than its own argument.
//
// Third, the complete-object destructor of an abstract class, which CIRGen
// emits as a trap; the class's vtable names D2 instead, as in classic CodeGen.

struct Base { ~Base(); int x; };
struct Derived : Base {};
struct User : Base { ~User() {} };

struct VBase { virtual ~VBase(); };
struct VDerived : VBase { ~VDerived() override {} };

struct Iface {
  virtual ~Iface() = default;
  virtual void f() = 0;
};
struct Impl : Iface { void f() override; };

struct Alloc {};
template <class A> struct Guard {
  Guard(A a, unsigned long n) : n(n) {}
  unsigned long n;
};

#ifdef USER_ALIAS
extern "C" void a(User *) __attribute__((alias("_ZN4UserD1Ev")));
#endif

// The static object's destructor goes to __cxa_atexit.
User global_user;

void use() {
  Derived d;
  User u;
  VDerived *p = new VDerived;
  delete p;
  Guard<Alloc> g(Alloc(), 3);
  Impl impl;
}

// NOD1-NOT: @_ZN7DerivedD1Ev
// NOD1-NOT: @_ZN4UserD1Ev
// NOD1-NOT: @_ZN8VDerivedD1Ev
// NOD1-NOT: @_ZN5GuardI5AllocEC1ES0_m
// NOD1-NOT: @_ZN5IfaceD1Ev

// LLVM-DAG: @_ZTV5Iface = {{.*}}[ptr null, ptr @_ZTI5Iface, ptr @_ZN5IfaceD2Ev, ptr @_ZN5IfaceD0Ev, ptr @__cxa_pure_virtual]
// LLVM-DAG: @_ZTV8VDerived = {{.*}}[ptr null, ptr @_ZTI8VDerived, ptr @_ZN5VBaseD2Ev, ptr @_ZN8VDerivedD0Ev]
// LLVM: call {{.*}}@__cxa_atexit(ptr @_ZN4BaseD2Ev, ptr @global_user,
// LLVM: define {{.*}}@_Z3usev()
// LLVM: call void @_ZN5GuardI5AllocEC2ES0_m(ptr
// LLVM: call void @_ZN4BaseD2Ev(ptr
// LLVM: call void @_ZN4BaseD2Ev(ptr
// LLVM: define linkonce_odr void @_ZN8VDerivedD0Ev(
// LLVM: call void @_ZN5VBaseD2Ev(

// OFF-DAG: cir.func {{.*}}linkonce_odr @_ZN7DerivedD1Ev(
// OFF-DAG: cir.func {{.*}}linkonce_odr @_ZN4UserD1Ev(
// OFF-DAG: cir.func {{.*}}linkonce_odr @_ZN8VDerivedD1Ev(
// OFF-DAG: cir.func {{.*}}linkonce_odr @_ZN5GuardI5AllocEC1ES0_m(
// OFF-DAG: cir.func {{.*}}linkonce_odr @_ZN5IfaceD1Ev(

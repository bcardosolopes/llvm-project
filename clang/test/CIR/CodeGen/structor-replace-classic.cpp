// -cir-replace-structors-like-classic: every complete-object constructor and
// destructor that classic CodeGen replaces by its base-object variant
// (StructorCodegen::RAUW) is replaced in ClangIR too, whatever the body of the
// stub CIRGen emitted. Classic never looks at the body; without the option,
// LoweringPrepare folds only a stub that passes its arguments on unchanged
// and returns nothing.
//
// RUN: %clang_cc1 -std=c++20 -triple armv7-none-linux-androideabi26 -O1 -mconstructor-aliases -fcxx-exceptions -fexceptions -fclangir -emit-llvm -disable-llvm-passes -mllvm -cir-replace-structors-like-classic %s -o %t-arm-cir.ll
// RUN: FileCheck --check-prefixes=NOC1,KEEP,ARM --input-file=%t-arm-cir.ll %s
// RUN: %clang_cc1 -std=c++20 -triple armv7-none-linux-androideabi26 -O1 -mconstructor-aliases -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s -o %t-arm-ogcg.ll
// RUN: FileCheck --check-prefixes=NOC1,KEEP,ARM --input-file=%t-arm-ogcg.ll %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-none-linux-android26 -O1 -mconstructor-aliases -fcxx-exceptions -fexceptions -fclangir -emit-llvm -disable-llvm-passes -mllvm -cir-replace-structors-like-classic %s -o %t-a64-cir.ll
// RUN: FileCheck --check-prefixes=NOC1,KEEP,A64 --input-file=%t-a64-cir.ll %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-none-linux-android26 -O1 -mconstructor-aliases -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s -o %t-a64-ogcg.ll
// RUN: FileCheck --check-prefixes=NOC1,KEEP,A64 --input-file=%t-a64-ogcg.ll %s
//
// The CIR verifies after the fold. On ARM32 a structor returns `this`, so a
// call redirected to a base class's D2 must take that D2's result type.
// RUN: %clang_cc1 -std=c++20 -triple armv7-none-linux-androideabi26 -O2 -mconstructor-aliases -fcxx-exceptions -fexceptions -fclangir -emit-cir -mllvm -cir-replace-structors-like-classic %s -o %t-arm.cir
// RUN: cir-opt %t-arm.cir -o /dev/null
// RUN: %clang_cc1 -std=c++20 -triple aarch64-none-linux-android26 -O2 -mconstructor-aliases -fcxx-exceptions -fexceptions -fclangir -emit-cir -mllvm -cir-replace-structors-like-classic %s -o %t-a64.cir
// RUN: cir-opt %t-a64.cir -o /dev/null
//
// The same through the structured pipeline, on both targets.
// RUN: cir-opt %t-arm.cir -o /dev/null -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir-structured-ipsccp{erase-dead-tails=true evaluate-casts=true},cir.func(cir-peephole),cir.func(cir-generic-canonicalize),cir-overwritten-vptr-stores,cir-symbol-dce)'
// RUN: cir-opt %t-a64.cir -o /dev/null -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir-structured-ipsccp{erase-dead-tails=true evaluate-casts=true},cir.func(cir-peephole),cir.func(cir-generic-canonicalize),cir-overwritten-vptr-stores,cir-symbol-dce)'
//
// With the two other structor options, the same.
// RUN: %clang_cc1 -std=c++20 -triple armv7-none-linux-androideabi26 -O1 -mconstructor-aliases -fcxx-exceptions -fexceptions -fclangir -emit-llvm -disable-llvm-passes -mllvm -cir-replace-structors-like-classic -mllvm -cir-fold-all-structor-stubs -mllvm -cir-delegate-delegating-ctors %s -o - | FileCheck --check-prefixes=NOC1,KEEP,ARM %s
//
// Without the option, every ARM32 stub stays: it returns `this`.
// RUN: %clang_cc1 -std=c++20 -triple armv7-none-linux-androideabi26 -O1 -mconstructor-aliases -fcxx-exceptions -fexceptions -fclangir -emit-llvm -disable-llvm-passes %s -o - | FileCheck --check-prefix=OFF %s
//
// Without -mconstructor-aliases, classic emits C1 and ClangIR tags nothing,
// so the option changes nothing.
// RUN: %clang_cc1 -std=c++20 -triple armv7-none-linux-androideabi26 -O1 -fcxx-exceptions -fexceptions -fclangir -emit-llvm -disable-llvm-passes -mllvm -cir-replace-structors-like-classic %s -o - | FileCheck --check-prefix=NOALIAS %s
// RUN: %clang_cc1 -std=c++20 -triple armv7-none-linux-androideabi26 -O1 -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s -o - | FileCheck --check-prefix=NOALIAS %s

void f();

// An inline constructor and destructor.
struct S {
  S();
  ~S();
  int v;
};
inline S::S() : v(1) {}
inline S::~S() { v = 0; }

// A delegating constructor: its C1 does not call C2.
struct Dg {
  Dg(int n) : v(n) {}
  Dg() : Dg(0) {}
  int v;
};

// A destructor with a function-try-block: its D1 repeats the body.
struct FT {
  ~FT() try { f(); } catch (...) {}
};

// A variadic constructor: its C1 cannot pass the arguments on.
struct Va {
  Va(int n, ...) : v(n) {}
  int v;
};

// A template constructor.
template <class T> struct Tm {
  Tm(T t) : v(t) {}
  T v;
};

// The complete-object destructor in a vtable.
struct Poly {
  virtual ~Poly() {}
  int x;
};

// A class with a virtual base keeps C1.
struct VB {
  int b;
};
struct VD : virtual VB {
  VD() {}
};

// A trivial destructor over one base at offset zero: classic replaces D2 by
// the base class's D2, which this module only declares, and D1 by that.
struct Base2 {
  ~Base2();
  int x;
};
struct User2 : Base2 {
  ~User2() {}
};

// An abstract class: its D1 can never run, and classic replaces it too.
struct Iface {
  virtual ~Iface() = default;
  virtual void g() = 0;
};
struct Impl : Iface {
  void g() override;
};

// The same over a base whose D2 this module defines, for a polymorphic class,
// for an inheriting constructor, for an implicit destructor and for an
// extern template.
struct Base3 {
  ~Base3() { x = 0; }
  int x;
};
struct User3 : Base3 {
  ~User3() {}
};
struct Implicit3 : Base3 {};
struct PBase {
  virtual ~PBase() {}
  virtual void h() = 0;
};
struct PUser : PBase {
  ~PUser() {}
  void h() override {}
};
struct IBase {
  IBase(int n) : q(n) {}
  ~IBase() { q = 0; }
  int q;
};
struct IUser : IBase {
  using IBase::IBase;
  ~IUser() {}
};
template <class T> struct ETUser : Base3 {
  ~ETUser() {}
};
extern template struct ETUser<int>;

// Structors marked `used`: the used list names each base variant once.
struct U {
  __attribute__((used)) U() {}
  __attribute__((used)) ~U() {}
  int v;
};

// An out-of-line constructor: C1 is an alias of C2.
struct Ext {
  Ext();
};
Ext::Ext() {}

// An explicit instantiation definition: C1 is an alias in the C5 comdat.
template <class T> struct W {
  W() {}
};
template struct W<int>;

// The static object's destructor goes to __cxa_atexit.
S global_s;

S *make_s() { return new S; }

void use() {
  S s;
  Dg d;
  FT ft;
  Va va(1, 2);
  Tm<int> tm(3);
  Poly p;
  VD vd;
  User2 u2;
  Impl impl;
  U u;
  User3 u3;
  Implicit3 i3;
  PUser pu;
  IUser iu(1);
  ETUser<int> et;
}

// No complete-object variant classic replaces is defined or named.
// NOC1-NOT: {{@_ZN(1S|1U|2Dg|2FT|2Va|2TmIi|4Poly|5Iface)(C1|D1)E|@_ZN(5User2|5User3|9Implicit3|5PUser|5IUser)D[12]Ev|@_ZN5IUserCI1}}

// KEEP-DAG: @llvm.compiler.used = appending global [2 x ptr] [ptr @_ZN1UC2Ev, ptr @_ZN1UD2Ev]
// KEEP-DAG: @_ZN1WIiEC1Ev = weak_odr unnamed_addr alias {{.*}}, ptr @_ZN1WIiEC2Ev
// KEEP-DAG: @_ZN3ExtC1Ev = unnamed_addr alias {{.*}}, ptr @_ZN3ExtC2Ev
// KEEP-DAG: @_ZTV4Poly = linkonce_odr unnamed_addr constant {{.*}} ptr @_ZN4PolyD2Ev, ptr @_ZN4PolyD0Ev
// KEEP-DAG: call i32 @__cxa_atexit(ptr @_ZN1SD2Ev, ptr @global_s
// KEEP-DAG: define weak_odr {{.*}}@_ZN1WIiEC2Ev({{.*}} comdat($_ZN1WIiEC5Ev)
// KEEP-DAG: define linkonce_odr {{.*}}@_ZN2VDC1Ev(
// KEEP-DAG: define linkonce_odr {{.*}}@_ZN2FTD2Ev(
// KEEP-DAG: define linkonce_odr {{.*}}@_ZN2DgC2Ev(
// KEEP-DAG: define linkonce_odr {{.*}}@_ZN2VaC2Eiz(
// KEEP-DAG: @_ZTV5Iface = linkonce_odr unnamed_addr constant {{.*}} ptr @_ZN5IfaceD2Ev, ptr @_ZN5IfaceD0Ev
// KEEP-DAG: call {{.*}}@_ZN5Base2D2Ev(
// KEEP-DAG: define linkonce_odr {{.*}}@_ZN5Base3D2Ev(
// KEEP-DAG: @_ZTV5PUser = linkonce_odr unnamed_addr constant {{.*}} ptr @_ZN5PBaseD2Ev,

// ARM-DAG: call noundef ptr @_ZN1SC2Ev(ptr noundef nonnull align 4 dereferenceable(4) @global_s)
// ARM-DAG: noundef ptr @_ZN2TmIiEC2Ei(
// ARM-DAG: noundef ptr (ptr, i32, ...) @_ZN2VaC2Eiz(
// A64-DAG: call void @_ZN1SC2Ev(ptr noundef nonnull align 4 dereferenceable(4) @global_s)
// A64-DAG: void @_ZN2TmIiEC2Ei(
// A64-DAG: void (ptr, i32, ...) @_ZN2VaC2Eiz(

// OFF-DAG: define linkonce_odr noundef ptr @_ZN1SC1Ev(
// OFF-DAG: define linkonce_odr noundef ptr @_ZN1SD1Ev(
// OFF-DAG: @_ZTV4Poly = {{.*}} ptr @_ZN4PolyD1Ev,

// NOALIAS-DAG: define linkonce_odr noundef ptr @_ZN1SC1Ev(
// NOALIAS-DAG: define linkonce_odr noundef ptr @_ZN1SD1Ev(
// NOALIAS-DAG: @_ZTV4Poly = {{.*}} ptr @_ZN4PolyD1Ev,

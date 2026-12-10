// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -mconstructor-aliases -fclangir -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --check-prefix=DEFAULT --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -mconstructor-aliases -fclangir -mllvm -cir-delegate-delegating-ctors -emit-llvm %s -o %t-cir-on.ll
// RUN: FileCheck --check-prefix=BASE --input-file=%t-cir-on.ll %s
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -mconstructor-aliases -emit-llvm %s -o %t-ogcg.ll
// RUN: FileCheck --check-prefix=BASE --input-file=%t-ogcg.ll %s
// RUN: FileCheck --check-prefix=FOLDED --input-file=%t-cir-on.ll %s
// RUN: FileCheck --check-prefix=FOLDED --input-file=%t-ogcg.ll %s

// A delegating constructor of a class without virtual bases. The complete- and
// base-object variants are the same function. Classic CodeGen (OGCG) drops the
// complete-object variant under -mconstructor-aliases, so the module refers to
// the base-object variants only, including the target of the delegation.
//
// By default CIRGen emits the complete-object variant with its own body, so
// LoweringPrepare cannot fold it, and that body calls the target's
// complete-object constructor. A shared library built this way imports a
// different symbol than one built by OGCG: libc++'s inline delegating
// `random_device()` makes the library import
// `random_device::random_device(const string&)` as C1 where OGCG imports C2.
// With -cir-delegate-delegating-ctors the complete-object variant becomes a
// call to the base-object variant, LoweringPrepare folds it, and CIR imports
// what OGCG imports.

struct Dev {
  Dev() : Dev(42) {}
  explicit Dev(int token);
  int v;
};

int use_dev() {
  Dev d;
  return d.v;
}

// DEFAULT-DAG: define linkonce_odr void @_ZN3DevC1Ev(
// DEFAULT-DAG: call void @_ZN3DevC1Ei(
// DEFAULT-DAG: declare void @_ZN3DevC1Ei(

// BASE-DAG: call void @_ZN3DevC2Ev(
// BASE-DAG: define linkonce_odr void @_ZN3DevC2Ev(
// BASE-DAG: call void @_ZN3DevC2Ei(
// BASE-DAG: declare void @_ZN3DevC2Ei(

// The parameter is forwarded, as for libc++'s
// `directory_iterator(const path&) : directory_iterator(p, nullptr)`.

struct Path {
  Path(const Path &);
  ~Path();
};

struct Iter {
  explicit Iter(const Path &p) : Iter(p, nullptr) {}
  Iter(const Path &p, int *ec);
  int v;
};

int use_iter(const Path &p) {
  Iter it(p);
  return it.v;
}

// DEFAULT-DAG: call void @_ZN4IterC1ERK4PathPi(

// BASE-DAG: call void @_ZN4IterC2ERK4Path(
// BASE-DAG: define linkonce_odr void @_ZN4IterC2ERK4Path(
// BASE-DAG: call void @_ZN4IterC2ERK4PathPi(

// A body that can throw after the target constructor finished destroys the
// object through the base-object destructor in the base-object variant.

void may_throw();

struct Guarded {
  Guarded() : Guarded(1) { may_throw(); }
  explicit Guarded(int);
  ~Guarded();
};

void use_guarded() { Guarded g; }

// DEFAULT-DAG: call void @_ZN7GuardedC1Ei(

// BASE-DAG: call void @_ZN7GuardedC2Ev(
// BASE-DAG: define linkonce_odr void @_ZN7GuardedC2Ev(
// BASE-DAG: call void @_ZN7GuardedC2Ei(
// BASE-DAG: invoke void @_Z9may_throwv()
// BASE-DAG: call void @_ZN7GuardedD2Ev(

// With a virtual base the two variants differ, and the complete-object
// variant keeps its own body under the option too.

struct VB {
  VB();
};

struct WithVBase : virtual VB {
  WithVBase() : WithVBase(3) {}
  explicit WithVBase(int);
};

void use_vbase() { WithVBase w; }

// BASE-DAG: call void @_ZN9WithVBaseC1Ev(
// BASE-DAG: define linkonce_odr void @_ZN9WithVBaseC1Ev(
// BASE-DAG: call void @_ZN9WithVBaseC1Ei(

// No complete-object variant of a delegating constructor of a class without
// virtual bases, nor of its target, is defined or referenced anywhere.
// FOLDED-NOT: {{_ZN3DevC1|_ZN4IterC1|_ZN7GuardedC1}}

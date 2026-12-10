// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-translate --cir-to-llvmir %t.cir -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s \
// RUN:   -o - | FileCheck %s --check-prefix=CLASSIC

// CIRGen loads the member function pointer `*fn` when it evaluates that
// argument, before it builds the by-value `Tup` temporary with `Tup`'s copy
// constructor. CallConvLowering loads the pointer again at the constructor
// call, after the copy constructor; classic CodeGen passes the value it
// loaded first. C++ allows both orders: the initializations of the
// parameters are indeterminately sequenced. CallConvLowering keeps its order
// for member function pointers because no pass moves their loads across a
// write (clang/CIR/Dialect/Transforms/MovedLoads.h), and changing it would
// change code for no benefit.

struct Obj {
  void f();
};
using Fn = void (Obj::*)();
struct Tup {
  Tup(const Tup &);
  int x;
};
struct Msg {
  Msg(Obj &, Fn, Tup);
};

// CHECK-LABEL: define {{.*}}@_Z4makeR3ObjRMS_FvvER3Tup(
// CHECK: invoke void @_ZN3TupC1ERKS_(
// CHECK: %[[C:.*]] = load [2 x i64], ptr %1
// CHECK-NEXT: invoke void @_ZN3MsgC1ER3ObjMS0_FvvE3Tup({{.*}}[2 x i64] %[[C]],
// CLASSIC-LABEL: define {{.*}}@_Z4makeR3ObjRMS_FvvER3Tup(
// CLASSIC: %[[V:.*]] = load { i64, i64 }, ptr %{{.*}}
// CLASSIC: invoke void @_ZN3TupC1ERKS_(
// CLASSIC: store { i64, i64 } %[[V]], ptr %[[L:.*]],
// CLASSIC-NEXT: %[[C:.*]] = load [2 x i64], ptr %[[L]]
// CLASSIC-NEXT: invoke void @_ZN3MsgC1ER3ObjMS0_FvvE3Tup({{.*}}[2 x i64] %[[C]],
Msg *make(Obj &o, Fn &fn, Tup &t) { return new Msg(o, fn, t); }

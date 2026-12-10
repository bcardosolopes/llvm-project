// A class declared `class` in one unit and defined `struct` in another is one
// type: after the slot (a) inliner puts the accessor in each unit's function,
// cir-link must give both units one `SceneObject`, in either order.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir -O1 %t/a.cpp -o %t/a.cir
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir -O1 %t/b.cpp -o %t/b.cir
// RUN: cir-opt %t/a.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir-symbol-dce)' -o %t/a.inl.cir
// RUN: cir-opt %t/b.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir-symbol-dce)' -o %t/b.inl.cir
// RUN: cir-link %t/a.inl.cir %t/b.inl.cir -o %t/ab.cir
// RUN: FileCheck %s --input-file=%t/ab.cir --check-prefixes=CHECK,AB
// RUN: cir-link %t/b.inl.cir %t/a.inl.cir -o %t/ba.cir
// RUN: FileCheck %s --input-file=%t/ba.cir --check-prefixes=CHECK,BA

// AB: !rec_SceneObject = !cir.record<class "SceneObject" {!s32i}>
// BA: !rec_SceneObject = !cir.record<struct "SceneObject" {!s32i}>
// CHECK-NOT: "SceneObject
// CHECK: cir.func {{.*}}@_Z4use{{A|B}}R6Holder
// CHECK:   cir.get_member %{{.*}}[0] {name = "_value"} : !cir.ptr<!rec_raw_ptr3CSceneObject3E> -> !cir.ptr<!cir.ptr<!rec_SceneObject>>
// CHECK: cir.func {{.*}}@_Z4use{{A|B}}R6Holder
// CHECK:   cir.get_member %{{.*}}[0] {name = "_value"} : !cir.ptr<!rec_raw_ptr3CSceneObject3E> -> !cir.ptr<!cir.ptr<!rec_SceneObject>>

//--- a.cpp
class SceneObject;
template <class T> struct raw_ptr {
  T *_value;
  T *get() const { return _value; }
};
struct Holder { raw_ptr<SceneObject> p; };
SceneObject *useA(Holder &h) { return h.p.get(); }

//--- b.cpp
struct SceneObject { int x; };
template <class T> struct raw_ptr {
  T *_value;
  T *get() const { return _value; }
};
struct Holder { raw_ptr<SceneObject> p; };
int useB(Holder &h) { return h.p.get()->x; }

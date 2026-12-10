// Virtual function elimination for classes with no linkage outside the unit:
// a slot no call site can load is nulled. Slots a class with outside linkage
// declares can be called from other units and stay; so do the slots of a
// class a virtual member function pointer names.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy %s -o %t.cir
// RUN: cir-opt %t.cir -cir-hierarchy-devirt="devirt=false vfe=true" -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -fexperimental-relative-c++-abi-vtables -emit-cir \
// RUN:   -mllvm -clangir-class-hierarchy %s -o %t.rel.cir
// RUN: cir-opt %t.rel.cir -cir-hierarchy-devirt="devirt=false vfe=true" \
// RUN:   -o - | FileCheck %s --check-prefix=RELATIVE
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-hierarchy-vfe %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -fexperimental-relative-c++-abi-vtables -emit-cir \
// RUN:   -mllvm -clangir-hierarchy-vfe %s -o - \
// RUN:   | FileCheck %s --check-prefix=RELATIVE

struct Iface { virtual int api() const = 0; virtual ~Iface(); };

namespace {
struct Engine : Iface {
  int api() const override { return 0; }
  virtual int run() const { return 1; }
  virtual int debugDump() const { return 2; }
};
struct Turbo : Engine {
  int run() const override { return 3; }
  int debugDump() const override { return 4; }
};
struct Pointed { virtual int a() const { return 5; } virtual int b() const { return 6; } };
}

int useEngine(int k) {
  Engine *e = k ? new Turbo() : new Engine();
  return e->run();
}
Iface *escape() { return new Turbo(); }
int usePointed(int k) {
  Pointed p;
  int (Pointed::*mp)() const = k ? &Pointed::a : &Pointed::b;
  return (p.*mp)();
}

// Engine's slots: api and the two destructors (Iface's), then run and
// debugDump. Nothing calls debugDump.
// CHECK-DAG: @_ZTVN12_GLOBAL__N_16EngineE = #cir.vtable<{#cir.const_array<[{{.*}}#cir.global_view<@_ZNK12_GLOBAL__N_16Engine3apiEv> : !cir.ptr<!u8i>, #cir.global_view<@_ZN12_GLOBAL__N_16EngineD1Ev> : !cir.ptr<!u8i>, #cir.global_view<@_ZN12_GLOBAL__N_16EngineD0Ev> : !cir.ptr<!u8i>, #cir.global_view<@_ZNK12_GLOBAL__N_16Engine3runEv> : !cir.ptr<!u8i>, #cir.ptr<null> : !cir.ptr<!u8i>]>
// CHECK-DAG: @_ZTVN12_GLOBAL__N_15TurboE = #cir.vtable<{#cir.const_array<[{{.*}}#cir.global_view<@_ZNK12_GLOBAL__N_15Turbo3runEv> : !cir.ptr<!u8i>, #cir.ptr<null> : !cir.ptr<!u8i>]>
// CHECK-DAG: @_ZTVN12_GLOBAL__N_17PointedE = #cir.vtable<{#cir.const_array<[{{.*}}#cir.global_view<@_ZNK12_GLOBAL__N_17Pointed1aEv> : !cir.ptr<!u8i>, #cir.global_view<@_ZNK12_GLOBAL__N_17Pointed1bEv> : !cir.ptr<!u8i>]>
// The relative ABI's null entry is a zero offset.
// RELATIVE: @_ZTVN12_GLOBAL__N_15TurboE = #cir.vtable<{#cir.const_array<[{{.*}}@_ZNK12_GLOBAL__N_15Turbo3runEv{{.*}} : !s32i, #cir.int<0> : !s32i]>

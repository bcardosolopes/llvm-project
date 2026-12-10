// The class hierarchy table: under -clangir-class-hierarchy CIRGen describes
// each polymorphic class as a cir.class_info op, names each virtual call's
// static class and slot with cir.vtable.load_virtual_fn, and marks the classes
// of new-expressions and globals. The lowering expands it all away: the LLVM
// IR is the same with and without the table, for both vtable ABIs.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-cir \
// RUN:   -mllvm -clangir-class-hierarchy %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-cir \
// RUN:   -fexperimental-relative-c++-abi-vtables \
// RUN:   -mllvm -clangir-class-hierarchy %s -o - \
// RUN:   | FileCheck %s --check-prefix=RELATIVE
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm -O2 \
// RUN:   %s -o %t.off.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm -O2 \
// RUN:   -mllvm -clangir-class-hierarchy %s -o %t.on.ll
// RUN: diff %t.off.ll %t.on.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm -O2 \
// RUN:   -fexperimental-relative-c++-abi-vtables %s -o %t.rel.off.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm -O2 \
// RUN:   -fexperimental-relative-c++-abi-vtables \
// RUN:   -mllvm -clangir-class-hierarchy %s -o %t.rel.on.ll
// RUN: diff %t.rel.off.ll %t.rel.on.ll
//

struct Base {
  virtual int f();
  virtual int g() { return 2; }
  virtual int p() = 0;
  virtual ~Base();
};
struct Left { virtual int l() { return 3; } virtual ~Left() {} };
struct Derived final : Base, Left {
  int f() override;
  int p() override { return 4; }
  int l() override { return 5; }
};
struct V { virtual int v() { return 6; } };
struct WithVBase : virtual V { int v() override { return 7; } };
namespace {
struct Local : Base { int p() override { return 8; } };
}

// CHECK: module {{.*}}attributes {cir.class_hierarchy,
// OFF-NOT: cir.class_hierarchy
// OFF-NOT: cir.dynamic_type

// A global of class type names its class, whatever type its initializer has.
// CHECK: cir.global external @global = {{.*}}cir.dynamic_type = @"class:_ZTS7Derived"
Derived global;

// CHECK-LABEL: cir.func {{.*}} @_Z6callItP4Base
// CHECK: %[[VPTR:.*]] = cir.load {{.*}} : !cir.ptr<!cir.vptr>, !cir.vptr
// CHECK: %[[FN:.*]] = cir.vtable.load_virtual_fn %[[VPTR]], @"class:_ZTS4Base"[1] {alignment = 8 : i64}
// CHECK: cir.call %[[FN]](
// OFF-LABEL: cir.func {{.*}} @_Z6callItP4Base
// OFF: cir.vtable.get_virtual_fn_addr {{.*}}[1]
// RELATIVE-LABEL: cir.func {{.*}} @_Z6callItP4Base
// RELATIVE: cir.vtable.load_virtual_fn {{.*}}, @"class:_ZTS4Base"[1] relative :
int callIt(Base *b) { return b->g(); }

// A new-expression's value is a complete object of the allocated class.
// CHECK-LABEL: cir.func {{.*}} @_Z11makeDerivedv
// CHECK: cir.cast bitcast {{.*}} -> !cir.ptr<!rec_Derived> {cir.dynamic_type = @"class:_ZTS7Derived"}
Base *makeDerived() { return new Derived(); }
Base *makeLocal() { return new Local(); }

int viaMemberPointer(Base *b, int (Base::*mp)()) { return (b->*mp)(); }
int (Base::*takeG())() { return &Base::g; }
int useVBase() { WithVBase w; V &v = w; return v.v(); }

// The table. A pure virtual slot has no function; an inline method is one a
// unit that names it must emit itself.
// CHECK: cir.class_info linkonce_odr @"class:_ZTS4Base" {abstract,
// CHECK-SAME: address_points = [#cir.vtable_address_point<bases = [@"class:_ZTS4Base"], offset = 0, vtable_index = 0, address_point_index = 2, offset_to_top = 0, slots = [
// CHECK-SAME: #cir.vtable_slot<kind = method, fn = @_ZN4Base1fEv, fn_type = !cir.func<(!cir.ptr<!rec_Base>) -> !s32i>>,
// CHECK-SAME: #cir.vtable_slot<kind = method, fn = @_ZN4Base1gEv, fn_type = !cir.func<(!cir.ptr<!rec_Base>) -> !s32i>, may_be_absent = true>,
// CHECK-SAME: #cir.vtable_slot<kind = pure>,
// CHECK-SAME: #cir.vtable_slot<kind = complete_dtor, fn = @_ZN4BaseD1Ev{{.*}}>,
// CHECK-SAME: #cir.vtable_slot<kind = deleting_dtor, fn = @_ZN4BaseD0Ev{{.*}}>]>]
// CHECK-SAME: bases = [], key_function = @_ZN4Base1fEv, record = !rec_Base, type_id = "_ZTS4Base", typeinfo = @_ZTI4Base, virtual_member_pointer, vtable = @_ZTV4Base}

// A secondary base's address point holds this-adjusting thunks.
// CHECK: cir.class_info linkonce_odr @"class:_ZTS7Derived" {
// CHECK-SAME: #cir.vtable_address_point<bases = [@"class:_ZTS7Derived", @"class:_ZTS4Base"], offset = 0, vtable_index = 0,
// CHECK-SAME: #cir.vtable_address_point<bases = [@"class:_ZTS4Left"], offset = 8, vtable_index = 1, address_point_index = 2, offset_to_top = -8, slots = [
// CHECK-SAME: #cir.vtable_slot<kind = method, fn = @_ZThn8_N7Derived1lEv, {{.*}}, is_thunk = true, may_be_absent = true>,
// CHECK-SAME: bases = [#cir.class_base<base = @"class:_ZTS4Base", offset = 0>, #cir.class_base<base = @"class:_ZTS4Left", offset = 8>], final,

// A class in an anonymous namespace has no linkage outside the unit.
// CHECK: cir.class_info internal @"class:_ZTSN12_GLOBAL__N_15LocalE" {
// CHECK-SAME: hidden_lto_visibility, local,

// CHECK: cir.class_info linkonce_odr @"class:_ZTS9WithVBase" {
// CHECK-SAME: bases = [#cir.class_base<base = @"class:_ZTS1V", offset = 0, is_virtual = true>],
// CHECK-SAME: virtual_bases,

// OFF-NOT: cir.class_info
// OFF-NOT: cir.vtable.load_virtual_fn

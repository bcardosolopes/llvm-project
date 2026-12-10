// A dynamic_cast to a final class may be emitted as a compare of the object's
// vtable pointer with the class's vtable only if all objects of the class use
// one vtable address. -cir-exact-dynamic-cast-unique-vtables-check makes
// ClangIR use the rule of classic CodeGen (hasUniqueVTablePointer). Without
// the option, ClangIR emits the compare also under -fno-assume-unique-vtables.

// Without the option, ClangIR ignores -fno-assume-unique-vtables.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fclangir -fno-assume-unique-vtables -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CMP,KEYED-CMP

// -fno-assume-unique-vtables: no compare, as in classic CodeGen.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fclangir -fno-assume-unique-vtables -mllvm -cir-exact-dynamic-cast-unique-vtables-check -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CALL
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fno-assume-unique-vtables -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CALL
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fexperimental-relative-c++-abi-vtables -O1 -fclangir -fno-assume-unique-vtables -mllvm -cir-exact-dynamic-cast-unique-vtables-check -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CALL
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fexperimental-relative-c++-abi-vtables -O1 -fno-assume-unique-vtables -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CALL

// Unique vtables: the option keeps the compare.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fclangir -mllvm -cir-exact-dynamic-cast-unique-vtables-check -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CMP,KEYED-CMP
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CMP,KEYED-CMP
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fexperimental-relative-c++-abi-vtables -O1 -fclangir -mllvm -cir-exact-dynamic-cast-unique-vtables-check -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CMP,KEYED-CMP

// Hidden visibility: a vtable without a key function can have one copy in
// each module, so the cast calls the runtime. A vtable with a key function
// has one definition, so the cast keeps the compare.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fclangir -fvisibility=hidden -mllvm -cir-exact-dynamic-cast-unique-vtables-check -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CMP
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fvisibility=hidden -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CMP

// -fapple-kext: no compare.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fclangir -fapple-kext -mllvm -cir-exact-dynamic-cast-unique-vtables-check -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CALL
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -fapple-kext -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FINAL-CALL,KEYED-CALL

struct A {
  virtual ~A();
};

// No key function: the vtable is emitted in every module that uses it.
struct B final : A {};

// Key function: the vtable has one definition.
struct K final : A {
  virtual void f();
};

struct C {
  virtual ~C();
};

struct D final : private C {};

B *ptr_final(A *a) { return dynamic_cast<B *>(a); }

// CHECK-LABEL: define {{.*}}ptr @_Z9ptr_finalP1A(
// FINAL-CMP-NOT: @__dynamic_cast
// FINAL-CMP:     icmp eq ptr {{.*}}@_ZTV1B
// FINAL-CMP-NOT: @__dynamic_cast
// FINAL-CALL:    call {{.*}}ptr @__dynamic_cast(ptr {{.*}}, ptr {{.*}}@_ZTI1A, ptr {{.*}}@_ZTI1B, i64 0)
// CHECK:         ret ptr

K *ptr_keyed(A *a) { return dynamic_cast<K *>(a); }

// CHECK-LABEL: define {{.*}}ptr @_Z9ptr_keyedP1A(
// KEYED-CMP-NOT: @__dynamic_cast
// KEYED-CMP:     icmp eq ptr {{.*}}@_ZTV1K
// KEYED-CMP-NOT: @__dynamic_cast
// KEYED-CALL:    call {{.*}}ptr @__dynamic_cast(ptr {{.*}}, ptr {{.*}}@_ZTI1A, ptr {{.*}}@_ZTI1K, i64 0)
// CHECK:         ret ptr

B &ref_final(A &a) { return dynamic_cast<B &>(a); }

// CHECK-LABEL: define {{.*}}ptr @_Z9ref_finalR1A(
// FINAL-CMP-NOT: @__dynamic_cast
// FINAL-CMP:     icmp eq ptr {{.*}}@_ZTV1B
// FINAL-CMP-NOT: @__dynamic_cast
// FINAL-CALL:    call {{.*}}ptr @__dynamic_cast(ptr {{.*}}, ptr {{.*}}@_ZTI1A, ptr {{.*}}@_ZTI1B, i64 0)
// CHECK:         call void @__cxa_bad_cast()

// D has no public path to C, so the compare form is a constant null.
D *private_base(C *c) { return dynamic_cast<D *>(c); }

// CHECK-LABEL: define {{.*}}ptr @_Z12private_baseP1C(
// FINAL-CMP-NOT: @__dynamic_cast
// FINAL-CMP:     ret ptr null
// FINAL-CALL:    call {{.*}}ptr @__dynamic_cast(ptr {{.*}}, ptr {{.*}}@_ZTI1C, ptr {{.*}}@_ZTI1D, i64 -2)

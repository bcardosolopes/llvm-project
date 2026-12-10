// Devirtualization from the class hierarchy table, by rule: a local object, a
// new-expression's result, a global or member (counting the classes between
// the call's static class and the object's class while its constructor or
// destructor runs), a class with no linkage outside the unit, whose derived
// classes are all here, the `this` of such a class's method, and a parameter
// of a function whose callers are all here. A parameter of an external class
// stays virtual.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy %s -o %t.cir
// RUN: cir-opt %t.cir -cir-hierarchy-devirt="stats-file=%t.json" \
// RUN:   -o %t.devirt.cir
// RUN: FileCheck %s --input-file=%t.devirt.cir
// RUN: FileCheck %s --input-file=%t.devirt.cir --check-prefix=ADDR
// RUN: FileCheck %s --input-file=%t.json --check-prefix=STATS
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-hierarchy-devirt %s -o %t.pipeline.cir
// RUN: FileCheck %s --input-file=%t.pipeline.cir
// RUN: FileCheck %s --input-file=%t.pipeline.cir --check-prefix=ADDR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-llvm -O1 -mllvm -clangir-hierarchy-devirt %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM

struct Base {
  virtual int f();
  virtual int g();
  virtual ~Base();
};
struct Derived : Base { int f() override; };
struct Holder { int pad; Derived d; };
Holder holder;
// A qualified call declares Derived::f, which another unit defines.
int direct(Derived &d) { return d.Derived::f(); }

// Other::f is defined in another unit and named nowhere here: the pass
// declares it from the slot's function type.
struct Other : Base { int f() override; };
// CHECK-LABEL: cir.func {{.*}} @_Z8useOtherv
// CHECK: cir.get_global @_ZN5Other1fEv
int useOther() { Base *b = new Other(); return b->f(); }

// CHECK-LABEL: cir.func {{.*}} @_Z8useLocalv
// CHECK-NOT: cir.vtable.load_virtual_fn
// CHECK: cir.get_global @_ZN7Derived1fEv
// CHECK-NOT: cir.vtable.load_virtual_fn
// CHECK: cir.return
// LLVM-LABEL: define {{.*}} @_Z8useLocalv
// LLVM: call {{.*}} @_ZN7Derived1fEv(
int useLocal() { Derived d; Base &b = d; return b.f(); }

// CHECK-LABEL: cir.func {{.*}} @_Z6useNewv
// CHECK: cir.get_global @_ZN7Derived1fEv
// CHECK-NOT: cir.vtable.load_virtual_fn
// CHECK: cir.return
int useNew() { Base *b = new Derived(); return b->f(); }

// While `holder.d` is constructed, Base's vtable is installed in it, and a
// call through another path than `this` dispatches to Base::f. Both classes
// put Base::g in slot 1, so that call is direct; slot 0 is not.
// CHECK-LABEL: cir.func {{.*}} @_Z9useMemberv
// CHECK: cir.vtable.load_virtual_fn {{.*}}, @"class:_ZTS4Base"[0]
// CHECK: cir.get_global @_ZN4Base1gEv
// CHECK: cir.return
int useMember() { Base *b = &holder.d; return b->f() + b->g(); }

namespace {
struct Codec { virtual int encode(int) const = 0; virtual int extra() const { return 1; } };
struct Plain : Codec { int encode(int x) const override { return x; } };
struct Fancy : Plain { int extra() const override { return 2; } };
struct Never : Codec { int encode(int x) const override { return -x; } };
}

// Never is not instantiated, so its vtable is never installed: encode has one
// candidate. extra has two.
// CHECK-LABEL: cir.func {{.*}}useCodec
// CHECK: cir.get_global @_ZNK12_GLOBAL__N_15Plain6encodeEi
// CHECK: cir.vtable.load_virtual_fn {{.*}}, @"class:_ZTSN12_GLOBAL__N_15CodecE"[1]
static int useCodec(const Codec *c) { return c->encode(3) + c->extra(); }
int useSealed(int k) {
  Codec *c = k ? static_cast<Codec *>(new Fancy()) : new Plain();
  return useCodec(c);
}

// Its address is taken, so its callers are not all known: the sealed class
// decides.
// ADDR-LABEL: cir.func {{.*}}useCodecByAddress
// ADDR: cir.get_global @_ZNK12_GLOBAL__N_15Plain6encodeEi
static int useCodecByAddress(const Codec *c) { return c->encode(1); }
static int (*codecFn)(const Codec *) = useCodecByAddress;
int callThroughPointer() { Plain p; return codecFn(&p); }

// CHECK-LABEL: cir.func {{.*}} @_Z8useParamP4Base
// CHECK: cir.vtable.load_virtual_fn {{.*}}, @"class:_ZTS4Base"[0]
int useParam(Base *b) { return b->f(); }

// A function whose callers are all here: its parameter holds what they pass,
// a local Derived and a new Derived.
// CHECK-LABEL: cir.func {{.*}}callerKnown
// CHECK: cir.get_global @_ZN7Derived1fEv
static int callerKnown(Base *b) { return b->f(); }
int useCallers(int k) { Derived d; return callerKnown(&d) + callerKnown(new Derived()); }

// The `this` of a method of a class with no linkage outside the unit: the
// call names Base, but the object is a Leaf or a class derived from it, and
// every such class is here. The method is virtual, so its callers are not
// all known.
namespace {
struct Leaf : Base {
  int f() override { return 9; }
  virtual int viaThis() { return g() + f(); }
};
}
// CHECK-LABEL: cir.func {{.*}}Leaf7viaThis
// CHECK: cir.get_global @_ZN4Base1gEv
// CHECK: cir.get_global @_ZN12_GLOBAL__N_14Leaf1fEv
Base *makeLeaf() { Leaf *l = new Leaf(); l->viaThis(); return l; }

// STATS: "sites":
// STATS-SAME: "devirt_local":1,"devirt_new":3,"devirt_storage":1,"devirt_sealed":1,
// STATS-SAME: "devirt_this":2,"devirt_callers":2,"kept_external":1,"kept_multi":2,"kept_absent":0,
// STATS-SAME: "declarations_added":1,

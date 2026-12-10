// A call on an object while a base's constructor runs reaches the base's
// function. The known-callers walk reaches the object through the
// constructors' `this`, so it must treat the object as under construction.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy %s -o %t.cir
// RUN: cir-opt %t.cir -cir-hierarchy-devirt -o - | FileCheck %s

namespace {
struct Base {
  int seen;
  Base() { seen = hook(); }
  virtual ~Base() {}
  virtual int f() { return 1; }
  // Called only from Base's constructor, on an object being made.
  int hook() { return f(); }
};
struct Derived : Base {
  int f() override { return 2; }
};
} // namespace

int makeLocal() {
  Derived d;
  return d.seen;
}
int makeNew() {
  Base *b = new Derived();
  int r = b->seen;
  delete b;
  return r;
}

// CHECK-LABEL: cir.func {{.*}}4Base4hookEv
// CHECK-NOT: @_ZN12_GLOBAL__N_17Derived1fEv
// CHECK: cir.return

// The same through the `this` rule: Derived2 is only ever made where the walk
// cannot see the storage, so its constructor's `this` is Derived2 or a class
// derived from it. Inside Base2's constructor it is still a Base2.
namespace {
struct Base2 {
  int seen;
  Base2() { seen = hook(); }
  virtual ~Base2() {}
  virtual int f() { return 1; }
  int hook() { return f(); }
};
struct Derived2 : Base2 {
  int f() override { return 2; }
};
} // namespace

void *operator new(decltype(sizeof(0)), void *p) noexcept;
int makeIn(void *storage) {
  Base2 *b = new (storage) Derived2();
  return b->seen;
}

// CHECK-LABEL: cir.func {{.*}}5Base24hookEv
// CHECK-NOT: @_ZN12_GLOBAL__N_18Derived21fEv
// CHECK: cir.return

// Through the `this` rule: retire() runs Base3's destructor on itself, and
// the walk knows only that retire()'s `this` is a Derived3 or a class derived
// from it. Inside Base3's destructor the object is a Base3.
namespace {
struct Base3 {
  int seen;
  ~Base3() { seen = hook(); }
  virtual int f() { return 1; }
  int hook() { return f(); }
};
struct Derived3 : Base3 {
  int f() override { return 2; }
  void retire() { this->Base3::~Base3(); }
};
} // namespace

void retireAll(void *p) { static_cast<Derived3 *>(p)->retire(); }

// CHECK-LABEL: cir.func {{.*}}5Base34hookEv
// CHECK-NOT: @_ZN12_GLOBAL__N_18Derived31fEv
// CHECK: cir.return

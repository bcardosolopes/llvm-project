// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-mark-dtor-vptr-resets \
// RUN:   -mllvm -skip-local-dtor-vptr-resets %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-llvm -flto=full -flto-unit -fwhole-program-vtables \
// RUN:   -mllvm -clangir-mark-dtor-vptr-resets \
// RUN:   -mllvm -skip-local-dtor-vptr-resets %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM

// With -clangir-mark-dtor-vptr-resets and -skip-local-dtor-vptr-resets both
// on, ClangIR drops the resets of a class that only this translation unit
// can name and that no class of it derives from, and marks every other
// reset for the whole-app step. A class that qualifies for both loses its
// store with its mark; the others keep the store and the mark.

struct Ext {
  virtual ~Ext();
  virtual void f();
};
Ext::~Ext() { f(); }

namespace {
// Only this unit names it, and nothing derives from it: dropped.
struct Leaf : Ext {
  ~Leaf() override;
};
Leaf::~Leaf() { f(); }

// Only this unit names it, but Child derives from it: kept and marked.
// Child itself has no subclass: dropped.
struct Parent : Ext {
  ~Parent() override;
};
Parent::~Parent() { f(); }
struct Child : Parent {
  ~Child() override;
};
Child::~Child() { f(); }
} // namespace

void use() {
  Leaf l;
  Child c;
}

// CIR-LABEL: cir.func {{.*}}@_ZN3ExtD2Ev(
// CIR:         cir.store {{.*}} {cir.dtor_vptr_reset = ["_ZTS3Ext", "public"]}

// CIR-LABEL: cir.func {{.*}}@_ZN12_GLOBAL__N_16ParentD2Ev(
// CIR:         cir.vtable.address_point(@_ZTVN12_GLOBAL__N_16ParentE
// CIR:         cir.store {{.*}} {cir.dtor_vptr_reset = ["_ZTSN12_GLOBAL__N_16ParentE", "hidden"]}

// CIR-LABEL: cir.func {{.*}}@_ZN12_GLOBAL__N_15ChildD2Ev(
// CIR-NOT:     cir.vtable.address_point(@_ZTVN12_GLOBAL__N_15ChildE
// CIR-NOT:     cir.dtor_vptr_reset
// CIR:         cir.return

// CIR-LABEL: cir.func {{.*}}@_ZN12_GLOBAL__N_14LeafD2Ev(
// CIR-NOT:     cir.vtable.address_point(@_ZTVN12_GLOBAL__N_14LeafE
// CIR-NOT:     cir.dtor_vptr_reset
// CIR:         cir.return

// LLVM-LABEL: define {{.*}}void @_ZN3ExtD2Ev(
// LLVM:         store ptr {{.*}}@_ZTV3Ext{{.*}}, !dtor_vptr_reset

// LLVM-LABEL: define {{.*}}void @_ZN12_GLOBAL__N_16ParentD2Ev(
// LLVM:         store ptr {{.*}}@_ZTVN12_GLOBAL__N_16ParentE{{.*}}, !dtor_vptr_reset

// LLVM-LABEL: define {{.*}}void @_ZN12_GLOBAL__N_15ChildD2Ev(
// LLVM-NOT:     @_ZTVN12_GLOBAL__N_15ChildE
// LLVM-NOT:     !dtor_vptr_reset
// LLVM:         ret void

// LLVM-LABEL: define {{.*}}void @_ZN12_GLOBAL__N_14LeafD2Ev(
// LLVM-NOT:     @_ZTVN12_GLOBAL__N_14LeafE
// LLVM-NOT:     !dtor_vptr_reset
// LLVM:         ret void

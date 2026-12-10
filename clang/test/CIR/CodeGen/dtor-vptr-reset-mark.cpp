// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-mark-dtor-vptr-resets %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-mlir=llvm -mllvm -clangir-mark-dtor-vptr-resets %s -o - \
// RUN:   | FileCheck %s --check-prefix=MLIR
// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-llvm -flto=full -flto-unit -fwhole-program-vtables \
// RUN:   -mllvm -clangir-mark-dtor-vptr-resets %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android21 -fclangir \
// RUN:   -emit-llvm -flto=full -flto-unit -fwhole-program-vtables %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF

// A destructor resets each vtable pointer of its object to its own class's
// vtable group before its body runs. With -clangir-mark-dtor-vptr-resets
// each such store names the destructor's class by the type identifier its
// vtable's type metadata uses, so that a whole-program step that proves the
// class has no subclass can delete it. Constructors' stores, and the
// destructors of classes with virtual bases (whose base destructor takes its
// vtable pointers from a VTT), are not marked.

// OFF-NOT: dtor_vptr_reset

// LLVM: @_ZTVN12_GLOBAL__N_11HE = internal {{.*}}, align 8, !type ![[HTYPE:[0-9]+]],

struct A {
  A();
  virtual ~A();
  virtual void f();
  int x;
};
A::A() {}
A::~A() { f(); }

// CIR-LABEL: cir.func {{.*}}@_ZN1AC2Ev(
// CIR-NOT:     cir.dtor_vptr_reset
// CIR:       }

// CIR-LABEL: cir.func {{.*}}@_ZN1AD2Ev(
// CIR:         %[[VP:.*]] = cir.vtable.address_point(@_ZTV1A, address_point = <index = 0, offset = 2>)
// CIR:         cir.store {{.*}}%[[VP]], %{{.*}} {cir.dtor_vptr_reset = ["_ZTS1A", "public"]}

// MLIR-LABEL: llvm.func {{.*}}@_ZN1AD2Ev(
// MLIR:         llvm.store {{.*}} {{{.*}}cir.dtor_vptr_reset = ["_ZTS1A", "public"]{{.*}}} : !llvm.ptr, !llvm.ptr

// LLVM-LABEL: define {{.*}}void @_ZN1AD2Ev(
// LLVM:         store ptr getelementptr inbounds inrange(-16, 24) ({ [5 x ptr] }, ptr @_ZTV1A, i32 0, i32 0, i32 2), ptr %{{.*}}, align 8, !dtor_vptr_reset ![[A:[0-9]+]]

struct B : A {
  ~B() override;
};
B::~B() { f(); }

// CIR-LABEL: cir.func {{.*}}@_ZN1BD2Ev(
// CIR:         cir.store {{.*}} {cir.dtor_vptr_reset = ["_ZTS1B", "public"]}

// LLVM-LABEL: define {{.*}}void @_ZN1BD2Ev(
// LLVM:         store ptr {{.*}}@_ZTV1B{{.*}}, !dtor_vptr_reset ![[B:[0-9]+]]

// Every vtable pointer of a class with a secondary base, each with the
// class's own type identifier.
struct I {
  virtual void g();
  virtual ~I();
};
struct M : A, I {
  ~M() override;
};
M::~M() { f(); }

// CIR-LABEL: cir.func {{.*}}@_ZN1MD2Ev(
// CIR:         cir.vtable.address_point(@_ZTV1M, address_point = <index = 0, offset = 2>)
// CIR:         cir.store {{.*}} {cir.dtor_vptr_reset = ["_ZTS1M", "public"]}
// CIR:         cir.vtable.address_point(@_ZTV1M, address_point = <index = 1, offset = 2>)
// CIR:         cir.store {{.*}} {cir.dtor_vptr_reset = ["_ZTS1M", "public"]}

// LLVM-LABEL: define {{.*}}void @_ZN1MD2Ev(
// LLVM:         store ptr {{.*}}@_ZTV1M, i32 0, i32 0, i32 2), ptr %{{.*}}, align 8, !dtor_vptr_reset ![[M:[0-9]+]]
// LLVM:         store ptr {{.*}}@_ZTV1M, i32 0, i32 1, i32 2), ptr %{{.*}}, align 8, !dtor_vptr_reset ![[M]]

// A virtual base: not marked.
struct V : virtual A {
  ~V() override;
};
V::~V() { f(); }

// CIR-LABEL: cir.func {{.*}}@_ZN1VD2Ev(
// CIR-NOT:     cir.dtor_vptr_reset
// CIR:       }

// A class with internal linkage: its type identifier is hidden, and in LLVM
// IR the store and the vtable's !type share one distinct node.
namespace {
struct H {
  virtual ~H();
  virtual void h();
};
H::~H() { h(); }
void H::h() {}
} // namespace
void useH() { H h; }

// CIR-LABEL: cir.func {{.*}}@_ZN12_GLOBAL__N_11HD2Ev(
// CIR:         cir.store {{.*}} {cir.dtor_vptr_reset = ["_ZTSN12_GLOBAL__N_11HE", "hidden"]}

// LLVM-LABEL: define internal void @_ZN12_GLOBAL__N_11HD2Ev(
// LLVM:         store ptr {{.*}}@_ZTVN12_GLOBAL__N_11HE{{.*}}, !dtor_vptr_reset ![[H:[0-9]+]]

// A final class's destructor makes no store at all.
struct F final : A {
  ~F() override;
};
F::~F() { f(); }

// CIR-LABEL: cir.func {{.*}}@_ZN1FD2Ev(
// CIR-NOT:     cir.store {{.*}}cir.vtable
// CIR-NOT:     cir.dtor_vptr_reset
// CIR:       }

// LLVM-DAG: ![[A]] = !{!"_ZTS1A"}
// LLVM-DAG: ![[B]] = !{!"_ZTS1B"}
// LLVM-DAG: ![[M]] = !{!"_ZTS1M"}
// LLVM-DAG: ![[H]] = !{![[HID:[0-9]+]]}
// LLVM-DAG: ![[HTYPE]] = !{i64 16, ![[HID]]}
// LLVM-DAG: ![[HID]] = distinct !{}
